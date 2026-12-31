// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/Controller.h"
#include "CameraCciModel.h"
#include <cstdio>
#include <map>
#include <vector>
using namespace lapis_camera;

enum Failure { none, busy, powered, gdsc, fabricOff, qch, cciReset, noPmic, rootStuck,
               gateOff, noRoute, noMap, shortMap, unaligned, wrap, belowPool, abovePool, noTiming, wrongTiming, lanes,
               foreignPhy, badEnable, csidReset, stale, stalePacket, captureLost, noSof, noEof, noDone, overflow, iommu, wrongTarget, wrongWidth, wrongHeight, badSize, badCcif, constraint, sizeLatch, noPacket, wrongVc, wrongDt, paddedWc, badFooter, tornHeader, foreignDone, mixedDone, lateError, lateSize, stuckEnable, drainFail, releaseFail };

struct Sim final : Platform {
    static constexpr unsigned titan = 0xadf32bc, q = 0xac1305c;
    const bool full;
    const unsigned f, bus, wm, done;
    unsigned inject=0;
    unsigned slot, cci, root, phy, ticks = 0, edges = 0, rails = 0;
    Failure fail;
    bool irqWait=false;
    bool held = false, poweredUp = false, high = false, mux = false;
    bool mapped = false, streaming = false, dma = false;
    std::map<unsigned,unsigned> regs;
    std::vector<unsigned char> raw;
    Model queue;
    Sim(unsigned s, Failure fault, bool ife2=false) : full(ife2),
        f(full ? 0xacbc000 : 0xaccb000), bus(full ? 0xac80c00 : 0xaccc200),
        wm(full ? 0xac82500 : 0xaccc400), done(full ? 0x4000 : 2), slot(s), cci(s==1 ? 0xac16000 : 0xac15000),
        root(s==0 ? 0xadf5000 : s==1 ? 0xadf5054 : 0xadf501c),
        phy(s==0 ? 0xacec000 : s==1 ? 0xace4000 : 0xace6000), fail(fault) {
        if (full) regs[0xacb6008]=0x101;
        if (fail==foreignPhy) regs[phy+0x103c]=1;
        regs[titan] = fail==powered ? 0x80000000 : 1;
    }
    bool usesIfe2() const override { return full; }
    bool claim(const Profile &p) override {
        assert(!held && p.slot==slot);
        held = fail!=busy;
        return held;
    }
    bool powerUp() override { return held; }
    bool stopFabric() override { return held; }
    bool relinquish(bool) override {
        assert(fail==powered || regs[titan]==1);
        assert(held && !mapped && !mux && !rails && !poweredUp && !high && !dma);
        if (fail==releaseFail) return false;
        held = false;
        return true;
    }
    bool output(unsigned pin, bool on) override {
        if (pin==5) poweredUp = on;
        else {
            assert(pin==(slot==0 ? 7 : slot==1 ? 109 : 15));
            if (on) { assert(rails && poweredUp); ++edges; }
            high = on;
        }
        return true;
    }
    bool muxMclk(unsigned pin, bool on) override {
        assert(pin==(slot==0 ? 100 : slot==1 ? 103 : 101));
        if (on) assert(high && regs[root+4]==1);
        mux = on;
        return true;
    }
    bool fabric(unsigned n, unsigned hz) override {
        assert(n==(slot==1) && hz==37500000 && (regs[titan]>>31));
        return fail!=fabricOff;
    }
    bool cciPins(unsigned sda, unsigned scl) override {
        assert(sda==(slot==0 ? 113 : slot==1 ? 117 : 115) && scl==sda+1);
        return true;
    }
    bool route(unsigned n, unsigned clk) override {
        assert(phy==0xace4000+8192*n && root==0xadf5000+28*clk);
        return fail!=noRoute;
    }
    bool mapFrame(unsigned stride, unsigned height, unsigned bytes, Buffer &b) override {
        assert(!mapped && !streaming);
        assert(stride==(slot==2 ? 2000 : 2640) && height==(slot==2 ? 1200 : 1560));
        assert(bytes==(slot==2 ? 2400000 : 4118528));
        if (fail==noMap) return false;
        mapped = true;
        raw.assign(bytes+1, 0xaa);
        b = {0x0a34567800ull, bytes, uint8_t(slot==2 ? 0x81 : 0xd5), uint8_t(slot==2 ? 20 : 26)};
        if (fail==shortMap) --b.capacity;
        if (fail==unaligned) ++b.iova;
        if (fail==wrap) b.iova = ~255ull;
        if (fail==belowPool) b.iova=0xfff00;
        if (fail==abovePool) b.iova=(1ull<<36)-0x100000-bytes+256;
        if (fail==wrongTiming) b.settle=36;
        if (fail==noTiming) b.settle = 0;
        if (fail==lanes) b.laneMask = 0;
        return true;
    }
    bool permitted() override { return held; }
    bool faulted() override { return ticks && fail==iommu; }
    bool drain() override {
        assert(mapped && !dma && !streaming && !regs[phy+0x1014]);
        if (fail==drainFail) return false;
        mapped = false;
        return true;
    }
    unsigned read32(unsigned a) override {
        assert(held && !(a&3));
        if (a-cci<4096) return queue.get(a-cci);
        if (a==f+0x220 && fail==tornHeader) return regs[a]++;
        return regs[a];
    }
    void write32(unsigned a, unsigned v) override {
        assert(held && !(a&3));
        if (a-cci<4096) {
            queue.put(a-cci,v);
            if (a==cci+4 && fail!=cciReset) queue.cells[0xc0c/4]=1<<24;
            if (a!=cci+8) return;
            assert(mux && high && (regs[root+24]&1));
            unsigned sid=(queue.words[1]>>4)&127;
            if (v==2 || v==8) {
                queue.cells[(slot==2 ? 0x218 : 0x118)/4] = sid==0x50 ? 0xb00 :
                    slot==0 ? 0xa01300 : slot==1 ? 0xa21300 : 0x52eb00;
            } else if ((queue.words[2]&0xffffff)==0x139) {
                streaming = (queue.words[2]>>24)==1;
                if (streaming) assert(dma && mapped);
            }
            return;
        }
        if (a-phy<8192) assert(fail!=foreignPhy);
        if (a==phy+0x1034 && v && fail==badEnable) return;
        if (a==phy+0x1048 && !v && fail==stuckEnable) return;
        if (a==phy+0x1000 && v==2) {
            constexpr unsigned enables[]={255,255,251,255,127,255,255,239,255,255,255};
            assert(irqWait && fail!=badEnable);
            for (unsigned i=0;i<11;++i) assert(regs[phy+0x102c+i*4]==enables[i]);
        }
        assert(a==titan || a==q || a-root<=24 || a-phy<8192 || a-f<0xa00 || a-bus<0x80 || a-wm<0x94 ||
               (!full && a-0xaccc000<0x100));
        regs[a]=v;
        if (a==titan) regs[a]=(v&0xfff) | ((v&1 || fail==gdsc) ? 0 : 0x80000000);
        if (a==q && fail!=qch) regs[q+4]=v;
        if (a==root && fail!=rootStuck) regs[a]&=~1u;
        if (a==root+24 && fail==gateOff) regs[a]|=0x80000000;
        if (a==f+0x10 && fail!=csidReset) regs[f+0x7c]=1;
        if (a==f+0x208 && fail==captureLost) regs[a]=0;
        if (a==f+0xa4) regs[f+0x9c]=fail==stalePacket ? 0x100 : regs[f+0x9c]&~v;
        if (a==f+0x84) regs[f+0x7c]&=~v;
        if (a==f+0xf4) regs[f+0xec]&=~v;
        if (a==bus+0x20) regs[bus+0x28]=fail==stale ? done : regs[bus+0x28]&~v;
        if (a==wm+0x00) {
            dma = v;
            if (!dma && fail==lateSize) regs[bus+0x70]=1;
            if (!dma && fail==lateError) regs[bus+0x64]=1;
            if (dma) {
                if (full) assert(regs[bus+0x18]==0xdc004000 && !regs.count(0xaccc400));
                assert(regs[wm+0x0c]==((slot==2 ? 1200u : 1560u)<<16 | (slot==2 ? 125u : 165u)));
                assert(mapped && regs[wm+0x04]==0x0a345678 && regs[f+0x500]==0x802b2240);
                assert(regs[f+0x510]==0x8008 && regs[f+0x580]==3);
                assert(regs[f+0x584]==(slot==2 ? (1200u<<16)+1600 : (1560u<<16)+2104));
                assert(!regs[wm+0x18] && !regs[wm+0x30] && regs[wm+0x34]==1);
                assert(regs[wm+0x08]*256+1==raw.size() && regs[phy+0x1000]==2);
                unsigned expected=slot==2 ? 20 : 26;
                assert(regs[phy+0xe08]==expected && regs[phy+8]==expected);
                assert(regs[phy+0x1014]==(slot==2 ? 0x81 : 0xd5));
                if (slot==2) assert(!regs.count(phy+0x408) && !regs.count(phy+0x808));
                assert(regs[phy+0xc08]==(slot==2 ? 0 : 26));
            }
        }
    }
    void waitUs(unsigned us) override {
        if (us==100 && regs[phy+0x1054]==255 && regs[phy+0x1000]==1) irqWait=true;
        if (!streaming || us!=1000) return;
        assert(dma && mapped && ++ticks<=500);
        assert(regs[f+0x200]==(slot==0 ? 0x532103 : slot==1 ? 0x132103 : 0x200000));
        if (ticks==1 && fail!=noSof) regs[f+0xec]=16;
        if (ticks!=2) return;
        if (inject) regs[inject]=1;
        if (fail==overflow) regs[bus+0x68]=1;
        unsigned stride=regs[wm+0x14], h=regs[wm+0x0c]>>16;
        for (unsigned y=0; y<h; ++y)
            for (unsigned x=0; x<(slot==2 ? 2000 : 2630); ++x)
                raw.at(y*stride+x)=uint8_t(x+y);
        if (fail!=noEof) regs[f+0xec]=8;
        assert(regs[f+0x208]==0x2b1 && regs[f+0x20c]==1);
        if (fail!=noPacket) regs[f+0x9c]=0x100;
        regs[f+0x220]=0x2b0000+(slot==2 ? 2000 : 2630);
        if (fail==wrongVc) regs[f+0x220]|=1<<22;
        if (fail==wrongDt) regs[f+0x220]^=1<<16;
        if (fail==paddedWc) regs[f+0x220]+=slot==2 ? 16 : 10;
        regs[f+0x228]=fail==badFooter ? 0xabcdabce : 0xabcdabcd;
        regs[wm+0x78]=fail==wrongTarget ? 0x0a345679 : 0x0a345678;
        regs[f+0x588]=(h<<16)|(slot==2 ? 1600 : 2104);
        if (fail==wrongWidth) regs[f+0x588]--;
        if (fail==wrongHeight) regs[f+0x588]+=1<<16;
        if (fail!=noDone) regs[bus+0x28]=done;
        unsigned peer=full ? 2 : 0x4000;
        if (fail==foreignDone) regs[bus+0x28]=peer;
        if (fail==mixedDone) regs[bus+0x28]|=peer;
        if (fail==badSize) regs[bus+0x28]|=1u<<31;
        if (fail==badCcif) regs[bus+0x28]|=1u<<30;
        if (fail==constraint) regs[bus+0x28]|=1u<<28;
        if (fail==sizeLatch) regs[bus+0x70]=1;
    }
};

struct TestBoard final : Controller {
    Sim &sim;
    explicit TestBoard(Sim &s) : Controller(s), sim(s) {}
    bool identifyPmic() override { return sim.poweredUp && sim.fail!=noPmic; }
    bool ldo(unsigned i, bool on) override {
        if (on) sim.rails |= 1u<<i;
        else sim.rails &= ~(1u<<i);
        return true;
    }
};

int main()
{
    for (unsigned s=0; s<3; ++s) {
        Sim id(s,none);
        TestBoard probe(id);
        assert(Sensor(probe).probe(s)==Result::ok && id.raw.empty() && !id.held);
        for (bool full : {false,true}) for (int i=none; i<=releaseFail; ++i) {
            Sim sim(s,Failure(i),full);
            TestBoard board(sim);
            Sensor sensor(board);
            Result r=sensor.capture(s);
            if (i==none) {
                assert(r==Result::ok && sim.edges==(s==2 ? 2u : 1u));
                unsigned last=s==2 ? 2399999 : 1559*2640+2629;
                assert(sim.raw[last]==uint8_t(s==2 ? 1199+1999 : 1559+2629));
                assert(sim.raw.back()==0xaa && (s==2 || sim.raw[last+1]==0xaa));
            } else if (i>=lateError) {
                assert(r==Result::cleanup && sim.held && sim.mapped==(i==drainFail || i==stuckEnable));
                assert(sensor.capture(s)==Result::busy);
                sim.fail=none;
                assert(sensor.stop()==Result::ok);
            } else if (i==noEof || i==noDone) assert(r==Result::timeout && sim.ticks==500);
            else if (i>=noSof) assert(r==Result::fault);
            else if (i>=noRoute) assert(r==Result::receiver && !sim.ticks);
            else assert(r==(i==busy ? Result::busy : Result::power));
            for (unsigned k=0;k<11;++k)
                assert(sim.regs[sim.phy+0x102c+4*k]==unsigned(i==foreignPhy && k==4));
            assert(!sim.regs[sim.f+0x208]);
            assert(!sim.held && !sim.dma && !sim.streaming && !sim.mapped);
        }
    }
    for (unsigned status : {0xacb6008u,0xacb6014u}) {
        Sim sim(0,none,true);
        sim.regs[status]=1;
        TestBoard board(sim);
        assert(Sensor(board).capture(0)==Result::receiver && sim.raw.empty() && !sim.mapped);
    }
    for (unsigned status : {0xac80c28u,0xac80c2cu,0xac80044u,0xac80048u}) {
        Sim sim(0,none,true);
        sim.regs[status]=1;
        TestBoard board(sim);
        assert(Sensor(board).capture(0)==Result::receiver && !sim.dma && !sim.mapped);
        assert(sim.regs[status]==1 && !sim.regs.count(sim.wm+4));
    }
    for (unsigned status : {0xacb6008u,0xacb6014u,0xac80c2cu}) {
        Sim sim(0,none,true);
        sim.inject=status;
        TestBoard board(sim);
        assert(Sensor(board).capture(0)==Result::fault && !sim.mapped && !sim.dma);
    }
    printf("6 simulated Lite0/IFE2 RAW10 captures, 3 probes, %d controller failures passed\n",6*releaseFail);
}
