// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "BoardServices.h"
#include "DisplayLease.h"
#include "BankWindow.h"
#include "../LapisScanout.h"

extern "C" {
unsigned lapis_camera_ldoi3_mv();
unsigned lapis_gpu_mx_plus_one();
unsigned lapis_iris_arc_pair();
bool lapis_panel_lit();
bool lapis_panel_edge(unsigned *);
extern volatile uint32_t native_legacy_panel_off;
}

namespace {
// One writer count with an exclusive high bit for the stationary GOP.
constexpr unsigned exclusive=1u<<31, gic=0x17100000, rsc=0x17a20000;
unsigned writers, linearReady, reserved=~0u;
lapis_camera::BoardServices *lease;
constexpr unsigned mdp=0xae01000;
constexpr unsigned first=lapis_scan::base+32*lapis_scan::stride+(2944-48)*4;
unsigned pixel(unsigned i) { return first+(i/16)*lapis_scan::stride+(i%16)*4; }
unsigned phy(unsigned i) { return 0xace4000+8192*(i==0 ? 4 : i==1 ? 0 : 1); }
}

extern "C" unsigned lapis_camera_reserved_bank()
{
    return __atomic_load_n(&reserved,__ATOMIC_ACQUIRE);
}

// Called under the shared Apps SMMU lock after route installation. Keep
// the disabled context reserved between streams, but not the SMR slots.
extern "C" void lapis_camera_hold_bank(unsigned bank)
{
    __atomic_store_n(&reserved, bank, __ATOMIC_RELEASE);
}

extern "C" void lapis_camera_scanout_ready(bool linear)
{
    __atomic_store_n(&linearReady,unsigned(linear),__ATOMIC_RELEASE);
}
extern "C" bool lapis_camera_writer_enter()
{
    unsigned n=__atomic_load_n(&writers,__ATOMIC_ACQUIRE);
    while (n<exclusive-1)
        if (__atomic_compare_exchange_n(&writers,&n,n+1,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
            return true;
    return false;
}
extern "C" void lapis_camera_writer_leave()
{
    __atomic_sub_fetch(&writers,1,__ATOMIC_RELEASE);
}

namespace lapis_camera {
bool BoardServices::quiet(bool initial)
{
    unsigned typer=m.get(gic+4);
    // Titan and CPAS are shared even for an ID check. Cover both unused
    // CCI routes and every CSIPHY, CSID, IFE and SFE sharing the fabric.
    // The DT generator checks this order and every INTID against live.dtb.
    constexpr unsigned ids[]={458,459,460,491,509,510,511,480,154,121,
                              633,634,635,636,463,720,637,638,408,409,468,465,461};
    if (typer==~0u || (typer&31)<720/32) return false;
    unsigned masks[23]{}, owned[23]{};
    for (unsigned id:ids) masks[id/32]|=1u<<(id%32);
    // The polling-only CRM grant cannot coexist with a live CRM IRQ.
    if (policy.full && !probe) masks[153/32]|=1u<<(153%32);
    // Only the selected CCI and, during streaming, its PHY and receiver pair
    // can generate expected pending events. Never clear a peer's interrupt.
    unsigned cci=slot==1 ? 459 : 458;
    owned[cci/32]|=1u<<(cci%32);
    if (!probe) {
        unsigned lane=slot==0 ? 154 : slot==1 ? 509 : 510;
        owned[lane/32]|=1u<<(lane%32);
        unsigned a=policy.full ? 463 : 637, b=policy.full ? 720 : 638;
        owned[a/32]|=1u<<(a%32);
        owned[b/32]|=1u<<(b%32);
    }
    for (unsigned i=0;i<23;++i) {
        if (!masks[i]) continue;
        unsigned off=4*i;
        if ((m.get(gic+0x100+off)|m.get(gic+0x300+off))&masks[i]) return false;
        if (m.get(gic+0x200+off)&masks[i]&(initial ? ~0u : ~owned[i])) return false;
    }
    return true;
}
void BoardServices::release()
{
    if (!held) return;
    if (fabricLease) {
        policy.crm->releaseIfe2(fabricLease);
        fabricLease=0;
    }
    if (railLease) {
        policy.ldo.authority->release(railLease);
        railLease=0;
    }
    m.close();
    held=false;
    __atomic_store_n(&writers,0,__ATOMIC_RELEASE);
    __atomic_store_n(&lease,static_cast<BoardServices *>(nullptr),__ATOMIC_RELEASE);
}
// Advisory snapshot only. No register mappings, power commands or display writes.
unsigned BoardServices::dependencies()
{
    unsigned n=0, edge=0, gpu=lapis_gpu_mx_plus_one(), iris=lapis_iris_arc_pair();
    if (!__atomic_load_n(&linearReady,__ATOMIC_ACQUIRE)) n|=1;
    if (!(lapis_camera_ldoi3_mv()==1200)) n|=2;
    if (!gpu || gpu>16) n|=4;
    if ((iris&0xfffff0f0u)!=0x10000) n|=8;
    if (__atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE) || !lapis_panel_lit()) n|=16;
    if (!lapis_panel_edge(&edge)) n|=32;
    if (__atomic_load_n(&writers,__ATOMIC_ACQUIRE)) n|=64;
    return n;
}

// Repeat all checks during the real lease. This reads the idle GIC, Titan,
// RSC and panel state only. Do not trigger TCS2 or draw the indicator.
bool BoardServices::preflight(unsigned index)
{
    Grant g{};
    g.probeOnly=true;
    if (!reserve(index,g)) return false;
    unsigned edge;
    stage="panel";
    bool ok=panel(edge);
    if (ok) stage="checked";
    release();
    return ok;
}
bool BoardServices::reserve(unsigned index,Grant &g)
{
    stage="policy";
    if (index>=3 || held || token || !policy.ready(!g.probeOnly) ||
        !__atomic_load_n(&linearReady,__ATOMIC_ACQUIRE) || !(lapis_camera_ldoi3_mv()==1200)) return false;
    stage="exclusive";
    BoardServices *none=nullptr;
    if (!__atomic_compare_exchange_n(&lease,&none,this,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
        return false;
    unsigned idle=0;
    if (!__atomic_compare_exchange_n(&writers,&idle,exclusive,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
        __atomic_store_n(&lease,static_cast<BoardServices *>(nullptr),__ATOMIC_RELEASE);
        return false;
    }
    held=true;
    slot=index;
    probe=g.probeOnly;
    if (acquire(index,g)) return true;
    release();
    return false;
}
bool BoardServices::acquire(unsigned index,Grant &g)
{
    stage="gic";
    if (!m.open(gic,4096) || !quiet(true)) return false;
    stage="titan";
    if (!m.open(rsc,0x2000) ||
        !m.open(0x81c60000,0x20000) || !m.open(0xadf3000,4096) ||
        (m.get(0xadf32bc)&0x80000001u)!=1 || !m.lock(Shared::rpmh)) return false;
    // Verify the actual APSS voter, not stale TCS command data. Keep the
    // logical lease through rollback, but release TCS2 between transactions.
    stage="rsc";
    QcomRpmhResource mm{},ldo{};
    constexpr unsigned own=rsc+0xd00+1344;
    bool available=m.get(rsc)==0x30200 && m.get(rsc+12)==0x800c8104 &&
        m.get(own+0x28)==1 && !m.get(own+0x24) && !m.get(own+0x2c) &&
        !(m.get(rsc+0xd04)&4) && m.lookup("MM0",mm) && (mm.address>>16)==5 &&
        (probe || (m.lookup("ldoi2",ldo) && ldo.address==policy.ldo.address)) && (lapis_camera_ldoi3_mv()==1200);
    mx=lapis_gpu_mx_plus_one();
    arc=lapis_iris_arc_pair();
    m.unlock(Shared::rpmh);
    if (!available || !mx || mx>16 || (arc&0xfffff0f0u)!=0x10000) return false;
    stage="scanout";
    if (!m.open(mdp,0x16000) || !m.open(first,15*lapis_scan::stride+64) ||
        !__atomic_load_n(&linearReady,__ATOMIC_ACQUIRE)) return false;
    report={};
    report.slot=index;
    if (probe) {
        g={{arc&255,(arc>>8)&255,mx-1,0x60000001},~0u,0,0,
           true,false,true,true,false,true,mm.address,0,0};
        return true;
    }
    unsigned sampleSequence=0;
    railLease=policy.ldo.authority->acquire(0x8c2,0x3f);
    if (!railLease || !policy.ldo.authority->physical(railLease,false,sampleSequence)) return false;
    if (policy.full) {
        fabricLease=policy.crm->reserveIfe2();
        if (!fabricLease) return false;
    }
    if (!Receiver{policy.full}.open(m) || !m.open(phy(index),8192) ||
        !m.open(SM8550_APPS_SMMU_BASE,SM8550_APPS_SMMU_SIZE) || !m.lock(Shared::smmu)) return false;
    BankWindow window(m,policy.acl.id1,policy.bank);
    sm8550_apps_smmu_domain d{};
    // Restrict the picker before it reads any context bank. A permission
    // for one bank cannot authorize a fallback bank. Serialize with peers.
    unsigned previous=lapis_camera_reserved_bank();
    if (previous==~0u) __atomic_store_n(&reserved,policy.bank,__ATOMIC_RELEASE);
    bool ok=lapis_camera_reserved_bank()==policy.bank &&
            m.get(SM8550_APPS_SMMU_BASE+0x24)==policy.acl.id1 &&
            (window.pick(d) || (previous==policy.bank && window.pick(d,true))) && d.count==2 &&
            d.slots[0]==policy.acl.slot0 && d.slots[1]==policy.acl.slot1;
    if (!ok && previous==~0u) __atomic_store_n(&reserved,~0u,__ATOMIC_RELEASE);
    // ArmCpu retains the callback until shutdown. Keep the bank out of peer
    // candidate lists even after the context and all mapping slots are free.
    m.unlock(Shared::smmu);
    if (!ok) return false;
    g={{arc&255,(arc>>8)&255,mx-1,0x60000001},d.bank,
       policy.settle(index),policy.lanes(index),true,true,true,true,true,false,
       mm.address,ldo.address,policy.acl.id1,policy.ldo.authority,railLease,sampleSequence,d.slots[0],d.slots[1],policy.full ? policy.crm : nullptr,fabricLease};
    return true;
}

bool BoardServices::panel(unsigned &edge)
{
    if (!held || !quiet(false) || !__atomic_load_n(&linearReady,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE) ||
        !lapis_panel_lit() || !lapis_panel_edge(&edge) || (m.get(mdp+0x15018)&3)) return false;
    return lapis_scan::linear([this](unsigned offset) { return m.get(mdp+offset); });
}
bool BoardServices::matches()
{
    for (unsigned i=0;i<256;++i)
        if (pixels[i] && m.get(pixel(i))!=pixels[i]) return false;
    return true;
}

bool BoardServices::present(unsigned id,const uint32_t *argb,unsigned side)
{
    unsigned edge;
    stage="indicator";
    if (!id || token || !argb || side!=16 || !panel(edge)) return false;
    for (unsigned i=0;i<256;++i) {
        pixels[i]=argb[i];
        if (!pixels[i]) continue;
        saved[i]=m.get(pixel(i));
        m.put(pixel(i),pixels[i]);
    }
    token=id;
    // The first edge can fall in the middle of drawing. Start counting
    // after ordered readback and wait for a full subsequent scan interval.
    if (!matches() || !panel(edge)) return false;
    for (unsigned i=0;i<60;++i) {
        m.delay(1000);
        unsigned now;
        if (!panel(now) || !matches()) return false;
        unsigned elapsed=now-edge;
        if (elapsed>=2 && elapsed<0x80000000u) { stage="indicated"; return true; }
    }
    return false;
}
bool BoardServices::visible(unsigned id)
{
    unsigned edge;
    return token && id==token && (lapis_camera_ldoi3_mv()==1200) && mx==lapis_gpu_mx_plus_one() &&
           arc==lapis_iris_arc_pair() && panel(edge) && matches();
}
void BoardServices::dismiss(unsigned id)
{
    if (!token || token!=id) return;
    for (unsigned i=0;i<256;++i) {
        if (pixels[i] && m.get(pixel(i))==pixels[i]) m.put(pixel(i),saved[i]);
        saved[i]=pixels[i]=0;
    }
    token=0;
}

bool BoardServices::inspect(unsigned index)
{
    if (probe || !token || slot!=index) return true;
    Receiver rx{policy.full};
    unsigned ife=rx.csidBase(), bus=rx.busBase();
    if (rx.full) {
        if (!fabricLease || !policy.crm->clocksLive(fabricLease)) return report.fault=true;
        report.vfeStatus |= m.get(rx.vfeBase()+0x44);
        report.vfeTiming |= m.get(rx.vfeBase()+0x48);
        report.fault |= (report.vfeStatus&0x7f1d0) || (report.vfeTiming&~0x300u);
        report.secondary |= m.get(bus+0x2c);
        report.fault |= report.secondary!=0;
    }
    // PixelOS camera.ko CSID880 RX and path descriptors and
    // csiphy_v2_2_0. Sample before W1C and never clear a peer's interrupt.
    report.top |= m.get(ife+0x7c);
    report.topErrors=report.top&0x1c0002u; // switch, vote down/up, line-buffer conflict
    report.rx |= m.get(ife+0x9c);
    report.laneEot=report.rx&15;
    report.laneSot=(report.rx>>4)&15;
    // The macro uses DL0 only. A missing event is not proof of a lost lane:
    // events can be masked, but a transition on an inactive lane is suspect.
    report.unexpectedLanes=(report.laneEot|report.laneSot)&(index==2 ? 14u : 0u);
    report.fault |= report.topErrors || report.unexpectedLanes || (report.rx & (1u<<10));
    report.rdi |= m.get(ife+0xec);
    report.busStatus |= m.get(bus+0x28);
    report.imageSizeViolation |= m.get(bus+0x70);
    report.fault |= (report.busStatus&~rx.doneMask()) || report.imageSizeViolation;
    report.violation |= m.get(bus+0x64);
    report.overflow |= m.get(bus+0x68);
    constexpr unsigned rxErrors=0x03fff800u; // bits 11..25 incl ECC warning
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // B-200 live HA2437CC proved CSID-Lite0 fires startup FRAME_DROP_SOF/SOL/EOL (bits 5..8, 0x1e0)
    // on frame 0 while RESUME_AT_FRAME_BOUNDARY latches RUP_DONE before frame 1 CAMIF_SOF.
    constexpr unsigned pathErrors=0x3f1c61e7u & ~0x1e0u;
#else
    constexpr unsigned pathErrors=0x3f1c61e7u; // errors and drops, not SOF/EOF
#endif
    // CSID-lite 880 descriptors are separate from CSIPHY common status.
    report.laneOverflow=(report.rx>>15)&15;
    report.crc=(report.rx>>19)&1;
    report.ecc=(report.rx>>20)&1;
    report.eccWarning=(report.rx>>14)&1;
    report.unknownRx=report.rx&~0x07ffffffu;
    report.unknownRdi=report.rdi&~0x3fffffffu;
    report.fault |= report.unknownRx || report.unknownRdi || (report.rx&rxErrors) || (report.rdi&pathErrors) ||
                    report.violation || report.overflow;
    for (unsigned i=0;i<11;++i) {
        unsigned v=m.get(phy(slot)+0x10b0+4*i);
        report.phy[i] |= v;
        // Unknown transitions are not classified as PHY errors. Withhold
        // the frame until a per-bit decoder proves they are benign.
        // Record disabled sources separately. They still veto the frame.
        report.maskedPhy[i] |= v & ~BoardPolicy::phyEnable(i);
        report.unknownPhy[i] |= v & ~(policy.phyError[i]|policy.phyBenign[i]);
        report.errorPhy[i] |= v&policy.phyError[i];
        report.benignPhy[i] |= v&policy.phyBenign[i];
        report.fault |= report.unknownPhy[i] || report.errorPhy[i] || v==~0u;
    }
    return report.fault;
}
Services BoardServices::callbacks()
{
    return {this,
        [](void *c,unsigned i,Grant &g) { return static_cast<BoardServices *>(c)->reserve(i,g); },
        [](void *c) { static_cast<BoardServices *>(c)->release(); },
        [](void *c,unsigned t,const uint32_t *v,unsigned n) {
            return static_cast<BoardServices *>(c)->present(t,v,n);
        },
        [](void *c,unsigned t) { return static_cast<BoardServices *>(c)->visible(t); },
        [](void *c,unsigned t) { static_cast<BoardServices *>(c)->dismiss(t); },
        [](void *c,unsigned i) { return static_cast<BoardServices *>(c)->inspect(i); }};
}
}
