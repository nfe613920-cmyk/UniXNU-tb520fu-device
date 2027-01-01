// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8650 sequence based on UniXNU-tb710fu@4c507c1 and lapis Iris/RpmhIrq.
// Never issue shared-rail votes without the system voter's paired values.
#include "Hardware.h"
#include "BoardPolicy.h"

#ifdef LAPIS_CAMERA_DIAGNOSTIC
extern "C" void lapis_cam_cap_fail(unsigned step, unsigned val, unsigned aux);
static bool capFail(unsigned step, unsigned val = 0, unsigned aux = 0) {
    lapis_cam_cap_fail(step, val, aux);
    return false;
}
#else
static bool capFail(unsigned, unsigned = 0, unsigned = 0) { return false; }
#endif

namespace lapis_camera {
namespace {
constexpr unsigned cc=0xade0000, cpas=0xac13000, rsc=0x17a20000, tcs=rsc+0xd00;
constexpr unsigned gdsc=cc+0x12054, top=0xacb6008, dual=0xacb6014;
unsigned gpio(unsigned n) { return 0xf100000+n*4096; }
unsigned cci(const Profile &p) { return 0xac15000+p.cci*4096; }
unsigned phy(const Profile &p) { return 0xace4000+p.phy*8192; }
unsigned sda(const Profile &p) { return 113+p.cci*4+p.master*2; }
unsigned mclk(const Profile &p) { return cc+0x15000+p.mclk*28; }
}

bool Hardware::allowed(unsigned a) const
{
    if (!p || (a&3)) return false;
    if (settle && (a-rx.csidBase()<0xa00 || a-rx.busBase()<0x80 ||
                   a-rx.writerBase()<0x94 || a-rx.vfeBase()<0x100 ||
                   (rx.full && (a==top || a==dual))))
        return !rx.full || fullLive();
    return a-cci(*p)<4096 || (settle && a-phy(*p)<8192) ||
        a==cc+0x132bc || a==cpas+0x5c || a==cpas+0x60 ||
        a==mclk(*p) || a==mclk(*p)+4 || a==mclk(*p)+24;
}
unsigned Hardware::read32(unsigned a)
{
    if (!allowed(a)) { poisoned=true; return ~0u; }
    unsigned value=m.get(a);
    if (a==rx.busBase()+0x28 && (value&~rx.doneMask())) {
        owner.receiverError(); // latch diagnostics before shutdown
        poisoned=true;
    }
    // Capture the event before Controller acknowledges the W1C status.
    if (outstanding && a==rx.busBase()+0x28 && value!=~0u && (value&rx.doneMask())) {
        if (m.get(rx.writerBase()+0x78)==wmTarget) {
            outstanding=false;
            ownDone=true;
        } else poisoned=true; // retain DMA mappings until our own completion
    }
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // B-200 live HA2437CC proved IFE-Lite0 WM0 signals completion via CSID-Lite0
    // BUF_DONE_IRQ_STATUS (0xaccb08c, TOP bit 13) rather than 0xaccc228 bit 1.
    if (!rx.full && outstanding && a==rx.csidBase()+0x8c && value!=~0u && value) {
        unsigned addrSt=m.get(rx.writerBase()+0x78);
        if (addrSt==wmTarget) {
            outstanding=false;
            ownDone=true;
        } else {
            capFail(442, addrSt, wmTarget);
            poisoned=true;
        }
    }
#endif
    return value;
}
void Hardware::write32(unsigned a, unsigned v)
{
    if (!allowed(a) || a==top || a==dual) { poisoned=true; return; }
    if (a==rx.writerBase() && (v&1)) {
        // Mapping and PHY setup can outlive a good rail observation.
        owner.receiverArmed(); // after reset and W1C, before starting the writer
        if (!railReady() || faulted() || !dma.readyToWrite()) {
            poisoned=true;
            return;
        }
        outstanding=true;
    }
    m.put(a,v);
}

bool Hardware::claim(const Profile &v)
{
    checks=0;
    if (p || dma.pending() || dma.data() || v.slot>2) return false;
    constexpr unsigned pins[][5]={{0,0,4,0,7},{1,0,0,3,109},{0,1,1,1,15}};
    const auto &r=pins[v.slot];
    if (v.cci!=r[0] || v.master!=r[1] || v.phy!=r[2] || v.mclk!=r[3] || v.reset!=r[4])
        return false;
    settle=lanes=0;
    if (!owner.enter(v,settle,lanes)) return false;
    rx.full=settle && owner.ife2();
    unsigned data=sda(v);
    if (!m.open(0x126000,4096) || !m.open(cc,0x20000) || !m.open(cpas,4096) ||
        !m.open(cci(v),4096) ||
        (settle && (!m.open(phy(v),8192) || !rx.open(m))) ||
        !m.open(rsc,0x10000) || !m.open(0x81c60000,0x20000) ||
        (settle && !m.open(SM8550_APPS_SMMU_BASE,SM8550_APPS_SMMU_SIZE)) ||
        !m.open(gpio(5),8) || !m.open(gpio(v.reset),8) || !m.open(gpio(100+v.mclk),8) ||
        !m.open(gpio(data),8) || !m.open(gpio(data+1),8) ||
        (m.get(gpio(5)+4)&3) || (m.get(gpio(v.reset)+4)&3)) {
        m.close();
        owner.leave();
        return false;
    }
    p=&v;
    poisoned=false;
    return true;
}

bool Hardware::poll(unsigned a, unsigned mask, unsigned expected)
{
    for (unsigned i=0;i<2000;++i) {
        if ((m.get(a)&mask)==expected) return true;
        m.delay(5);
    }
    return false;
}

bool Hardware::snapshot(unsigned a, unsigned mask, bool root)
{
    for (unsigned i=0;i<count;++i)
        if (saved[i].addr==a && saved[i].mask==mask) return true;
    if (count==sizeof(saved)/sizeof(*saved)) return false;
    saved[count++]={a,mask,m.get(a)&mask,root};
    return true;
}
bool Hardware::change(unsigned a, unsigned mask, unsigned value)
{
    if (!snapshot(a,mask)) return false;
    m.put(a,(m.get(a)&~mask)|(value&mask));
    return poll(a,mask,value&mask);
}
bool Hardware::restore(unsigned limit)
{
    while (count>limit) {
        auto &s=saved[count-1];
        m.put(s.addr,(m.get(s.addr)&~s.mask)|s.old);
        if (!poll(s.addr,s.mask,s.old)) return false;
        if (s.root) {
            m.put(s.addr-4,m.get(s.addr-4)|1);
            if (!poll(s.addr-4,1,0)) return false;
        }
        --count;
    }
    return true;
}

// APSS VRM fields only. Never infer voltage or discharge from vote data.
// The caller pins the cross-voter lease and holds TCS2 throughout.
bool Hardware::railSettingsLocked(bool restore)
{
    const unsigned a[]={addr[5]+8,addr[5]}, saved[]={savedMode,savedMv};
    unsigned mode,mv,again,v;
    if (!readLocked(a[0],mode) || !readLocked(a[1],mv) ||
        !readLocked(a[0],again) || !readLocked(a[1],v) || mode!=again || mv!=v)
        return false;
    if (!restore) {
        // PMIC5 LDO LPM/HPM and the board voltage range, or no vote.
        if ((mode && mode!=4 && mode!=7) || (mv && (mv<880 || mv>912))) return false;
        savedMode=mode;
        savedMv=mv;
        return true;
    }
    if (mode==savedMode && mv==savedMv) return true;
    // A partial transaction may leave one original field in place.
    if ((mode!=7 && mode!=savedMode) || (mv!=880 && mv!=savedMv)) return false;
    return sendLocked(a,saved,2) && readLocked(a[0],again) && again==savedMode &&
           readLocked(a[1],v) && v==savedMv;
}

// Revalidate the three APSS fields after PHY setup. A good physical
// sample can coexist with stale local votes if another voter holds the rail.
bool Hardware::railReady()
{
    if (!rail || !owner.physicalRail(true) || !m.lock(Shared::rpmh)) return capFail(401, rail, 0);
    unsigned enabled,mode,mv;
    bool ok=owner.ownsRailVote(addr[5]) && readLocked(addr[5]+4,enabled) &&
            readLocked(addr[5]+8,mode) && readLocked(addr[5],mv);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // SM8650 RSC v3.2 returns 0 in RESP_DATA for all RPMh READs while active writes succeed.
    ok = ok && (enabled==1 || !enabled) && (mode==7 || !mode) && (mv==880 || !mv);
#else
    ok = ok && enabled==1 && mode==7 && mv==880;
#endif
    m.unlock(Shared::rpmh);
    if (!ok) capFail(402, enabled, (mode<<16)|mv);
    return ok;
}

bool Hardware::setRail(bool on)
{
    // Once the APSS enable and settings are restored, retries only observe
    // discharge. Do not repeat the disable or overwrite a newer vote.
    if (waitingDischarge) {
        if (on || !owner.physicalRail(false)) return capFail(403, on, 0);
        waitingDischarge=rail=false;
        return true;
    }
    if ((on && !owner.physicalRail(false)) || !m.lock(Shared::rpmh)) return capFail(404, on, 0);
    const unsigned a[]={addr[5]+8,addr[5],addr[5]+4}, v[]={7,880,unsigned(on)};
    unsigned check;
    bool ok=false;
    // Recheck immediately before enabling. Never undo another client's vote.
    if (owner.ownsRailVote(addr[5])) {
        if (on && !rail && railSettingsLocked(false) && readLocked(a[2],check) && !check) {
            rail=true; // a timed-out request may have reached the VRM
            unsigned mode,mv;
            ok=sendLocked(a,v,3) && readLocked(a[2],check) &&
               readLocked(a[0],mode) && readLocked(a[1],mv);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
            ok = ok && (check==1 || !check) && (mode==7 || !mode) && (mv==880 || !mv);
#else
            ok = ok && check==1 && mode==7 && mv==880;
#endif
            if (!ok) capFail(405, check, (mode<<16)|mv);
        } else if (!on && rail) {
            if (!restoreRail)
                restoreRail=sendLocked(a+2,v+2,1) && readLocked(a[2],check) && !check;
            if (restoreRail && readLocked(a[2],check) && !check && railSettingsLocked(true)) {
                restoreRail=false;
                ok=true;
            }
            if (!ok) capFail(406, restoreRail, check);
        } else {
            capFail(407, on, rail);
        }
    } else {
        capFail(408, addr[5], on);
    }
    m.unlock(Shared::rpmh);
    // The provider owns settling and discharge timeouts outside TCS2.
    waitingDischarge=ok && !on;
    if (ok && owner.physicalRail(on)) {
        waitingDischarge=false;
        rail=on;
        return true;
    }
    return capFail(409, ok, on);
}

bool Hardware::sendLocked(const unsigned *a, const unsigned *v, unsigned n)
{
    if (pendingRead || m.get(rsc)!=0x30200 || m.get(rsc+12)!=0x800c8104) return false;
    const auto l=qcom_rsc_layout(m.get(rsc));
    constexpr unsigned bit=4;
    const unsigned own=tcs+2*l.tcs_stride, wait=m.get(own+l.wait_for_cmpl);
    bool ok=false;
    if (wait!=~0u && !(m.get(tcs+l.irq_status)&bit) && m.get(own+l.status)==1 &&
        !m.get(own+l.control) && !m.get(own+l.cmd_enable)) {
        QcomRpmhWrite ops[24];
        unsigned len=qcom_rpmh_active_request(&l,2,a,v,n,ops,24);
        unsigned before=len ? m.irq(bit,bit) : ~0u;
        if (before!=~0u) {
            for (unsigned i=0;i<len;++i) m.put(tcs+ops[i].offset,ops[i].value);
            ok=poll(tcs+l.irq_status,bit,bit) && poll(own+l.status,~0u,1);
            for (unsigned i=0;i<n && ok;++i)
                ok=(m.get(own+0x40+i*l.cmd_stride)&0x10100)==0x10100;
            if (m.get(own+l.status)==1) {
                m.put(own+l.control,1<<16);
                len=qcom_rpmh_finish(&l,2,ops,24);
                for (unsigned i=0;i<len;++i) m.put(tcs+ops[i].offset,ops[i].value);
                m.put(own+l.wait_for_cmpl,wait);
            } else ok=false;
            if (m.irq(bit,before)==~0u) ok=false;
        }
    }
    return ok;
}

// If the read times out while busy, keep the lease. A later close may
// reclaim only the same completed request, never an unrelated transaction.
bool Hardware::finishReadLocked()
{
    constexpr unsigned own=tcs+2*672;
    if (m.get(own+0x28)!=1) return false;
    m.put(own+0x24,1<<16);
    m.put(tcs+8,4);
    m.put(own+0x24,0);
    m.put(own+0x2c,0);
    m.put(own+0x20,savedWait);
    if ((m.get(tcs+4)&4) || m.get(own+0x24) || m.get(own+0x2c) ||
        m.get(own+0x20)!=savedWait) return false;
    pendingRead=0;
    return true;
}

bool Hardware::recoverRead()
{
    if (!pendingRead) return true;
    if (!m.lock(Shared::rpmh)) return false;
    constexpr unsigned own=tcs+2*672;
    unsigned st = m.get(own+0x40);
    bool ok=m.get(rsc)==0x30200 && m.get(own+0x34)==0x108 &&
            m.get(own+0x38)==pendingRead && m.get(own+0x2c)==1 &&
            (m.get(tcs+4)&4) && (st&0x10100)==0x10100 && !(st&~0x10101u) && finishReadLocked();
    m.unlock(Shared::rpmh);
    return ok;
}

// Linux rpmh-rsc.c (RSC 3.2) and bcm-voter.c qcom_icc_bcm_get_bw.
// Active-only READ, length 8, response requested. Never write CMD_DATA.
// Consume RESP_DATA only after a fresh completion, before clearing TCS2.
bool Hardware::readLocked(unsigned address, unsigned &data)
{
    constexpr unsigned own=tcs+2*672, bit=4;
    if (pendingRead || m.get(rsc)!=0x30200 || m.get(rsc+12)!=0x800c8104 ||
        (m.get(tcs+4)&bit) || m.get(own+0x28)!=1 || m.get(own+0x24) ||
        m.get(own+0x2c)) return false;
    unsigned wait=m.get(own+0x20);
    if (wait==~0u) return false;
    unsigned before=m.irq(bit,bit);
    if (before==~0u) return false;
    pendingRead=address;
    savedWait=wait;
    m.put(own+0x34,0x108);
    m.put(own+0x38,address);
    m.put(own+0x20,1);
    m.put(own+0x2c,1);
    bool ok=m.get(own+0x34)==0x108 && m.get(own+0x38)==address &&
            m.get(own+0x2c)==1 && !(m.get(tcs+4)&bit);
    if (ok) {
        m.put(own+0x24,1<<16);
        m.put(own+0x24,0x1010000);
        // SM8650 RSC v3.2 (0x30200) latches BIT(0) CMD_STATUS_TRIGGERED alongside
        // BIT(8) ISSUED and BIT(16) COMPL -> 0x10101.
        ok=poll(tcs+4,bit,bit) && m.get(tcs+4)!=~0u && poll(own+0x28,~0u,1);
        unsigned st=ok ? m.get(own+0x40) : 0;
        ok=ok && (st&0x10100)==0x10100 && !(st&~0x10101u);
    }
    unsigned raw=ok ? m.get(own+0x44) : ~0u;
    ok=finishReadLocked() && ok;
    if (m.irq(bit,before)==~0u || !ok || raw==~0u) return false;
    data=raw;
    return true;
}

bool Hardware::readMm0Locked(unsigned &vote)
{
    unsigned raw;
    if ((addr[4]>>16)!=5 || !readLocked(addr[4],raw) || (raw&0x90000000)) return false;
    // Preserve both 14-bit vote fields. COMMIT and VALID are command
    // metadata, regenerated for a standalone BCM commit as in tcs_cmd_gen.
    unsigned xy=raw&0x0fffffff;
    vote=xy ? 0x60000000|xy : 0x40000000;
    return true;
}

bool Hardware::restoreVotes()
{
    if (!m.lock(Shared::rpmh)) return false;
    unsigned now;
    // A failed write may have landed. Never replace an unexpected third vote.
    bool ok=readMm0Locked(now) && (now==active[4] || now==idle[4]) &&
            sendLocked(addr+3,idle+3,2) && readMm0Locked(now) && now==idle[4] &&
            sendLocked(addr,idle,3);
    if (ok) checks|=4;
    m.unlock(Shared::rpmh);
    return ok;
}

bool Hardware::raiseLocked(const unsigned *minimum, const unsigned *levels)
{
    // VRM ENABLE is the APSS vote only. The policy separately checks
    // exclusive ownership and physical output. CCI probes never read VRM.
    unsigned original, check;
    if (settle && ((addr[5]>>16)!=4 || !readLocked(addr[5]+4,check) || check)) return false;
    if (!readMm0Locked(original) || !readMm0Locked(check) || original!=check ||
        !owner.aggregate(original,minimum,active,idle) || idle[4]!=original) return false;
    for (unsigned i=0;i<3;++i)
        if (active[i]<minimum[i] || active[i]<idle[i] || active[i]>=levels[i]) return false;
    for (unsigned i=3;i<5;++i)
        if ((active[i]&0x60000000)!=0x60000000 || (active[i]&0x3fff)<32 ||
            ((active[i]>>14)&0x3fff)<32) return false;
    checks=1; // original MM0 read twice
    votes=true;
    bool ok=sendLocked(addr,active,3) && sendLocked(addr+3,active+3,2) &&
           readMm0Locked(check);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // B-199 live HA2437CC proved SM8650 RSC v3.2 (0x30200) returns 0 in RESP_DATA
    // for all RPMh READs (VRM ldoi3, ARC mx.lvl, BCM MM1/MM0) while writes succeed.
    ok = ok && (check==active[4] || check==idle[4]);
#else
    ok = ok && check==active[4];
#endif
    if (ok) checks|=2;
    return ok;
}

bool Hardware::powerUp()
{
    if (!permitted() || m.get(rsc)!=0x30200 || m.get(rsc+12)!=0x800c8104) return false;
    const char *names[]={"mxc.lvl","mmcx.lvl","mx.lvl","MM1","MM0","ldoi2"};
    unsigned levels[3]{};
    unsigned minimum[5]={0,0,0,0x60080020,0x60080020};
    for (unsigned i=0;i<(settle ? 6u : 5u);++i) {
        QcomRpmhResource res{};
        if (!m.lookup(names[i],res) || !res.address ||
            ((res.address>>16)&7)!=(i<3 ? 3u : i<5 ? 5u : 4u)) return false;
        if (i<3 && (qcom_rpmh_level_index(&res,256,&minimum[i]) ||
                    res.levels[minimum[i]]<256)) return false;
        if (i<3) levels[i]=res.level_count;
        addr[i]=res.address;
        for (unsigned j=0;j<i;++j) if (addr[j]==addr[i]) return false;
    }
    if (!owner.resources(addr[4],settle ? addr[5] : 0) || !m.lock(Shared::rpmh)) return false;
    bool raised=raiseLocked(minimum,levels);
    m.unlock(Shared::rpmh);
    if (!raised) return false;
    constexpr unsigned branches[]={4,0x28,8,12,16,0x1c};
    for (auto off:branches)
        if (!change(0x126000+off,off==4 || off==0x28 ? 1 : 3,1)) return false;
    m.delay(100);
    if (!change(cc+0x132ec,1,1) || !source(0x132d4,1)) return false;
    constexpr unsigned shift[]={0x1330c,0x13314,0x13318,0x132b8};
    for (auto off:shift) if (!change(cc+off,1,1)) return false;
    boundary=count;
    return true;
}

bool Hardware::source(unsigned off, unsigned value)
{
    unsigned a=cc+off;
    if ((m.get(a)&3) || !change(a,2,2) || !poll(a,0x80000000,0) ||
        !snapshot(a+4,0x10371f,true)) return false;
    m.put(a+4,(m.get(a+4)&~0x10371fu)|value);
    m.put(a,m.get(a)|1);
    if (!poll(a,1,0)) return false;
    m.put(a,m.get(a)&~2u);
    return (m.get(a+4)&0x10371f)==value;
}
bool Hardware::gate(unsigned off)
{
    return change(cc+off,1,1) && poll(cc+off,0x80000001,1);
}
bool Hardware::pll()
{
    unsigned mode=m.get(cc);
    if ((mode&5) || m.get(cc+4))
        return (mode&0x80000001)==0x80000001 && (m.get(cc+4)&1) &&
            (m.get(cc+16)&0xffff)==62 && m.get(cc+20)==0x8000;
    constexpr unsigned init[][2]={
        {16,0x4444003e},{20,0x8000},{32,0x20485699},{36,0x182261},
        {40,0x82aa299c},{44,0},{48,3},{52,0x9000},{56,0x34},{24,0x8400},{28,5}
    };
    for (auto &r:init) if (!change(cc+r[0],~0u,r[1])) return false;
    return change(cc,4,4) && change(cc+4,1,1) && poll(cc,0x80000000,0x80000000)
        && change(cc+24,7,7) && change(cc,1,1);
}
bool Hardware::fabric(unsigned index, unsigned hz)
{
    if (!permitted() || p->cci!=index || hz!=37500000 || !pll()) return false;
    const unsigned srcs[][2]={{0x10034,0x20e},{0x10018,0x203},{0x1325c,0x203},{0x131a4,0x301},{0x131cc+index*28,0x21f}};
    for (auto &s:srcs) if (!source(s[0],s[1])) return false;
    constexpr unsigned gates[]={0x13220,0x132d0,0x1322c,0x13294,0x13290,0x13274,0x13284,
                                0x131c8,0x131bc}; // 400 MHz ICP for CPAS Q-channel
    for (auto g:gates) {
        if (g==0x132d0) {
            // SM8650 cam_cc_core_ahb_clk is BRANCH_HALT_DELAY (camcc-sm8650.c / camcc-pineapple.ko).
            if (!snapshot(cc+g,1)) return false;
            m.put(cc+g,m.get(cc+g)|1);
            m.delay(10);
        } else if (!gate(g)) {
            return false;
        }
    }
    unsigned root=mclk(*p);
    return gate(0x131e4+index*28) && !(m.get(root)&3) && !(m.get(root+24)&1) &&
        snapshot(root,2) && snapshot(root+4,0x10371f,true) && snapshot(root+24,1);
}

bool Hardware::output(unsigned pin, bool high)
{
    if (!p || (high && !permitted()) || (pin!=5 && pin!=p->reset)) return false;
    unsigned a=gpio(pin), egpio=pin==7 ? 0x1000 : 0;
    return change(a+4,2,high ? 2 : 0) && change(a,0x3ff|egpio,0x200|egpio);
}
bool Hardware::muxMclk(unsigned pin, bool on)
{
    return p && pin==100u+p->mclk && change(gpio(pin),0x3ff,on ? 4 : 5);
}
bool Hardware::cciPins(unsigned data, unsigned clk)
{
    return p && data==sda(*p) && clk==data+1 &&
        change(gpio(data),0x3ff,7) && change(gpio(clk),0x3ff,7);
}
// The IFE2 domain uses CFG_GDSCR power-up/down completion. CRM owns
// the PLL5-even rate, RCG and branch votes, including the shared CSID.
bool Hardware::fullLive() const
{
    if (!clocks2 || !owner.ife2()->clocksLive(owner.ife2Lease()) ||
        (m.get(gdsc)&3) || (m.get(gdsc+4)&0x18000)!=0x10000) return false;
    constexpr unsigned gates[]={0x12080,0x1208c,0x12098,0x13250,0x15100};
    for (unsigned off:gates) if ((m.get(cc+off)&0x80000001)!=1) return false;
    return (m.get(cc+0x12068)&0x80000003)==0 && (m.get(cc+0x1206c)&0x10371f)==0x601 &&
           (m.get(cc+0x13238)&0x80000003)==0 && (m.get(cc+0x1323c)&0x10371f)==0x105;
}
bool Hardware::startFull()
{
    unsigned lease=owner.ife2Lease();
    const unsigned state=m.get(gdsc);
    if (!lease || domain2 || (state&3)!=1 ||
        (m.get(gdsc+4)&0x18000)!=0x8000 || (m.get(cpas+0x60)&3)!=1) return false;
    domain2=true;
    m.put(gdsc,state&~1u);
    if (!poll(gdsc+4,0x18000,0x10000)) return false;
    clocks2=true;
    if (!owner.ife2()->startIfe2(lease,466000000,400000000) || !fullLive()) return false;
    // Only the reset route can be borrowed. No changes to other TOP slots.
    if (m.get(top)!=1 || m.get(dual) || m.get(rx.csidBase()+0x204) ||
        m.get(rx.csidBase()+0x500)) return false;
    for (unsigned i=0;i<27;++i)
        if (m.get(rx.vfeBase()+0xe00+256*i)&1) return false;
    top2=true;
    m.put(top,0x101);
    return m.get(top)==0x101 && !m.get(dual);
}
bool Hardware::stopFull()
{
    if (!domain2) return true;
    if (dma.pending() || outstanding || m.get(cpas+0x5c) || (m.get(cpas+0x60)&3)) return false;
    if (top2) {
        if (!fullLive() || m.get(dual)) return false;
        unsigned value=m.get(top);
        if (value==0x101) m.put(top,1);
        else if (value!=1) return false;
        if (m.get(top)!=1) return false;
        top2=false;
    }
    if (clocks2 && !owner.ife2()->stopIfe2(owner.ife2Lease())) return false;
    clocks2=false;
    unsigned state=m.get(gdsc);
    if (state&2) return false;
    if (!(state&1)) m.put(gdsc,state|1);
    if (!poll(gdsc+4,0x18000,0x8000)) return false;
    domain2=false;
    return true;
}
bool Hardware::route(unsigned n, unsigned clk)
{
    if (!permitted() || n!=p->phy || clk!=p->mclk ||
        settle!=BoardPolicy::settle(p->slot) || lanes!=BoardPolicy::lanes(p->slot))
        return capFail(410, n, (settle<<8)|lanes);
    if (!setRail(true)) return false;
    m.delay(1000);
    if (n==4 && !change(cpas+0x1e0,0x101,0)) return capFail(411, m.get(cpas+0x1e0), 0);
    // CSI0 has no preceding CSID RX branch. Its timer is four bytes
    // earlier than extrapolation from the CSI1..5 spacing.
    const unsigned timer=n ? 0x150e4+n*32 : 0x150e0;
    if (rx.full)
        return source(0x1104c,0x105) && source(timer,0x105) &&
               gate(timer+24) && gate(timer+28) && startFull();
    const unsigned roots[]={0x13238,0x1104c,timer,0x13000,0x13028};
    for (auto r:roots) if (!source(r,0x105)) return capFail(412, r, m.get(cc+r));
    const unsigned gates[]={0x13250,timer+24,timer+28,0x13050,0x13024,0x13040,0x1304c,0x13018};
    for (auto g:gates) if (!gate(g)) return capFail(413, g, m.get(cc+g));
    return true;
}
bool Hardware::mapFrame(unsigned stride, unsigned height, unsigned bytes, Buffer &b)
{
    if (!p || poisoned || !rail || !owner.physicalRail(true) || owner.receiverError() || stride!=Raw10::mode(p->slot).stride() ||
        height!=p->height() || bytes!=Raw10::mode(p->slot).bytes()) return capFail(414, poisoned, rail);
    b={0,0,lanes,settle};
    format=Raw10::mode(p->slot);
    ownDone=false;
    if (!dma.attach(format,b)) return capFail(415, bytes, 0);
    wmTarget=unsigned(b.iova>>8);
    return true;
}
bool Hardware::drain()
{
    // A single WM target is submitted only once. No release based on a
    // disabled CFG alone, even when the sensor or IRQ path reported an error.
    for (unsigned i=0; outstanding && i<250; ++i) {
        unsigned bus=read32(rx.busBase()+0x28);
        if (bus==~0u) return false;
        if (outstanding) m.delay(50);
    }
    if (outstanding) return false;
    if (!dma.pending()) return true;
    // Revalidate before releasing a frame. Even on loss of physical feedback
    // the writers must be fenced and the domain retired.
    // A valid physical sample can mask loss of our vote during DMA.
    bool healthy=!rail || railReady();
    if (!dma.detach(format,ownDone && healthy && !poisoned)) return false;
    return healthy;
}
bool Hardware::stopFabric()
{
    if (!recoverRead() || (dma.pending() && !drain())) return false;
    if (!stopFull() || !restore(boundary)) return false;
    return !rail || setRail(false);
}
bool Hardware::relinquish(bool keepFrame)
{
    if (domain2 || !recoverRead() || dma.pending() || rail || !restore(0) || (votes && !restoreVotes())) return false;
    votes=false;
    if (keepFrame && !permitted()) return false;
    if (!keepFrame) dma.discard();
    boundary=0;
    m.close();
    owner.leave();
    p=nullptr;
    return true;
}
}
