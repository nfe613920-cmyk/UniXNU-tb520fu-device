// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "ServiceOwner.h"
#include "../Tb520fuIris/Tb520fuIrisInputs.h"

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
extern "C" int armcpu_spi_mask(uint32_t, bool);

namespace lapis_camera {
namespace {
constexpr unsigned interrupts[]=TB520FU_IRIS_CB_INTIDS;
constexpr unsigned cpas=0xac13000;
unsigned busy, sequence;
// ArmCpu@13a27d4 has no detach. Never retain a session pointer or an MMIO
// mapping in the permanent callback. A late interrupt invalidates a new frame.
struct FaultLine { unsigned id, events, inFlight; };
FaultLine line;
void faultInterrupt(void *context)
{
    auto *l=static_cast<FaultLine *>(context);
    __atomic_add_fetch(&l->inFlight,1,__ATOMIC_SEQ_CST);
    __atomic_add_fetch(&l->events,1,__ATOMIC_SEQ_CST);
    armcpu_spi_mask(l->id,true);
    __atomic_sub_fetch(&l->inFlight,1,__ATOMIC_SEQ_CST);
}
unsigned events() { return __atomic_load_n(&line.events,__ATOMIC_SEQ_CST); }
}

bool ServiceOwner::enter(const Profile &p, uint8_t &settle, uint8_t &lanes)
{
    auto &s=services;
    if (p.slot>=3 || !s.reserve || !s.release || !s.present || !s.visible ||
        !s.dismiss || !s.receiverFault || __atomic_exchange_n(&busy,1,__ATOMIC_ACQUIRE))
        return false;
    grant={};
    grant.probeOnly=probe;
    if (!s.reserve(s.cookie,p.slot,grant)) {
        __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
        return false;
    }
    if (bool(grant.crm)!=bool(grant.fabricLease) || (probe && grant.crm) || grant.probeOnly!=probe || !grant.exclusive || !grant.ldoi3Ready || !grant.irqsQuiesced ||
        (!probe && (!grant.ldoi2Idle || !grant.authority || !grant.railLease || !grant.dedicatedBank ||
                    grant.bank>=sizeof(interrupts)/sizeof(*interrupts) ||
                    (line.id && line.id!=interrupts[grant.bank])))) {
        s.release(s.cookie);
        __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
        return false;
    }
    baseline=events();
    slot=p.slot;
    armed=failed=stopping=drained=false;
    token=++sequence;
    if (!token) token=++sequence;
    // Opaque green centre, contrasting black rim, transparent corners.
    for (int y=0;y<16;++y) for (int x=0;x<16;++x) {
        int dx=2*x-15, dy=2*y-15, r=dx*dx+dy*dy;
        dot[16*y+x]=r<=144 ? 0xff30d158u : r<=225 ? 0xff000000u : 0;
    }
    if (!s.present(s.cookie,token,dot,16) || !s.visible(s.cookie,token)) {
        leave();
        return false;
    }
    settle=probe ? 0 : grant.settle;
    lanes=probe ? 0 : grant.lanes;
    return true;
}

bool ServiceOwner::aggregate(unsigned mm0, const unsigned minimum[5], unsigned active[5], unsigned idle[5])
{
    if (!token || !services.visible(services.cookie,token)) return false;
    for (unsigned i=0;i<5;++i) {
        unsigned a=minimum[i], b=i==4 ? mm0 : grant.other[i];
        idle[i]=b;
        if (i<3) {
            if (a>=16 || b>=16) return false;
            active[i]=a>b ? a : b;
        } else {
            // Never compare packed bandwidth words numerically. X and Y
            // are independent 14-bit fields. Reject unrecognised command bits.
            if ((a|b)&0x90000000u || (a&0x60000000)!=0x60000000 ||
                !(b&0x40000000) || ((b&0xfffffff) && !(b&0x20000000))) return false;
            unsigned x=a&0x3fff, y=(a>>14)&0x3fff;
            unsigned bx=b&0x3fff, by=(b>>14)&0x3fff;
            active[i]=0x60000000u | (x>bx ? x : bx) | ((y>by ? y : by)<<14);
        }
    }
    return true;
}

bool ServiceOwner::bankIrq(unsigned bank, bool install)
{
    if (probe || !token || grant.bank!=bank || installed==install) return false;
    unsigned id=interrupts[bank];
    if (install) {
        if (events()!=baseline) return false;
        if (!line.id) {
            line.id=id;
            if (armcpu_spi_attach(id,false,faultInterrupt,&line,nullptr,nullptr)) {
                line.id=0;
                return false;
            }
        } else if (line.id!=id || armcpu_spi_mask(id,false)) return false;
        installed=true;
        return true;
    }
    if (armcpu_spi_mask(id,true)) return false;
    for (unsigned i=0;i<2000;++i) {
        if (!__atomic_load_n(&line.inFlight,__ATOMIC_SEQ_CST)) {
            failed |= events()!=baseline;
            installed=false;
            return true;
        }
        bus.delay(1);
    }
    return false;
}

bool ServiceOwner::indicated()
{
    if (!token || events()!=baseline || !services.visible(services.cookie,token)) failed=true;
    return !failed;
}

bool ServiceOwner::receiverError()
{
    if (!token) return true;
    if (events()!=baseline || !services.visible(services.cookie,token) ||
        (armed && !stopping && services.receiverFault(services.cookie,slot))) failed=true;
    return failed;
}

bool ServiceOwner::fenceWriters()
{
    if (!token) return false;
    if (drained) return true;
    if (!stopping) {
        // Read only while CAMNOC is live. WM disable alone is not a fence.
        Receiver rx{ife2()!=nullptr};
        unsigned ife=rx.csidBase(), base=rx.busBase();
        if (rx.full && !ife2()->clocksLive(ife2Lease())) return false;
        if ((bus.get(rx.writerBase())&1) || bus.get(ife+0x204) || bus.get(ife+0x500) ||
            (bus.get(cpas+0x60)&3)!=1) return false;
        if (rx.full) {
            for (unsigned i=0;i<27;++i)
                if (bus.get(rx.vfeBase()+0xe00+i*256)&1) return false;
        }
        failed |= (bus.get(base+0x28)&~rx.doneMask()) || (rx.full && bus.get(base+0x2c)) || bus.get(base+0x70) ||
                  bus.get(base+0x64)!=0 || bus.get(base+0x68)!=0 ||
                  (bus.get(ife+0xec)&16)!=0;
        receiverError();
        stopping=true;
        bus.put(cpas+0x5c,0);
    }
    // PixelOS camera.ko cam880_cpas100_qchannel_info and
    // cam_cpastop_qchannel_handshake: neither ACCEPT nor DENY on stop.
    for (unsigned i=0;i<250;++i) {
        unsigned state=bus.get(cpas+0x60)&3;
        if (!state) { drained=true; return true; }
        if (state&2) return false;
        bus.delay(50);
    }
    return false;
}

void ServiceOwner::leave()
{
    if (!token || installed) return;
    services.dismiss(services.cookie,token);
    services.release(services.cookie);
    token=0;
    __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
}
}
