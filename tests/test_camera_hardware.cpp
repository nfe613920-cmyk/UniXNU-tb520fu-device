// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/ServiceOwner.h"
#include "CameraCciModel.h"
#include <map>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace lapis_camera;
namespace {
constexpr unsigned sm=0x15000000, cc=0xade0000, rsc=0x17a20000, tcs=rsc+0xd00;
constexpr unsigned own=tcs+1344, cb=sm+(128+71)*4096, ife=0xaccb000;
enum Failure { good, privacy, window, db, missingLock, busyTcs, pllTimeout, sourceTimeout,
               noSupply, noTiming, conflict, noFrame, noIrq, failedRoute, fence, timeout, stolen, releaseBusy, fault };

enum Mode { attachFail, pass, shared, reject, hidden, badVote, irqFault, rxFault, deny, wedged, maskFail, lateIrq, missingDone, lost };
Mode mode=pass;
struct ModelBus;
ModelBus *current;
unsigned shown;
void (*handler)(void *);
void *context;

struct ModelBus final : Machine, Owner {
    std::map<unsigned,unsigned> regs;
    unsigned slot, port, opened=0, allocations=0, polls=0, shared=0, releases=0, enables=0;
    bool held=false, irqOn=false, dataReady=false, tablesReady=false, cpu=false;
    bool streaming=false, fenced=false, locked=false;
    Failure fail;
    Model queue;
    uint64_t *tables=nullptr;
    uint8_t *frame=nullptr;
    ModelBus(unsigned s, Failure f) : slot(s),port(s==1 ? 0xac16000 : 0xac15000),fail(f) {
        regs[rsc]=0x30200; regs[rsc+12]=0x800c8104;
        regs[own+0x28]=fail!=busyTcs;
        regs[sm]=1<<10; regs[sm+32]=0x48000080;
        regs[sm+36]=0x60000050; regs[sm+40]=0x1555;
        regs[cc+0x132bc]=1;
        if (fail==conflict) regs[sm+0x800]=0x80200800;
    }
    bool enter(const Profile &,uint8_t &s,uint8_t &l) override {
        assert(!held);
        s=fail==noTiming ? 0 : 36;
        l=slot==2 ? 0x81 : 0xd5;
        return held=fail!=privacy;
    }
    void leave() override {
        assert(held && !opened && !irqOn && !streaming && !locked);
        assert(regs[cc+0x132bc]==1 && !regs[0x126004] && !regs[cc+4]);
        assert(!regs[0xf105004] && !regs[cc+0x132ec] && !regs[0xac131e0]);
        held=false;
    }
    bool aggregate(const unsigned *v,unsigned *active,unsigned *idle) override {
        for (unsigned i=0;i<5;++i) { active[i]=v[i]; idle[i]=i<3 ? 0 : 0x40000000; }
        return fail!=noSupply;
    }
    bool bankIrq(unsigned b,bool on) override {
        assert(locked && b==71 && irqOn!=on);
        if (fail==noIrq) return false;
        irqOn=on;
        return true;
    }
    bool fenceWriters() override {
        assert(!regs[ife+0x1400] && !streaming);
        return fenced=fail!=fence;
    }
    bool indicated() override { return held; }
    bool receiverError() override { return false; }
    bool open(unsigned a,unsigned) override {
        assert(held && a!=0xf177000 && a!=0xf148000 && a!=0xf149000);
        return ++opened!=8 || fail!=window;
    }
    void close() override { opened=0; }
    bool lock(Shared k) override {
        assert(!locked);
        if (fail==missingLock) return false;
        locked=true;
        shared=unsigned(k);
        return true;
    }
    void unlock(Shared k) override { assert(locked && shared==unsigned(k)); locked=false; }
    unsigned irq(unsigned mask,unsigned value) override {
        assert(locked && !shared && mask==4);
        unsigned v=regs[tcs];
        regs[tcs]=(v&~mask)|(value&mask);
        return v;
    }
    bool lookup(const char *key,QcomRpmhResource &r) override {
        if (fail==db) return false;
        const char *names[]={"mxc.lvl","mmcx.lvl","mx.lvl","MM1","MM0","ldoi2"};
        for (unsigned i=0;i<6;++i) if (!strcmp(key,names[i])) {
            r.address=(i<3 ? 0x30000 : i<5 ? 0x50000 : 0x40000)+32*i;
            r.level_count=3;
            r.levels[2]=320;
            r.levels[1]=256;
            return true;
        }
        return false;
    }
    bool allocate(Memory &mem,unsigned n,unsigned bits) override {
        assert(locked && bits==48 && allocations<2);
        if (allocations && fail==noFrame) return false;
        mem={calloc(1,n),allocations ? 0x94000000u : 0x90000000u,n,nullptr};
        if (!allocations++) tables=static_cast<uint64_t *>(mem.va);
        else frame=static_cast<uint8_t *>(mem.va);
        return true;
    }
    void freeMemory(Memory &mem) override {
        assert(!irqOn && !(regs[cb]&1) && allocations);
        --allocations;
        free(mem.va);
        mem={};
    }
    void sync(Memory &mem,bool forCpu) override {
        if (forCpu) {
            assert(fenced && !irqOn && !(regs[cb]&1) && mem.va==frame);
            cpu=true;
        } else if (mem.va==frame) dataReady=true;
        else {
            assert(dataReady && mem.va==tables);
            tablesReady=true;
            unsigned pages=((slot==2 ? 2400000 : 4118528)+4095)/4096;
            assert(tables[0]==0x90001003 && !tables[1] && !tables[512]);
            assert(tables[513]==0x90002003 && tables[514]==0x90003003 && !tables[515]);
            for (unsigned i=0;i<1024;++i) {
                auto pte=tables[1024+i];
                if (i>=pages) assert(!pte);
                else {
                    assert((pte&0xfffffffff000ull)==0x94000000u+i*4096);
                    assert((pte&(3ull<<53))==(3ull<<53));
                }
            }
        }
    }
    unsigned get(unsigned a) override {
        if (a-port<4096) return queue.get(a-port);
        if (a==cb+0x7f4 && fail==timeout && fenced) return 1;
        return regs[a];
    }
    void put(unsigned a,unsigned v) override {
        assert(held && !(a&3));
        if (a-port<4096) {
            queue.put(a-port,v);
            if (a==port+4) queue.cells[0xc0c/4]=1<<24;
            if (a==port+8) {
                unsigned sid=(queue.words[1]>>4)&127;
                if (v==2 || v==8)
                    queue.cells[(slot==2 ? 0x218 : 0x118)/4]=sid==0x50 ? 0xb00 :
                        slot==0 ? 0xa01300 : slot==1 ? 0xa21300 : 0x52eb00;
                else if ((queue.words[2]&0xffffff)==0x139)
                    streaming=(queue.words[2]>>24)==1;
            }
            return;
        }
        if (a-sm<0x100000) {
            assert(locked && shared==1);
            if (a==cb+0x58) { regs[a]&=~v; return; }
            if (a==cb && (v&1)) assert(irqOn && tablesReady && regs[cb+4]==1);
            if (a==sm+0x844 && v && fail==failedRoute) return;
        }
        if (a==0xf105004 && (v&2)) ++enables;
        if (a==tcs+8) regs[tcs+4]&=~v;
        if (a==own+0x24 && (v&(1<<24))) {
            assert(locked && !shared && (regs[tcs]&4));
            if (current && !enables && regs[own+0x38]==0x30000)
                assert(regs[own+0x3c]==2 && regs[own+0x54]==1);
            if (current && !enables && regs[own+0x38]==0x50060) {
                assert(regs[own+0x3c]==0x60100020 && regs[own+0x54]==0x60080040);
            }
            regs[tcs+4]=4;
            for (unsigned i=0;i<3;++i) regs[own+0x40+24*i]=0x10100;
            if (regs[own+0x38]==0x400a4 && !regs[own+0x3c]) ++releases;
        }
        if (a==cc+4) regs[cc]=(regs[cc]&~0x80000000u)|
            ((v && fail!=pllTimeout) ? 0x80000000 : 0);
        constexpr unsigned roots[]={0x132d4,0x10034,0x10018,0x1325c,0x131a4,0x131cc,0x131e8,
            0x15000,0x1501c,0x15054,0x13238,0x1104c,0x150e4,0x15104,0x15164,0x13000,0x13028};
        for (unsigned off:roots) if (a==cc+off && !(fail==sourceTimeout && off==0x10018))
            v&=~1u;
        if (a==cc+0x132bc) v=(v&0xfff)|((v&1) ? 0 : 0x80000000);
        if (a==0xac1305c) {
            assert((regs[cc+0x131bc]&1) && (regs[cc+0x131c8]&1));
            regs[a+4]=v;
            if (current && !v && polls) {
                assert(!streaming && !regs[ife+0x1400] && shown);
                regs[a+4]=mode==deny ? 2 : mode==wedged ? 1 : 0;
                fenced=!regs[a+4];
            }
        }
        if (a==ife+16) regs[ife+0x7c]=1;
        if (a==ife+0x84) regs[ife+0x7c]&=~v;
        if (a==ife+0xf4) regs[ife+0xec]&=~v;
        if (a==ife+0x1220) regs[ife+0x1228]&=~v;
        if (a==ife+0x1400 && v) {
            assert(regs[sm+0x840]==0x80000800 && regs[sm+0x844]==0x80000820);
            assert(regs[sm+0xc40]==71 && regs[sm+0xc44]==71 && regs[ife+0x1404]==0x2000);
        }
        regs[a]=v;
    }
    void delay(unsigned us) override {
        if (!streaming || us!=1000) return;
        assert(++polls==1 && frame && !cpu);
        frame[0]=123;
        regs[ife+0xec]=24;
        regs[ife+0x1228]=mode==missingDone ? 0 : 2;
        if (current && mode==irqFault) handler(context);
        if (fail==releaseBusy) regs[own+0x28]=0;
        if (fail==fault) regs[cb+0x58]=2;
        if (fail==stolen) regs[sm+0xc40]=69;
    }
    ArmSmmu4KIo registers() override {
        return {this,0x100000,
            [](void *c,size_t o,uint32_t *v){ *v=static_cast<ModelBus *>(c)->get(sm+o); return 0; },
            [](void *c,size_t o,uint64_t *v){ auto &r=static_cast<ModelBus *>(c)->regs;
                *v=r[sm+o]|(uint64_t(r[sm+o+4])<<32); return 0; },
            [](void *c,size_t o,uint32_t v){ static_cast<ModelBus *>(c)->put(sm+o,v); return 0; },
            [](void *c,size_t o,uint64_t v){ auto &r=static_cast<ModelBus *>(c)->regs;
                r[sm+o]=v; r[sm+o+4]=v>>32; return 0; },[](void *){return 0;}};
    }
};
struct Board final : Controller {
    explicit Board(Platform &h) : Controller(h) {}
    bool identifyPmic() override { return true; }
    bool ldo(unsigned,bool) override { return true; }
};
}
extern "C" int armcpu_spi_attach(unsigned id,bool edge,void (*fn)(void *),void *arg,unsigned *,uint64_t *)
{
    assert(id==433 && !edge && !handler && current->locked);
    if (mode==attachFail) return -1;
    handler=fn;
    context=arg;
    current->irqOn=true;
    return 0;
}
extern "C" int armcpu_spi_mask(unsigned id,bool masked)
{
    assert(id==433);
    if (mode==maskFail && masked) return -1;
    if (mode==lateIrq && masked) {
        mode=pass;
        handler(context);
        mode=lateIrq;
    }
    current->irqOn=!masked;
    return 0;
}

static void checkService()
{
    unsigned previous=0;
    for (unsigned slot=0;slot<3;++slot) for (unsigned n=0;n<=lost;++n) {
        mode=Mode(n);
        if (mode==attachFail && slot) continue;
        ModelBus bus(slot,good);
        current=&bus;
        Services services{
            &bus,
            [](void *,unsigned s,Grant &g) {
                assert(!current->held && current->slot==s);
                g={{2,0,1,0x60100001,0x60004040},71,36,uint8_t(s==2 ? 0x81 : 0xd5),
                   true,true,true,true,true};
                if (mode==shared) g.ldoi2Idle=false;
                if (mode==badVote) g.other[4]=0xffffffff;
                return current->held=true;
            },
            [](void *) { assert(!shown); current->leave(); },
            [](void *,unsigned t,const uint32_t *pixels,unsigned width) {
                assert(t && !shown && !current->opened && width==16);
                assert(!pixels[0] && pixels[119]==0xff30d158 && pixels[23]==0xff000000);
                shown=t;
                return mode!=reject;
            },
            [](void *,unsigned t) {
                assert(t==shown);
                return mode!=hidden && !(mode==lost && current->polls);
            },
            [](void *,unsigned t) {
                assert(shown==t && !current->opened && !current->irqOn);
                shown=0;
            },
            [](void *,unsigned) { return (mode==rxFault || mode==missingDone) && current->polls; }
        };
        ServiceOwner owner(bus,services);
        Hardware hw(bus,owner);
        Board board(hw);
        Sensor sensor(board);
        auto result=sensor.capture(slot);
        if (mode==pass) {
            assert(result==Result::ok && bus.cpu && bus.fenced && hw.data());
            hw.discard();
        } else {
            assert(result!=Result::ok && !hw.data());
            if (mode>=irqFault) assert(bus.polls==1);
            if (mode==shared || mode==reject || mode==hidden || mode==badVote)
                assert(!bus.enables && !bus.polls);
            if (mode==deny || mode==wedged || mode==maskFail || mode==missingDone) {
                assert(result==Result::cleanup && shown && shown!=previous);
                previous=shown;
                assert(bus.held && bus.allocations==2 && !bus.cpu);
                ServiceOwner competitor(bus,services);
                Profile p{};
                uint8_t a=0,b=0;
                assert(!competitor.enter(p,a,b));
                if (mode==missingDone) {
                    assert(!bus.fenced && bus.regs[0xac13060]==1);
                    bus.regs[ife+0x1228]=2; // late completion permits cleanup only
                } else {
                    bus.regs[0xac13060]=0;
                    bus.fenced=true;
                }
            }
            if (mode==missingDone) {
                assert(sensor.stop()==Result::cleanup && !bus.allocations && !hw.data());
                assert(bus.held && shown);
            }
            mode=pass;
            assert(sensor.stop()==Result::ok && !hw.data());
        }
        assert(!bus.held && !bus.allocations && !shown && !bus.irqOn && !bus.locked);
        current=nullptr;
    }
    puts("Service owner: three captures, exclusive lease, privacy, ARC/BCM, IRQ and drain failures passed");
}

int main()
{
    for (unsigned slot=0;slot<3;++slot) for (unsigned i=0;i<=fault;++i) {
        ModelBus bus(slot,Failure(i));
        Hardware hw(bus,bus);
        Board board(hw);
        Sensor sensor(board);
        auto result=sensor.capture(slot);
        if (i==good) {
            assert(result==Result::ok && bus.cpu && bus.releases==1 && bus.enables==1);
            assert(hw.data() && static_cast<const uint8_t *>(hw.data())[0]==123);
            assert(sensor.capture(slot)==Result::busy); // caller still owns first frame
            hw.discard();
            assert(!hw.data() && !bus.allocations);
            bus.polls=0;
            bus.dataReady=bus.tablesReady=bus.cpu=bus.fenced=false;
            assert(sensor.capture(slot)==Result::ok && bus.cpu && bus.fenced);
            assert(bus.releases==2 && bus.enables==2 && hw.data());
        } else {
            assert(result!=Result::ok && !hw.data());
            if (i==stolen || i==timeout || i==fence)
                assert(bus.allocations==2 && bus.held && !bus.cpu);
            if (i==stolen) bus.regs[sm+0xc40]=71;
            if (i==timeout) {
                bus.regs[sm+0x840]=0x80000041;
                bus.regs[sm+0xc40]=42;
            }
            if (i==busyTcs || i==releaseBusy) bus.regs[own+0x28]=1;
            bus.fail=good;
            assert(sensor.stop()==Result::ok && !hw.data() && !bus.allocations);
            if (i==timeout) assert(bus.regs[sm+0x840]==0x80000041 && bus.regs[sm+0xc40]==42);
        }
        hw.discard();
        assert(!bus.held && !bus.allocations && !bus.locked);
    }
    checkService();
    printf("6 captures across 3 hardware models and %u injected resource/DMA failures passed\n",3*fault);
}
