// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lenovo TB520FU (lapis, SM8650) USB-C OTG / Host driver using native AppleUSBXHCI on DWC3 (0x0a600000).
// Hardware addresses & wiring verified in inputs/tb520fu/device-dump/live.dts:
//   dwc3@a600000 (SID 0x40, GIC SPI 133 -> INTID 165), hsphy@88e3000, ssphy@88e8000 (ldog3),
//   pm8550b-eusb2-repeater@fd00 (SPMI 0x7fd), orientation GPIO 29 (0x1d), PS5169@0x30 on QUP1_SE6.
// Runtime AppleUSBXHCI subclassing uses PAC-verified 427-slot vtable cloning against macOS 27.3
// 26C5035r (verified delta -0x426e788 in local kernelcache.decompressed) overriding slots 7, 292,
// 419, 420, and 421.
#include "../LapisCameraLease.h"
#include "Tb520fuOtgAbi.h"
#include "Tb520fuOtgRole.h"
#include "Tb520fuPs5169.h"
#include "Tb520fuUsb2Phy.h"
#include "QcomRpmh.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOInterruptController.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/thread.h>
#include <libkern/kernel_mach_header.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <ptrauth.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

extern "C" {
int      armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                           uint32_t *out_flags, uint64_t *out_token) __attribute__((weak_import));
int      armcpu_spi_mask(uint32_t intid, bool mask) __attribute__((weak_import));
IOLock  *lapis_apps_smmu_lock(void) __attribute__((weak_import));
IOLock  *lapis_rpmh_tcs2_lock(void) __attribute__((weak_import));
uint32_t tb710fu_rpmh_irq_update(uintptr_t address, uint32_t mask, uint32_t value) __attribute__((weak_import));
int      tb710fu_cdc_yield_to_host(void) __attribute__((weak_import));
void     tb710fu_cdc_reclaim_from_host(void) __attribute__((weak_import));
int      tb710fu_cdc_hw_ready(void) __attribute__((weak_import));
int      tb710fu_cdc_smmu_info(uint32_t *slot, uint32_t *bank) __attribute__((weak_import));
}

namespace {

constexpr uint64_t kDwc3Base = 0x0a600000ULL;
constexpr uint64_t kDwc3GlobalBase = kDwc3Base + 0xc000ULL;
constexpr uint64_t kQscratchBase = kDwc3Base + 0xf8800ULL;
constexpr uint64_t kSmmuBase = 0x15000000ULL;
constexpr uint64_t kSmmuBytes = 0x100000ULL;
constexpr uint64_t kSpmiCoreBase = 0x0c400000ULL;
constexpr uint64_t kSpmiCnfgBase = 0x0c42d000ULL;
constexpr uint64_t kSpmiObsBase  = 0x0c440000ULL;
constexpr uint64_t kSpmiChnBase  = 0x0c500000ULL;
constexpr uint32_t kUsbIrq = 133u + 32u; // GIC SPI 133 -> INTID 165
constexpr uint32_t kUsbSid = 0x40u;
constexpr uint64_t kGicDistributor = 0x17100000ULL;

constexpr uint32_t kCbSctlr = 0x000u;
constexpr uint32_t kCbTtbr0 = 0x020u;
constexpr uint32_t kCbTtbr1 = 0x028u;
constexpr uint32_t kCbTcr = 0x030u;
constexpr uint32_t kCbTcr2 = 0x010u;
constexpr uint32_t kCbMair0 = 0x038u;
constexpr uint32_t kCbMair1 = 0x03cu;
constexpr uint32_t kCbFsr = 0x058u;
constexpr uint32_t kCbTlbiAsid = 0x610u;
constexpr uint32_t kCbTlbSync = 0x7f0u;
constexpr uint32_t kCbTlbStatus = 0x7f4u;

using namespace tb520fu_otg;

struct MmioRegion {
    IOMemoryMap *map;
    volatile uint32_t *va;
};

void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }

bool mapMmio(MmioRegion &r, uint64_t pa, uint64_t bytes)
{
    IODeviceMemory *d = IODeviceMemory::withRange(pa, bytes);
    r.map = d ? d->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(d);
    r.va = r.map ? reinterpret_cast<volatile uint32_t *>(r.map->getVirtualAddress()) : nullptr;
    return r.va != nullptr;
}

void unmapMmio(MmioRegion &r)
{
    if (r.map) {
        r.map->release();
        r.map = nullptr;
    }
    r.va = nullptr;
}

// ---------------------------------------------------------------------------
// PM8550B eUSB2 Repeater (SPMI SID 7, 0xfd00) helpers (full reinit in Usb2Phy)
// ---------------------------------------------------------------------------
bool spmiWait(volatile uint32_t *reg)
{
    for (unsigned i = 0; i < 1000; ++i) {
        const uint32_t st = reg[0x8 / 4];
        if (st & 1u) return (st & 0xeu) == 0;
        IODelay(10);
    }
    return false;
}

bool spmiWriteByte(volatile uint32_t *chn, uint8_t off, uint8_t val)
{
    chn[0x10 / 4] = val;
    barrier();
    chn[0x0 / 4] = (0u << 27) | (static_cast<uint32_t>(off) << 4);
    barrier();
    return spmiWait(chn);
}

bool spmiReadByte(volatile uint32_t *obs, uint8_t off, uint8_t &val)
{
    obs[0x0 / 4] = (1u << 27) | (static_cast<uint32_t>(off) << 4);
    barrier();
    if (!spmiWait(obs)) return false;
    val = static_cast<uint8_t>(obs[0x18 / 4]);
    return true;
}

static bool gLastUsb2ReinitOk = false;
static uint32_t gLastRepeaterStatus = 0;
static uint32_t gLastUsb2PhyState = 0;

// ---------------------------------------------------------------------------
// SMMU SID 0x40 coherent WB-ISH Stage-1 identity map (serialized by lapis_apps_smmu_lock)
// ---------------------------------------------------------------------------
IOBufferMemoryDescriptor *gSmmuTable = nullptr;
bool gSmmuCoherentActive = false;
bool gSmmuRestorePending = false;
bool gSmmuClaimedFresh = false;
uint32_t gSmmuSavedSctlr = 0;
uint32_t gSmmuSavedCbar = 0;
uint32_t gSmmuSavedCba2r = 0;
constexpr unsigned kContextRegs[] = {
    kCbTcr2, kCbTcr, kCbTtbr0, kCbTtbr0 + 4, kCbTtbr1, kCbTtbr1 + 4, kCbMair0, kCbMair1
};
constexpr unsigned kContextCount = sizeof(kContextRegs) / sizeof(kContextRegs[0]);
uint32_t gSavedContext[kContextCount] = {};
uint32_t gSmmuSlot = 0xffffffffu;
uint32_t gSmmuBank = 0xffffffffu;

static inline void smmuWrite32(volatile uint32_t *addr, uint32_t val)
{
    // Avoid wzr store on Qualcomm trapped SMMU MMIO.
    uint32_t reg = val;
    __asm__ volatile("str %w0, [%1]\ndsb sy" :: "r"(reg), "r"(addr) : "memory");
}

bool ensureSmmuCoherent(bool enable)
{
    MmioRegion smmu = {};
    if (!mapMmio(smmu, kSmmuBase, kSmmuBytes)) return false;

    IOLock *smmuLock = lapis_apps_smmu_lock ? lapis_apps_smmu_lock() : nullptr;
    if (smmuLock) IOLockLock(smmuLock);

    const uint32_t idr0 = smmu.va[0x20 / 4];
    const uint32_t idr1 = smmu.va[0x24 / 4];
    unsigned groups = idr0 & 0xffu;
    if (groups > 128u) groups = 128u;
    const unsigned banks = idr1 & 0xffu;
    const unsigned pages = 1u << (((idr1 >> 28) & 7u) + 1u);
    if (!groups || banks < 2u || banks > 128u || pages > 128u || (pages + banks) * 4096u > kSmmuBytes) {
        if (smmuLock) IOLockUnlock(smmuLock);
        unmapMmio(smmu);
        return false;
    }

    if (gSmmuBank == 0xffffffffu) {
        uint32_t cSlot = 0xffffffffu, cBank = 0xffffffffu;
        if (tb710fu_cdc_smmu_info && tb710fu_cdc_smmu_info(&cSlot, &cBank) && cBank < banks) {
            gSmmuSlot = cSlot;
            gSmmuBank = cBank;
        } else {
            uint64_t usedBanks[2] = {0, 0};
            uint32_t freeSlot = 0xffffffffu;
            for (unsigned i = 0; i < groups; ++i) {
                const uint32_t smr = smmu.va[(0x800 + 4 * i) / 4];
                if (!(smr & 0x80000000u)) {
                    if (freeSlot == 0xffffffffu) freeSlot = i;
                    continue;
                }
                const uint32_t s2cr = smmu.va[(0xc00 + 4 * i) / 4];
                if (((s2cr >> 16) & 3u) == 0u) {
                    const unsigned b = s2cr & 0x7fu;
                    usedBanks[b / 64u] |= 1ULL << (b % 64u);
                }
                const uint32_t mask = (smr >> 16) & 0x7fffu;
                if (((smr ^ kUsbSid) & 0xffffu & ~mask) == 0 && (mask & kUsbSid) == 0) {
                    if (((s2cr >> 16) & 3u) == 0u) {
                        gSmmuSlot = i;
                        gSmmuBank = s2cr & 0x7fu;
                        break;
                    }
                }
            }
            // Non-CDC fallback: allocate a free SMR + context bank for SID 0x40.
            if (gSmmuBank == 0xffffffffu && freeSlot != 0xffffffffu) {
                for (unsigned b = banks - 1u; b-- > 0u;) {
                    if (lapis_camera_owns(b)) continue;
                    if ((usedBanks[b / 64u] >> (b % 64u)) & 1u) continue;
                    if (smmu.va[(pages + b) * 1024u + kCbSctlr / 4] & 1u) continue;
                    gSmmuSlot = freeSlot;
                    gSmmuBank = b;
                    gSmmuClaimedFresh = true;
                    break;
                }
            }
        }
    }

    if (gSmmuBank == 0xffffffffu || gSmmuBank >= banks) {
        printf("TB520FU OTG: SMMU SID 0x40 bank not found\n");
        if (smmuLock) IOLockUnlock(smmuLock);
        unmapMmio(smmu);
        return false;
    }

    volatile uint32_t *cb = smmu.va + (pages + gSmmuBank) * 1024u;
    if (enable) {
        if (!gSmmuTable) {
            gSmmuTable = IOBufferMemoryDescriptor::withOptions(
                static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
                4096, 4096);
            if (!gSmmuTable || gSmmuTable->prepare() != kIOReturnSuccess) {
                OSSafeReleaseNULL(gSmmuTable);
                if (smmuLock) IOLockUnlock(smmuLock);
                unmapMmio(smmu);
                return false;
            }
            uint64_t *table = static_cast<uint64_t *>(gSmmuTable->getBytesNoCopy());
            bzero(table, 4096);
            for (uint64_t i = 2; i < 64; ++i) {
                table[i] = (i << 30) | (1ULL << 10) | (3ULL << 8) | (1ULL << 6) | 1ULL;
            }
            for (uintptr_t at = reinterpret_cast<uintptr_t>(table);
                 at < reinterpret_cast<uintptr_t>(table) + 4096; at += 64) {
                __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
            }
            barrier();
        }
        const uint64_t tablePa = gSmmuTable->getPhysicalSegment(0, nullptr, 0);
        if (!gSmmuRestorePending) {
            gSmmuSavedSctlr = cb[kCbSctlr / 4];
            if (gSmmuSavedSctlr & 1u) {
                if (smmuLock) IOLockUnlock(smmuLock);
                unmapMmio(smmu);
                return false;
            }
            gSmmuSavedCbar = smmu.va[0x1000 / 4 + gSmmuBank];
            gSmmuSavedCba2r = smmu.va[0x1800 / 4 + gSmmuBank];
            for (unsigned index = 0; index < kContextCount; ++index)
                gSavedContext[index] = cb[kContextRegs[index] / 4];
            gSmmuRestorePending = true;
        }
        smmuWrite32(&smmu.va[(0x1800 + 4 * gSmmuBank) / 4], 1u);
        smmuWrite32(&smmu.va[(0x1000 + 4 * gSmmuBank) / 4], (1u << 16) | (0xfu << 12) | (2u << 8));
        if (gSmmuClaimedFresh && gSmmuSlot < groups) {
            smmuWrite32(&smmu.va[(0xc00 + 4 * gSmmuSlot) / 4], gSmmuBank);
            smmuWrite32(&smmu.va[(0x800 + 4 * gSmmuSlot) / 4], 0x80000000u | kUsbSid);
        }
        smmuWrite32(&cb[kCbTcr2 / 4], 2u | (7u << 15));
        smmuWrite32(&cb[kCbTcr / 4], 28u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23));
        smmuWrite32(&cb[kCbTtbr0 / 4], static_cast<uint32_t>(tablePa));
        smmuWrite32(&cb[kCbTtbr0 / 4 + 1], static_cast<uint32_t>(tablePa >> 32));
        smmuWrite32(&cb[kCbTtbr1 / 4], 0);
        smmuWrite32(&cb[kCbTtbr1 / 4 + 1], 0);
        smmuWrite32(&cb[kCbMair0 / 4], 0xffu);
        smmuWrite32(&cb[kCbMair1 / 4], 0);
        smmuWrite32(&cb[kCbTlbiAsid / 4], 0);
        smmuWrite32(&cb[kCbTlbSync / 4], 0);
        for (unsigned i = 0; i < 1000 && (cb[kCbTlbStatus / 4] & 1u); ++i) IODelay(10);
        smmuWrite32(&cb[kCbFsr / 4], cb[kCbFsr / 4]);
        smmuWrite32(&cb[kCbSctlr / 4], 1u | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 12));
        gSmmuCoherentActive = (cb[kCbSctlr / 4] & 1u) != 0;
        printf("TB520FU OTG: SMMU slot=%u bank=%u fresh=%u coherent=%u sctlr=%08x\n",
               gSmmuSlot, gSmmuBank, gSmmuClaimedFresh ? 1u : 0u,
               gSmmuCoherentActive ? 1u : 0u, cb[kCbSctlr / 4]);
    } else if (gSmmuRestorePending) {
        printf("TB520FU OTG: host SMMU exit bank=%u fsr=%08x\n", gSmmuBank, cb[kCbFsr / 4]);
        smmuWrite32(&cb[kCbSctlr / 4], gSmmuSavedSctlr);
        smmuWrite32(&cb[kCbTlbiAsid / 4], 0);
        smmuWrite32(&cb[kCbTlbSync / 4], 0);
        for (unsigned poll = 0; poll < 1000 && (cb[kCbTlbStatus / 4] & 1u); ++poll) IODelay(10);
        if ((cb[kCbTlbStatus / 4] & 1u) || cb[kCbSctlr / 4] != gSmmuSavedSctlr) {
            if (smmuLock) IOLockUnlock(smmuLock);
            unmapMmio(smmu);
            return false;
        }
        smmuWrite32(&smmu.va[0x1800 / 4 + gSmmuBank], gSmmuSavedCba2r);
        smmuWrite32(&smmu.va[0x1000 / 4 + gSmmuBank], gSmmuSavedCbar);
        for (unsigned index = 0; index < kContextCount; ++index)
            smmuWrite32(&cb[kContextRegs[index] / 4], gSavedContext[index]);
        if (smmu.va[0x1000 / 4 + gSmmuBank] != gSmmuSavedCbar ||
            smmu.va[0x1800 / 4 + gSmmuBank] != gSmmuSavedCba2r) {
            if (smmuLock) IOLockUnlock(smmuLock);
            unmapMmio(smmu);
            return false;
        }
        gSmmuCoherentActive = false;
        gSmmuRestorePending = false;
    }

    if (smmuLock) IOLockUnlock(smmuLock);
    unmapMmio(smmu);
    return enable ? gSmmuCoherentActive : true;
}

static int gUsb3Requested = 8;
static struct sysctl_oid gUsb3Oid;

static int usb3Control(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    int value = __atomic_load_n(&gUsb3Requested, __ATOMIC_ACQUIRE);
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 8) return EINVAL;
    __atomic_store_n(&gUsb3Requested, value, __ATOMIC_RELEASE);
    return 0;
}

static void registerUsb3Control()
{
    uint32_t usb3Arg = 0;
    if (PE_parse_boot_argn("otg-usb3", &usb3Arg, sizeof(usb3Arg)) && usb3Arg <= 8u) {
        __atomic_store_n(&gUsb3Requested, static_cast<int>(usb3Arg), __ATOMIC_RELEASE);
    }
    gUsb3Oid.oid_parent = &sysctl__kern_children;
    gUsb3Oid.oid_number = OID_AUTO;
    gUsb3Oid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gUsb3Oid.oid_name = "tb520fu_otg_usb3";
    gUsb3Oid.oid_handler = usb3Control;
    gUsb3Oid.oid_fmt = "I";
    gUsb3Oid.oid_descr = "TB520FU OTG USB3 mode (0=USB2, 1..8=SuperSpeed tuning, default 8)";
    gUsb3Oid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gUsb3Oid);
}

static bool selectPipeClock(volatile uint32_t *qs, bool superspeed)
{
    constexpr uint32_t selection = 1u | (1u << 3);
    constexpr uint32_t disable = 1u << 8;
    const uint32_t wanted = superspeed ? 0u : selection;
    volatile uint32_t &config = qs[0x8 / 4];
    config = config | disable;
    barrier();
    IODelay(100);
    config = (config & ~selection) | wanted;
    barrier();
    IODelay(100);
    config = config & ~disable;
    barrier();
    return (config & (selection | disable)) == wanted;
}

#include "Tb520fuUsb3Phy.h"

static uint32_t gUsb2RailAddrs[4] = {};

static bool ensureUsb30ClocksActive()
{
    MmioRegion gcc = {}, clkref = {};
    if (!mapMmio(gcc, tb520fu_usb2::kGccUsb30Base, 0x1000) ||
        !mapMmio(clkref, tb520fu_usb2::kTcsrClkrefBase, 0x1000)) {
        unmapMmio(clkref);
        unmapMmio(gcc);
        return false;
    }
    auto branchOn = [&](unsigned off, bool hwg) -> bool {
        uint32_t v = gcc.va[off / 4u];
        if ((v & 1u) && (!(v & (1u << 31)) || (hwg && (v & 2u)))) return true;
        if (!(v & 1u)) { gcc.va[off / 4u] = v | 1u; barrier(); }
        for (unsigned i = 0; i < 50u; ++i) {
            v = gcc.va[off / 4u];
            if ((v & 1u) && (!(v & (1u << 31)) || (hwg && (v & 2u)))) return true;
            IODelay(10);
        }
        return false;
    };
    if (gcc.va[0] & 1u) { gcc.va[0] = gcc.va[0] & ~1u; barrier(); IODelay(1); }
    if (!(gcc.va[0x8 / 4u] & (1u << 16))) {
        gcc.va[0x4 / 4u] = gcc.va[0x4 / 4u] & ~1u;
        barrier();
        for (unsigned i = 0; i < 100u && !(gcc.va[0x8 / 4u] & (1u << 16)); ++i) IODelay(10);
    }
    bool ok = (gcc.va[0x8 / 4u] & (1u << 16)) != 0;
    if (ok) {
        ok = branchOn(0x18u, false) && branchOn(0x24u, false) &&
             branchOn(0x28u, false) && branchOn(0x88u, true) && branchOn(0x8cu, true);
    }
    if (ok) {
        const uint32_t xo = clkref.va[tb520fu_usb2::kTcsrWrapperXo / 4u];
        if (!(xo & 1u)) {
            clkref.va[tb520fu_usb2::kTcsrWrapperXo / 4u] = xo | 1u;
            barrier();
            IODelay(10);
        }
        ok = (clkref.va[tb520fu_usb2::kTcsrWrapperXo / 4u] & 1u) != 0;
    }
    unmapMmio(clkref);
    unmapMmio(gcc);
    return ok;
}

static bool repeaterSetHostMode(bool host)
{
    // Ensure all 4 USB2 HSPHY + PM8550B repeater rails are powered (critical on main/non-CDC).
    bool railsOk = true;
    for (unsigned i = 0; i < 4u; ++i) {
        if (!Usb3Phy::voteRailByName(tb520fu_usb2::kUsb2Rails[i].name, gUsb2RailAddrs[i],
                                     tb520fu_usb2::kUsb2Rails[i].millivolts, true)) {
            railsOk = false;
        }
    }
    if (!railsOk) {
        printf("TB520FU OTG: USB2 rail vote incomplete (continuing with inherited rails)\n");
    }
    const bool clocksOk = ensureUsb30ClocksActive();

    MmioRegion core = {}, cnfg = {}, obsPage = {}, chn = {};
    if (!mapMmio(core, kSpmiCoreBase, 0x3000) || !mapMmio(cnfg, kSpmiCnfgBase, 0x2000)) {
        unmapMmio(core);
        unmapMmio(cnfg);
        return false;
    }
    int apid = -1;
    const uint32_t count = core.va[0x4 / 4] & 0x7ffu;
    for (uint32_t i = 0; i < count && i < 1024; ++i) {
        const uint32_t m = core.va[(0x2000 + 4 * i) / 4];
        if (((m >> 8) & 0xfffu) != tb520fu_usb2::kRepeaterPpid) continue;
        const int owner = static_cast<int>(cnfg.va[i] & 7u);
        if (apid < 0 || owner == 0) apid = static_cast<int>(i);
    }

    bool rptrOk = false;
    uint8_t rptrStatus = 0;
    if (apid >= 0) {
        const uint64_t obsPa = kSpmiObsBase + 0x20ULL * static_cast<uint64_t>(apid);
        const uint64_t obsBase = obsPa & ~0xfffULL;
        const uint64_t obsOff = obsPa & 0xfffULL;
        if (mapMmio(obsPage, obsBase, 0x1000) &&
            mapMmio(chn, kSpmiChnBase + 0x1000ULL * static_cast<uint64_t>(apid), 0x1000)) {
            volatile uint32_t *obs = obsPage.va + (obsOff / 4u);
            auto rd = [obs](uint8_t off, uint8_t &val) -> bool { return spmiReadByte(obs, off, val); };
            auto wr = [&chn](uint8_t off, uint8_t val) -> bool { return spmiWriteByte(chn.va, off, val); };
            auto dly = [](unsigned us) { IODelay(us); };
            // Full power-cycle reinit on host entry (tb520fu-linux qcom,host-usb2-phy-reinit-quirk).
            rptrOk = tb520fu_usb2::reinitRepeater(rd, wr, dly, host, host, &rptrStatus);
        }
    }
    unmapMmio(chn);
    unmapMmio(obsPage);
    unmapMmio(cnfg);
    unmapMmio(core);

    bool hsphyOk = false;
    uint32_t hsphyState = 0;
    if (rptrOk) {
        MmioRegion rst = {}, xo = {}, phy = {};
        if (mapMmio(rst, tb520fu_usb2::kGccHsphyReset, 0x1000) &&
            mapMmio(xo, tb520fu_usb2::kTcsrClkrefBase, 0x1000) &&
            mapMmio(phy, tb520fu_usb2::kSnpsHsphyBase, 0x1000)) {
            auto rdRst = [&rst](unsigned off) -> uint32_t { return rst.va[off / 4u]; };
            auto wrRst = [&rst](unsigned off, uint32_t v) { rst.va[off / 4u] = v; barrier(); };
            auto rdXo  = [&xo](unsigned off) -> uint32_t { return xo.va[off / 4u]; };
            auto wrXo  = [&xo](unsigned off, uint32_t v) { xo.va[off / 4u] = v; barrier(); };
            auto rdPhy = [&phy](unsigned off) -> uint32_t { return phy.va[off / 4u]; };
            auto wrPhy = [&phy](unsigned off, uint32_t v) { phy.va[off / 4u] = v; barrier(); };
            auto dly   = [](unsigned us) { IODelay(us); };
            hsphyOk = tb520fu_usb2::reinitSnpsHsphy(rdRst, wrRst, rdXo, wrXo, rdPhy, wrPhy, dly, &hsphyState);
        }
        unmapMmio(phy);
        unmapMmio(xo);
        unmapMmio(rst);
    }

    gLastRepeaterStatus = rptrStatus;
    gLastUsb2PhyState = hsphyState;
    gLastUsb2ReinitOk = rptrOk && hsphyOk;
    printf("TB520FU OTG: USB2 reinit host=%u clks=%u rptr=%u(st=%02x) hsphy=%u(st=%08x)\n",
           host ? 1u : 0u, clocksOk ? 1u : 0u, rptrOk ? 1u : 0u, rptrStatus,
           hsphyOk ? 1u : 0u, hsphyState);
    return rptrOk && hsphyOk;
}

constexpr unsigned kLinkLfpsRxTim = 0x1010 / 4;
constexpr unsigned kLinkControl = 0x1024 / 4;
constexpr unsigned kLinkDebug = 0x1050 / 4;
constexpr unsigned kExtraInput = 0x1e4 / 4;
constexpr uint32_t kLfpsU3ExitMask = (0xffu << 16) | 0xffu;
constexpr uint32_t kLfpsU3Exit300ns = (6u << 16) | 5u;
constexpr uint32_t kSparseControl = 1u << 17;

static bool configureHostLink(volatile uint32_t *g, volatile uint32_t *qs, bool host, bool gen1)
{
    constexpr uint32_t forceUtmi = 1u << 26;
    constexpr uint32_t disableSS = 1u << 5;
    constexpr uint32_t forceGen1 = 1u << 10;
    auto &st = Usb3Phy::state;
    if (!host && !st.linkConfigured) return true;
    volatile uint32_t &clock = g[0x11c / 4], &extra = qs[kExtraInput], &ll = g[kLinkControl];
    volatile uint32_t &lfps = g[kLinkLfpsRxTim];
    const uint32_t c = clock, e = extra, l = ll, t = lfps;
    if (c == UINT32_MAX || e == UINT32_MAX || l == UINT32_MAX || t == UINT32_MAX) return false;
    if (host) {
        st.savedClock = c & forceUtmi;
        st.savedExtra = e & disableSS;
        st.savedGen1 = l & forceGen1;
        st.savedLfpsTim = t & kLfpsU3ExitMask;
        st.linkConfigured = true;
    }
    const uint32_t wantC = (c & ~forceUtmi) | (host ? 0u : st.savedClock);
    const uint32_t wantE = (e & ~disableSS) | (host ? 0u : st.savedExtra);
    const uint32_t wantL = (l & ~forceGen1) | (host && gen1 ? forceGen1 : st.savedGen1);
    const uint32_t wantT = (t & ~kLfpsU3ExitMask) | (host ? kLfpsU3Exit300ns : st.savedLfpsTim);
    if (l != wantL) ll = wantL;
    if (t != wantT) lfps = wantT;
    if (c != wantC) clock = wantC;
    if (e != wantE) extra = wantE;
    barrier();
    const uint32_t afterC = clock, afterE = extra, afterL = ll;
    return !(((afterC ^ wantC) & forceUtmi) | ((afterE ^ wantE) & disableSS) |
             ((afterL ^ wantL) & forceGen1));
}

bool switchDwc3Role(bool host)
{
    MmioRegion gbl = {}, scratch = {};
    if (!mapMmio(gbl, kDwc3GlobalBase, 0x2000) || !mapMmio(scratch, kQscratchBase & ~0xfffULL, 0x1000)) {
        unmapMmio(gbl);
        unmapMmio(scratch);
        return false;
    }
    volatile uint32_t *qs = scratch.va + ((kQscratchBase & 0xfffULL) / 4);
    const uint32_t gsnpsid = gbl.va[0x120 / 4];
    const uint32_t gver = gbl.va[0x1a0 / 4];
    const uint32_t ip = gsnpsid >> 16;
    const bool needsCoreReset = (ip == 0x5533u) || (ip == 0x3331u && gver < 0x3139302au);

    if (host) {
        gbl.va[0x408 / 4] = gbl.va[0x408 / 4] | (1u << 31);
        barrier();
        const uint32_t dctl0 = gbl.va[0x704 / 4] & ~(0xfu << 5);
        if (dctl0 & (1u << 31)) {
            gbl.va[0x704 / 4] = dctl0 & ~(1u << 31);
            barrier();
            for (unsigned i = 0; i < 1000 && !(gbl.va[0x70c / 4] & (1u << 22)); ++i) IODelay(100);
        }
        qs[0x30 / 4] = qs[0x30 / 4] & ~(1u << 24);
        qs[0x10 / 4] = qs[0x10 / 4] & ~((1u << 20) | (1u << 28));
        barrier();
    }
    const int usb3Mode = host ? __atomic_load_n(&gUsb3Requested, __ATOMIC_ACQUIRE) : 0;
    if (host && usb3Mode > 0) {
        gbl.va[0x2c0 / 4] = gbl.va[0x2c0 / 4] & ~((1u << 27) | (1u << 17));
        barrier();
        (void)Usb3Phy::start(qs, usb3Mode == 2, usb3Mode == 5);
    }
    if (!host && Usb3Phy::state.suspendAfterStart) {
        gbl.va[0x2c0 / 4] = gbl.va[0x2c0 / 4] & ~(1u << 17);
        barrier();
    }
    if (Usb3Phy::state.ready && ip == 0x3331u &&
        !configureHostLink(gbl.va, qs, host, usb3Mode == 4)) {
        unmapMmio(scratch);
        unmapMmio(gbl);
        return false;
    }
    const bool restoreUtmi = host ? !Usb3Phy::state.ready : Usb3Phy::state.ready;
    if (restoreUtmi && !selectPipeClock(qs, false)) {
        unmapMmio(scratch);
        unmapMmio(gbl);
        return false;
    }

    if (host) {
        if (usb3Mode == 3 && Usb3Phy::state.ready) {
            gbl.va[0x2c0 / 4] = gbl.va[0x2c0 / 4] | (1u << 31);
            barrier();
            IOSleep(10);
            gbl.va[0x2c0 / 4] = gbl.va[0x2c0 / 4] & ~(1u << 31);
            barrier();
            IOSleep(10);
        }
        gbl.va[0x704 / 4] = (gbl.va[0x704 / 4] & ~((1u << 31) | (0xfu << 5))) | (1u << 30);
        barrier();
        for (unsigned i = 0; i < 250 && (gbl.va[0x704 / 4] & (1u << 30)); ++i) IOSleep(1);
        IOSleep(50);
    }

    volatile uint32_t *gctl = gbl.va + (0x110 / 4);
    if (needsCoreReset) {
        *gctl = *gctl | (1u << 11);
        barrier();
        IOSleep(100);
        *gctl = *gctl & ~(1u << 11);
        barrier();
    }

    gbl.va[0x200 / 4] = gbl.va[0x200 / 4] & ~((1u << 6) | (1u << 8));
    gbl.va[0x2c0 / 4] = gbl.va[0x2c0 / 4] & ~((1u << 27) | (1u << 17));
    barrier();

    auto &phy = Usb3Phy::state;
    if (host) {
        phy.guardEnumeration = usb3Mode == 8 && phy.ready && phy.linkConfigured;
        phy.suspendAfterStart = usb3Mode == 7 && phy.ready && phy.linkConfigured;
    }
    if (host && usb3Mode == 6 && phy.linkConfigured) {
        phy.savedSparse = gbl.va[0x12c / 4] & kSparseControl;
        phy.sparseControl = true;
    }
    if (phy.sparseControl) {
        volatile uint32_t &reg = gbl.va[0x12c / 4];
        const uint32_t old = reg;
        const uint32_t wanted = host ? kSparseControl : phy.savedSparse;
        reg = (old & ~kSparseControl) | wanted;
        barrier();
        if (host && !(reg & kSparseControl)) {
            unmapMmio(scratch);
            unmapMmio(gbl);
            return false;
        }
    }

    if (host) {
        *gctl = (*gctl & ~((3u << 12) | (3u << 4))) | (1u << 12);
        barrier();
        gbl.va[0x100 / 4] = (gbl.va[0x100 / 4] & 0x0000ffffu) | 0xbbbb0000u;
        gbl.va[0x12c / 4] = gbl.va[0x12c / 4] | (1u << 14);
        barrier();
        for (unsigned i = 0; i < 100 && (gbl.va[0x118 / 4] & 3u) != 1u; ++i) IODelay(100);
    } else {
        *gctl = (*gctl & ~(3u << 12)) | (2u << 12);
        barrier();
        for (unsigned poll = 0; poll < 100 && (gbl.va[0x118 / 4] & 3u); ++poll) IODelay(100);
    }

    printf("TB520FU OTG: dwc3 role=%s id=%08x ver=%08x gctl=%08x gsts=%08x pipe=%08x u2=%08x\n",
           host ? "host" : "device", gsnpsid, gver, *gctl, gbl.va[0x118 / 4],
           gbl.va[0x2c0 / 4], gbl.va[0x200 / 4]);

    const bool switched = ((*gctl >> 12) & 3u) == (host ? 1u : 2u) &&
                          (gbl.va[0x118 / 4] & 3u) == (host ? 1u : 0u);
    unmapMmio(scratch);
    unmapMmio(gbl);
    return switched;
}

// ---------------------------------------------------------------------------
// Runtime AppleUSBXHCI subclass (PAC-verified 427-slot vtable cloning)
// ---------------------------------------------------------------------------
class Tb520fuXhciMetaClass;
static Tb520fuXhciMetaClass *gXhciMeta = nullptr;
static void *gXhciVtable[tb710fu_otg_abi::kXhciSlotCount] __attribute__((aligned(16)));
static bool gXhciVtableReady = false;
static uint32_t gXhciDboff = 0;
static uint32_t gDb1Count = 0;
static uint32_t gSsResetRequests = 0;
static uint32_t gSsResetBefore = 0;
static uint32_t gSsResetWrite = 0;
static uint32_t gSsWriteCount = 0;
static uint32_t gSsWrites[8] = {};
static uint32_t gSsGuard = 0;
static uint32_t gSsBlocked = 0;

static const OSMetaClass *tb520fu_xhci_getMetaClass(const void *)
{
    return reinterpret_cast<const OSMetaClass *>(gXhciMeta);
}

static unsigned long tb520fu_xhci_defaultPowerState(const void *)
{
    return 3ul;
}

static uint64_t tb520fu_xhci_regRead64(void *, uint64_t base, uint32_t offset)
{
    volatile uint32_t *at = reinterpret_cast<volatile uint32_t *>(base + offset);
    const uint32_t low = at[0];
    const uint32_t high = at[1];
    return static_cast<uint64_t>(low) | (static_cast<uint64_t>(high) << 32);
}

static void tb520fu_xhci_regWrite32(void *, uint64_t base, uint32_t offset, uint32_t value)
{
    const uint32_t pageOff = static_cast<uint32_t>((base + offset) & 0xfffu);
    if (gXhciDboff != 0u && pageOff == ((gXhciDboff + 4u) & 0xfffu)) {
        __atomic_fetch_add(&gDb1Count, 1u, __ATOMIC_RELAXED);
    }
    if (pageOff == 0x430u) {
        const uint32_t idx = __atomic_fetch_add(&gSsWriteCount, 1u, __ATOMIC_RELAXED);
        if (idx < 8u) __atomic_store_n(&gSsWrites[idx], value, __ATOMIC_RELAXED);
        if ((value & 0x800101f2u) == 0x00010060u &&
            __atomic_load_n(&gSsGuard, __ATOMIC_ACQUIRE)) {
            value &= ~0x000101e0u;
            __atomic_fetch_add(&gSsBlocked, 1u, __ATOMIC_RELAXED);
        }
    }
    if (pageOff == 0x430u && (value & ((1u << 31) | (1u << 4)))) {
        if (__atomic_fetch_add(&gSsResetRequests, 1u, __ATOMIC_RELAXED) == 0) {
            const uint32_t before = *reinterpret_cast<volatile uint32_t *>(base + offset);
            __atomic_store_n(&gSsResetBefore, before, __ATOMIC_RELAXED);
            __atomic_store_n(&gSsResetWrite, value, __ATOMIC_RELAXED);
        }
    } else if (pageOff == 0x434u) {
        value &= ~0x0001ffffu;
    } else if (pageOff == 0x424u) {
        value &= ~(1u << 3);
    } else if (pageOff == 0x420u) {
        if ((value & (1u << 16)) && (((value >> 5) & 0xfu) == 3u)) {
            value &= ~((1u << 16) | (0xfu << 5));
        }
    }
    volatile uint32_t *at = reinterpret_cast<volatile uint32_t *>(base + offset);
    *at = value;
    barrier();
}

static void tb520fu_xhci_regWrite64(void *, uint64_t base, uint32_t offset, uint64_t value)
{
    volatile uint32_t *at = reinterpret_cast<volatile uint32_t *>(base + offset);
    at[1] = static_cast<uint32_t>(value >> 32);
    barrier();
    at[0] = static_cast<uint32_t>(value);
    barrier();
}

struct Tb520fuXhciCtorHelper : public IOService {
    explicit Tb520fuXhciCtorHelper(const OSMetaClass *m) : IOService(m) {}
    static void *operator new(size_t, void *p) noexcept { return p; }
};

static constexpr char kXhciBundle[] = "com.apple.driver.usb.AppleUSBXHCI";

static kalloc_type_view_t xhciAllocationType()
{
    auto *collection = static_cast<kernel_mach_header_t *>(PE_get_kc_header(KCKindPrimary));
    if (!collection || collection->magic != MH_MAGIC_64 || collection->filetype != MH_FILESET)
        return nullptr;
    const auto *cursor = reinterpret_cast<const uint8_t *>(collection + 1);
    size_t remaining = collection->sizeofcmds;
    for (uint32_t index = 0; index < collection->ncmds; ++index) {
        if (remaining < sizeof(load_command)) return nullptr;
        const auto *command = reinterpret_cast<const load_command *>(cursor);
        const size_t length = command->cmdsize;
        if (length < sizeof(load_command) || length > remaining || (length & 7u)) return nullptr;
        cursor += length;
        remaining -= length;
        if (command->cmd != LC_FILESET_ENTRY) continue;
        if (length < sizeof(fileset_entry_command)) return nullptr;
        const auto *entry = reinterpret_cast<const fileset_entry_command *>(command);
        const size_t offset = entry->entry_id.offset;
        if (offset < sizeof(*entry) || offset >= length) return nullptr;
        const auto *name = reinterpret_cast<const char *>(entry) + offset;
        if (length - offset < sizeof(kXhciBundle) ||
            memcmp(name, kXhciBundle, sizeof(kXhciBundle)) != 0) continue;
        auto *header = reinterpret_cast<kernel_mach_header_t *>(entry->vmaddr);
        if (!header || header->magic != MH_MAGIC_64) return nullptr;
        const auto *section = getsectbynamefromheader(header, KALLOC_TYPE_SEGMENT, "__kalloc_type");
        if (!section || !section->addr || section->size % sizeof(kalloc_type_view)) return nullptr;
        auto *views = reinterpret_cast<kalloc_type_view_t>(section->addr);
        kalloc_type_view_t match = nullptr;
        for (size_t slot = 0; slot < section->size / sizeof(*views); ++slot) {
            auto *view = &views[slot];
            if (!view->kt_zv.zv_name || strcmp(view->kt_zv.zv_name, "site.AppleUSBXHCI")) continue;
            if (match || kalloc_type_size(view) != tb710fu_otg_abi::kXhciInstanceSize) return nullptr;
            match = view;
        }
        return match;
    }
    return nullptr;
}

class Tb520fuXhciMetaClass : public OSMetaClass {
    kalloc_type_view_t const allocationType;
public:
    Tb520fuXhciMetaClass(const OSMetaClass *superMeta, kalloc_type_view_t type)
        : OSMetaClass("Tb520fuXhci", superMeta, tb710fu_otg_abi::kXhciInstanceSize),
          allocationType(type) {}
    static void *operator new(size_t, void *p) noexcept { return p; }

    OSObject *alloc() const override
    {
        if (!gXhciVtableReady || !allocationType) return nullptr;
        void *mem = OSObject_typed_operator_new(allocationType, tb710fu_otg_abi::kXhciInstanceSize);
        if (!mem) return nullptr;
        bzero(mem, tb710fu_otg_abi::kXhciInstanceSize);
        new (mem) Tb520fuXhciCtorHelper(this);
        void *signedVt = ptrauth_sign_unauthenticated(
            &gXhciVtable[0],
            ptrauth_key_cxx_vtable_pointer,
            ptrauth_blend_discriminator(mem, tb710fu_otg_abi::kXhciVtablePtrDiv));
        *reinterpret_cast<void **>(mem) = signedVt;
        instanceConstructed();
        return reinterpret_cast<OSObject *>(mem);
    }
};

static bool buildXhciVtable(const OSMetaClass *appleXhciMeta)
{
    using namespace tb710fu_otg_abi;
    if (!appleXhciMeta || appleXhciMeta->getClassSize() != kXhciInstanceSize) return false;

    const intptr_t origAddr = reinterpret_cast<intptr_t>(appleXhciMeta) + kXhciVtableDelta;
    void *const *origVtable = reinterpret_cast<void *const *>(origAddr);

    IOService *plat = IOService::getPlatform();
    void *platVtRaw = *reinterpret_cast<void **>(plat);
    void **ioSvcVtable = reinterpret_cast<void **>(
        ptrauth_auth_data(platVtRaw,
                          ptrauth_key_cxx_vtable_pointer,
                          ptrauth_blend_discriminator(plat, kXhciVtablePtrDiv)));
    void *expectRelease = ptrauth_auth_function(
        ioSvcVtable[kSlotReleaseInt],
        ptrauth_key_function_pointer,
        ptrauth_blend_discriminator(&ioSvcVtable[kSlotReleaseInt], kXhciSlotDiversity[kSlotReleaseInt]));
    void *gotRelease = ptrauth_auth_function(
        const_cast<void *>(origVtable[kSlotReleaseInt]),
        ptrauth_key_function_pointer,
        ptrauth_blend_discriminator(const_cast<void *>(static_cast<const void *>(&origVtable[kSlotReleaseInt])),
                                    kXhciSlotDiversity[kSlotReleaseInt]));
    if (expectRelease != gotRelease) {
        printf("TB520FU OTG: vtable self-check failed expect=%p got=%p\n", expectRelease, gotRelease);
        return false;
    }

    for (uint32_t i = 0; i < kXhciSlotCount; ++i) {
        const uint16_t div = kXhciSlotDiversity[i];
        void *src = const_cast<void *>(origVtable[i]);
        if (!src) {
            gXhciVtable[i] = nullptr;
            continue;
        }
        gXhciVtable[i] = ptrauth_auth_and_resign(
            src,
            ptrauth_key_function_pointer,
            ptrauth_blend_discriminator(const_cast<void *>(static_cast<const void *>(&origVtable[i])), div),
            ptrauth_key_function_pointer,
            ptrauth_blend_discriminator(&gXhciVtable[i], div));
    }

    auto installOverride = [](uint32_t slot, void *fn) {
        const uint16_t div = kXhciSlotDiversity[slot];
        gXhciVtable[slot] = ptrauth_auth_and_resign(
            fn,
            ptrauth_key_function_pointer,
            0,
            ptrauth_key_function_pointer,
            ptrauth_blend_discriminator(&gXhciVtable[slot], div));
    };
    installOverride(kSlotGetMetaClass, reinterpret_cast<void *>(&tb520fu_xhci_getMetaClass));
    installOverride(kSlotDefaultPowerState, reinterpret_cast<void *>(&tb520fu_xhci_defaultPowerState));
    installOverride(kSlotRegRead64, reinterpret_cast<void *>(&tb520fu_xhci_regRead64));
    installOverride(420u, reinterpret_cast<void *>(&tb520fu_xhci_regWrite32));
    installOverride(kSlotRegWrite64, reinterpret_cast<void *>(&tb520fu_xhci_regWrite64));

    gXhciVtableReady = true;
    printf("TB520FU OTG: cloned AppleUSBXHCI vtable (427 slots verified, 5 overrides)\n");
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// USB Host Nub (device memory [0x0a600000, 0x8000) + GIC SPI 165)
// ---------------------------------------------------------------------------
static volatile uint32_t gOtgIrqCount = 0;
static volatile uint32_t gSecondaryKicks = 0;
static IOSimpleLock *gOtgIrqLock = nullptr;
constexpr unsigned kXhciIrCount = 3;
constexpr uint32_t kImanPendingEnabled = 3u;
constexpr unsigned kGicBank = kUsbIrq / 32u;
constexpr uint32_t kGicBit = 1u << (kUsbIrq % 32u);
constexpr unsigned kGicIspendr = 0x200u / 4u + kGicBank;
constexpr unsigned kGicIcpendr = 0x280u / 4u + kGicBank;
constexpr unsigned kGicIsactiver = 0x300u / 4u + kGicBank;

class Tb520fuUsbHostNub : public IOService {
    OSDeclareDefaultStructors(Tb520fuUsbHostNub)
    struct Source {
        IOInterruptAction handler;
        OSObject *target;
        void *refCon;
        uint32_t delivered;
        bool running;
    };
    static Tb520fuUsbHostNub *gActive;
    static bool gSpiAttached;
    static bool gSpiMasked;
    Source sources[kXhciIrCount] = {};
    uint32_t enabledMask = 0;
    const volatile uint32_t *runtime = nullptr;
    const volatile uint32_t *opRegs = nullptr;
    volatile uint32_t *gicDist = nullptr;
    bool softPending = false;

    static void updateSpiMask()
    {
        const bool iman0Blocked = gActive && gActive->runtime &&
                                  !(gActive->enabledMask & 1u) &&
                                  (gActive->runtime[8u] & kImanPendingEnabled) == kImanPendingEnabled;
        const bool masked = !gActive || !gActive->enabledMask || iman0Blocked;
        if (gSpiAttached && masked != gSpiMasked && !armcpu_spi_mask(kUsbIrq, masked)) {
            gSpiMasked = masked;
        }
    }

    bool pendSecondaryLocked()
    {
        if (!gicDist || !runtime || gSpiMasked) return false;
        for (unsigned i = 1; i < kXhciIrCount; ++i) {
            if ((enabledMask & (1u << i)) && !sources[i].running &&
                (runtime[8u * (i + 1u)] & kImanPendingEnabled) == kImanPendingEnabled) {
                if (!((gicDist[kGicIspendr] | gicDist[kGicIsactiver]) & kGicBit)) {
                    softPending = true;
                    gicDist[kGicIspendr] = kGicBit;
                    barrier();
                    __atomic_fetch_add(&gSecondaryKicks, 1u, __ATOMIC_RELAXED);
                    return true;
                }
                break;
            }
        }
        return false;
    }

    static void spiIsr(void *)
    {
        __atomic_fetch_add(&gOtgIrqCount, 1u, __ATOMIC_RELAXED);
        auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        Tb520fuUsbHostNub *nub = gActive;
        if (nub && nub->gicDist && nub->softPending) {
            nub->gicDist[kGicIcpendr] = kGicBit;
            barrier();
            nub->softPending = false;
        }
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);

        bool dispatched = false;
        for (unsigned i = 0; i < kXhciIrCount; ++i) {
            state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
            nub = gActive;
            if (nub && nub->runtime && (nub->enabledMask & (1u << i)) &&
                (nub->runtime[8u * (i + 1u)] & kImanPendingEnabled) == kImanPendingEnabled) {
                Source &entry = nub->sources[i];
                const IOInterruptAction handler = entry.handler;
                OSObject *target = entry.target;
                void *refCon = entry.refCon;
                entry.running = true;
                ++entry.delivered;
                dispatched = true;
                IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
                handler(target, refCon, nub, static_cast<int>(i));
                state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
                entry.running = false;
            }
            IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
        }

        state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        if (!dispatched) updateSpiMask();
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
    }

    void drain(unsigned index)
    {
        for (;;) {
            const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
            const bool running = sources[index].running;
            IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
            if (!running) return;
            IOSleep(1);
        }
    }

    IOReturn setSourceEnabled(int source, bool enabled)
    {
        if (static_cast<unsigned>(source) >= kXhciIrCount) return kIOReturnBadArgument;
        const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        if (enabled && sources[source].handler) enabledMask |= 1u << source;
        else enabledMask &= ~(1u << source);
        updateSpiMask();
        if (enabled && this == gActive) (void)pendSecondaryLocked();
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
        return kIOReturnSuccess;
    }

public:
    static void route(Tb520fuUsbHostNub *nub,
                      const volatile uint32_t *rtRegs = nullptr,
                      const volatile uint32_t *op = nullptr,
                      volatile uint32_t *gic = nullptr)
    {
        const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        Tb520fuUsbHostNub *old = gActive;
        if (old && !nub && old->gicDist && old->softPending) {
            old->gicDist[kGicIcpendr] = kGicBit;
            barrier();
            old->softPending = false;
        }
        if (nub) {
            nub->runtime = rtRegs;
            nub->opRegs = op;
            nub->gicDist = gic;
            nub->softPending = false;
        }
        gActive = nub;
        updateSpiMask();
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
        if (old && !nub) {
            for (unsigned i = 0; i < kXhciIrCount; ++i) old->drain(i);
            const auto st2 = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
            old->enabledMask = 0;
            for (auto &source : old->sources) source = {};
            old->runtime = nullptr;
            old->opRegs = nullptr;
            old->gicDist = nullptr;
            IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, st2);
        }
    }

    static bool pollSecondary()
    {
        const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        Tb520fuUsbHostNub *nub = gActive;
        bool connected = false;
        if (nub && nub->opRegs) {
            connected = ((nub->opRegs[0x400u / 4u] | nub->opRegs[0x410u / 4u]) & 1u) != 0;
            if (connected) (void)nub->pendSecondaryLocked();
        }
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
        return connected;
    }

    IOReturn getInterruptType(int source, int *interruptType) override
    {
        if (static_cast<unsigned>(source) >= kXhciIrCount || !interruptType) return kIOReturnBadArgument;
        *interruptType = kIOInterruptTypeLevel;
        return kIOReturnSuccess;
    }

    IOReturn registerInterrupt(int source, OSObject *t, IOInterruptAction h, void *r) override
    {
        if (static_cast<unsigned>(source) >= kXhciIrCount || !h || !runtime) return kIOReturnBadArgument;
        if (!gSpiAttached) {
            if (!armcpu_spi_attach || !armcpu_spi_mask) return kIOReturnUnsupported;
            uint32_t flags = 0;
            uint64_t token = 0;
            if (armcpu_spi_attach(kUsbIrq, false, &Tb520fuUsbHostNub::spiIsr, nullptr, &flags, &token) != 0)
                return kIOReturnError;
            const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
            gSpiAttached = true;
            updateSpiMask();
            IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
        }
        const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        Source &entry = sources[source];
        entry.target = t;
        entry.refCon = r;
        entry.handler = h;
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
        return kIOReturnSuccess;
    }

    IOReturn unregisterInterrupt(int source) override
    {
        if (static_cast<unsigned>(source) >= kXhciIrCount) return kIOReturnBadArgument;
        const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        enabledMask &= ~(1u << source);
        sources[source].handler = nullptr;
        updateSpiMask();
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
        drain(static_cast<unsigned>(source));
        return kIOReturnSuccess;
    }

    IOReturn enableInterrupt(int source) override { return setSourceEnabled(source, true); }
    IOReturn disableInterrupt(int source) override { return setSourceEnabled(source, false); }

    void snapshotInterrupts(uint32_t (&delivered)[kXhciIrCount], uint32_t &enabled)
    {
        const auto state = IOSimpleLockLockDisableInterrupt(gOtgIrqLock);
        enabled = enabledMask;
        for (unsigned i = 0; i < kXhciIrCount; ++i) delivered[i] = sources[i].delivered;
        IOSimpleLockUnlockEnableInterrupt(gOtgIrqLock, state);
    }
};
OSDefineMetaClassAndStructors(Tb520fuUsbHostNub, IOService)
Tb520fuUsbHostNub *Tb520fuUsbHostNub::gActive = nullptr;
bool Tb520fuUsbHostNub::gSpiAttached = false;
bool Tb520fuUsbHostNub::gSpiMasked = false;

// ---------------------------------------------------------------------------
// IORegistry Status Service (visible via `ioreg -r -c Tb520fuOtgStatus`)
// ---------------------------------------------------------------------------
class Tb520fuOtgStatus : public IOService {
    OSDeclareDefaultStructors(Tb520fuOtgStatus)
public:
    void publishState(int mode, int role, int stage, uint32_t ucsiStatus,
                      uint32_t usbcmd, uint32_t usbsts, uint32_t portsc1, uint32_t portsc2,
                      uint32_t devCount, uint32_t lastVidPid,
                      const uint32_t (&irqDelivered)[kXhciIrCount], uint32_t irqEnabledMask)
    {
        setProperty("Tb520fuOtgMode", static_cast<uint64_t>(mode), 32);
        setProperty("Tb520fuOtgRole", role == kRoleHost ? "host" :
                    role == kRoleDevice ? "device" : "blocked");
        setProperty("Tb520fuOtgStage", static_cast<uint64_t>(stage), 32);
        setProperty("Tb520fuOtgUcsiStatus", static_cast<uint64_t>(ucsiStatus), 32);
        setProperty("Tb520fuOtgXhciUsbcmd", static_cast<uint64_t>(usbcmd), 32);
        setProperty("Tb520fuOtgXhciUsbsts", static_cast<uint64_t>(usbsts), 32);
        setProperty("Tb520fuOtgXhciPortsc1", static_cast<uint64_t>(portsc1), 32);
        setProperty("Tb520fuOtgXhciPortsc2", static_cast<uint64_t>(portsc2), 32);
        setProperty("Tb520fuOtgDevices", static_cast<uint64_t>(devCount), 32);
        setProperty("Tb520fuOtgUsb3PhyReady", Usb3Phy::state.ready);
        setProperty("Tb520fuOtgUsb3Reverse", Usb3Phy::state.reverse);
        setProperty("Tb520fuOtgPs5169Present", Usb3Phy::gPs5169.present);
        setProperty("Tb520fuOtgUsb2ReinitOk", gLastUsb2ReinitOk);
        setProperty("Tb520fuOtgRepeaterStatus", static_cast<uint64_t>(gLastRepeaterStatus), 32);
        setProperty("Tb520fuOtgUsb2PhyState", static_cast<uint64_t>(gLastUsb2PhyState), 32);
        setProperty("Tb520fuOtgLastVidPid", static_cast<uint64_t>(lastVidPid), 32);
        setProperty("Tb520fuOtgIrqCount", static_cast<uint64_t>(__atomic_load_n(&gOtgIrqCount, __ATOMIC_RELAXED)), 32);
        setProperty("Tb520fuOtgSecondaryKicks", static_cast<uint64_t>(__atomic_load_n(&gSecondaryKicks, __ATOMIC_RELAXED)), 32);
        uint32_t irqStats[kXhciIrCount + 1u] = { irqDelivered[0], irqDelivered[1], irqDelivered[2], irqEnabledMask };
        if (OSData *d = OSData::withBytes(irqStats, sizeof(irqStats))) {
            setProperty("Tb520fuOtgIrqStats", d);
            d->release();
        }
    }
};
OSDefineMetaClassAndStructors(Tb520fuOtgStatus, IOService)

namespace {

static uint32_t gOtgMode = 0;
static IOLock *gRoleLock = nullptr;
static int gRoleWanted = kRoleDevice;
static int gRoleApplied = kRoleDevice;
static bool gCableDetached = false;
static int gOtgStage = 0;
static uint32_t gLastUcsiStatus = 0;
static Tb520fuUsbHostNub *gHostNub = nullptr;
static IOService *gHostCtrl = nullptr;
static Tb520fuOtgStatus *gStatusSvc = nullptr;
static MmioRegion gXhciRegs = {};
static MmioRegion gGicDist = {};

// Updated and published only by the role worker. Distinguish a missing
// Apple port service from a port with no enumerated IOUSBHostDevice.
static uint32_t gMatchedPorts[2], gHostStarts;

static void pinUsbPortsOn()
{
    static const char *const kPortClasses[2] = { "AppleUSB20XHCIPort", "AppleUSB30XHCIPort" };
    for (unsigned c = 0; c < 2; ++c) {
        gMatchedPorts[c] = 0;
        OSDictionary *match = IOService::serviceMatching(kPortClasses[c]);
        OSIterator *it = match ? IOService::getMatchingServices(match) : nullptr;
        while (OSObject *obj = it ? it->getNextObject() : nullptr) {
            if (IOService *port = OSDynamicCast(IOService, obj)) {
                ++gMatchedPorts[c];
                (void)port->setIdleTimerPeriod(0);
                if (port->getPowerState() != 3ul) {
                    (void)port->changePowerStateTo(3);
                    (void)port->changePowerStateToPriv(3);
                }
            }
        }
        OSSafeReleaseNULL(it);
        OSSafeReleaseNULL(match);
    }
}

static void updateHostTelemetry()
{
    uint32_t usbcmd = 0, usbsts = 0, p1 = 0, p2 = 0, devCount = 0, lastVidPid = 0;
    uint32_t irqDelivered[kXhciIrCount] = {};
    uint32_t irqEnabledMask = 0;
    if (gRoleApplied == kRoleHost && gXhciRegs.va) {
        const uint32_t capLen = gXhciRegs.va[0] & 0xffu;
        const volatile uint32_t *op = gXhciRegs.va + (capLen / 4u);
        usbcmd = op[0];
        usbsts = op[1];
        p1 = op[0x400 / 4];
        p2 = op[0x410 / 4];
        if (gHostNub) gHostNub->snapshotInterrupts(irqDelivered, irqEnabledMask);

        OSDictionary *match = IOService::serviceMatching("IOUSBHostDevice");
        OSIterator *it = match ? IOService::getMatchingServices(match) : nullptr;
        while (OSObject *obj = it ? it->getNextObject() : nullptr) {
            ++devCount;
            IORegistryEntry *e = OSDynamicCast(IORegistryEntry, obj);
            OSNumber *vid = e ? OSDynamicCast(OSNumber, e->getProperty("idVendor")) : nullptr;
            OSNumber *pid = e ? OSDynamicCast(OSNumber, e->getProperty("idProduct")) : nullptr;
            if (vid && pid) {
                lastVidPid = (vid->unsigned32BitValue() << 16) | (pid->unsigned32BitValue() & 0xffffu);
            }
        }
        OSSafeReleaseNULL(it);
        OSSafeReleaseNULL(match);
    }
    if (gStatusSvc) {
        gStatusSvc->setProperty("Tb520fuOtgHostStarts", static_cast<uint64_t>(gHostStarts), 32);
        gStatusSvc->setProperty("Tb520fuOtgUsb2Ports", static_cast<uint64_t>(gRoleApplied == kRoleHost ? gMatchedPorts[0] : 0), 32);
        gStatusSvc->setProperty("Tb520fuOtgUsb3Ports", static_cast<uint64_t>(gRoleApplied == kRoleHost ? gMatchedPorts[1] : 0), 32);
        gStatusSvc->publishState(static_cast<int>(gOtgMode), gRoleApplied, gOtgStage,
                                 __atomic_load_n(&gLastUcsiStatus, __ATOMIC_ACQUIRE),
                                 usbcmd, usbsts, p1, p2, devCount, lastVidPid,
                                 irqDelivered, irqEnabledMask);
    }
}

static void secondaryIrqWorker(void *, wait_result_t)
{
    for (;;) {
        const bool connected = Tb520fuUsbHostNub::pollSecondary();
        IOSleep(connected ? 1 : 50);
    }
}

static bool hostNubIdle()
{
    return !gHostNub->isInactive() && !gHostNub->getClient() && !gHostNub->isOpen();
}

static bool prepareHostNub()
{
    if (gHostNub) return hostNubIdle();
    Tb520fuUsbHostNub *nub = OSTypeAlloc(Tb520fuUsbHostNub);
    IODeviceMemory *range = IODeviceMemory::withRange(kDwc3Base, 0x8000);
    const OSObject *rangeObj = range;
    OSArray *ranges = rangeObj ? OSArray::withObjects(&rangeObj, 1) : nullptr;
    OSData *zero = OSData::withBytes("\0\0\0\0", 4);
    if (nub && nub->init() && ranges && zero) {
        nub->setDeviceMemory(ranges);
        nub->setName("usb-host0");
        nub->setProperty("bus-number", zero);
        if (nub->attach(IOService::getPlatform())) {
            gHostNub = nub;
            nub->registerService();
        }
    }
    OSSafeReleaseNULL(ranges);
    OSSafeReleaseNULL(range);
    OSSafeReleaseNULL(zero);
    if (!gHostNub) OSSafeReleaseNULL(nub);
    return gHostNub != nullptr;
}

static bool haltXhci(volatile uint32_t *op);

static int restoreDevice(bool restoreRepeater, bool restoreController)
{
    unmapMmio(gGicDist);
    if (restoreRepeater && !repeaterSetHostMode(false)) return -34;
    if (restoreController && !switchDwc3Role(false)) return -35;
    if (Usb3Phy::state.ready) Usb3Phy::stop();
    if (gSmmuRestorePending && !ensureSmmuCoherent(false)) return -36;
    if (tb710fu_cdc_reclaim_from_host) tb710fu_cdc_reclaim_from_host();
    return 5;
}

static OtgRole hostStartFailed(int failure, bool restoreRepeater, bool restoreController)
{
    const int restored = restoreDevice(restoreRepeater, restoreController);
    printf("TB520FU OTG: host start failed stage=%d restore=%d\n", failure, restored);
    gOtgStage = restored == 5 ? failure : restored;
    return restored == 5 ? kRoleDevice : kRoleBlocked;
}

static OtgRole enterHostMode()
{
    gOtgStage = 10;
    if (!gXhciVtableReady || !gXhciMeta) { gOtgStage = -10; return kRoleDevice; }
    if (gHostNub && !hostNubIdle()) { gOtgStage = -37; return kRoleDevice; }

    if (tb710fu_cdc_hw_ready) {
        for (unsigned i = 0; i < 100 && !tb710fu_cdc_hw_ready(); ++i) IOSleep(50);
    }
    if (tb710fu_cdc_yield_to_host) {
        if (!tb710fu_cdc_yield_to_host()) {
            if (tb710fu_cdc_reclaim_from_host) tb710fu_cdc_reclaim_from_host();
            gOtgStage = -12;
            return kRoleDevice;
        }
    }
    gOtgStage = 11;

    if (!ensureSmmuCoherent(true)) return hostStartFailed(-11, false, false);
    gOtgStage = 12;

    if (!repeaterSetHostMode(true)) return hostStartFailed(-14, true, false);
    gOtgStage = 13;

    if (!switchDwc3Role(true)) return hostStartFailed(-13, true, true);
    gOtgStage = 14;

    if (!gXhciRegs.va) mapMmio(gXhciRegs, kDwc3Base, 0x4000);
    if (!gGicDist.va) mapMmio(gGicDist, kGicDistributor, 0x1000);
    const uint32_t capLen = gXhciRegs.va ? (gXhciRegs.va[0] & 0xffu) : 0u;
    const uint32_t runtimeOffset = gXhciRegs.va ? (gXhciRegs.va[0x18 / 4] & ~0x1fu) : 0u;
    if (gXhciRegs.va) gXhciDboff = gXhciRegs.va[0x14 / 4] & ~3u;

    bool started = false;
    if (gGicDist.va && capLen >= 0x20u && !(capLen & 3u) &&
        runtimeOffset && runtimeOffset <= 0x4000u - 0x20u * (kXhciIrCount + 1u) &&
        prepareHostNub()) {
        __atomic_store_n(&gSsResetRequests, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&gSsResetBefore, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&gSsResetWrite, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&gSsWriteCount, 0u, __ATOMIC_RELAXED);
        for (unsigned i = 0; i < 8u; ++i) __atomic_store_n(&gSsWrites[i], 0u, __ATOMIC_RELAXED);

        Tb520fuUsbHostNub::route(gHostNub, gXhciRegs.va + runtimeOffset / 4u,
                                 gXhciRegs.va + capLen / 4u, gGicDist.va);
        OSObject *object = gXhciMeta->alloc();
        IOService *host = OSDynamicCast(IOService, object);
        if (host && host->init() && host->attach(gHostNub)) {
            started = host->start(gHostNub);
            if (!started) host->detach(gHostNub);
            else gHostCtrl = host;
        }
        if (!started) {
            Tb520fuUsbHostNub::route(nullptr);
            if (!hostNubIdle() || !haltXhci(gXhciRegs.va + capLen / 4u)) {
                gHostCtrl = host;
                if (!host) OSSafeReleaseNULL(object);
                gOtgStage = -33;
                return kRoleBlocked;
            }
            OSSafeReleaseNULL(object);
        }
    }

    if (started) {
        __atomic_store_n(&gSecondaryKicks, 0u, __ATOMIC_RELAXED);
        ++gHostStarts;
        gOtgStage = 20;
        MmioRegion gbl = {}, scratch = {};
        if (mapMmio(gbl, kDwc3GlobalBase, 0x2000) && mapMmio(scratch, kQscratchBase & ~0xfffULL, 0x1000)) {
            const uint32_t pipeBefore = gbl.va[0x2c0 / 4];
            const uint32_t u2Before = gbl.va[0x200 / 4];
            const uint32_t gsbusBefore = gbl.va[0x100 / 4];
            const uint32_t guctlBefore = gbl.va[0x12c / 4];
            gbl.va[0x200 / 4] = u2Before & ~((1u << 6) | (1u << 8));
            const uint32_t suspend = Usb3Phy::state.suspendAfterStart ? (1u << 17) : 0u;
            gbl.va[0x2c0 / 4] = (pipeBefore & ~((1u << 27) | (1u << 17))) | suspend;
            if (Usb3Phy::state.linkConfigured) {
                gbl.va[kLinkLfpsRxTim] = (gbl.va[kLinkLfpsRxTim] & ~kLfpsU3ExitMask) | kLfpsU3Exit300ns;
            }
            gbl.va[0x100 / 4] = (gsbusBefore & 0x0000ffffu) | 0xbbbb0000u;
            gbl.va[0x12c / 4] = guctlBefore | (1u << 14) |
                (Usb3Phy::state.sparseControl ? kSparseControl : 0u);
            barrier();
            volatile uint32_t *op = gXhciRegs.va + capLen / 4u;
            if (Usb3Phy::state.linkConfigured) {
                op[0x414 / 4] = op[0x414 / 4] & ~0x0001ffffu;
                barrier();
            }
            IOSleep(50);
        }
        unmapMmio(scratch);
        unmapMmio(gbl);
        pinUsbPortsOn();
        printf("TB520FU OTG: AppleUSBXHCI host controller STARTED on usb-host0!\n");
        return kRoleHost;
    }
    return hostStartFailed(-20, true, true);
}

static bool waitForPortDisconnect(volatile uint32_t *op)
{
    constexpr uint32_t connectedOrReset = 1u | (1u << 4) | (1u << 31);
    unsigned quiet = 0;
    for (unsigned poll = 0; poll < 150; ++poll) {
        const uint32_t usb2 = op[0x400 / 4];
        const uint32_t usb3 = op[0x410 / 4];
        if ((usb2 & connectedOrReset) || (usb3 & 1u)) quiet = 0;
        else if (++quiet >= 11) return true;
        IOSleep(10);
    }
    return false;
}

static bool haltXhci(volatile uint32_t *op)
{
    constexpr uint32_t runAndInterrupts = 1u | (1u << 2) | (1u << 3) | (1u << 10);
    constexpr uint32_t reset = 1u << 1;
    constexpr uint32_t notReady = 1u << 11;
    const uint32_t command = op[0];
    if (command == 0xffffffffu || (command & reset) || (op[1] & notReady)) return false;
    op[0] = command & ~runAndInterrupts;
    barrier();
    for (unsigned poll = 0; poll < 100; ++poll) {
        const uint32_t status = op[1];
        if ((status & (notReady | 1u)) == 1u && !(op[0] & (reset | runAndInterrupts))) return true;
        IOSleep(1);
    }
    return false;
}

static bool terminateAndWaitForDetach(IOService *service)
{
    if (!service->isInactive() && !service->terminate()) return false;
    for (unsigned poll = 0; poll < 500; ++poll) {
        if (service->isInactive() && !service->getBusyState() && !service->getProvider()) return true;
        IOSleep(10);
    }
    return false;
}

static int leaveHostMode()
{
    if (!gHostNub || !gHostCtrl || !gXhciRegs.va) return -30;
    const unsigned capLen = gXhciRegs.va[0] & 0xffu;
    if (capLen < 0x20 || (capLen & 3u)) return -30;
    volatile uint32_t *op = gXhciRegs.va + capLen / 4;
    const bool disconnected = waitForPortDisconnect(op);
    IOLockLock(gRoleLock);
    const bool stillWanted = gRoleWanted == kRoleDevice;
    IOLockUnlock(gRoleLock);
    if (!stillWanted) return 20;
    if (!disconnected) return -31;
    if (!terminateAndWaitForDetach(gHostCtrl)) return -32;
    Tb520fuUsbHostNub::route(nullptr);
    if (!hostNubIdle()) return -37;
    if (!haltXhci(op)) return -33;
    IOSleep(250);
    OSSafeReleaseNULL(gHostCtrl);
    IOSleep(250);
    return restoreDevice(true, true);
}

static bool idleSuperSpeedHost(bool detached, uint32_t p1, uint32_t p2)
{
    constexpr uint32_t busy = 1u | (1u << 4) | (1u << 31);
    const bool emptyRxDetect = (p2 & 0x800001e3u) == (5u << 5);
    return detached && !(p1 & (busy | 2u)) && emptyRxDetect;
}

static bool resumeEarlySs(volatile uint32_t *port)
{
    const uint32_t live = *port;
    if ((live & 0x800003fbu) != 0x263u) return false;
    *port = (live & 0x0e00c200u) | (1u << 16);
    barrier();
    return true;
}

static constexpr uint32_t kSsEnumTraceTicks = 500;
static constexpr uint32_t kSsEnumBudgetTicks = 15000;
static constexpr uint32_t kSsEnumDoneDb = 4;
static constexpr uint32_t kSsMaxResumes = 16;
static constexpr uint32_t kSsResumeGapTicks = 20;

static void otgWorker(void *, wait_result_t)
{
    if (gOtgMode == 2) {
        IOSleep(8000);
        IOLockLock(gRoleLock);
        gRoleWanted = kRoleHost;
        IOLockUnlock(gRoleLock);
    }

    for (;;) {
        IOLockLock(gRoleLock);
        uint32_t telemetryTicks = 0;
        unsigned idleSamples = 0, samples = 0, enumerationTicks = 0;
        uint32_t initialDb = 0, lastResumeTick = 0, resumeCount = 0, enumerationTick = 0, prevPls = 0;
        bool ssEnumerated = false;

        while (gRoleWanted == gRoleApplied) {
            uint64_t deadline;
            const bool host = gRoleApplied == kRoleHost;
            const bool trace = host && Usb3Phy::state.ready && !gCableDetached && samples < 200;
            const bool enumerating = host && enumerationTicks && !gCableDetached;
            const uint32_t intervalMs = enumerating ? 1u : (trace ? 10u : (host ? 500u : 2000u));
            clock_interval_to_deadline(intervalMs, kMillisecondScale, &deadline);
            IOLockSleepDeadline(gRoleLock, &gRoleWanted, deadline, THREAD_UNINT);
            if (gRoleWanted == gRoleApplied) {
                if (host && Usb3Phy::state.ready && gXhciRegs.va) {
                    const uint32_t cap = gXhciRegs.va[0] & 0xffu;
                    const volatile uint32_t *op = gXhciRegs.va + cap / 4;
                    const uint32_t p1 = op[0x400 / 4], p2 = op[0x410 / 4];
                    if (idleSuperSpeedHost(gCableDetached, p1, p2)) {
                        if (++idleSamples >= 2) {
                            gRoleWanted = kRoleDevice;
                            break;
                        }
                    } else {
                        idleSamples = 0;
                    }
                    if (gCableDetached) {
                        __atomic_store_n(&gSsGuard, 0u, __ATOMIC_RELEASE);
                        enumerationTicks = 0;
                        ssEnumerated = false;
                    } else if (Usb3Phy::state.guardEnumeration && ssEnumerated && !enumerating &&
                               ((p2 >> 5) & 15u) == 3u) {
                        (void)resumeEarlySs(gXhciRegs.va + (cap + 0x410u) / 4u);
                    }
                    if (enumerating && !gCableDetached) {
                        const uint32_t dbDelta = __atomic_load_n(&gDb1Count, __ATOMIC_RELAXED) - initialDb;
                        const uint32_t tick = ++enumerationTick;
                        const uint32_t pls = (p2 >> 5) & 15u;
                        const bool suspendEdge = pls == 3u && prevPls != 3u;
                        prevPls = pls;
                        if (Usb3Phy::state.guardEnumeration && dbDelta < kSsEnumDoneDb &&
                            resumeCount < kSsMaxResumes && suspendEdge &&
                            (!resumeCount || tick - lastResumeTick >= kSsResumeGapTicks) &&
                            resumeEarlySs(gXhciRegs.va + (cap + 0x410u) / 4u)) {
                            lastResumeTick = tick;
                            ++resumeCount;
                        }
                        if (dbDelta >= kSsEnumDoneDb) {
                            ssEnumerated = true;
                            if (tick >= kSsEnumTraceTicks) enumerationTicks = 1;
                        }
                        if (--enumerationTicks == 0) __atomic_store_n(&gSsGuard, 0u, __ATOMIC_RELEASE);
                        if (enumerationTicks || gRoleWanted != gRoleApplied) continue;
                    }
                    if (trace && !gCableDetached) {
                        if (++samples == 200 || ((p1 | p2) & 1u)) {
                            if (p2 & 1u) {
                                initialDb = __atomic_load_n(&gDb1Count, __ATOMIC_RELAXED);
                                __atomic_store_n(&gSsBlocked, 0u, __ATOMIC_RELAXED);
                                __atomic_store_n(&gSsGuard, Usb3Phy::state.guardEnumeration ? 1u : 0u, __ATOMIC_RELEASE);
                                enumerationTicks = Usb3Phy::state.guardEnumeration ? kSsEnumBudgetTicks : kSsEnumTraceTicks;
                                enumerationTick = prevPls = resumeCount = lastResumeTick = 0;
                                ssEnumerated = false;
                            }
                            samples = 200;
                        } else if (samples % 50u) {
                            continue;
                        }
                    }
                }
                IOLockUnlock(gRoleLock);
                if (host) {
                    pinUsbPortsOn();
                    if ((++telemetryTicks % 4u) == 0u) updateHostTelemetry();
                } else {
                    updateHostTelemetry();
                }
                IOLockLock(gRoleLock);
            }
        }
        const int targetRole = gRoleWanted;
        __atomic_store_n(&gSsGuard, 0u, __ATOMIC_RELEASE);
        IOLockUnlock(gRoleLock);

        if (targetRole == kRoleHost && gRoleApplied != kRoleHost) {
            gRoleApplied = enterHostMode();
            if (gRoleApplied != kRoleHost) {
                IOLockLock(gRoleLock);
                gRoleWanted = gRoleApplied;
                IOLockUnlock(gRoleLock);
            }
        } else if (targetRole == kRoleDevice && gRoleApplied == kRoleHost) {
            gOtgStage = leaveHostMode();
            if (gOtgStage == 5) {
                gRoleApplied = kRoleDevice;
            } else if (gOtgStage < 0) {
                IOLockLock(gRoleLock);
                gRoleApplied = gRoleWanted = kRoleBlocked;
                IOLockUnlock(gRoleLock);
            }
        }
        updateHostTelemetry();
    }
}

} // namespace

extern "C" void tb520fu_otg_meta_init(void) __asm__("__GLOBAL__sub_I_Tb520fuOtg.cpp");

extern "C" void tb520fu_otg_ucsi_update(int connected, int usb, int partner, uint32_t status)
{
    __atomic_store_n(&gLastUcsiStatus, status, __ATOMIC_RELEASE);
    if (gOtgMode != 1 || !gRoleLock) return;
    IOLockLock(gRoleLock);
    if (gRoleWanted == kRoleBlocked) {
        IOLockUnlock(gRoleLock);
        return;
    }
    gCableDetached = connected == 0;
    const int pwrDir = static_cast<int>((status >> 20) & 1u);
    const int nextRole = requestedRole(gRoleWanted, connected, usb, partner, pwrDir);
    if (gRoleWanted != nextRole) {
        printf("TB520FU OTG: UCSI conn=%d usb=%d pwr=%d partner=%d status=%08x -> role=%s\n",
               connected, usb, pwrDir, partner, status, nextRole == kRoleHost ? "host" : "device");
        gRoleWanted = nextRole;
        IOLockWakeup(gRoleLock, &gRoleWanted, false);
    }
    IOLockUnlock(gRoleLock);
}

extern "C" void tb520fu_otg_start(void)
{
    uint32_t mode = 1;
    (void)PE_parse_boot_argn("otg", &mode, sizeof(mode));
    if (!mode) return;
    gOtgMode = mode;
    gOtgStage = 1;

    const OSReturn loadRc = OSKextLoadKextWithIdentifier(kXhciBundle);
    const OSSymbol *sym = OSSymbol::withCString("AppleUSBXHCI");
    const OSMetaClass *xhciMeta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
    OSSafeReleaseNULL(sym);
    printf("TB520FU OTG: mode=%u AppleUSBXHCI load=%x meta=%p size=0x%x\n",
           mode, loadRc, xhciMeta, xhciMeta ? xhciMeta->getClassSize() : 0u);

    const auto allocationType = xhciAllocationType();
    if (!allocationType) { gOtgStage = -4; return; }
    if (!xhciMeta || !buildXhciVtable(xhciMeta)) { gOtgStage = -2; return; }

    static uint8_t gXhciMetaStorage[sizeof(Tb520fuXhciMetaClass)] __attribute__((aligned(16)));
    extern kmod_info_t g_kernel_kmod_info;
    void *h = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (h) {
        gXhciMeta = new (gXhciMetaStorage) Tb520fuXhciMetaClass(xhciMeta, allocationType);
        if (OSMetaClass::postModLoad(h) != kOSReturnSuccess) { gOtgStage = -3; return; }
    }

    if (IOService *res = IOService::getResourceService()) {
        gStatusSvc = OSTypeAlloc(Tb520fuOtgStatus);
        if (gStatusSvc && gStatusSvc->init() && gStatusSvc->attach(res)) {
            gStatusSvc->setName("Tb520fuOtgStatus");
            gStatusSvc->registerService();
        } else {
            OSSafeReleaseNULL(gStatusSvc);
        }
    }

    gRoleLock = IOLockAlloc();
    registerUsb3Control();
    gOtgStage = 5;
    updateHostTelemetry();

    thread_t th = nullptr;
    gOtgIrqLock = IOSimpleLockAlloc();
    if (gRoleLock && gOtgIrqLock && kernel_thread_start(otgWorker, nullptr, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
        thread_t irqTh = nullptr;
        if (kernel_thread_start(secondaryIrqWorker, nullptr, &irqTh) == KERN_SUCCESS) {
            thread_deallocate(irqTh);
        }
        printf("TB520FU OTG: role manager started (mode=%u)\n", mode);
    }
}
