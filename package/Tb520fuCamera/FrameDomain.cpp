// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reuse the Iris Apps SMMU allocator and the framework's inactive 4K builder.
// One private, contiguous, page-rounded frame. No identity or bypass fallback.
#include "BankWindow.h"

#ifdef LAPIS_CAMERA_DIAGNOSTIC
extern "C" void lapis_cam_cap_fail(unsigned step, unsigned val, unsigned aux);
static void smmuFail(unsigned step, unsigned val = 0, unsigned aux = 0) {
    lapis_cam_cap_fail(step, val, aux);
}
#else
static void smmuFail(unsigned, unsigned = 0, unsigned = 0) {}
#endif

namespace lapis_camera {
namespace {
constexpr unsigned base = SM8550_APPS_SMMU_BASE, iova = 0x200000, budget = 2000;
unsigned rd(void *c, unsigned off) { return static_cast<Machine *>(c)->get(base+off); }
void wr(void *c, unsigned off, unsigned v) { static_cast<Machine *>(c)->put(base+off,v); }
}

bool FrameDomain::attach(Raw10 format, Buffer &b)
{
    unsigned bytes=format.bytes();
    if (pending() || frame.va || !bytes || bytes > 0x400000 || !m.lock(Shared::smmu)) return false;
    const sm8550_apps_smmu_io io{&m,rd,wr};
    bool ok = false;
    do {
        unsigned layout=m.get(base+0x24);
        BankWindow window(m,layout,owner.grantedBank());
        bool resume=parkedBank!=~0u;
        if ((resume && owner.grantedBank()!=parkedBank) || !owner.geometry(layout) ||
            !window.pick(d,resume) || d.count!=2 ||
            !owner.routes(d.slots[0],d.slots[1])) { smmuFail(420, layout, owner.grantedBank()); break; }
        // Only this FrameDomain can reuse its own disabled, synchronized
        // context. The board-level reservation alone cannot establish that.
        if (resume) {
            if (!parked.sctlr || rd(&m,cb+4)!=oldActlr ||
                rd(&m,cb+0x10)!=parked.tcr2 || rd(&m,cb+0x30)!=parked.tcr ||
                rd(&m,cb+0x38)!=parked.mair0 || rd(&m,cb+0x3c)!=parked.mair1) break;
            auto kit=m.registers(cb,d.bank);
            uint64_t lower,upper;
            if (kit.read64(kit.cookie,cb+0x20,&lower) || kit.read64(kit.cookie,cb+0x28,&upper) ||
                lower!=parked.ttbr0 || upper!=parked.ttbr1) break;
        }
        constexpr unsigned widths[] = {32,36,40,42,44,48};
        unsigned code = (d.id2>>4)&15;
        if (code >= 6) break;
        unsigned bits = widths[code], length = (bytes+4095)&~4095u;
        if (!m.allocate(tables,16384,bits) || !m.allocate(frame,length,bits)) { smmuFail(421, length, bits); break; }
        config = {32,bits,tables.pa,1024};
        static ArmSmmu4KRange ranges[260];
        unsigned rcount = 0, off = 0;
        while (off < length && rcount < 260) {
            uint64_t segPa = 0;
            unsigned segLen = 0;
            if (!m.segment(frame, off, segPa, segLen) || !segLen || (segPa & 4095) || (segLen & 4095)) break;
            unsigned chunk = segLen > (length - off) ? (length - off) : segLen;
            ranges[rcount++] = {iova + off, segPa, chunk, ArmSmmu4KRead|ArmSmmu4KWrite, 1, 3};
            off += chunk;
        }
        if (off != length || !rcount ||
            ArmSmmu4KBuild(&config,ranges,rcount,static_cast<uint64_t *>(tables.va),4,&result)
            || result.leaf_pages != length/4096) { smmuFail(428, off, rcount); break; }
        // The WM is allowed its full 256-byte increment, but no part of
        // the remaining mapped page. Seed the tail before cache clean.
        if (frame.bytes<length) break;
        payload=bytes;
        if (!format.markers(frame.va,true)) break;
        for (unsigned i=payload;i<length;++i)
            static_cast<uint8_t *>(frame.va)[i]=uint8_t(i^0xa5);
        m.sync(frame,false);
        m.sync(tables,false);
        context = {&config,nullptr,&result,nullptr,d.id0,d.id2,d.asid,0,0,1,0};
        cb = (d.pages+d.bank)*4096;
        if (!authorized() || !owner.bankIrq(d.bank,true)) { smmuFail(422, d.bank, 0); break; }
        irq = claimed = true;
        oldActlr = rd(&m,cb+4);
        wr(&m,cb+4,oldActlr|1); // lapis qcom,actlr <0x800 0x20 1>
        if (rd(&m,cb+4)!=(oldActlr|1)) { smmuFail(423, oldActlr, rd(&m,cb+4)); break; }
        ArmSmmu4KProgramResult r{};
        auto kit = m.registers(cb,d.bank);
        parked={};
        auto status = ArmSmmu4KProgramDisabledContext(&kit,d.bank,&context,budget,&r);
        programmed = r.must_retain_tables || r.enabled;
        if (status || !r.enabled || !r.readback_valid || r.context_offset!=cb ||
            r.readback.ttbr0!=((uint64_t(d.asid)<<48)|tables.pa) ||
            r.readback.ttbr1!=(uint64_t(d.asid)<<48)) { smmuFail(424, unsigned(status), r.enabled); break; }
        parked=r.readback;
        checkSlots = true;
        if (sm8550_apps_smmu_route(&io,&d)) { smmuFail(425, d.slots[0], d.slots[1]); break; }
        b.iova = iova;
        b.capacity = length;
        ok = true;
    } while (false);
    if (!ok && retire()) discard();
    m.unlock(Shared::smmu);
    return ok;
}

bool FrameDomain::authorized()
{
    return owner.grantedBank()==d.bank && owner.geometry(d.id1) &&
           rd(&m,0x24)==d.id1 && cb==(d.pages+d.bank)*4096;
}

bool FrameDomain::routesIntact()
{
    if (!d.routed || d.count!=2 || !owner.routes(d.slots[0],d.slots[1])) return false;
    for (unsigned i=0;i<2;++i) {
        unsigned off=4*d.slots[i];
        if (rd(&m,0x800+off)!=(0x80000000u|d.sids[i]) || rd(&m,0xc00+off)!=d.bank)
            return false;
    }
    return true;
}

// Recheck the shared picker assumptions at the two DMA ownership boundaries.
// A second masked match or a third master on our bank invalidates isolation
// even when both dedicated SMRs still read back correctly.
bool FrameDomain::isolatedLocked()
{
    if (!authorized() || rd(&m,0x20)!=d.id0 || rd(&m,0x28)!=d.id2 ||
        (rd(&m,0)&0x401)!=0x400) return false;
    for (unsigned i=0;i<(d.id0&255);++i) {
        if (d.routed && (i==d.slots[0] || i==d.slots[1])) continue;
        unsigned smr=rd(&m,0x800+4*i);
        if (!(smr>>31)) continue;
        unsigned route=rd(&m,0xc00+4*i);
        if (route==~0u || (route&0x300ff)==d.bank) return false;
        unsigned significant=0x7fff & ~(smr>>16);
        for (unsigned j=0;j<d.count;++j)
            if (!((smr^d.sids[j])&significant)) return false;
    }
    return true;
}

// The hardware may still have SCTLR.M set after a root or ASID change.
// Observe only the leased context, while quiesced, before starting or
// withdrawing the two streams. A faulted but intact image can be retired.
bool FrameDomain::contextIntact(bool retiring)
{
    if (!programmed || rd(&m,cb+4)!=(oldActlr|1)) return false;
    auto kit=m.registers(cb,d.bank);
    ArmSmmu4KProgramResult r{};
    auto status=ArmSmmu4KObserveOwnedContext(&kit,d.bank,&context,&r);
    return (!status || (retiring && status==ArmSmmu4KFault)) &&
           r.readback_valid && r.enabled && r.context_offset==cb &&
           r.id0==d.id0 && r.id1==d.id1 && r.id2==d.id2 &&
           r.readback.ttbr0==((uint64_t(d.asid)<<48)|tables.pa) &&
           r.readback.ttbr1==(uint64_t(d.asid)<<48);
}

bool FrameDomain::readyToWrite()
{
    if (!claimed || !m.lock(Shared::smmu)) return false;
    bool ok=isolatedLocked() && !fault() && contextIntact(false);
    m.unlock(Shared::smmu);
    return ok;
}

bool FrameDomain::fault()
{
    // Recheck before WM enable and during polling, not just on unroute.
    return !authorized() || !routesIntact() || !(rd(&m,cb)&1) ||
           (rd(&m,cb+0x58)&0xc00001feu);
}

// Caller holds the global Apps lock. Never release tables on a failed
// ownership check, stream readback, disable or TLB synchronization.
bool FrameDomain::retire()
{
    if (claimed) {
        if (!isolatedLocked()) return false;
        if (d.routed) {
            if (!routesIntact() || !contextIntact(true)) return false;
            const sm8550_apps_smmu_io io{&m,rd,wr};
            sm8550_apps_smmu_unroute(&io,&d);
        }
        if (checkSlots) {
            for (unsigned i=0; i<d.count; ++i) {
                unsigned off = 4*d.slots[i];
                if ((rd(&m,0x800+off)&0x80000000u) || rd(&m,0xc00+off)!=(2u<<16))
                    return false;
            }
            // Slots are free now. A later TLB retry must not touch new owners.
            checkSlots = false;
        }
        if (programmed) {
            auto kit = m.registers(cb,d.bank);
            ArmSmmu4KProgramResult r{};
            if (ArmSmmu4KDisableOwnedContext(&kit,d.bank,&context,budget,&r) ||
                !r.disabled_verified || !r.tlb_synchronized || r.must_retain_tables) return false;
            programmed = false;
        }
        unsigned fsr=rd(&m,cb+0x58)&0xc00001feu;
        if (fsr) {
            wr(&m,cb+0x58,fsr);
            if (rd(&m,cb+0x58)&0xc00001feu) return false;
        }
        if (irq && !owner.bankIrq(d.bank,false)) return false;
        irq = false;
        wr(&m,cb+4,oldActlr);
        // B-142: writing CBAR.TYPE=0 can trap under QHEE. Keep the
        // translation disabled and Stage-1 attributes intact. Never publish
        // this bank to peers or treat a foreign Stage-1 bank as reusable.
        if (rd(&m,cb+4)!=oldActlr || (rd(&m,cb)&1)) return false;
        unsigned cbar=rd(&m,0x1000+4*d.bank), cba2r=rd(&m,0x1800+4*d.bank);
        if (cbar==0x1f300 && cba2r==1 && !rd(&m,cb)) {
            parkedBank=d.bank;
            // A partial program leaves parked.sctlr zero and cannot be reused.
        } else if (cbar || cba2r || parkedBank!=~0u) return false;
        claimed = false;
    }
    if (tables.va) m.freeMemory(tables);
    return true;
}

bool FrameDomain::detach(Raw10 format, bool ownDone)
{
    if (!pending()) return true;
    if (!owner.fenceWriters() || !m.lock(Shared::smmu)) return false;
    // After a failed disable the streams may already be detached. A
    // cleanup retry cannot publish a frame and needs no live route.
    bool bad = d.routed && (fault() || owner.receiverError());
    bool ok = retire();
    m.unlock(Shared::smmu);
    if (!ok) return false;
    if (!frame.va) return true;
    bad |= owner.receiverError();
    m.sync(frame,true);
    for (unsigned i=payload;i<((payload+4095)&~4095u);++i)
        if (static_cast<uint8_t *>(frame.va)[i]!=uint8_t(i^0xa5)) { smmuFail(426, i, static_cast<uint8_t *>(frame.va)[i]); bad=true; break; }
    if (ownDone && !bad && !format.markers(frame.va,false)) { smmuFail(427, payload, static_cast<uint8_t *>(frame.va)[0]); bad=true; }
    exposed = ownDone && !bad;
    if (!exposed) discard();
    return !bad;
}

void FrameDomain::discard()
{
    if (pending()) return;
    if (frame.va) m.freeMemory(frame);
    exposed = false;
}
}
