// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "BoardServices.h"
#include "../LapisScanout.h"

extern "C" {
#ifdef __APPLE__
unsigned lapis_usb_ldoi3_mv() __attribute__((weak_import));
#else
unsigned lapis_usb_ldoi3_mv() __attribute__((weak));
#endif
unsigned lapis_gpu_mx_plus_one();
unsigned lapis_iris_arc_pair();
bool lapis_panel_lit();
bool lapis_panel_edge(unsigned *);
extern volatile uint32_t native_legacy_panel_off;
}

namespace {
// When CDC is linked, require its one-time rail acknowledgement as well.
bool usbReady() { return !lapis_usb_ldoi3_mv || lapis_usb_ldoi3_mv()==1200; }
unsigned reserved=~0u;
constexpr unsigned mdp=0xae01000, ife=0xaccb000;
constexpr unsigned first=lapis_scan::base+32*lapis_scan::stride+(2944-48)*4;
unsigned pixel(unsigned i) { return first+(i/16)*lapis_scan::stride+(i%16)*4; }
unsigned phy(unsigned i) { return 0xace4000+8192*(i==0 ? 4 : i==1 ? 0 : 1); }
unsigned smmuRead(void *c,unsigned off)
{
    return static_cast<lapis_camera::Machine *>(c)->get(SM8550_APPS_SMMU_BASE+off);
}
void unexpectedWrite(void *,unsigned,unsigned) { __builtin_trap(); }
}

extern "C" unsigned lapis_camera_reserved_bank()
{
    return __atomic_load_n(&reserved,__ATOMIC_ACQUIRE);
}

namespace lapis_camera {
bool BoardServices::reserve(unsigned index,Grant &g)
{
    if (index>=3 || token || !policy.ldoi2ExclusiveOff || !policy.ldoi3At1200 ||
        !policy.receiverIrqsMasked || !policy.linearGopExclusive) return false;
    unsigned known=0;
    for (unsigned mask : policy.phyError) known|=mask;
    if (!known || !usbReady()) return false;
    mx=lapis_gpu_mx_plus_one();
    arc=lapis_iris_arc_pair();
    if (!mx || mx>16 || (arc&0xfffff0f0u)!=0x10000 || !policy.settle[index] ||
        policy.lanes[index]!=(index==2 ? 0x81 : 0xd5)) return false;
    if (!m.open(mdp,0x16000) || !m.open(first,15*lapis_scan::stride+64) ||
        !m.open(ife,0x2800) || !m.open(phy(index),8192) ||
        !m.open(SM8550_APPS_SMMU_BASE,SM8550_APPS_SMMU_SIZE) || !m.lock(Shared::smmu)) {
        m.close();
        return false;
    }
    const uint16_t streams[]={0x800,0x820};
    const sm8550_apps_smmu_io io{&m,smmuRead,unexpectedWrite};
    sm8550_apps_smmu_domain d{};
    bool ok=!sm8550_apps_smmu_pick(&io,streams,2,&d) && d.bank<96 &&
        (lapis_camera_reserved_bank()==~0u || lapis_camera_reserved_bank()==d.bank);
    // ArmCpu retains the callback until shutdown. Keep the bank out of peer
    // candidate lists even after the context and all mapping slots are free.
    if (ok) __atomic_store_n(&reserved,d.bank,__ATOMIC_RELEASE);
    m.unlock(Shared::smmu);
    if (!ok) { m.close(); return false; }
    slot=index;
    report={};
    report.slot=slot;
    g={{arc&255,(arc>>8)&255,mx-1,0x60000001,policy.mm0},d.bank,
       policy.settle[index],policy.lanes[index],true,true,true,true,true};
    return true;
}

bool BoardServices::panel(unsigned &edge)
{
    if (__atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE) ||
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
        if (elapsed>=2 && elapsed<0x80000000u) return true;
    }
    return false;
}
bool BoardServices::visible(unsigned id)
{
    unsigned edge;
    return token && id==token && usbReady() && mx==lapis_gpu_mx_plus_one() &&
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
    if (!token || slot!=index) return true;
    // PixelOS camera.ko cam_ife_csid_lite_880_{rx,path}_irq_desc and
    // csiphy_v2_2_0. Sample before W1C and never clear a peer's interrupt.
    report.rx |= m.get(ife+0x9c);
    report.rdi |= m.get(ife+0xec);
    report.violation |= m.get(ife+0x1264);
    report.overflow |= m.get(ife+0x1268);
    constexpr unsigned rxErrors=0x03fff800u; // bits 11..25 incl ECC warning
    constexpr unsigned pathErrors=0x3f1c61e7u; // errors and drops, not SOF/EOF
    report.fault |= (report.rx&rxErrors) || (report.rdi&pathErrors) ||
                    report.violation || report.overflow;
    for (unsigned i=0;i<11;++i) {
        unsigned v=m.get(phy(slot)+0x10b0+4*i);
        report.phy[i] |= v;
        report.fault |= v==~0u || (v&policy.phyError[i]);
    }
    return report.fault;
}
Services BoardServices::callbacks()
{
    return {this,
        [](void *c,unsigned i,Grant &g) { return static_cast<BoardServices *>(c)->reserve(i,g); },
        [](void *c) { static_cast<BoardServices *>(c)->m.close(); },
        [](void *c,unsigned t,const uint32_t *v,unsigned n) {
            return static_cast<BoardServices *>(c)->present(t,v,n);
        },
        [](void *c,unsigned t) { return static_cast<BoardServices *>(c)->visible(t); },
        [](void *c,unsigned t) { static_cast<BoardServices *>(c)->dismiss(t); },
        [](void *c,unsigned i) { return static_cast<BoardServices *>(c)->inspect(i); }};
}
}
