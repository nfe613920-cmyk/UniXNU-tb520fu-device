// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/BoardServices.h"
#include "CameraCciModel.h"
#include "../package/Tb520fuCamera/ProbeDiagnostic.h"
#include "../package/Tb520fuCamera/BankWindow.h"
#include "../package/Tb520fuCamera/DisplayLease.h"
#include <map>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace lapis_camera;
namespace {
constexpr unsigned sm=0x15000000, cc=0xade0000, rsc=0x17a20000, tcs=rsc+0xd00;
constexpr unsigned own=tcs+1344, cb=sm+(128+62)*4096, ife=0xaccb000;
enum Failure { good, privacy, window, db, missingLock, busyTcs, pllTimeout, sourceTimeout,
               noSupply, noTiming, conflict, noFrame, noIrq, failedRoute, fence, timeout, stolen, releaseBusy, badRoot, badAsid, overrun, wrongDone, layoutDrift, noPixels, shortRow, skippedRow, slotDrift, preArmDrift, aliasSid, aliasBank, policyDrift, invalidMode, invalidMv, busConstraint, rootMoved, asidMoved, actlrMoved, modeMoved, mvMoved, fault };

enum Mode { attachFail, pass, shared, reject, hidden, badVote, irqFault, rxFault, deny, wedged, maskFail, lateIrq, missingDone, lost };
Mode mode=pass;
struct ModelBus;
ModelBus *current;
unsigned shown;
void (*handler)(void *);
void *context;

struct ModelBus final : Machine, Owner, RailAuthority, Ife2Authority {
    unsigned rx=ife, wm=0xaccc400, busBase=0xaccc200, done=2;
    bool reserved2=false, live2=false;
    unsigned issue=0;
    void fullRoute() {
        rx=0xacbc000; wm=0xac82500; busBase=0xac80c00; done=0x4000;
        regs[cc+0x12054]=1;
        regs[cc+0x12058]=0x8000;
        regs[0xacb6008]=1;
    }
    unsigned reserveIfe2() override {
        assert(!reserved2 && !live2);
        if (issue==1) return 0;
        reserved2=true;
        return 42;
    }
    bool startIfe2(unsigned key,unsigned hz,unsigned csid) override {
        assert(reserved2 && key==42 && hz==466000000 && csid==400000000);
        assert(regs[cc+0x12058]==0x10000 && regs[0xac13060]==1);
        live2=true;
        for (unsigned off:{0x12080,0x1208c,0x12098,0x13250,0x15100}) regs[cc+off]=1;
        regs[cc+0x1206c]=issue==4 ? 0x105 : 0x601;
        regs[cc+0x1323c]=0x105;
        return issue!=3;
    }
    bool clocksLive(unsigned key) const override { return reserved2 && live2 && key==42; }
    bool stopIfe2(unsigned key) override {
        assert(clocksLive(key) && !regs[0xac13060] && (!allocations || (cpu && fenced)) && !irqOn);
        if (issue==7) return false;
        for (unsigned off:{0x12080,0x1208c,0x12098,0x13250,0x15100,0x1206c,0x1323c}) regs[cc+off]=0;
        live2=false;
        return true;
    }
    void releaseIfe2(unsigned key) override {
        assert(reserved2 && !live2 && key==42 && regs[cc+0x12058]==0x8000);
        reserved2=false;
    }
    bool denyRail=false, stuck=false, low=false, powered=false;
    bool denyRollback=false;
    bool dischargeFailure=false, loseOnDone=false, loseBeforeStart=false;
    unsigned sampleFault=0;
    unsigned generation=0, heldRail=0, samples=0;
    unsigned acquire(unsigned ppid,unsigned consumers) override {
        assert(!heldRail && !locked && ppid==0x8c2 && consumers==63);
        if (denyRail) return 0;
        return heldRail=++generation;
    }
    bool sample(unsigned lease,bool on,RailSample &out) override {
        assert(!locked);
        ++samples;
        if (!heldRail || lease!=heldRail) return false;
        if (!on && dischargeFailure && current && current->releases) return false;
        bool voltage=stuck || (!low && (current ? current->powered : powered));
        out={heldRail,samples,0x8c2,0x3f,true,false,voltage ? RailState::regulated : RailState::discharged,
             voltage ? 880000u : 0u,voltage ? 912000u : 0u};
        if (sampleFault==1 || (loseOnDone && current && current->polls && on)) out.foreignVote=true;
        if (loseBeforeStart && current && current->allocations && on) out.allVotersPinned=false;
        if (sampleFault==2) out.allVotersPinned=false;
        if (sampleFault==3) --out.generation;
        if (sampleFault==4) out.ppid=0x8c3;
        if (sampleFault==5) out.consumers=1;
        if (sampleFault==6) out.output=RailState::transitioning;
        if (sampleFault==7) out.sequence=1;
        if (sampleFault==8) out.output=RailState::fault;
        if (sampleFault==9) out.highUv=880000;
        if (sampleFault==10) out.lowUv=1;
        if (sampleFault==11) out.lowUv=879999;
        if (sampleFault==12) out.highUv=912001;
        return true;
    }
    bool ownsVote(unsigned lease,unsigned address) const override {
        assert(current && current->locked && !current->shared);
        return heldRail && lease==heldRail && address==0x400a0 && !(denyRollback && current->powered);
    }
    bool ownsRailVote(unsigned address) const override {
        assert(locked && !shared);
        return address==0x400a0;
    }
    void release(unsigned lease) override {
        assert(heldRail && lease==heldRail);
        heldRail=0;
    }
    bool physicalRail(bool on) override { return bool(vrm)==on; }
    bool routes(unsigned a,unsigned b) const override { return a==16 && b==17; }
    unsigned grantedBank() const override { return 62; }
    std::map<unsigned,unsigned> regs;
    bool integrated=false, mappedReceiver=false;
    unsigned putsCount=0, smmuWrites=0;
    unsigned mm0=0, reads=0, writes=0, altered=0, response=0;
    unsigned vrm=0, railReads=0, modeVote=4, mvVote=904, restores=0;
    bool driftVote=false, restoreFail=false;
    bool noReply=false, incomplete=false, lateRead=false;
    unsigned slot, port, opened=0, allocations=0, polls=0, shared=0, releases=0, enables=0;
    bool held=false, irqOn=false, dataReady=false, tablesReady=false, cpu=false;
    bool streaming=false, fenced=false, locked=false;
    Failure fail;
    Model queue;
    uint64_t *tables=nullptr;
    uint8_t *frame=nullptr;
    ModelBus(unsigned s, Failure f) : slot(s),port(s==1 ? 0xac16000 : 0xac15000),fail(f) {
        regs[0x17100004]=31;
        regs[rsc]=0x30200; regs[rsc+12]=0x800c8104;
        regs[own+0x28]=fail!=busyTcs;
        regs[sm]=0x290406; regs[sm+32]=0x4c017e6b;
        regs[sm+36]=0x60000047; regs[sm+40]=0x5111;
        regs[cc+0x132bc]=1;
        if (fail==conflict) regs[sm+0x800]=0x80200800;
    }
    bool enter(const Profile &,uint8_t &s,uint8_t &l) override {
        assert(!held);
        s=fail==noTiming ? 0 : BoardPolicy::settle(slot);
        l=slot==2 ? 0x81 : 0xd5;
        return held=fail!=privacy;
    }
    void leave() override {
        assert(held && !opened && !irqOn && !streaming && !locked);
        assert(regs[cc+0x132bc]==1 && !regs[0x126004] && !regs[cc+4]);
        assert(!regs[0xf105004] && !regs[cc+0x132ec] && !regs[0xac131e0]);
        held=false;
    }
    bool resources(unsigned mm,unsigned ldo) override { return mm==0x50080 && (!ldo || ldo==0x400a0); }
    bool geometry(unsigned id1) override { return id1==0x60000047; }
    bool aggregate(unsigned mm, const unsigned *v,unsigned *active,unsigned *idle) override {
        for (unsigned i=0;i<5;++i) { active[i]=v[i]; idle[i]=i<3 ? 0 : 0x40000000; }
        idle[4]=mm;
        return fail!=noSupply;
    }
    bool bankIrq(unsigned b,bool on) override {
        assert(locked && b==62 && irqOn!=on);
        if (fail==noIrq) return false;
        irqOn=on;
        return true;
    }
    bool fenceWriters() override {
        assert(!regs[wm+0x00] && !streaming);
        return fenced=fail!=fence;
    }
    bool indicated() override { return held; }
    bool receiverError() override { return false; }
    bool open(unsigned a,unsigned) override {
        assert(held && a!=0xf177000 && a!=0xf148000 && a!=0xf149000);
        if (a==sm || a==rx || (a>=0xace4000 && a<=0xacee000)) mappedReceiver=true;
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
        assert(locked && bits==36 && allocations<2);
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
        // Both owners map the same IFE2/CSID2 registers.
        if (current && current!=this && current->reserved2 &&
            (a-0xac80000<0x3000 || a-0xacbc000<0xd00)) return current->get(a);
        if (regs[sm+0x24]==0x50000030 && fail==layoutDrift)
            assert(a<sm+0x1000 || a>=sm+0x100000);
        if (a-port<4096) return queue.get(a-port);
        if (a==cb+0x7f4 && fail==timeout && fenced) return 1;
        return regs[a];
    }
    void put(unsigned a,unsigned v) override {
        ++putsCount;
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
            ++smmuWrites;
            assert(locked && shared==1);
            if (a>=sm+0x1000 && a<sm+0x1800) assert(v==0x1f300);
            if (a>=sm+0x1800 && a<sm+0x2000) assert(v==1);
            if (a==cb+0x58) { regs[a]&=~v; return; }
            if (a==cb && (v&1)) assert(irqOn && tablesReady && regs[cb+4]==1);
            if (a==sm+0x844 && v && fail==failedRoute) return;
        }
        if (a==0xf105004 && (v&2)) ++enables;
        if (a==own+0x3c) assert(regs[own+0x34]==0x10108);
        if (a==tcs+8) regs[tcs+4]&=~v;
        if (a==own+0x24 && (v&(1<<24))) {
            assert(locked && !shared && (regs[tcs]&4));
            if (regs[own+0x34]==0x108) {
                assert(regs[own+0x2c]==1 && regs[own+0x20]==1);
                if (regs[own+0x38]==0x400a0 || regs[own+0x38]==0x400a8) {
                    regs[own+0x44]=regs[own+0x38]==0x400a0 ? mvVote : modeVote;
                    regs[own+0x40]=0x10100;
                    regs[tcs+4]|=4;
                    return;
                }
                if (regs[own+0x38]==0x400a4) {
                    ++railReads;
                    regs[own+0x44]=vrm;
                    regs[own+0x40]=0x10100;
                    regs[tcs+4]|=4;
                    return;
                }
                assert(regs[own+0x38]==0x50080);
                ++reads;
                regs[own+0x44]=reads==altered ? response : mm0&0xfffffff;
                regs[own+0x40]=incomplete ? 0x100 : 0x10100;
                if (lateRead) regs[own+0x28]=0;
                else if (!noReply) regs[tcs+4]|=4;
                return;
            }
            assert(regs[own+0x34]==0x10108);
            ++writes;
            if (current && !enables && regs[own+0x38]==0x30000)
                assert(regs[own+0x3c]==2 && regs[own+0x54]==1);
            if (current && !integrated && !enables && regs[own+0x38]==0x50060) {
                assert(regs[own+0x3c]==0x60100020 && regs[own+0x54]==0x60080040);
            }
            if (regs[own+0x38]==0x50060) mm0=regs[own+0x54];
            regs[tcs+4]=4;
            for (unsigned i=0;i<3;++i) regs[own+0x40+24*i]=0x10100;
            if (regs[own+0x38]==0x400a8) {
                assert(regs[own+0x50]==0x400a0);
                if (regs[own+0x2c]==7) {
                    assert(regs[own+0x68]==0x400a4 && regs[own+0x6c]==1);
                    assert(regs[own+0x3c]==7 && regs[own+0x54]==880);
                    vrm=1; powered=true;
                } else {
                    assert(!vrm && regs[own+0x2c]==3);
                    ++restores;
                    if (restoreFail) return;
                }
                modeVote=regs[own+0x3c];
                mvVote=regs[own+0x54];
            }
            if (regs[own+0x38]==0x400a4 && !regs[own+0x3c]) { vrm=0; powered=false; ++releases; }
        }
        if (a==cc+0x12054) {
            assert(reserved2 && !live2 && (regs[cc+0x132bc]>>31));
            if ((v&1) ? issue!=8 : issue!=2) regs[a+4]=(v&1) ? 0x8000 : 0x10000;
        }
        if (a==0xacb6008) assert(live2 && (v==1 || v==0x101));
        if (a==cc+4) regs[cc]=(regs[cc]&~0x80000000u)|
            ((v && fail!=pllTimeout) ? 0x80000000 : 0);
        constexpr unsigned roots[]={0x132d4,0x10034,0x10018,0x1325c,0x131a4,0x131cc,0x131e8,
            0x15000,0x1501c,0x15054,0x13238,0x1104c,0x150e0,0x15104,0x15164,0x13000,0x13028};
        for (unsigned off:roots) if (a==cc+off && !(fail==sourceTimeout && off==0x10018))
            v&=~1u;
        if (a==cc+0x132bc) v=(v&0xfff)|((v&1) ? 0 : 0x80000000);
        if (a==0xac1305c) {
            assert((regs[cc+0x131bc]&1) && (regs[cc+0x131c8]&1));
            regs[a+4]=v;
            if (current && !v && (polls || (integrated && allocations))) {
                assert(!streaming && !regs[wm+0x00] && (shown || integrated));
                regs[a+4]=mode==deny ? 2 : mode==wedged ? 1 : 0;
                fenced=!regs[a+4];
            }
        }
        if (a==wm+0x34) {
            if (fail==rootMoved) regs[cb+0x20]^=4096;
            if (fail==actlrMoved) regs[cb+4]^=2;
            if (fail==modeMoved) modeVote=5;
            if (fail==mvMoved) mvVote=896;
        }
        if (a==wm+0x34 && fail==aliasSid) {
            regs[sm+0x810]=0x80200800;
            regs[sm+0xc10]=12;
        }
        if (a==wm+0x34 && fail==preArmDrift) regs[sm+0xc44]=69;
        if (a==rx+16) regs[rx+0x7c]=1;
        if (a==rx+0xa4) regs[rx+0x9c]&=~v;
        if (a==rx+0x84) regs[rx+0x7c]&=~v;
        if (a==rx+0xf4) regs[rx+0xec]&=~v;
        if (a==busBase+0x20) regs[busBase+0x28]&=~v;
        if (a==wm && v) {
            assert(regs[cc+(slot==1 ? 0x150f8 : slot==0 ? 0x1517c : 0x1511c)]==1);
            if (reserved2) assert(live2 && regs[0xacb6008]==0x101 && !regs.count(ife+0x1400));
            assert(regs[sm+0x840]==0x80000800 && regs[sm+0x844]==0x80000820);
            assert(regs[sm+0xc40]==62 && regs[sm+0xc44]==62 && regs[wm+0x04]==0x2000);
        }
        regs[a]=v;
    }
    void delay(unsigned us) override {
        if (!streaming || us!=1000) return;
        if (polls && mode==missingDone) return;
        assert(++polls==1 && frame && !cpu);
        if (integrated) {
            // Independent synthetic sensor ramp, including nonzero padding.
            unsigned width=slot==2 ? 1600 : 2104, height=slot==2 ? 1200 : 1560;
            unsigned pitch=slot==2 ? 2000 : 2640;
            assert(regs[wm+0x14]==pitch);
            memset(frame,0xed,pitch*height);
            for (unsigned y=0;y<height;++y) for (unsigned x=0;x<width;x+=4) {
                auto dst=frame+y*pitch+x/4*5;
                dst[4]=0;
                for (unsigned k=0;k<4;++k) {
                    unsigned sample=(y*17+x+k+slot)&1023;
                    dst[k]=sample/4;
                    dst[4]|=(sample%4)<<(k*2);
                }
            }
        } else {
            unsigned h=slot==2 ? 1200 : 1560, pitch=slot==2 ? 2000 : 2640;
            for (unsigned y=0;y<h;++y) {
                if (fail==noPixels || (fail==skippedRow && y==h/2)) continue;
                unsigned n=fail==shortRow && y==h-1 ? pitch-32 : pitch;
                memset(frame+y*pitch,123,n);
            }
        }
        if (issue==9) regs[0xacb6008]=0x102;
        if (issue==10) regs[busBase+0x2c]=1;
        if (issue==13) regs[0xac80044]=0x10;
        if (issue==14) regs[0xac80048]=1;
        if (issue==15) regs[0xac80e00]=1;
        if (issue==16) regs[cc+0x12080]=0;
        if (driftVote) mvVote=896;
        if (fail==overrun) frame[slot==2 ? 2400000 : 4118528]^=1;
        regs[wm+0x78]=fail==wrongDone ? 0x2100 : 0x2000;
        regs[rx+0x588]=slot==2 ? (1200u<<16)+1600 : (1560u<<16)+2104;
        assert(regs[rx+0x208]==0x2b1 && regs[rx+0x20c]==1);
        regs[rx+0x9c]=0x100;
        regs[rx+0x220]=0x2b0000+(slot==2 ? 2000 : 2630);
        regs[rx+0x228]=0x12341234;
        regs[rx+0xec]=24;
        regs[busBase+0x28]=mode==missingDone ? 0 : done;
        if (current && mode==irqFault) handler(context);
        if (fail==releaseBusy) regs[own+0x28]=0;
        if (fail==asidMoved) regs[cb+0x2c]^=1u<<16;
        if (fail==busConstraint) regs[busBase+0x28]|=1u<<28;
        if (fail==aliasBank) {
            regs[sm+0x810]=0x80001940;
            regs[sm+0xc10]=62;
        }
        if (fail==policyDrift) regs[sm]=0;
        if (fail==layoutDrift) regs[sm+0x24]=0x50000030;
        if (fail==fault) regs[cb+0x58]=2;
        if (fail==stolen) regs[sm+0xc40]=69;
    }
    ArmSmmu4KIo registers(unsigned offset,unsigned index) override {
        assert(offset==cb-sm && index==62);
        return {this,0x100000,
            [](void *c,size_t o,uint32_t *v){ assert(cameraBankWord(cb-sm,62,o,false)); *v=static_cast<ModelBus *>(c)->get(sm+o); return 0; },
            [](void *c,size_t o,uint64_t *v){ auto &r=static_cast<ModelBus *>(c)->regs;
                assert(sm+o==cb+0x20 || sm+o==cb+0x28);
                *v=r[sm+o]|(uint64_t(r[sm+o+4])<<32);
                auto f=static_cast<ModelBus *>(c)->fail;
                if (f==badRoot && sm+o==cb+0x20 && !(r[cb]&1)) *v^=4096;
                if (f==badAsid && sm+o==cb+0x28 && (r[cb]&1)) *v^=1ull<<48;
                return 0; },
            [](void *c,size_t o,uint32_t v){ assert(cameraBankWord(cb-sm,62,o,true)); static_cast<ModelBus *>(c)->put(sm+o,v); return 0; },
            [](void *c,size_t o,uint64_t v){ auto &r=static_cast<ModelBus *>(c)->regs;
                assert(!(r[cb]&1) && (sm+o==cb+0x20 || sm+o==cb+0x28));
                assert(v==((190ull<<48)|(sm+o==cb+0x20 ? 0x90000000ull : 0)));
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
    assert(id==375 && !edge && !handler && current->locked);
    if (mode==attachFail) return -1;
    handler=fn;
    context=arg;
    current->irqOn=true;
    return 0;
}
extern "C" int armcpu_spi_mask(unsigned id,bool masked)
{
    assert(id==375);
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
        bus.mm0=0x60004040;
        current=&bus;
        Services services{
            &bus,
            [](void *,unsigned s,Grant &g) {
                assert(!current->held && current->slot==s);
                g={{2,0,1,0x60100001},62,BoardPolicy::settle(s),BoardPolicy::lanes(s),
                   true,true,true,true,true,false,0x50080,0x400a0,0x60000047,current,current->acquire(0x8c2,63),0,16,17};
                if (mode==shared) g.ldoi2Idle=false;
                if (mode==badVote) g.other[3]=0xffffffff;
                return current->held=true;
            },
            [](void *) { assert(!shown); current->release(current->heldRail); current->leave(); },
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

static unsigned usb;
extern "C" unsigned lapis_camera_ldoi3_mv() { return usb; }
static unsigned gpu=3, iris=0x10102, edge;
static bool edgeHealthy=true, lit=true, advance=true;
extern "C" unsigned lapis_gpu_mx_plus_one() { return gpu; }
extern "C" unsigned lapis_iris_arc_pair() { return iris; }
extern "C" bool lapis_panel_lit() { return lit; }
extern "C" bool lapis_panel_edge(unsigned *v) {
    *v=edge;
    if (!edgeHealthy) return false;
    if (advance) ++edge;
    return true;
}
extern "C" { volatile unsigned native_legacy_panel_off=0; }
extern "C" unsigned lapis_camera_reserved_bank();

static void boardChecks()
{
    constexpr unsigned mdp=0xae01000, first=0xd5100000+32*11776+2896*4;
    ModelBus b(0,good);
    b.held=true;
    b.regs[mdp]=0xa0000000;
    b.regs[mdp+0x150f4]=6;
    for (unsigned i=0;i<2;++i) {
        unsigned a=mdp+0x4000+8192*i;
        b.regs[a]=0x073005c0;
        b.regs[a+8]=b.regs[a+16]=i*1472;
        b.regs[a+20]=0xd5100000;
        b.regs[a+36]=11776;
        b.regs[a+48]=0x237ff;
    }
    unsigned bank=cb-sm;
    assert(cameraBankWord(bank,62,0x24,false) && !cameraBankWord(bank,62,0x24,true));
    assert(cameraBankWord(bank,62,0x1000+4*62,true) && !cameraBankWord(bank,62,0x1000+4*61,true));
    assert(cameraBankWord(bank,62,bank+0x7f4,false) && !cameraBankWord(bank,62,bank+0x7f4,true));
    for (unsigned off:{0x20u,0x24u,0x28u,0x2cu,0x1000u,0x7f8u,1u})
        assert(!cameraBankWord(bank,62,bank+off,false) && !cameraBankWord(bank,62,bank+off,true));
    assert(!cameraStageWord(62,0x1000+4*62,0) && !cameraStageWord(62,0x1800+4*62,0));
    assert(cameraStageWord(62,0x1000+4*62,0x1f300) && cameraStageWord(62,0x1800+4*62,1));
    assert(!cameraBankWord(bank,61,0x24,false));
    assert(cameraTtbr(bank,bank+32) && cameraTtbr(bank,bank+40));
    assert(!cameraTtbr(0,32) && !cameraTtbr(bank,bank+36) &&
           !cameraTtbr(bank,bank+4096+32) && !cameraTtbr(0x100000,0x100020));
    // Before a global reservation exists the filter must not read an
    // alternative bank even when the authorized one is occupied.
    {
        ModelBus isolated(0,good);
        sm8550_apps_smmu_domain d{};
        BankWindow allowed(isolated,0x60000047,62);
        isolated.regs[cb]=1;
        assert(!allowed.pick(d));
        assert(!isolated.regs.count(cb-4096) && !isolated.regs.count(sm+0x1000+4*61));
        ModelBus changed(0,good);
        changed.regs[sm+0x24]=0x50000030;
        assert(!BankWindow(changed,0x60000047,62).pick(d));
        assert(!changed.regs.count(sm+0x1000+4*39));
    }
    {
        // RAW10 tails 3,2,1,0, independent of the simulated sensor packer.
        auto fmt=Raw10::mode(2);
        std::vector<uint8_t> data(fmt.bytes());
        data[0]=255; data[1]=0x80; data[2]=1; data[4]=0x1b;
        uint16_t row[1600];
        assert(fmt.unpack(data.data(),fmt.bytes(),0,row,1600));
        assert(row[0]==1023 && row[1]==514 && row[2]==5 && row[3]==0);
    }
    for (unsigned bankId:{0u,4u,63u,70u,71u,95u,~0u}) {
        ModelBus denied(0,good);
        sm8550_apps_smmu_domain domain{};
        auto before=denied.regs;
        assert(!BankWindow(denied,LapisSmmu::id1,bankId).pick(domain));
        assert(before==denied.regs && !BoardPolicy::model(b,0,2,bankId).ready());
        assert(!cameraBankWord(LapisSmmu::offset(bankId),bankId,0x20,false));
    }
    for (unsigned off:{0x20u,0x24u,0x28u}) {
        ModelBus denied(0,good);
        sm8550_apps_smmu_domain domain{};
        denied.regs[sm+off]^=1;
        assert(!BankWindow(denied,LapisSmmu::id1,62).pick(domain));
        assert(!denied.regs.count(sm+0x800) && !denied.regs.count(cb));
    }
    auto cfg=BoardPolicy::model(b);
    assert(cfg.ready() && !BoardPolicy::platform().ready());
    for (unsigned bit=1;bit<=BoardPolicy::bankAccess;bit<<=1)
        assert(!BoardPolicy::model(b,bit).ready());
    assert(BoardPolicy::platform().ready(false));
    auto bad=cfg;
    bad.ldo.authority=nullptr;
    assert(!bad.ready() && bad.ready(false));
    for (auto field:{&cfg.acl.apssContextRW,&cfg.acl.ttbr0RW64,&cfg.acl.ttbr1RW64,&cfg.acl.globalRead,
                     &cfg.acl.bankConfigRW,&cfg.acl.routeRW,&cfg.phyVerified}) {
        *field=false;
        assert(!cfg.ready() && cfg.ready(false));
        *field=true;
    }
    bad=cfg; bad.acl.slot0=17;
    assert(!bad.ready());
    bad=cfg; bad.acl.slot1=107;
    assert(!bad.ready());
    bad=cfg; bad.acl.context+=4096;
    assert(!bad.ready());
    bad=cfg; bad.acl.sid1=0x800;
    assert(!bad.ready());
    bad=cfg; bad.phyError[2]=4;
    assert(!bad.ready());
    bad=cfg; bad.phyBenign[7]=16;
    assert(!bad.ready());
    bad=cfg; bad.phyBenign[0]=0x100;
    assert(!bad.ready());
    bad=cfg; bad.phyBenign[0]=2;
    assert(!bad.ready());
    bad=cfg; bad.bank=63; // bank 63 now in reserved top eight
    assert(!bad.ready());
    bad=cfg; bad.acl.id1=0x60000050; // obsolete mock layout
    assert(!bad.ready());
    BoardServices board(b,cfg);
    auto s=board.callbacks();
    unsigned dot[256]={};
    dot[0]=dot[1]=0xff30d158;
    b.regs[first]=0xff010203;
    Grant g{};
    assert(!s.reserve(s.cookie,0,g));
    assert(BoardServices::dependencies()==3);
    usb=1200;
    assert(!s.reserve(s.cookie,0,g)); // no primary linear writer
    lapis_camera_scanout_ready(true);
    {
        LapisDisplayWriter active;
        assert(active && !s.reserve(s.cookie,0,g));
        assert(BoardServices::dependencies()==64 && !board.preflight(0));
    }
    {
        unsigned oldGpu=gpu, oldIris=iris;
        gpu=iris=0;
        lit=edgeHealthy=false;
        assert(BoardServices::dependencies()==60);
        gpu=oldGpu; iris=oldIris;
        lit=edgeHealthy=true;
        assert(!BoardServices::dependencies());
        BoardServices check(b,BoardPolicy::platform());
        assert(!check.preflight(3));
        for (unsigned i=0;i<3;++i) {
            assert(check.preflight(i) && !strcmp(check.lastStage(),"checked"));
            unsigned irq=i==1 ? 459 : 458;
            auto &pending=b.regs[0x17100200+4*(irq/32)];
            pending=1u<<(irq%32);
            assert(!check.preflight(i) && !strcmp(check.lastStage(),"gic"));
            pending=0;
        }
        b.regs[cc+0x132bc]=0;
        assert(!check.preflight(0) && !strcmp(check.lastStage(),"titan"));
        b.regs[cc+0x132bc]=1;
        b.regs[own+0x28]=0;
        assert(!check.preflight(0) && !strcmp(check.lastStage(),"rsc"));
        b.regs[own+0x28]=1;
        b.regs[mdp+0x4014]=0;
        assert(!check.preflight(0) && !strcmp(check.lastStage(),"panel"));
        b.regs[mdp+0x4014]=0xd5100000;
        assert(!b.putsCount && !b.opened && !b.locked && !b.mappedReceiver && !b.heldRail);
    }
    b.regs[0x17100004]=21;
    assert(!board.preflight(0));
    b.regs[0x17100004]=22;
    for (unsigned irq:{458u,459u,460u,491u,509u,510u,511u,480u,154u,121u,
                       633u,634u,635u,636u,463u,720u,637u,638u,408u,409u,468u,465u,461u}) for (unsigned off:{0x100u,0x200u,0x300u}) {
        auto &reg=b.regs[0x17100000+off+4*(irq/32)];
        reg=1u<<(irq%32);
        assert(!board.preflight(0) && !b.opened && !b.locked && !b.putsCount);
        assert(!s.reserve(s.cookie,0,g) && !b.opened && !b.locked);
        reg=0;
    }
    for (unsigned n=1;n<=10;++n) {
        b.sampleFault=n;
        if (n==7) {
            unsigned l=b.acquire(0x8c2,63),last=0;
            assert(b.physical(l,false,last) && !b.physical(l,false,last));
            b.release(l);
        } else assert(!s.reserve(s.cookie,0,g) && !b.heldRail && !b.opened);
    }
    b.powered=true;
    for (unsigned n:{11u,12u,0u}) {
        b.sampleFault=n;
        unsigned l=b.acquire(0x8c2,63),last=0;
        assert(b.physical(l,true,last)==(n==0));
        b.release(l);
    }
    b.powered=false;
    b.denyRail=true;
    assert(!s.reserve(s.cookie,0,g) && !b.heldRail);
    b.denyRail=false;
    b.stuck=true;
    assert(!s.reserve(s.cookie,0,g) && !b.heldRail);
    b.stuck=false;
    b.regs[own+0x28]=0;
    assert(!s.reserve(s.cookie,0,g) && !b.opened && !b.locked);
    b.regs[own+0x28]=1;
    b.fail=db;
    assert(!s.reserve(s.cookie,0,g) && !b.opened && !b.locked);
    b.fail=good;
    BoardServices production(b,BoardPolicy::platform());
    assert(!production.callbacks().reserve(&production,0,g) && !b.opened && !b.locked);
    assert(!BoardPolicy::model(b,0,2,4).ready());
    assert(!BoardPolicy::model(b,0,2,96).ready());
    auto unknown=BoardPolicy::model(b,0,0);
    BoardServices invalid(b,unknown);
    assert(!invalid.callbacks().reserve(&invalid,0,g));
    gpu=0;
    assert(!s.reserve(s.cookie,0,g));
    gpu=3;
    iris=0;
    assert(!s.reserve(s.cookie,0,g));
    iris=0x10102;
    b.regs[sm+0x800]=0x80200800;
    assert(!s.reserve(s.cookie,0,g) && !b.opened);
    b.regs[sm+0x800]=0;
    b.regs[cb]=1;
    assert(!s.reserve(s.cookie,0,g) && lapis_camera_reserved_bank()==~0u);
    b.regs[cb]=0;
    for (unsigned which=1;which<4;++which) {
        bad=cfg;
        if (which==1) bad.ldo.address+=32;
        if (which==2) bad.acl.id1++;
        if (which==3) bad.acl.slot1++;
        BoardServices mismatch(b,bad);
        assert(!mismatch.callbacks().reserve(&mismatch,0,g) && !b.opened);
    }
    // Neither a valid Stage-1 image nor an observed IRQ is a grant.
    b.regs[sm+0x1000+4*62]=0x1f300;
    b.regs[sm+0x1800+4*62]=1;
    assert(!s.reserve(s.cookie,0,g) && lapis_camera_reserved_bank()==~0u);
    b.regs[sm+0x1000+4*62]=b.regs[sm+0x1800+4*62]=0;
    assert(s.reserve(s.cookie,0,g) && g.bank==62 && lapis_camera_reserved_bank()==62);
    assert(!lapis_camera_writer_enter());
    BoardServices competitor(b,cfg);
    assert(!competitor.callbacks().reserve(&competitor,0,g));
    assert(g.other[0]==2 && g.other[1]==1 && g.other[2]==2 && g.other[3]==0x60000001);
    const sm8550_apps_smmu_io io{&b,[](void *p,unsigned o) { return static_cast<ModelBus *>(p)->get(sm+o); },
        [](void *,unsigned,unsigned) { assert(false); }};
    sm8550_apps_smmu_domain d{};
    const uint16_t peer[]={0x1940,0x1947}, camera[]={0x800,0x820};
    assert(!sm8550_apps_smmu_pick(&io,peer,2,&d) && d.bank==61);
    assert(!sm8550_apps_smmu_pick(&io,camera,2,&d) && d.bank==62);
    b.regs[cb]=1;
    assert(sm8550_apps_smmu_pick(&io,camera,2,&d));
    b.regs[cb]=0;
    native_legacy_panel_off=1;
    assert(!s.present(s.cookie,7,dot,16));
    native_legacy_panel_off=0;
    lit=false;
    assert(!s.present(s.cookie,7,dot,16));
    lit=true;
    b.regs[mdp+0x4014]=0x90000000;
    assert(!s.present(s.cookie,7,dot,16) && b.regs[first]==0xff010203);
    b.regs[mdp+0x4014]=0xd5100000;
    advance=false;
    assert(!s.present(s.cookie,7,dot,16));
    s.dismiss(s.cookie,7);
    assert(b.regs[first]==0xff010203);
    advance=true;
    edge=~0u-1;
    assert(s.present(s.cookie,8,dot,16) && s.visible(s.cookie,8) && !s.visible(s.cookie,9));
    auto &peerPending=b.regs[0x17100200+4*(460/32)];
    peerPending=1u<<(460%32);
    assert(!s.visible(s.cookie,8));
    peerPending=0;
    assert(s.visible(s.cookie,8));
    b.regs[0x17100100+4*(637/32)]=1u<<(637%32);
    assert(!s.visible(s.cookie,8));
    b.regs[0x17100100+4*(637/32)]=0;
    lapis_camera_scanout_ready(false);
    assert(!s.visible(s.cookie,8));
    lapis_camera_scanout_ready(true);
    gpu=4;
    assert(!s.visible(s.cookie,8));
    gpu=3;
    b.regs[first+4]=0x12345678;
    assert(!s.visible(s.cookie,8));
    s.dismiss(s.cookie,8);
    assert(b.regs[first]==0xff010203 && b.regs[first+4]==0x12345678);
    s.release(s.cookie);
    for (unsigned i=0;i<3;++i) for (unsigned j=0;j<18;++j) {
        unsigned phy=(i==0 ? 0xacec000 : i==1 ? 0xace4000 : 0xace6000);
        const unsigned a[]={ife+0x9c,ife+0xec,ife+0x1264,ife+0x1268,phy+0x10b0,ife+0x9c,ife+0x9c,ife+0x9c,ife+0xec,
                            ife+0x7c,ife+0x7c,ife+0x7c,ife+0x7c,ife+0x1228,ife+0x1228,ife+0x1228,ife+0x1270,ife+0x1228};
        const unsigned v[]={1<<19,1<<14,1,1,2,0x7c000,1<<20,1u<<31,1u<<31,2,1<<18,1<<19,1<<20,
                            0x80000002,0x40000002,0x10000002,1,0x4002};
        assert(s.reserve(s.cookie,i,g) && s.present(s.cookie,10,dot,16));
        assert(g.settle==(i==2 ? 20 : 26) && g.lanes==(i==2 ? 0x81 : 0xd5));
        b.regs[ife+0xec]=24;
        b.regs[ife+0x9c]=i==2 ? 0x311 : 0x3ff;
        assert(!s.receiverFault(s.cookie,i));
        b.regs[a[j]]=v[j];
        assert(s.receiverFault(s.cookie,i) && board.errors().slot==i);
        const auto &err=board.errors();
        assert(err.laneSot==(i==2 ? 1u : 15u) && err.laneEot==err.laneSot);
        if (j>=9 && j<13) assert(err.topErrors==v[j]);
        if (j>=13 && j<16) assert(err.busStatus==v[j]);
        if (j==16) assert(err.imageSizeViolation==1);
        if (j==0) assert(err.crc && !err.ecc);
        if (j==4) assert(err.errorPhy[0]==2 && !err.unknownPhy[0]);
        if (j==5) assert(err.laneOverflow==15 && err.eccWarning);
        if (j==6) assert(err.ecc && !err.crc);
        if (j==7) assert(err.unknownRx);
        if (j==8) assert(err.unknownRdi);
        b.regs[a[j]]=0;
        assert(s.receiverFault(s.cookie,i));
        s.dismiss(s.cookie,10);
        s.release(s.cookie);
    }
    // Enumerate the low byte of all 11 status words. The sole synthetic
    // error is bit 1 of word 0. An enabled event alone is never benign.
    for (unsigned word=0;word<11;++word) for (unsigned bit=1;bit<256;bit<<=1) {
        unsigned address=0xacec000+0x10b0+4*word;
        assert(s.reserve(s.cookie,0,g) && s.present(s.cookie,10,dot,16));
        b.regs[address]=bit;
        assert(s.receiverFault(s.cookie,0));
        bool known=word==0 && bit==2;
        assert(board.errors().errorPhy[word]==(known ? bit : 0));
        assert(board.errors().unknownPhy[word]==(known ? 0 : bit));
        unsigned disabled=word==2 ? 4 : word==4 ? 128 : word==7 ? 16 : 0;
        assert(board.errors().maskedPhy[word]==(bit&disabled));
        assert(!board.errors().benignPhy[word]);
        b.regs[address]=0;
        s.dismiss(s.cookie,10);
        s.release(s.cookie);
    }
    for (unsigned bit:{2u,4u,8u,32u,64u,128u,1024u}) {
        assert(s.reserve(s.cookie,2,g) && s.present(s.cookie,10,dot,16));
        b.regs[ife+0x9c]=bit;
        assert(s.receiverFault(s.cookie,2));
        assert(board.errors().unexpectedLanes==(bit<16 ? bit : (bit>>4)&15));
        s.dismiss(s.cookie,10);
        s.release(s.cookie);
    }
    ServiceOwner owner(b,s);
    Profile profile{};
    uint8_t settle=0, lanes=0;
    b.regs[ife+0x9c]=1<<19; // stale status from before receiver reset
    assert(owner.enter(profile,settle,lanes));
    assert(owner.geometry(0x60000047) && !owner.geometry(0x60000051));
    assert(owner.resources(0x50080,0x400a0) && !owner.resources(0x50060,0x400a0) &&
           !owner.resources(0x50080,0x40080));
    assert(!owner.receiverError() && !board.errors().rx);
    b.regs[ife+0x9c]=0;
    owner.receiverArmed();
    assert(!owner.receiverError());
    b.regs[ife+0x9c]=1<<19;
    assert(owner.receiverError() && board.errors().fault);
    owner.leave();
    assert(!b.opened && b.regs[first]==0xff010203);
    // Drive the full board callbacks, ServiceOwner, Controller and Hardware
    // together. Probe has no PHY or bank authorization even in this model.
    constexpr unsigned baseline=0x60004040;
    b.regs[ife+0x9c]=0;
    for (unsigned i=0;i<3;++i) for (unsigned step=0;step<13;++step) {
        bool probing=step==0;
        auto policy=probing ? BoardPolicy::platform() : BoardPolicy::model(b);
        if (step==1) policy.phyBenign[10]=0x40; // synthetic classification only
        assert(policy.ready(false) && policy.ready()!=probing);
        ModelBus bus(i,step==3 ? releaseBusy : good);
        // Model both disabled 880 mV profiles seen in Android. Sysfs
        // mode is not proof of the APSS vote, so test both initial votes.
        if (step>=11) {
            bus.modeVote=step==11 ? 4 : 7;
            bus.mvVote=880;
        }
        const unsigned originalMode=bus.modeVote, originalMv=bus.mvVote;
        b.low=step==4;
        b.dischargeFailure=step==5;
        b.loseOnDone=step==6;
        b.loseBeforeStart=step==7;
        b.denyRollback=step==8;
        bus.driftVote=step==9;
        bus.restoreFail=step==10;
        bus.mm0=baseline;
        bus.integrated=bus.held=true;
        b.mappedReceiver=false;
        current=&bus;
        mode=pass;
        BoardServices concrete(b,policy);
        ServiceOwner lease(bus,concrete.callbacks());
        lease.setProbe(probing);
        Hardware hw(bus,lease);
        Board controller(hw);
        Sensor sensor(controller);
        unsigned status=(i==0 ? 0xacec000 : i==1 ? 0xace4000 : 0xace6000)+0x10b0+40;
        if (step==1 || step==2) b.regs[status]=0x40;
        Identity id{};
        auto result=probing ? sensor.probe(i,&id) : sensor.capture(i);
        assert(probing ? !bus.railReads : bus.railReads>=3);
        if (probing) {
            assert(result==Result::ok && !bus.mappedReceiver && !b.mappedReceiver);
            assert(!bus.allocations && !bus.polls && !bus.releases);
            assert(bus.reads==5 && bus.writes==4 && hw.voteChecks()==7);
            const unsigned chips[]={0x13a0,0x13a2,0xeb52};
            assert(id.slot==i && id.chip==chips[i] && id.vendor==(i==1 ? 11 : 0));
            assert(id.module==id.chip+id.vendor);
        } else if (step==1 || step>=11) {
            assert(result==Result::ok && bus.cpu && bus.polls==1 && hw.data());
            assert(concrete.errors().phy[10]==(step==1 ? 0x40u : 0u) && !concrete.errors().unknownPhy[10]);
            b.regs[status]=0;
            auto fmt=Raw10::mode(i);
            uint16_t row[2105]{};
            row[fmt.width]=0xfeed;
            assert(!hw.readRow(fmt.height,row,fmt.width) && !hw.readRow(0,row,fmt.width-1));
            assert(!fmt.unpack(hw.data(),fmt.bytes()-1,0,row,fmt.width));
            for (unsigned y=0;y<fmt.height;++y) {
                assert(hw.readRow(y,row,fmt.width) && row[fmt.width]==0xfeed);
                for (unsigned x=0;x<fmt.width;++x) assert(row[x]==((17*y+x+i)&1023));
            }
            hw.discard();
            assert(!hw.readRow(0,row,fmt.width));
        } else {
            assert(result!=Result::ok && !hw.data());
            if (step==2) {
                assert(concrete.errors().unknownPhy[10]==0x40);
                b.regs[status]=0;
            }
            if (step==9 || step==10) {
                assert(result==Result::cleanup && b.heldRail);
                if (step==9) {
                    // The post-DMA vote check discarded the buffer before
                    // rollback. Retry may disable but cannot undo drift.
                    assert(bus.vrm && !bus.releases && !bus.allocations);
                } else assert(!bus.vrm && bus.releases==1);
                assert(sensor.stop()==Result::cleanup && !bus.vrm && bus.releases==1 && !hw.data());
                if (step==9) {
                    assert(!bus.restores && bus.mvVote==896);
                    bus.mvVote=880;
                }
                bus.restoreFail=false;
            }
            if (step==8) {
                assert(result==Result::cleanup && bus.vrm && bus.powered && b.heldRail && !bus.releases);
                assert(sensor.stop()==Result::cleanup && !bus.releases && !hw.data());
                b.denyRollback=false;
            }
            if (step==6) assert(result==Result::cleanup && !bus.allocations && !hw.data());
            if (step==4 || step==7 || step==2) assert(!bus.polls && !bus.allocations);
            if (step==7) assert(bus.cpu && !bus.regs[ife+0x1400]);
            if (step==5) {
                assert(b.heldRail && !bus.vrm && !bus.powered && !hw.data());
                unsigned last=0;
                assert(!b.physical(b.heldRail-1,false,last));
                b.dischargeFailure=false;
            }
            if (step==3 || step==5) assert(result==Result::cleanup);
            if (result==Result::cleanup) {
                assert(!lapis_camera_writer_enter());
                bus.regs[own+0x28]=1;
                bus.regs[ife+0x1228]=2;
                bus.regs[ife+0x1478]=0x2000;
                bus.fail=good;
                for (unsigned retry=0;retry<3 && result!=Result::ok;++retry) result=sensor.stop();
                assert(result==Result::ok);
            }
        }
        assert(!bus.allocations && !b.opened && !bus.opened && !bus.irqOn && bus.mm0==baseline);
        assert(!bus.vrm && !b.heldRail && !hw.data());
        assert(probing || (bus.railReads>=5 && bus.releases==1));
        if (!probing) assert(step==12 ? !bus.restores : bus.restores>0);
        assert(bus.modeVote==originalMode && bus.mvVote==originalMv);
        b.low=b.loseBeforeStart=false;
        LapisDisplayWriter resumed;
        assert(resumed);
        current=nullptr;
    }
    // Separate service/driver mappings, one simulated device. Replay
    // full IFE2 startup, completion, fault and retained cleanup paths.
    for (unsigned i=0;i<3;++i) for (unsigned issue=0;issue<=20;++issue) {
        ModelBus bus(i,good);
        bus.fullRoute();
        bus.integrated=bus.held=true;
        bus.issue=issue;
        bus.mm0=baseline;
        current=&bus;
        mode=issue==11 ? missingDone : issue==12 ? deny : pass;
        auto cfg2=BoardPolicy::model(b);
        cfg2.full=true;
        assert(!cfg2.ready() && cfg2.ready(false));
        cfg2.crm=&bus;
        if (issue==17) cfg2.acl.ttbr1RW64=false;
        if (issue==18) cfg2.acl.context+=4096;
        if (issue==19) b.sampleFault=1;
        unsigned phyStatus=(i==0 ? 0xacec000 : i==1 ? 0xace4000 : 0xace6000)+0x10b0;
        if (issue==20) b.regs[phyStatus]=4;
        BoardServices concrete(b,cfg2);
        if (!issue) {
            auto hooks=concrete.callbacks();
            Grant grant{};
            auto &crmIrq=b.regs[0x17100200+4*(153/32)];
            crmIrq=1u<<(153%32);
            assert(!hooks.reserve(hooks.cookie,i,grant) && !bus.reserved2);
            crmIrq=0;
            assert(hooks.reserve(hooks.cookie,i,grant));
            uint32_t dot[256]={0xff30d158};
            assert(hooks.present(hooks.cookie,10,dot,16));
            for (unsigned irq:{463u,720u,637u,638u,153u}) {
                auto &pending=b.regs[0x17100200+4*(irq/32)];
                pending=1u<<(irq%32);
                assert(hooks.visible(hooks.cookie,10)==(irq==463 || irq==720));
                pending=0;
            }
            hooks.dismiss(hooks.cookie,10);
            hooks.release(hooks.cookie);
        }
        ServiceOwner lease(bus,concrete.callbacks());
        Hardware hw(bus,lease);
        Board controller(hw);
        Sensor sensor(controller);
        if (issue==5) bus.regs[0xacb6008]=0x102;
        if (issue==6) bus.regs[0xac80e00]=1;
        auto result=sensor.capture(i);
        if (!issue) {
            assert(result==Result::ok && bus.fenced && bus.cpu && hw.data());
            uint16_t row[2104]{};
            auto fmt=Raw10::mode(i);
            for (unsigned y=0;y<fmt.height;++y) {
                assert(hw.readRow(y,row,fmt.width));
                for (unsigned x=0;x<fmt.width;++x) assert(row[x]==((17*y+x+i)&1023));
            }
            hw.discard();
        } else {
            assert(result!=Result::ok && !hw.data());
            if (issue<=6 || issue>=17) assert(!bus.polls);
            if (issue==10) assert(concrete.errors().secondary==1);
            if (issue==13) assert(concrete.errors().vfeStatus==0x10);
            if (issue==14) assert(concrete.errors().vfeTiming==1);
            if (issue>=17 && issue<=19) assert(!bus.putsCount && !bus.smmuWrites && !bus.mappedReceiver);
            if (issue==19) b.sampleFault=0;
            if (issue==20) {
                assert(concrete.errors().unknownPhy[0]==4 && !bus.regs[bus.wm]);
                b.regs[phyStatus]=0;
            }
            if (issue==5) assert(bus.regs[0xacb6008]==0x102);
            if (issue==6) assert(bus.regs[0xac80e00]==1);
            if (issue==9) {
                assert(bus.regs[0xacb6008]==0x102 && bus.reserved2);
                bus.regs[0xacb6008]=0x101;
            }
            if (issue==15 || issue==16) {
                assert(result==Result::cleanup && bus.allocations && bus.live2 && bus.reserved2);
                bus.regs[0xac80e00]=0;
                bus.regs[cc+0x12080]=1;
            }
            if (issue==11 || issue==12) {
                assert(bus.allocations && bus.reserved2 && bus.live2);
                if (issue==11) bus.regs[0xac80c28]=0x4000;
                if (issue==12) { bus.regs[0xac13060]=0; bus.fenced=true; }
            }
            if (issue==8) bus.regs[cc+0x12058]=0x8000;
            bus.issue=0;
            mode=pass;
            for (unsigned n=0;n<4 && result==Result::cleanup;++n) result=sensor.stop();
            assert(result!=Result::cleanup && !hw.data());
        }
        assert(!bus.reserved2 && !bus.live2 && !bus.allocations && !bus.opened && !b.opened);
        assert(!bus.irqOn && !bus.vrm && !b.heldRail && bus.mm0==baseline);
        assert(bus.regs[cc+0x12054]==1 && bus.regs[cc+0x12058]==0x8000);
        assert(bus.regs[0xacb6008]==(issue==5 ? 0x102u : 1u));
        current=nullptr;
    }
    puts("IFE2 integrated RAW10 on three slots and 60 resource/route/drain failures passed");
    // Probe with the real platform policy. No supplied MM0 word or DMA grant.
    for (unsigned n=0;n<12;++n) {
        ModelBus bus(0,good);
        bus.held=bus.integrated=true;
        bus.regs[own+0x20]=0x88;
        bus.regs[tcs]=0x10;
        bus.regs[own+0x44]=0x1234; // stale response
        bus.mm0=n==0 ? 0x40000000 : 0x60004040;
        if (n==1) bus.noReply=true;
        if (n==2) bus.incomplete=true;
        if (n==3) bus.regs[tcs+4]=4;
        if (n>=4 && n<=8) {
            bus.altered=n-3;
            bus.response=n==4 ? ~0u : 0x42;
        }
        if (n==9) bus.mm0=0x6fffffff;
        if (n==10) bus.vrm=1;
        if (n==11) bus.vrm=~0u;
        unsigned saved=bus.mm0;
        current=&bus;
        BoardServices concrete(b,n<10 ? BoardPolicy::platform() : BoardPolicy::model(b));
        ServiceOwner lease(bus,concrete.callbacks());
        lease.setProbe(n<10);
        Hardware hw(bus,lease);
        Board controller(hw);
        Sensor sensor(controller);
        Identity id{1,2,3,4};
        auto r=n<10 ? sensor.probe(0,&id) : sensor.capture(0);
        if (n==0 || n==9) {
            assert(r==Result::ok && id.chip==0x13a0 && bus.reads==5);
        } else {
            assert(r!=Result::ok && (bus.enables!=0)==(n==7 || n==8));
            if (n<10) assert(!id.chip && !id.module && !id.vendor && !id.slot);
            if (n<=5 || n>=10) assert(!bus.writes);
            if (n==7 || n==8) {
                assert(r==Result::cleanup && !lapis_camera_writer_enter());
                assert(bus.writes==(n==7 ? 2u : 3u));
                assert(sensor.stop()==Result::ok);
            }
        }
        assert(!bus.locked && !bus.opened && !b.opened && bus.mm0==saved);
        assert(bus.regs[tcs]==0x10 && bus.regs[own+0x20]==0x88 && !bus.regs[own+0x2c]);
        assert(bus.railReads==unsigned(n>=10));
        current=nullptr;
    }
    {
        ModelBus bus(0,good);
        bus.held=bus.integrated=bus.lateRead=true;
        bus.regs[own+0x20]=0x80;
        current=&bus;
        BoardServices concrete(b,BoardPolicy::platform());
        ServiceOwner lease(bus,concrete.callbacks());
        lease.setProbe(true);
        Hardware hw(bus,lease);
        Board controller(hw);
        Sensor sensor(controller);
        assert(sensor.probe(0)==Result::cleanup && !bus.writes && !bus.enables);
        assert(!lapis_camera_writer_enter() && sensor.stop()==Result::cleanup);
        bus.regs[own+0x28]=1;
        bus.regs[tcs+4]=4;
        bus.regs[own+0x38]=0x50060;
        assert(sensor.stop()==Result::cleanup && bus.regs[own+0x2c]==1);
        bus.regs[own+0x38]=0x50080;
        assert(sensor.stop()==Result::ok && bus.regs[own+0x20]==0x80 && !bus.regs[tcs+4]);
        assert(!bus.opened && !b.opened && !bus.locked);
        current=nullptr;
    }
    puts("Six-PHY exclusion, physical rail failure/retry, bank filtering and three RAW10 pixel ramps passed");
    puts("MM0 zero/max, stale IRQ, missing or changing votes, rollback retry and LDOI2 veto passed");
    puts("Integrated three probes and nine RAW10 frames (including idle/fast 880 mV), unknown PHY veto, RPMh retry and GOP release passed");
    printf("Board services: GOP readback, edge timeout/wrap, votes, bank exclusion and 61 receiver faults and 88 PHY bit injections passed\n");
}
struct DiagnosticModel {
    explicit DiagnosticModel(const BoardPolicy &policy) { assert(!policy.ready()); }
    Result next=Result::ok;
    unsigned count=0, checks=7;
    bool preflight(unsigned slot) { return slot<3; }
    unsigned voteChecks() const { return checks; }
    Result probe(unsigned slot,Identity *id) {
        ++count;
        *id={0x13a0,0x13a0,uint8_t(slot),0};
        return next;
    }
    Result close() { return next; }
};

static void diagnosticChecks()
{
    ProbeDiagnostic<DiagnosticModel> d(BoardPolicy::platform());
    for (unsigned bad:{0u,4u,11u,12u,13u,14u,99u,~0u}) assert(!d.run(bad,0));
    assert(!d.run(1,1) && !d.camera.count);
    assert(d.run(1,0) && !d.run(12,0) && !d.run(11,0));
    assert(d.run(1,0) && !d.run(11,64) && !d.run(11,0));
    assert(d.run(1,0) && d.run(11,0) && d.id.chip && d.camera.count==1);
    assert(!d.run(1,0) && !d.run(11,0) && !d.id.chip && d.camera.count==1);
    d.camera.checks=3;
    assert(d.run(2,0) && !d.run(12,0) && !d.id.chip);
    assert(d.stopped && !d.run(3,0) && d.result==Result::fault);
    ProbeDiagnostic<DiagnosticModel> retry(BoardPolicy::platform());
    retry.camera.next=Result::cleanup;
    assert(retry.run(3,0) && !retry.run(13,0) && retry.pending && !retry.id.chip);
    assert(!retry.run(1,0) && !retry.run(99,64) && retry.pending);
    retry.camera.next=Result::ok;
    assert(retry.run(99,64) && !retry.pending && !retry.id.chip && retry.camera.count==1);
    assert(retry.stopped && !retry.run(2,0));
    puts("Probe preflight, slot binding, one-shot, missing votes and cleanup retry passed");
}

int main()
{
    diagnosticChecks();
    for (unsigned slot=0;slot<3;++slot) for (unsigned i=0;i<=fault;++i) {
        ModelBus bus(slot,Failure(i));
        Hardware hw(bus,bus);
        Board board(hw);
        Sensor sensor(board);
        if (i==invalidMode) bus.modeVote=8;
        if (i==invalidMv) bus.mvVote=920;
        if (i==slotDrift) bus.regs[sm+0x840]=0x80001940;
        auto result=sensor.capture(slot);
        if (i==good) {
            assert(result==Result::ok && bus.cpu && bus.releases==1 && bus.enables==1);
            assert(hw.data() && static_cast<const uint8_t *>(hw.data())[0]==123);
            assert(sensor.capture(slot)==Result::busy); // caller still owns first frame
            hw.discard();
            assert(!hw.data() && !bus.allocations);
            bus.polls=0;
            bus.dataReady=bus.tablesReady=bus.cpu=bus.fenced=false;
            // The camera must not reset CBAR.TYPE to Stage-2. Keep an
            // exclusive disabled Stage-1 bank. Every stale image is refused
            // before allocating pages, writing the SMMU or starting the WM.
            assert(!bus.regs[cb] && bus.regs[sm+0x1000+4*62]==0x1f300 &&
                   bus.regs[sm+0x1800+4*62]==1);
            unsigned writes=bus.smmuWrites;
            for (unsigned addr:{sm+0x1000+4*62,sm+0x1800+4*62,cb,cb+4,cb+0x10,cb+0x30,
                                cb+0x38,cb+0x3c,cb+0x20,cb+0x2c,cb+0x58}) {
                unsigned before=bus.regs[addr];
                bus.regs[addr]^=addr==cb+0x58 ? 2 : 1;
                assert(sensor.capture(slot)!=Result::ok && !hw.data() && !bus.allocations);
                assert(!bus.polls && bus.smmuWrites==writes && !bus.held);
                bus.regs[addr]=before;
            }
            assert(sensor.capture(slot)==Result::ok && bus.cpu && bus.fenced);
            assert(bus.releases==13 && bus.enables==13 && hw.data());
        } else {
            assert(result!=Result::ok && !hw.data());
            if (i==invalidMode || i==invalidMv)
                assert(!bus.polls && !bus.vrm && !bus.releases && !bus.restores);
            if (i==rootMoved || i==actlrMoved || i==asidMoved) {
                assert(result==Result::cleanup && bus.allocations==2 && !bus.cpu);
                assert(bus.polls==unsigned(i==asidMoved));
                assert(sensor.stop()==Result::cleanup && bus.regs[sm+0x840]==0x80000800);
                if (i==rootMoved) bus.regs[cb+0x20]^=4096;
                if (i==actlrMoved) bus.regs[cb+4]^=2;
                if (i==asidMoved) bus.regs[cb+0x2c]^=1u<<16;
            }
            if (i==modeMoved || i==mvMoved) {
                assert(result==Result::cleanup && !bus.polls && !bus.restores);
                assert(sensor.stop()==Result::cleanup && bus.releases==1);
                bus.modeVote=7;
                bus.mvVote=880;
            }
            if (i==busConstraint) assert(bus.polls && bus.cpu && !bus.allocations);
            if (i==aliasSid || i==aliasBank || i==policyDrift) {
                assert(result==Result::cleanup && bus.allocations==2 && !bus.cpu);
                assert(sensor.stop()==Result::cleanup);
                if (i==aliasSid) assert(!bus.polls && bus.regs[sm+0x810]==0x80200800);
                if (i==aliasBank) assert(bus.polls && bus.regs[sm+0xc10]==62);
                bus.regs[sm+0x810]=0;
                bus.regs[sm]=0x290406;
            }
            if (i==preArmDrift) {
                assert(!bus.polls && result==Result::cleanup && bus.allocations==2 &&
                       bus.regs[sm+0xc44]==69 && !bus.regs[ife+0x1400]);
                bus.regs[sm+0xc44]=62;
            }
            if (i==layoutDrift) {
                assert(result==Result::cleanup && bus.allocations==2 && !bus.cpu);
                bus.regs[sm+0x24]=0x60000047;
            }
            if (i==wrongDone) {
                assert(result==Result::cleanup && bus.allocations==2 && !bus.cpu && bus.irqOn);
                assert(sensor.stop()==Result::cleanup && bus.allocations==2);
                bus.regs[ife+0x1478]=0x2000;
            }
            if (i==overrun || i==noPixels || i==shortRow || i==skippedRow)
                assert(bus.cpu && !bus.allocations && bus.polls);
            if (i==slotDrift)
                assert(!bus.allocations && !bus.polls && bus.regs[sm+0x840]==0x80001940);
            if (i==badRoot || i==badAsid) assert(!bus.polls && !bus.cpu && !bus.regs[sm+0x840]);
            if (i==stolen || i==timeout || i==fence)
                assert(bus.allocations==2 && bus.held && !bus.cpu);
            if (i==stolen) bus.regs[sm+0xc40]=62;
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
    boardChecks();
    puts("HA2437CC 107 SMRs, 71 banks, 36-bit PA, 33 parked context conflicts and Stage-2 veto passed");
    printf("6 captures across 3 hardware models and %u injected resource/DMA failures passed\n",3*fault);
}
