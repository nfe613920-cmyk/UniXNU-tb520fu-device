// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lenovo TB520FU (lapis, SM8650) Live 3-Camera Continuous Streaming Engine
//
// Drives GC13A0 (Rear Main, 4-lane CSIPHY4, GT9772B VCM AF), GC13A2 (Front, 4-lane CSIPHY0),
// and SC202CS (Rear Macro, 1-lane CSIPHY1) through WL2868C PMIC, SM8650 CAM_CC/IFE-Lite0,
// and Stage-1 4K scatter-gather Apps SMMU ping-pong buffers into Tb520fuVirtualUvc.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>

#include "ArmSmmu4K.h"
#include "ArmSmmu4KProgram.h"
#include "LapisSmmu.h"
#include "../LapisQup1.h"
#include "../Tb520fuA750/QcomRpmh.h"
#include "../Tb520fuIris/Sm8550AppsSmmu.h"
#include "BoardPolicy.h"
#include "Cci.h"
#include "Rails.h"
#include "Raw10.h"
#include "Sensor.h"
#include "Tb520fuIsp.h"
#include "Tb520fuStream.h"
#include "StreamDrain.h"

extern "C" {
IOLock  *lapis_apps_smmu_lock(void);
IOLock  *lapis_rpmh_tcs2_lock(void);
uint32_t tb710fu_rpmh_irq_update(uintptr_t, uint32_t, uint32_t);
unsigned lapis_gpu_mx_plus_one(void);
unsigned lapis_iris_arc_pair(void);
}

namespace {
using namespace lapis_camera;

#include "LapisTables.inc"
constexpr const Profile *kProfiles[kLapisCamCount] = {&p0, &p1, &p2};

constexpr uint64_t kGccBase      = 0x00126000ULL;
constexpr uint64_t kCamCcBase    = 0x0ade0000ULL;
constexpr uint64_t kCpasBase     = 0x0ac13000ULL;
constexpr uint64_t kCci0Base     = 0x0ac15000ULL;
constexpr uint64_t kCci1Base     = 0x0ac16000ULL;
constexpr uint64_t kIfeLite0Base = 0x0accb000ULL; // CSID-Lite0 (+0x0000) + VFE-Lite0 (+0x1000)
constexpr uint64_t kCsiphyBase   = 0x0ace4000ULL; // 0x2000 stride per PHY
constexpr uint64_t kTlmmBase     = 0x0f100000ULL;
constexpr uint64_t kRscBase      = 0x17a20000ULL;
constexpr uint64_t kCmdDbBase    = 0x81c60000ULL;
constexpr uint32_t kCmdDbSize    = 0x00020000u;

constexpr uint32_t kTitanGdsc    = 0x132bcu;
constexpr uint32_t kPowerOnBit   = 1u << 31;

constexpr uint64_t kIovaSlot0    = 0x00200000ULL;
constexpr uint64_t kIovaSlot1    = 0x00800000ULL;
constexpr uint32_t kSlotBytes    = 0x003f0000u; // 4,128,768 B (252 x 16 KiB pages >= 4,118,528 B)
constexpr uint32_t kTableBytes   = 0x00008000u; // 32 KiB (8 x 4K pages; needs 6 pages for 2 slots)
constexpr uint32_t kMaxRanges    = 600u;

struct Win {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *va = nullptr;
    uint32_t size = 0;
};

static inline void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }

static bool winMap(Win &w, uint64_t pa, uint32_t bytes)
{
    if (w.va) return true;
    auto *dev = IODeviceMemory::withRange(pa, bytes);
    if (!dev) return false;
    auto *m = dev->map(kIOMapAnywhere | kIOMapInhibitCache);
    dev->release();
    if (!m) return false;
    auto *p = reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress());
    if (!p || m->getLength() < bytes) { m->release(); return false; }
    w.map = m;
    w.va = p;
    w.size = bytes;
    return true;
}

static void winUnmap(Win &w)
{
    if (w.map) { w.map->release(); w.map = nullptr; }
    w.va = nullptr;
    w.size = 0;
}

static inline uint32_t rd32(const Win &w, uint32_t off)
{
    if (!w.va || off + 4u > w.size) return ~0u;
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(w.va + off);
    barrier();
    return v;
}

static inline void wr32(const Win &w, uint32_t off, uint32_t v)
{
    if (!w.va || off + 4u > w.size) return;
    *reinterpret_cast<volatile uint32_t *>(w.va + off) = v;
    barrier();
}

static inline void upd32(const Win &w, uint32_t off, uint32_t mask, uint32_t val)
{
    wr32(w, off, (rd32(w, off) & ~mask) | (val & mask));
}

static inline uint64_t rd64(const Win &w, uint32_t off)
{
    if (!w.va || off + 8u > w.size) return ~0ull;
    uint64_t v = *reinterpret_cast<volatile uint64_t *>(w.va + off);
    barrier();
    return v;
}

static inline void wr64(const Win &w, uint32_t off, uint64_t v)
{
    if (!w.va || off + 8u > w.size) return;
    *reinterpret_cast<volatile uint64_t *>(w.va + off) = v;
    barrier();
}

static bool poll32(const Win &w, uint32_t off, uint32_t mask, uint32_t want, unsigned tries = 2000u)
{
    for (unsigned i = 0; i < tries; ++i) {
        if ((rd32(w, off) & mask) == want) return true;
        IODelay(10);
    }
    return false;
}

static void cacheClean(void *va, uint32_t bytes)
{
    uintptr_t p = uintptr_t(va) & ~63ull;
    uintptr_t end = (uintptr_t(va) + bytes + 63ull) & ~63ull;
    for (; p < end; p += 64) __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    barrier();
}

static void cacheInvalidate(void *va, uint32_t bytes)
{
    uintptr_t p = uintptr_t(va) & ~63ull;
    uintptr_t end = (uintptr_t(va) + bytes + 63ull) & ~63ull;
    for (; p < end; p += 64) __asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
    barrier();
}

constexpr uint32_t kGpioNums[12] = {
    5, 7, 15, 100, 101, 103, 109, 113, 114, 115, 116, 117
};

struct StreamState {
    IOLock *lock = nullptr;
    uint32_t stage = 0;
    int32_t  lastErr = 0;
    bool     present[kLapisCamCount]{};
    uint16_t chipId[kLapisCamCount]{};
    uint16_t moduleId[kLapisCamCount]{};

    // RPMh cmd-db addresses
    bool     cmdDbOk = false;
    uint32_t addrMxc = 0, addrMmcx = 0, addrMx = 0, addrMm1 = 0, addrMm0 = 0, addrLdoi2 = 0;
    uint32_t minMxc = 0, minMmcx = 0, minMx = 0;
    uint32_t savedIdle[5]{};
    bool     rpmhVoted = false;

    // Permanent MMIO windows
    Win gcc, camcc, cpas, cci[2], ife, phy[6], rsc, smmu;
    Win gpioPin[12];
    Win gpio118;

    // WL2868C PMIC rail tracker
    Rails rails;
    bool  pmicOn = false;

    // Stage-1 4K scatter-gather SMMU ping-pong buffers
    IOBufferMemoryDescriptor *tableDesc = nullptr;
    uint64_t *tableVa = nullptr;
    uint64_t  tablePa = 0;
    IOBufferMemoryDescriptor *slotDesc[2]{};
    uint8_t  *slotVa[2]{};
    uint64_t  slotIova[2]{kIovaSlot0, kIovaSlot1};
    bool      smmuMapped = false;
    bool      smmuBankSaved = false;
    sm8550_apps_smmu_domain smmuDom{};
    uint32_t  smmuCbOff = 0;
    uint32_t  smmuOldActlr = 0;
    ArmSmmu4KContextConfig smmuCtx{};
    ArmSmmu4KConfig  smmuCfg{};
    ArmSmmu4KResult  smmuRes{};

    // Active stream state
    bool     streamActive = false;
    bool     quarantine = false;
    uint32_t drainAddr = 0, drains = 0;
    uint32_t streamCam = 0;
    uint32_t streamW = 0, streamH = 0, streamStride = 0, streamBytes = 0;
    uint32_t streamSeq = 0;
    uint32_t streamReadySlot = 0;
    uint32_t streamFramesOk = 0;
    uint32_t streamSofCnt = 0;
    uint32_t streamBdCnt = 0;
    bool     streamStopReq = false;
    bool     streamThreadExited = true;
    uint32_t savedTitan = 0;
    uint32_t touchedPower = 0;

    // ISP + AE/AWB + VCM AF
    lapis_isp::AeAwbState isp{};
    int32_t  orientMask = 0;
    bool     vcmPresent = false;
    int      focusDac = 0; // Last successful command, independent of the AF target.
    unsigned parks = 0, parkErrors = 0;
    int32_t  focusPos = 420;
    int32_t  afMode = 1; // 0=manual, 1=auto
    uint32_t afState = 0; // 0=idle, 1=coarse, 2=fine, 3=locked
    int32_t  afSweepPos = 120;
    int32_t  afBestPos = 420;
    uint32_t afBestSharp = 0;
    uint32_t afLastSharp = 0;
    uint32_t macroSharp = 0;
    uint32_t afSkipFrames = 0;

    // Snapshot self-test buffer
    uint8_t *snapYuy2 = nullptr;
    uint32_t snapBytes = 0;
};

static StreamState gS;
static uint32_t gBootStarted;

static Win *gpioWin(uint32_t pin)
{
    if (pin == 118u) return &gS.gpio118;
    for (unsigned i = 0; i < 12u; ++i)
        if (kGpioNums[i] == pin) return &gS.gpioPin[i];
    return nullptr;
}

static bool mapAllWindows()
{
    if (!winMap(gS.gcc, kGccBase, 0x1000u)) return false;
    if (!winMap(gS.camcc, kCamCcBase, 0x20000u)) return false;
    if (!winMap(gS.cpas, kCpasBase, 0x1000u)) return false;
    if (!winMap(gS.cci[0], kCci0Base, 0x1000u)) return false;
    if (!winMap(gS.cci[1], kCci1Base, 0x1000u)) return false;
    if (!winMap(gS.ife, kIfeLite0Base, 0x2000u)) return false;
    if (!winMap(gS.rsc, kRscBase, 0x10000u)) return false;
    if (!winMap(gS.smmu, SM8550_APPS_SMMU_BASE, SM8550_APPS_SMMU_SIZE)) return false;
    constexpr uint32_t phys[] = {0u, 1u, 4u};
    for (uint32_t p : phys) {
        if (!winMap(gS.phy[p], kCsiphyBase + uint64_t(p) * 0x2000ULL, 0x2000u)) return false;
    }
    for (unsigned i = 0; i < 12u; ++i) {
        if (!winMap(gS.gpioPin[i], kTlmmBase + uint64_t(kGpioNums[i]) * 0x1000ULL, 0x1000u))
            return false;
    }
    if (!winMap(gS.gpio118, kTlmmBase + 118ULL * 0x1000ULL, 0x1000u)) return false;
    return true;
}

// ============================================================================
// RPMh cmd-db + TCS2 active voting (safe with GPU & Iris33)
// ============================================================================
static bool loadCmdDb()
{
    if (gS.cmdDbOk) return true;
    Win dbw;
    if (!winMap(dbw, kCmdDbBase, kCmdDbSize)) return false;
    auto *copy = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    bool ok = false;
    if (copy) {
        for (uint32_t i = 0; i < kCmdDbSize; i += 4u) {
            uint32_t w = rd32(dbw, i);
            memcpy(copy + i, &w, 4u);
        }
        QcomRpmhResource r[6]{};
        const char *names[6] = {"mxc.lvl", "mmcx.lvl", "mx.lvl", "MM1", "MM0", "ldoi2"};
        ok = true;
        for (unsigned i = 0; i < 6u; ++i) {
            if (qcom_cmd_db_find(copy, kCmdDbSize, names[i], &r[i]) != 0 || !r[i].address) {
                ok = false; break;
            }
        }
        if (ok) {
            ok = (qcom_rpmh_level_index(&r[0], 256, &gS.minMxc) == 0) &&
                 (qcom_rpmh_level_index(&r[1], 256, &gS.minMmcx) == 0) &&
                 (qcom_rpmh_level_index(&r[2], 256, &gS.minMx) == 0);
        }
        if (ok) {
            gS.addrMxc   = r[0].address;
            gS.addrMmcx  = r[1].address;
            gS.addrMx    = r[2].address;
            gS.addrMm1   = r[3].address;
            gS.addrMm0   = r[4].address;
            gS.addrLdoi2 = r[5].address;
        }
        IOFreeData(copy, kCmdDbSize);
    }
    winUnmap(dbw);
    gS.cmdDbOk = ok;
    return ok;
}

static bool rpmhSend(const uint32_t *addrs, const uint32_t *vals, unsigned n)
{
    auto *l = lapis_rpmh_tcs2_lock();
    if (!l) return false;
    IOLockLock(l);
    bool ok = false;
    const uint32_t ver = rd32(gS.rsc, 0u);
    if (ver == 0x30200u) {
        const auto lay = qcom_rsc_layout(ver);
        constexpr uint32_t tcs = 0xd00u, bit = 4u;
        const uint32_t own = tcs + 2u * lay.tcs_stride;
        const uint32_t wait = rd32(gS.rsc, own + lay.wait_for_cmpl);
        if (wait != ~0u && !(rd32(gS.rsc, tcs + lay.irq_status) & bit) &&
            rd32(gS.rsc, own + lay.status) == 1u &&
            !rd32(gS.rsc, own + lay.control) && !rd32(gS.rsc, own + lay.cmd_enable)) {
            QcomRpmhWrite ops[24];
            unsigned len = qcom_rpmh_active_request(&lay, 2, addrs, vals, n, ops, 24);
            uint32_t before = len ? tb710fu_rpmh_irq_update(uintptr_t(gS.rsc.va + tcs), bit, bit) : ~0u;
            if (before != ~0u) {
                for (unsigned i = 0; i < len; ++i) wr32(gS.rsc, tcs + ops[i].offset, ops[i].value);
                ok = poll32(gS.rsc, tcs + lay.irq_status, bit, bit) &&
                     poll32(gS.rsc, own + lay.status, ~0u, 1u);
                for (unsigned i = 0; i < n && ok; ++i)
                    ok = (rd32(gS.rsc, own + 0x40u + i * lay.cmd_stride) & 0x10100u) == 0x10100u;
                if (rd32(gS.rsc, own + lay.status) == 1u) {
                    wr32(gS.rsc, own + lay.control, 1u << 16);
                    len = qcom_rpmh_finish(&lay, 2, ops, 24);
                    for (unsigned i = 0; i < len; ++i) wr32(gS.rsc, tcs + ops[i].offset, ops[i].value);
                    wr32(gS.rsc, own + lay.wait_for_cmpl, wait);
                } else {
                    ok = false;
                }
                if (tb710fu_rpmh_irq_update(uintptr_t(gS.rsc.va + tcs), bit, before) == ~0u)
                    ok = false;
            }
        }
    }
    IOLockUnlock(l);
    return ok;
}

static bool rpmhCameraPower(bool on)
{
    if (!loadCmdDb()) return false;
    const uint32_t addrs[5] = {gS.addrMxc, gS.addrMmcx, gS.addrMx, gS.addrMm1, gS.addrMm0};
    if (on) {
        if (gS.rpmhVoted) return true;
        // Coordinate with GPU mx.lvl and Iris33 mxc/mmcx; never undervolt active peers.
        const unsigned gpuMxPlus1 = lapis_gpu_mx_plus_one();
        const unsigned irisPair   = lapis_iris_arc_pair();
        const uint32_t gpuMx   = (gpuMxPlus1 > 0 && gpuMxPlus1 <= 16) ? (gpuMxPlus1 - 1u) : 0u;
        const uint32_t irisMxc = ((irisPair & 0xfffff0f0u) == 0x10000u) ? (irisPair & 0xffu) : 0u;
        const uint32_t irisMmcx= ((irisPair & 0xfffff0f0u) == 0x10000u) ? ((irisPair >> 8) & 0xffu) : 0u;

        uint32_t act[5];
        act[0] = irisMxc  > gS.minMxc  ? irisMxc  : gS.minMxc;
        act[1] = irisMmcx > gS.minMmcx ? irisMmcx : gS.minMmcx;
        act[2] = gpuMx    > gS.minMx   ? gpuMx    : gS.minMx;
        act[3] = 0x60080020u; // MM1 nominal BW
        act[4] = 0x60080020u; // MM0 nominal BW (shared with SM8650 DPU/MDSS!)

        if (!rpmhSend(addrs, act, 3u) || !rpmhSend(addrs + 3, act + 3, 2u)) return false;
        gS.rpmhVoted = true;
        return true;
    }
    // IMPORTANT: Never zero mxc/mmcx/MM0/MM1 back to 0! SM8650 DPU direct scanout
    // (VIG0/MDSS) shares mmcx & MM0 with camera/Iris; zeroing them collapses DPU
    // scanout (black screen with backlight). Camera-exclusive power (WL2868C LDOs,
    // LDOI2, MCLKs, CAM_CC gates, Titan GDSC) are all turned OFF in camFabricDown().
    return true;
}

static bool setLdoi2(bool on)
{
    if (!gS.addrLdoi2) return false;
    if (on) {
        const uint32_t a[3] = {gS.addrLdoi2 + 8u, gS.addrLdoi2, gS.addrLdoi2 + 4u};
        const uint32_t v[3] = {7u, 880u, 1u};
        return rpmhSend(a, v, 3u);
    }
    const uint32_t a[1] = {gS.addrLdoi2 + 4u};
    const uint32_t v[1] = {0u};
    return rpmhSend(a, v, 1u);
}

// ============================================================================
// WL2868C PMIC on QUP1 SE6 (0x2f), shared lock with PS5169 OTG
// ============================================================================
struct PmicBus : lapis_qup::Bus {
    bool read(uint8_t reg, uint8_t &val) {
        return master.writeRead(0x2f, &reg, 1, &val, 1) == lapis_i2c::I2c::ok;
    }
    bool writeChecked(uint8_t reg, uint8_t val) {
        uint8_t msg[2] = {reg, val}, confirm = 0;
        return master.write(0x2f, msg, 2) == lapis_i2c::I2c::ok &&
               read(reg, confirm) && confirm == val;
    }
};

template<class Fn> static bool withPmic(Fn fn)
{
    auto *l = lapis_qup::lock();
    if (!l) return false;
    IOLockLock(l);
    bool ok = false;
    {
        PmicBus bus;
        ok = bus.open(0) && fn(bus);
    }
    IOLockUnlock(l);
    return ok;
}

static bool pmicIdentify() { return withPmic([](PmicBus &b) { return gS.rails.identify(b); }); }
static bool pmicSetLdo(unsigned rail, bool on) { return withPmic([rail, on](PmicBus &b) { return gS.rails.set(b, rail, on); }); }

// ============================================================================
// TLMM GPIO + CAM_CC clocks
// ============================================================================
static void setGpioOut(uint32_t pin, bool high)
{
    Win *w = gpioWin(pin);
    if (!w || !w->va) return;
    const uint32_t egpio = (pin == 7u) ? 0x1000u : 0u;
    upd32(*w, 4u, 2u, high ? 2u : 0u);
    upd32(*w, 0u, 0x3ffu | egpio, 0x200u | egpio);
}

static void setMclkPin(uint32_t mclkIdx, bool on)
{
    Win *w = gpioWin(100u + mclkIdx);
    if (!w || !w->va) return;
    upd32(*w, 0u, 0x3ffu, on ? 4u : 5u);
}

static void setCciPins(const Profile &p)
{
    const uint32_t sda = 113u + 4u * p.cci + 2u * p.master;
    if (Win *w = gpioWin(sda))     upd32(*w, 0u, 0x3ffu, 7u);
    if (Win *w = gpioWin(sda + 1)) upd32(*w, 0u, 0x3ffu, 7u);
}

static bool rcgSet(uint32_t off, uint32_t cfg)
{
    upd32(gS.camcc, off, 2u, 2u);
    poll32(gS.camcc, off, kPowerOnBit, 0u, 500u);
    upd32(gS.camcc, off + 4u, 0x10371fu, cfg);
    upd32(gS.camcc, off, 1u, 1u);
    bool ok = poll32(gS.camcc, off, 1u, 0u, 500u);
    upd32(gS.camcc, off, 2u, 0u);
    return ok;
}

static bool cbcrSet(uint32_t off, bool on)
{
    upd32(gS.camcc, off, 1u, on ? 1u : 0u);
    if (!on) return true;
    if (off == 0x132d0u) {
        // SM8650 cam_cc_core_ahb_clk is BRANCH_HALT_DELAY
        IODelay(10);
        return true;
    }
    return poll32(gS.camcc, off, kPowerOnBit | 1u, 1u, 2000u);
}

static bool enableCamPll0()
{
    uint32_t mode = rd32(gS.camcc, 0u);
    if ((mode & 0x80000001u) == 0x80000001u && (rd32(gS.camcc, 4u) & 1u)) return true;
    constexpr uint32_t init[][2] = {
        {16, 0x4444003eu}, {20, 0x8000u}, {32, 0x20485699u}, {36, 0x182261u},
        {40, 0x82aa299cu}, {44, 0u}, {48, 3u}, {52, 0x9000u}, {56, 0x34u},
        {24, 0x8400u}, {28, 5u}
    };
    upd32(gS.camcc, 0u, 5u, 0u);
    wr32(gS.camcc, 4u, 0u);
    for (auto &r : init) wr32(gS.camcc, r[0], r[1]);
    upd32(gS.camcc, 0u, 4u, 4u);
    wr32(gS.camcc, 4u, 1u);
    if (!poll32(gS.camcc, 0u, kPowerOnBit, kPowerOnBit)) return false;
    upd32(gS.camcc, 24u, 7u, 7u);
    upd32(gS.camcc, 0u, 1u, 1u);
    return (rd32(gS.camcc, 0u) & 0x80000001u) == 0x80000001u;
}

static bool setMclk(unsigned idx, bool on)
{
    const uint32_t root = 0x15000u + 0x1cu * idx;
    const uint32_t gate = root + 0x18u;
    if (!on) {
        upd32(gS.camcc, gate, 1u, 0u);
        (void)poll32(gS.camcc, gate, 1u, 0u, 500u);
        setMclkPin(idx, false);
        return true;
    }
    if (!rcgSet(root, 1u)) return false; // BI_TCXO 19.2 MHz
    setMclkPin(idx, true);
    return cbcrSet(gate, true);
}

static bool camFabricUp(const Profile &p, bool withReceiver)
{
    if (!rpmhCameraPower(true)) { gS.lastErr = -10; return false; }

    // GCC camera branches
    constexpr uint32_t gccBranches[] = {4u, 0x28u, 8u, 12u, 16u, 0x1cu};
    for (auto off : gccBranches) upd32(gS.gcc, off, (off == 4u || off == 0x28u) ? 1u : 3u, 1u);
    IODelay(100);
    if (!cbcrSet(0x132ecu, true) || !rcgSet(0x132d4u, 1u)) { gS.lastErr = -11; return false; }
    constexpr uint32_t shiftClks[] = {0x1330cu, 0x13314u, 0x13318u, 0x132b8u};
    for (uint32_t off : shiftClks)
        upd32(gS.camcc, off, 1u, 1u);

    // Titan GDSC on
    gS.savedTitan = rd32(gS.camcc, kTitanGdsc);
    upd32(gS.camcc, kTitanGdsc, 0x801u, 0x800u);
    if (!poll32(gS.camcc, kTitanGdsc, kPowerOnBit, kPowerOnBit)) { gS.lastErr = -12; return false; }

    if (!enableCamPll0()) { gS.lastErr = -13; return false; }
    const uint32_t srcs[][2] = {
        {0x10034u, 0x20eu}, {0x10018u, 0x203u}, {0x1325cu, 0x203u},
        {0x131a4u, 0x301u}, {0x131ccu + p.cci * 28u, 0x21fu}
    };
    for (auto &s : srcs) if (!rcgSet(s[0], s[1])) { gS.lastErr = -14; return false; }
    constexpr uint32_t gates[] = {
        0x13220u, 0x132d0u, 0x1322cu, 0x13294u, 0x13290u, 0x13274u, 0x13284u, 0x131c8u, 0x131bcu
    };
    for (auto g : gates) if (!cbcrSet(g, true)) { gS.lastErr = -15; return false; }
    if (!cbcrSet(0x131e4u + p.cci * 28u, true)) { gS.lastErr = -16; return false; }

    // CPAS Q-channel handshake
    wr32(gS.cpas, 0x5cu, 1u);
    if (!poll32(gS.cpas, 0x60u, 3u, 1u)) { gS.lastErr = -17; return false; }

    if (withReceiver) {
        if (!setLdoi2(true)) { gS.lastErr = -18; return false; }
        IOSleep(2);
        if (p.phy == 4u) upd32(gS.cpas, 0x1e0u, 0x101u, 0u);
        const uint32_t timer = p.phy ? (0x150e4u + p.phy * 32u) : 0x150e0u;
        const uint32_t rRoots[] = {0x13238u, 0x1104cu, timer, 0x13000u, 0x13028u};
        for (auto r : rRoots) if (!rcgSet(r, 0x105u)) { gS.lastErr = -19; return false; }
        const uint32_t rGates[] = {0x13250u, timer + 24u, timer + 28u, 0x13050u, 0x13024u, 0x13040u, 0x1304cu, 0x13018u};
        for (auto g : rGates) if (!cbcrSet(g, true)) { gS.lastErr = -20; return false; }
    }
    return true;
}

static void camFabricDown(const Profile &p, bool withReceiver)
{
    if (withReceiver) {
        const uint32_t timer = p.phy ? (0x150e4u + p.phy * 32u) : 0x150e0u;
        const uint32_t rGates[] = {0x13018u, 0x1304cu, 0x13040u, 0x13024u, 0x13050u, timer + 28u, timer + 24u, 0x13250u};
        for (auto g : rGates) cbcrSet(g, false);
        (void)setLdoi2(false);
        IOSleep(2);
    }
    wr32(gS.cpas, 0x5cu, 0u);
    (void)poll32(gS.cpas, 0x60u, 3u, 0u, 500u);
    cbcrSet(0x131e4u + p.cci * 28u, false);
    constexpr uint32_t gates[] = {0x131bcu, 0x131c8u, 0x13284u, 0x13274u, 0x13290u, 0x13294u, 0x1322cu, 0x132d0u, 0x13220u};
    for (auto g : gates) cbcrSet(g, false);
    upd32(gS.camcc, kTitanGdsc, 1u, 1u);
    (void)poll32(gS.camcc, kTitanGdsc, kPowerOnBit, 0u, 1000u);
    upd32(gS.camcc, kTitanGdsc, 0x800u, gS.savedTitan);
    (void)rpmhCameraPower(false);
}

// ============================================================================
// CCI0/CCI1 helpers (16-bit sensor regs + 8-bit GT9772B VCM regs)
// ============================================================================
static bool cciInitMaster(unsigned cciIdx, unsigned master)
{
    Win &w = gS.cci[cciIdx];
    wr32(w, 0xc04u, 0x7fff7ff7u);
    wr32(w, 0xc10u, 0xdd0000u);
    wr32(w, 0xc08u, ~0u);
    wr32(w, 0xc14u, ~0u);
    wr32(w, 0xc00u, 1u);
    wr32(w, 4u, 0xf73f3f7u);
    if (!poll32(w, 0xc0cu, 0x1000000u, 0x1000000u)) return false;
    wr32(w, 0xc08u, 0x1000000u);
    wr32(w, 0xc00u, 1u);
    const uint32_t base = 0x100u + master * 0x100u;
    wr32(w, base + 0u,  0x260038u);
    wr32(w, base + 4u,  0x280028u);
    wr32(w, base + 8u,  0x160023u);
    wr32(w, base + 12u, 0x3eu);
    wr32(w, base + 16u, 0x163u);
    return true;
}

static bool cciRawXfer(unsigned cciIdx, unsigned master, uint8_t sid, uint32_t cmdWord, uint8_t *rxOut, unsigned rxLen)
{
    Win &w = gS.cci[cciIdx];
    const unsigned q = master * 2u + (rxLen ? 1u : 0u);
    const uint32_t fifo = 0x300u + q * 0x100u;
    const uint32_t rx   = 0x118u + master * 0x100u;
    const uint32_t done = (rxLen ? 1u : 16u) << (master * 12u);
    const uint32_t errs = master ? 0x60ee6000u : 0x18000ee6u;

    wr32(w, 0xc08u, done | errs);
    wr32(w, 0xc00u, 1u);
    wr32(w, fifo + 16u, 6u); // LOCK
    wr32(w, fifo + 16u, 1u | (uint32_t(sid) << 4) | (3u << 16));
    wr32(w, fifo + 16u, cmdWord);
    wr32(w, fifo + 16u, rxLen ? (10u | (rxLen << 4)) : 0x308u);
    wr32(w, fifo + 16u, 7u); // UNLOCK
    wr32(w, fifo, 5u);
    wr32(w, 8u, 1u << q);

    for (unsigned attempt = 0; attempt < 5000u; ++attempt) {
        const uint32_t st = rd32(w, 0xc0cu) & (done | errs);
        if (!st) { IODelay(10); continue; }
        wr32(w, 0xc08u, st);
        wr32(w, 0xc00u, 1u);
        if (st & errs) {
            wr32(w, 0x0cu, 1u << master);
            IODelay(200);
            wr32(w, 4u, master ? 0x3f001u : 0x3f1u);
            IODelay(200);
            wr32(w, 0xc08u, ~0u);
            wr32(w, 0xc00u, 1u);
            return false;
        }
        if (rxLen) {
            if (rd32(w, rx + 4u) < 1u) return false;
            const uint32_t word = rd32(w, rx);
            for (unsigned i = 0; i < rxLen; ++i)
                rxOut[i] = uint8_t(word >> (8u + i * 8u));
        }
        return true;
    }
    return false;
}

static bool cciRead16(unsigned cciIdx, unsigned master, uint8_t sid, uint16_t reg, uint8_t *out, unsigned n)
{
    const uint32_t addr = (reg & 0xff00u) | ((reg & 0xffu) << 16);
    return cciRawXfer(cciIdx, master, sid, addr | 0x2bu, out, n);
}

static bool cciWrite16(unsigned cciIdx, unsigned master, uint8_t sid, uint16_t reg, uint8_t val)
{
    const uint32_t addr = (reg & 0xff00u) | ((reg & 0xffu) << 16);
    return cciRawXfer(cciIdx, master, sid, addr | 0x39u | (uint32_t(val) << 24), nullptr, 0);
}

static bool cciWrite8(unsigned cciIdx, unsigned master, uint8_t sid, uint8_t reg, uint8_t val)
{
    return cciRawXfer(cciIdx, master, sid, 0x29u | (uint32_t(reg) << 8) | (uint32_t(val) << 16), nullptr, 0);
}

static bool cciWrite8_16(unsigned cciIdx, unsigned master, uint8_t sid, uint8_t reg, uint16_t val)
{
    return cciRawXfer(cciIdx, master, sid,
        0x39u | (uint32_t(reg) << 8) | (uint32_t((val >> 8) & 0xffu) << 16) | (uint32_t(val & 0xffu) << 24),
        nullptr, 0);
}

static bool cciWriteTable(const Profile &p, Span<Write> table)
{
    for (auto w : table) {
        if (!cciWrite16(p.cci, p.master, p.sid, w.reg, w.value)) return false;
        if (w.us >= 1000u) IOSleep(w.us / 1000u);
        if (w.us % 1000u) IODelay(w.us % 1000u);
    }
    return true;
}

// ============================================================================
// Sensor power up/down + AE + GT9772B VCM AF
// ============================================================================
static bool sensorPowerStep(const Profile &p, Power s, bool on)
{
    if (s.kind == 0u) return setMclk(p.mclk, on && s.value != 0u);
    if (s.kind == 8u) { setGpioOut(p.reset, on && s.value != 0u); return true; }
    if (s.kind >= 13u && s.kind <= 19u) return pmicSetLdo(s.kind - 12u, on);
    return false;
}

static bool sensorPowerUp(const Profile &p)
{
    setCciPins(p);
    setGpioOut(p.reset, false);
    if (!cciInitMaster(p.cci, p.master)) return false;
    setGpioOut(5u, true);
    gS.pmicOn = true;
    IOSleep(20);
    if (!pmicIdentify()) return false;
    gS.touchedPower = 0;
    for (auto s : p.up) {
        gS.touchedPower |= 1u << s.kind;
        if (!sensorPowerStep(p, s, true)) return false;
        if (s.ms) IOSleep(s.ms);
    }
    return true;
}

static void sensorPowerDown(const Profile &p)
{
    for (auto s : p.down) {
        if (!(gS.touchedPower & (1u << s.kind))) continue;
        (void)sensorPowerStep(p, s, false);
        gS.touchedPower &= ~(1u << s.kind);
        if (s.ms) IOSleep(s.ms);
    }
    if (gS.pmicOn) {
        setGpioOut(5u, false);
        gS.pmicOn = false;
    }
}

static void applySensorAe(const Profile &p, uint32_t expLines, uint32_t gainX1024)
{
    if (p.slot == kLapisCamRear) {
        // GC13A0: 16-bit exposure @ 0x0202..0x0203, 16-bit analogue gain @ 0x0204..0x0205 (1024=1x..16384=16x)
        if (expLines < 4u) expLines = 4u;
        if (expLines > 3200u) expLines = 3200u;
        if (gainX1024 < 1024u) gainX1024 = 1024u;
        if (gainX1024 > 16384u) gainX1024 = 16384u;
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0202u, uint8_t((expLines >> 8) & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0203u, uint8_t(expLines & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0204u, uint8_t((gainX1024 >> 8) & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0205u, uint8_t(gainX1024 & 0xffu));
    } else if (p.slot == kLapisCamFront) {
        // GC13A2: 16-bit exposure @ 0x0202..0x0203, 24-bit gain @ 0x0204..0x0206 as (gain << 3) & 0xfffff8
        if (expLines < 4u) expLines = 4u;
        if (expLines > 3200u) expLines = 3200u;
        if (gainX1024 < 1024u) gainX1024 = 1024u;
        if (gainX1024 > 8192u) gainX1024 = 8192u;
        const uint32_t g24 = (gainX1024 << 3) & 0xfffff8u;
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0104u, 0x01u);
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0202u, uint8_t((expLines >> 8) & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0203u, uint8_t(expLines & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0204u, uint8_t((g24 >> 16) & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0205u, uint8_t((g24 >> 8) & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0206u, uint8_t(g24 & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x0104u, 0x00u);
    } else if (p.slot == kLapisCamMacro) {
        // SC202CS: exposure 0x3e00..0x3e02, coarse gain 0x3e09, fine gain 0x3e07
        if (expLines < 4u) expLines = 4u;
        if (expLines > lapis_isp::kMacroMaxExposure) expLines = lapis_isp::kMacroMaxExposure;
        const auto gr = lapis_isp::encodeSc202csGain(gainX1024);
        (void)cciWrite16(p.cci, p.master, p.sid, 0x3e00u, uint8_t((expLines >> 12) & 0x0fu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x3e01u, uint8_t((expLines >> 4) & 0xffu));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x3e02u, uint8_t((expLines & 0x0fu) << 4));
        (void)cciWrite16(p.cci, p.master, p.sid, 0x3e09u, gr.coarse);
        (void)cciWrite16(p.cci, p.master, p.sid, 0x3e07u, gr.fine);
    }
}

static void initGt9772bFocus(int32_t pos)
{
    if (pos < 0) pos = 0;
    if (pos > 1023) pos = 1023;
    // GT9772B @ 0x0c on CCI0 Master 0 (tb520fu-linux dw9768.c gt9772b_sensormodule_init)
    bool ok = cciWrite8(0u, 0u, 0x0cu, 0x0bu, 0x53u);
    if (ok) {
        IOSleep(1);
        ok = cciWrite8(0u, 0u, 0x0cu, 0x02u, 0x02u) &&
             cciWrite8(0u, 0u, 0x0cu, 0x06u, 0x00u) &&
             cciWrite8(0u, 0u, 0x0cu, 0x07u, 0x7cu) &&
             cciWrite8_16(0u, 0u, 0x0cu, 0x03u, uint16_t(pos));
    }
    if (ok) gS.focusDac = pos;
    gS.vcmPresent = ok;
}

static void stepGt9772bFocus(int32_t *cur, int32_t target)
{
    if (target < 0) target = 0;
    if (target > 1023) target = 1023;
    int32_t pos = *cur;
    while (pos != target) {
        int32_t d = target - pos;
        if (d > 64) d = 64;
        else if (d < -64) d = -64;
        pos += d;
        if (!cciWrite8_16(0u, 0u, 0x0cu, 0x03u, uint16_t(pos))) return;
        *cur = pos;
        if (pos != target) IODelay(2000);
    }
}

static void startRearAfCoarse()
{
    gS.afState = 1u;
    gS.afSweepPos = 160;
    gS.afBestPos = 420;
    gS.afBestSharp = 0;
    gS.afSkipFrames = 2u;
    __atomic_store_n(&gS.focusPos, gS.afSweepPos, __ATOMIC_RELAXED);
}

static void updateRearAfFromYuy2(const uint8_t *yuy2)
{
    if (!gS.vcmPresent || __atomic_load_n(&gS.afMode, __ATOMIC_RELAXED) == 0) return;
    const uint32_t sharp = lapis_isp::yuy2CenterSharpness(yuy2);
    gS.afLastSharp = sharp;
    if (gS.afState == 0u || gS.afState == 3u) return;
    if (gS.afSkipFrames > 0u) { --gS.afSkipFrames; return; }

    if (sharp > gS.afBestSharp) {
        gS.afBestSharp = sharp;
        gS.afBestPos = gS.afSweepPos;
    }
    if (gS.afState == 1u) {
        gS.afSweepPos += 90;
        if (gS.afSweepPos <= 700) {
            __atomic_store_n(&gS.focusPos, gS.afSweepPos, __ATOMIC_RELAXED);
            gS.afSkipFrames = 2u;
        } else {
            gS.afState = 2u;
            gS.afSweepPos = gS.afBestPos - 60;
            if (gS.afSweepPos < 80) gS.afSweepPos = 80;
            __atomic_store_n(&gS.focusPos, gS.afSweepPos, __ATOMIC_RELAXED);
            gS.afSkipFrames = 2u;
        }
    } else if (gS.afState == 2u) {
        gS.afSweepPos += 30;
        int32_t limit = gS.afBestPos + 60;
        if (limit > 860) limit = 860;
        if (gS.afSweepPos <= limit) {
            __atomic_store_n(&gS.focusPos, gS.afSweepPos, __ATOMIC_RELAXED);
            gS.afSkipFrames = 2u;
        } else {
            gS.afState = 3u;
            __atomic_store_n(&gS.focusPos, gS.afBestPos, __ATOMIC_RELAXED);
        }
    }
}

// ============================================================================
// Stage-1 4K Scatter-Gather Apps SMMU (2 x 4.12 MiB ping-pong buffers)
// ============================================================================
static bool allocPingPongBuffers()
{
    if (gS.tableVa && gS.slotVa[0] && gS.slotVa[1]) return true;
    constexpr uint64_t kMask36 = (1ull << 36) - 16384ull;
    if (!gS.tableVa) {
        auto *td = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous),
            kTableBytes, kMask36);
        if (!td) return false;
        if (td->prepare() != kIOReturnSuccess) { td->release(); return false; }
        IOByteCount segLen = 0;
        const addr64_t pa = td->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (!pa || segLen < kTableBytes) { td->complete(); td->release(); return false; }
        gS.tableDesc = td;
        gS.tableVa = static_cast<uint64_t *>(td->getBytesNoCopy());
        gS.tablePa = uint64_t(pa);
    }
    for (unsigned s = 0; s < 2u; ++s) {
        if (gS.slotVa[s]) continue;
        // Non-contiguous allocation succeeds even after heavy uptime fragmentation.
        auto *sd = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, IOOptionBits(kIODirectionInOut), kSlotBytes, kMask36);
        if (!sd) return false;
        if (sd->prepare() != kIOReturnSuccess) { sd->release(); return false; }
        gS.slotDesc[s] = sd;
        gS.slotVa[s] = static_cast<uint8_t *>(sd->getBytesNoCopy());
    }
    return gS.tableVa && gS.slotVa[0] && gS.slotVa[1];
}

static uint32_t smmuIoRd(void *, uint32_t off) { return rd32(gS.smmu, off); }
static void     smmuIoWr(void *, uint32_t off, uint32_t v) { wr32(gS.smmu, off, v); }

static ArmSmmu4KIo makeSmmuRegOps()
{
    ArmSmmu4KIo ops{};
    ops.cookie = nullptr;
    ops.register_bytes = SM8550_APPS_SMMU_SIZE;
    ops.read32 = [](void *, size_t off, uint32_t *out) -> int { *out = rd32(gS.smmu, uint32_t(off)); return 0; };
    ops.write32 = [](void *, size_t off, uint32_t v) -> int { wr32(gS.smmu, uint32_t(off), v); return 0; };
    ops.read64 = [](void *, size_t off, uint64_t *out) -> int { *out = rd64(gS.smmu, uint32_t(off)); return 0; };
    ops.write64 = [](void *, size_t off, uint64_t v) -> int { wr64(gS.smmu, uint32_t(off), v); return 0; };
    ops.barrier = [](void *) -> int { barrier(); return 0; };
    return ops;
}

static bool smmuAttachPingPong()
{
    if (gS.smmuMapped) return false;
    if (!allocPingPongBuffers()) { gS.lastErr = -30; return false; }

    auto *l = lapis_apps_smmu_lock();
    if (!l) { gS.lastErr = -31; return false; }
    IOLockLock(l);

    bool ok = false;
    do {
        const sm8550_apps_smmu_io io{nullptr, smmuIoRd, smmuIoWr};
        sm8550_apps_smmu_domain dom{};
        if (gS.smmuBankSaved) {
            // SMR slots were released at close. They can now belong to another driver.
            if (sm8550_apps_smmu_pick_camera(&io, gS.smmuDom.bank, true, &dom) != 0) {
                gS.lastErr = -38; break;
            }
        } else {
            const uint16_t sids[2] = {0x800u, 0x820u};
            if (sm8550_apps_smmu_pick(&io, sids, 2, &dom) != 0 || dom.count != 2) {
                gS.lastErr = -32; break;
            }
        }
        constexpr unsigned widths[6] = {32, 36, 40, 42, 44, 48};
        const unsigned code = (dom.id2 >> 4) & 15u;
        if (code >= 6u) { gS.lastErr = -33; break; }
        const unsigned bits = widths[code];

        static ArmSmmu4KRange ranges[kMaxRanges];
        unsigned rcount = 0;
        bool segOk = true;
        for (unsigned s = 0; s < 2u && segOk; ++s) {
            uint32_t off = 0;
            while (off < kSlotBytes && rcount < kMaxRanges) {
                IOByteCount segLen = 0;
                const addr64_t pa = gS.slotDesc[s]->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
                if (!pa || !segLen || (pa & 4095u) || (segLen & 4095u)) { segOk = false; break; }
                uint32_t chunk = (segLen > (kSlotBytes - off)) ? (kSlotBytes - off) : uint32_t(segLen);
                ranges[rcount++] = {gS.slotIova[s] + off, uint64_t(pa), chunk,
                                    ArmSmmu4KRead | ArmSmmu4KWrite, 1, 3};
                off += chunk;
            }
            if (off != kSlotBytes) segOk = false;
        }
        if (!segOk || !rcount) { gS.lastErr = -34; break; }

        gS.smmuCfg = {32, bits, gS.tablePa, 2048};
        if (ArmSmmu4KBuild(&gS.smmuCfg, ranges, rcount, gS.tableVa, kTableBytes / 4096u, &gS.smmuRes) != ArmSmmu4KSuccess) {
            gS.lastErr = -35; break;
        }
        cacheClean(gS.tableVa, kTableBytes);
        for (unsigned s = 0; s < 2u; ++s) {
            memset(gS.slotVa[s], 0x10, kSlotBytes);
            cacheClean(gS.slotVa[s], kSlotBytes);
        }

        const uint32_t cb = (dom.pages + dom.bank) * 4096u;
        gS.smmuDom = dom;
        gS.smmuCbOff = cb;
        if (!gS.smmuBankSaved) gS.smmuOldActlr = rd32(gS.smmu, cb + 4u);
        wr32(gS.smmu, cb + 4u, gS.smmuOldActlr | 1u); // lapis qcom,actlr <0x800 0x20 1>

        gS.smmuCtx = {&gS.smmuCfg, nullptr, &gS.smmuRes, nullptr, dom.id0, dom.id2, dom.asid, 0, 0, 1, 0};
        auto ops = makeSmmuRegOps();
        ArmSmmu4KProgramResult pr{};
        if (ArmSmmu4KProgramDisabledContext(&ops, dom.bank, &gS.smmuCtx, 2000, &pr) != ArmSmmu4KSuccess || !pr.enabled) {
            gS.lastErr = -36; break;
        }
        if (sm8550_apps_smmu_route(&io, &gS.smmuDom) != 0) {
            (void)ArmSmmu4KDisableOwnedContext(&ops, dom.bank, &gS.smmuCtx, 2000, &pr);
            gS.lastErr = -37; break;
        }
        gS.smmuBankSaved = true;
        gS.smmuMapped = true;
        ok = true;
    } while (false);

    IOLockUnlock(l);
    return ok;
}

static bool smmuDetachPingPong()
{
    if (!gS.smmuMapped) return true;
    auto *l = lapis_apps_smmu_lock();
    if (!l) return false;
    IOLockLock(l);
    const sm8550_apps_smmu_io io{nullptr, smmuIoRd, smmuIoWr};
    auto &dom = gS.smmuDom;
    bool owned = dom.routed && dom.count == 2;
    for (unsigned i = 0; owned && i < dom.count; ++i) {
        owned = rd32(gS.smmu, 0x800u + 4u * dom.slots[i]) == (0x80000000u | dom.sids[i])
             && rd32(gS.smmu, 0xc00u + 4u * dom.slots[i]) == dom.bank;
    }
    if (owned) {
        sm8550_apps_smmu_unroute(&io, &dom);
        for (unsigned i = 0; i < dom.count; ++i)
            if (rd32(gS.smmu, 0x800u + 4u * dom.slots[i]) != 0u ||
                rd32(gS.smmu, 0xc00u + 4u * dom.slots[i]) != (2u << 16)) owned = false;
    }
    auto ops = makeSmmuRegOps();
    ArmSmmu4KProgramResult pr{};
    if (owned && ArmSmmu4KDisableOwnedContext(&ops, dom.bank, &gS.smmuCtx, 2000, &pr)
                 == ArmSmmu4KSuccess && pr.disabled_verified && !pr.must_retain_tables) {
        wr32(gS.smmu, gS.smmuCbOff + 4u, gS.smmuOldActlr);
        gS.smmuMapped = false;
    }
    IOLockUnlock(l);
    return !gS.smmuMapped;
}

// ============================================================================
// CSIPHY v2.2.0 + CSID-Lite0 + IFE-Lite0 WM0 streaming setup
// ============================================================================
static void csiphyStart(const Profile &p)
{
    Win &phy = gS.phy[p.phy];
    const uint32_t laneMask = BoardPolicy::lanes(p.slot);
    const uint32_t settle   = BoardPolicy::settle(p.slot);
    wr32(phy, 0x1000u, 1u);
    IODelay(5);
    wr32(phy, 0x1014u, laneMask);
    wr32(phy, 0x1084u, 0u);
    wr32(phy, 0x108cu, 0u);
    IODelay(2);
    wr32(phy, 0x101cu, 0x7au);
    wr32(phy, 0x1018u, 1u);

    constexpr uint32_t laneOffs[5] = {0xe00u, 0u, 0x400u, 0x800u, 0xc00u};
    for (unsigned i = 0; i <= p.lanes(); ++i) {
        const uint32_t o = laneOffs[i];
        wr32(phy, o + 0x94u, 0u);
        wr32(phy, o + 0xa0u, 0u);
        wr32(phy, o + 0x90u, 15u);
        wr32(phy, o + 0x98u, 8u);
        wr32(phy, o + 0x94u, 7u);
        IODelay(209);
    }
    for (unsigned i = 0; i <= p.lanes(); ++i) {
        const uint32_t o = laneOffs[i];
        wr32(phy, o + 0x30u, 0u);
        if (!i) wr32(phy, o + 0x28u, 4u);
        wr32(phy, o + 0x00u, i ? 0x8eu : 0x80u);
        if (!i) wr32(phy, o + 0x0cu, 255u);
        wr32(phy, o + 0x38u, i ? 0xfeu : 0x1fu);
        wr32(phy, o + 0x2cu, 1u);
        wr32(phy, o + 0x34u, 15u);
        wr32(phy, o + 0x1cu, 10u);
        wr32(phy, o + 0x14u, 0x60u);
        wr32(phy, o + 0x3cu, 0xb8u);
        wr32(phy, o + 0x04u, 12u);
        wr32(phy, o + 0x20u, 0u);
        wr32(phy, o + 0x08u, settle);
        wr32(phy, o + 0x10u, 0x52u);
    }
    for (unsigned i = 1; i <= p.lanes(); ++i) {
        const uint32_t o = laneOffs[i];
        wr32(phy, o + 0x94u, 0u);
        wr32(phy, o + 0x5cu, 0u);
        wr32(phy, o + 0x60u, 0u);
        wr32(phy, o + 0x64u, 0u);
    }
    wr32(phy, 0x1000u, 2u);
    IODelay(5);
}

static void csiphyStop(const Profile &p)
{
    Win &phy = gS.phy[p.phy];
    wr32(phy, 0x1014u, 0u);
    wr32(phy, 0x1000u, 1u);
    IODelay(2);
    wr32(phy, 0x1018u, 0u);
}

static void ifeStartStream(const Profile &p, uint32_t height, uint32_t stride, uint32_t frameBytes)
{
    Win &ife = gS.ife;
    wr32(ife, 0x0200u, 0u);
    wr32(ife, 0x0204u, 0u);
    wr32(ife, 0x0084u, ~0u);
    wr32(ife, 0x0014u, 1u);
    wr32(ife, 0x0084u, 0u);
    wr32(ife, 0x000cu, 0x11u);
    wr32(ife, 0x0010u, 2u);
    (void)poll32(ife, 0x007cu, 1u, 1u);

    constexpr uint32_t clrs[4] = {0x84u, 0x94u, 0xa4u, 0xf4u};
    for (auto a : clrs) wr32(ife, a, ~0u);
    wr32(ife, 0x0014u, 1u);
    // B-200 verified: SM8650 CSID-Lite0 *_IRQ_CLEAR are not self-clearing; zero them!
    for (auto a : clrs) wr32(ife, a, 0u);

    constexpr uint32_t vfeInit[5] = {0x1014u, 0x1018u, 0x1208u, 0x102cu, 0x1030u};
    for (auto a : vfeInit) wr32(ife, a, ~0u);
    wr32(ife, 0x1038u, 1u);
    wr32(ife, 0x1024u, ~0u);
    wr32(ife, 0x1220u, ~0u);
    wr32(ife, 0x1230u, 1u);
    wr32(ife, 0x1218u, ~0u);
    wr32(ife, 0x1260u, ~0u);

    // CSID-Lite0 RDI0: RAW10 MIPI packed, decode RAW10 (2)
    const uint32_t rdi0Cfg0 = (1u << 31) | (0x2bu << 16) | (2u << 12) | (2u << 8) | (1u << 6);
    const uint32_t rdi0Cfg1 = (1u << 15) | (1u << 3) | (1u << 1);
    wr32(ife, 0x0500u, rdi0Cfg0);
    wr32(ife, 0x0510u, rdi0Cfg1);
    wr32(ife, 0x0514u, 9u);
    wr32(ife, 0x0580u, 3u);
    wr32(ife, 0x0504u, 1u);

    // VFE-Lite0 WM0 -> IOVA Slot 0
    wr32(ife, 0x1404u, uint32_t(gS.slotIova[0] >> 8));
    wr32(ife, 0x1470u, 0u);
    wr32(ife, 0x1408u, frameBytes >> 8);
    wr32(ife, 0x140cu, (height << 16) | (stride / 16u));
    wr32(ife, 0x1410u, 0u);
    wr32(ife, 0x1414u, stride);
    wr32(ife, 0x1418u, 0u);
    wr32(ife, 0x1430u, 0u);
    wr32(ife, 0x1434u, 1u);
    wr32(ife, 0x1460u, 0u);
    wr32(ife, 0x1400u, 1u);

    constexpr uint32_t irqMasks[] = {0x80u, 0x90u, 0xa0u, 0xf0u};
    for (uint32_t m : irqMasks) wr32(ife, m, ~0u);
    wr32(ife, 0x0018u, 0x00100010u);
    const uint32_t rxCfg0 = ((p.phy + 1u) << 20) | (p.lanes() == 4u ? 0x32100u : 0u) | (p.lanes() - 1u);
    wr32(ife, 0x0200u, rxCfg0);
    wr32(ife, 0x0204u, 0x41u);
    wr32(ife, 0x0018u, 0x00100010u);
}

static bool ifeStopStream()
{
    Win &ife = gS.ife;
    wr32(ife, 0x1400u, 0u);
    wr32(ife, 0x0208u, 0u);
    wr32(ife, 0x0204u, 0u);
    wr32(ife, 0x0200u, 0u);
    wr32(ife, 0x0500u, 0u);
    return poll32(ife, 0x1400u, 1u, 0u, 500u);
}

// ============================================================================
// Ping-pong frame capture worker
// ============================================================================
static void streamCaptureLoop(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "tb520fu-cam-stream");
    const Profile &p = *kProfiles[gS.streamCam];
    Win &ife = gS.ife;
    uint32_t writeSlot = 0;
    uint32_t lastExp = gS.isp.expLines;
    uint32_t lastGain = gS.isp.gainX1024;
    uint32_t tick = 0;

    while (!__atomic_load_n(&gS.streamStopReq, __ATOMIC_ACQUIRE)) {
        const uint32_t rxIrq  = rd32(ife, 0x009cu);
        const uint32_t rdiIrq = rd32(ife, 0x00ecu);
        const uint32_t bdIrq  = rd32(ife, 0x008cu);
        const uint32_t busIrq = rd32(ife, 0x1228u);

        if (rxIrq)  wr32(ife, 0x00a4u, rxIrq);
        if (rdiIrq) wr32(ife, 0x00f4u, rdiIrq);
        if (bdIrq)  wr32(ife, 0x0094u, bdIrq);
        if (rxIrq || rdiIrq || bdIrq) {
            wr32(ife, 0x0014u, 1u);
            if (rxIrq)  wr32(ife, 0x00a4u, 0u);
            if (rdiIrq) wr32(ife, 0x00f4u, 0u);
            if (bdIrq)  wr32(ife, 0x0094u, 0u);
        }
        if (busIrq) {
            wr32(ife, 0x1220u, busIrq);
            wr32(ife, 0x1230u, 1u);
        }

        if (rdiIrq & 0x10u) __atomic_add_fetch(&gS.streamSofCnt, 1u, __ATOMIC_RELAXED);

        if (bdIrq || (busIrq & 2u)) {
            __atomic_add_fetch(&gS.streamBdCnt, 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&gS.streamReadySlot, writeSlot, __ATOMIC_RELEASE);
            __atomic_add_fetch(&gS.streamSeq, 1u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&gS.streamFramesOk, 1u, __ATOMIC_RELAXED);
            writeSlot ^= 1u;
            const uint64_t nextIova = gS.slotIova[writeSlot];
            wr32(ife, 0x1404u, uint32_t(nextIova >> 8));
            wr32(ife, 0x1470u, 0u);
            wr32(ife, 0x0018u, 0x00100010u);

            if ((++tick & 1u) == 0u) {
                const uint32_t wantExp  = __atomic_load_n(&gS.isp.expLines, __ATOMIC_RELAXED);
                const uint32_t wantGain = __atomic_load_n(&gS.isp.gainX1024, __ATOMIC_RELAXED);
                if (wantExp != lastExp || wantGain != lastGain) {
                    applySensorAe(p, wantExp, wantGain);
                    lastExp = wantExp;
                    lastGain = wantGain;
                }
                if (p.slot == kLapisCamRear && gS.vcmPresent) {
                    const int32_t wantFocus = __atomic_load_n(&gS.focusPos, __ATOMIC_RELAXED);
                    if (wantFocus != gS.focusDac) {
                        stepGt9772bFocus(&gS.focusDac, wantFocus);
                    }
                }
            }
        } else if (rdiIrq & 0x10u) {
            // Re-arm WM0 register update on SOF so RUP latches cleanly on first frame
            const uint64_t curIova = gS.slotIova[writeSlot];
            wr32(ife, 0x1404u, uint32_t(curIova >> 8));
            wr32(ife, 0x1470u, 0u);
            wr32(ife, 0x0018u, 0x00100010u);
        }
        IOSleep(2);
    }

    __atomic_store_n(&gS.streamThreadExited, true, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

// ============================================================================
// One-time boot probe (all 3 sensors powered off immediately after ID check)
// ============================================================================
static void probeAllSensorsOnce()
{
    IOLockLock(gS.lock);
    gS.stage = 1;
    if (!mapAllWindows()) { gS.lastErr = -1; IOLockUnlock(gS.lock); return; }
    if (!loadCmdDb()) { gS.lastErr = -2; IOLockUnlock(gS.lock); return; }
    gS.stage = 2;

    for (uint32_t s = 0; s < kLapisCamCount; ++s) {
        const Profile &p = *kProfiles[s];
        gS.present[s] = false;
        gS.chipId[s] = 0;
        gS.moduleId[s] = 0;
        if (!camFabricUp(p, false)) continue;
        if (sensorPowerUp(p)) {
            uint8_t idBytes[2]{};
            if (cciRead16(p.cci, p.master, p.sid, p.idReg, idBytes, 2u)) {
                uint16_t chip = uint16_t((uint16_t(idBytes[0]) << 8) | idBytes[1]);
                uint16_t mod = chip;
                if (s == kLapisCamFront && chip == 0x13a2u) {
                    uint8_t vendor = 0;
                    if (cciRead16(p.cci, p.master, 0x50u, 0x18u, &vendor, 1u)) mod = uint16_t(chip + vendor);
                }
                gS.chipId[s] = chip;
                gS.moduleId[s] = mod;
                gS.present[s] = (mod == p.moduleId);
            }
            sensorPowerDown(p);
        }
        camFabricDown(p, false);
        IOSleep(10);
    }

    (void)allocPingPongBuffers();
    gS.stage = 3;
    printf("TB520FU Camera: probe rear=0x%04x(%u) front=0x%04x/%04x(%u) macro=0x%04x(%u)\n",
           gS.chipId[0], unsigned(gS.present[0]),
           gS.chipId[1], gS.moduleId[1], unsigned(gS.present[1]),
           gS.chipId[2], unsigned(gS.present[2]));
    IOLockUnlock(gS.lock);
}

static void bootWorker(void *arg, wait_result_t)
{
    thread_set_thread_name(current_thread(), "tb520fu-cam-boot");
    if (arg != nullptr) IOSleep(8000);
    probeAllSensorsOnce();
    tb520fu_uvc_start();
    thread_terminate(current_thread());
}

} // namespace

extern "C" void tb520fu_cam_uvc_boot(void)
{
    if (!gS.lock) gS.lock = IOLockAlloc();
    unsigned enabled = 1u;
    (void)PE_parse_boot_argn("tb520fu-cam", &enabled, sizeof(enabled));
    if (!enabled) return;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gBootStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    thread_t thr = nullptr;
    if (kernel_thread_start(bootWorker, (void *)1, &thr) == KERN_SUCCESS)
        thread_deallocate(thr);
    else
        __atomic_store_n(&gBootStarted, 0u, __ATOMIC_RELEASE);
}

extern "C" int tb520fu_cam_enable(void)
{
    if (!gS.lock) gS.lock = IOLockAlloc();
    if (!gS.lock) return ENOMEM;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gBootStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return 0;
    thread_t thr = nullptr;
    if (kernel_thread_start(bootWorker, nullptr, &thr) != KERN_SUCCESS) {
        __atomic_store_n(&gBootStarted, 0u, __ATOMIC_RELEASE);
        return EAGAIN;
    }
    thread_deallocate(thr);
    return 0;
}

extern "C" int tb520fu_cam_is_enabled(void)
{
    return __atomic_load_n(&gBootStarted, __ATOMIC_ACQUIRE) ? 1 : 0;
}

extern "C" bool tb520fu_cam_is_present(uint32_t camIdx)
{
    return camIdx < kLapisCamCount && gS.present[camIdx];
}

namespace {
struct StreamShutdown {
    const Profile &p;
    bool join() const {
        __atomic_store_n(&gS.streamStopReq, true, __ATOMIC_RELEASE);
        for (unsigned i = 0; i < 200; ++i) {
            if (__atomic_load_n(&gS.streamThreadExited, __ATOMIC_ACQUIRE)) return true;
            IOSleep(2);
        }
        return __atomic_load_n(&gS.streamThreadExited, __ATOMIC_ACQUIRE);
    }
    bool awaitFrame() const {
        // The worker has stopped acknowledging interrupts and rearming WM0.
        for (unsigned i = 0; i < 100; ++i) {
            const auto bd = rd32(gS.ife, 0x008cu);
            const auto bus = rd32(gS.ife, 0x1228u);
            gS.drainAddr = rd32(gS.ife, 0x1478u);
            if (lapis_camera::ownFrameDone(bd, bus, gS.drainAddr,
                    unsigned(gS.slotIova[0] >> 8), unsigned(gS.slotIova[1] >> 8))) return true;
            IOSleep(2);
        }
        return false;
    }
    bool stopSensor() const {
        const bool ok = cciWriteTable(p, p.stop);
        IOSleep(5);
        return ok;
    }
    bool stopWriter() const { return ifeStopStream(); }
    void settle() const { csiphyStop(p); IOSleep(40); }
    bool detach() const { return smmuDetachPingPong(); }
};

// Called with gS.lock held. Never recycle an uncertain mapping or power down
// a fabric that the capture thread may still be accessing.
int closeLocked()
{
    StreamShutdown io{*kProfiles[gS.streamCam]};
    const int rc = lapis_camera::drainStream(io);
    if (rc) {
        gS.lastErr = rc;
        gS.quarantine = true;
        printf("TB520FU camera: close blocked err=%d addr=%x bank=%u\n", rc, gS.drainAddr, gS.smmuDom.bank);
        return EIO;
    }
    // Keep CCI and lens supply up through the final settling interval.
    // A failed DAC write must not strand the sensor or delay power-down.
    if (io.p.slot == kLapisCamRear && gS.vcmPresent) {
        const bool parked = lapis_camera::parkGt9772b(gS.focusDac,
            [](int pos) { return cciWrite8_16(0u, 0u, 0x0cu, 0x03u, uint16_t(pos)); },
            [](unsigned ms) { IOSleep(ms); });
        if (parked) ++gS.parks;
        else ++gS.parkErrors;
        gS.vcmPresent = false;
    }
    sensorPowerDown(io.p);
    camFabricDown(io.p, true);
    gS.streamActive = false;
    ++gS.drains;
    printf("TB520FU camera: closed cam=%u addr=%x drains=%u\n", gS.streamCam, gS.drainAddr, gS.drains);
    return 0;
}
}

extern "C" int tb520fu_cam_stream_open(uint32_t camIdx)
{
    if (!gS.lock || camIdx >= kLapisCamCount) return EINVAL;
    IOLockLock(gS.lock);
    // The caller must close its own stream before changing cameras. A sysctl
    // snapshot must never close or borrow an active Photo Booth stream.
    if (gS.quarantine || gS.streamActive) {
        const int rc = gS.quarantine ? EIO : EBUSY;
        IOLockUnlock(gS.lock);
        return rc;
    }

    const Profile &p = *kProfiles[camIdx];
    const auto fmt = Raw10::mode(camIdx);
    gS.streamCam    = camIdx;
    gS.streamW      = fmt.width;
    gS.streamH      = fmt.height;
    gS.streamStride = fmt.stride();
    gS.streamBytes  = fmt.bytes();
    gS.streamSeq    = 0;
    gS.streamReadySlot = 0;
    gS.streamFramesOk = 0;
    gS.streamSofCnt = 0;
    gS.streamBdCnt  = 0;

    // Reset AE/AWB to quick indoor starting points
    gS.isp = {};
    __atomic_store_n(&gS.macroSharp, 0u, __ATOMIC_RELAXED);
    gS.isp.expLines  = (camIdx == kLapisCamMacro) ? 1200u : 2000u;
    gS.isp.gainX1024 = (camIdx == kLapisCamFront) ? 4096u : 2048u;
    gS.isp.ispGain   = 256u;
    gS.isp.awbRGain  = 340u;
    gS.isp.awbBGain  = 340u;

    if (!mapAllWindows() || !smmuAttachPingPong()) {
        IOLockUnlock(gS.lock);
        return EIO;
    }
    if (!camFabricUp(p, true)) {
        smmuDetachPingPong();
        IOLockUnlock(gS.lock);
        return EIO;
    }
    if (!sensorPowerUp(p)) {
        camFabricDown(p, true);
        smmuDetachPingPong();
        IOLockUnlock(gS.lock);
        return EIO;
    }

    if (!cciWriteTable(p, p.config)) {
        gS.lastErr = -40;
        sensorPowerDown(p);
        camFabricDown(p, true);
        smmuDetachPingPong();
        IOLockUnlock(gS.lock);
        return EIO;
    }

    applySensorAe(p, gS.isp.expLines, gS.isp.gainX1024);
    if (camIdx == kLapisCamRear) {
        initGt9772bFocus(__atomic_load_n(&gS.focusPos, __ATOMIC_RELAXED));
        if (gS.vcmPresent && __atomic_load_n(&gS.afMode, __ATOMIC_RELAXED) != 0)
            startRearAfCoarse();
    }

    csiphyStart(p);
    ifeStartStream(p, gS.streamH, gS.streamStride, gS.streamBytes);

    if (!cciWriteTable(p, p.start)) {
        gS.lastErr = -41;
        gS.streamActive = true;
        (void)closeLocked();
        IOLockUnlock(gS.lock);
        return EIO;
    }

    __atomic_store_n(&gS.streamStopReq, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gS.streamThreadExited, false, __ATOMIC_RELEASE);
    gS.streamActive = true;
    thread_t thr = nullptr;
    if (kernel_thread_start(streamCaptureLoop, nullptr, &thr) == KERN_SUCCESS) {
        thread_deallocate(thr);
    } else {
        __atomic_store_n(&gS.streamThreadExited, true, __ATOMIC_RELEASE);
        (void)closeLocked();
        IOLockUnlock(gS.lock);
        return EIO;
    }
    IOLockUnlock(gS.lock);
    return 0;
}

extern "C" int tb520fu_cam_stream_grab_yuy2(uint32_t camIdx, uint8_t *dstYuy2, uint32_t *outSeq)
{
    if (!dstYuy2 || camIdx >= kLapisCamCount) return EINVAL;
    if (!gS.lock) return ENODEV;
    IOLockLock(gS.lock);
    struct Unlock { ~Unlock() { IOLockUnlock(gS.lock); } } unlock;
    if (gS.quarantine || !gS.streamActive || gS.streamCam != camIdx) return ENODEV;

    const uint32_t wantPrev = outSeq ? *outSeq : 0u;
    uint32_t seq = __atomic_load_n(&gS.streamSeq, __ATOMIC_ACQUIRE);
    for (unsigned w = 0; w < 50u && seq == wantPrev && gS.streamActive; ++w) {
        IOSleep(2);
        seq = __atomic_load_n(&gS.streamSeq, __ATOMIC_ACQUIRE);
    }
    if (outSeq) *outSeq = seq;

    if (seq == 0u || !gS.slotVa[0] || !gS.slotVa[1]) {
        for (size_t i = 0; i < kLapisCamOutYuy2Bytes; i += 2) {
            dstYuy2[i] = 0x18u;
            dstYuy2[i + 1] = 0x80u;
        }
        return 0;
    }

    const uint32_t slot = __atomic_load_n(&gS.streamReadySlot, __ATOMIC_ACQUIRE) & 1u;
    uint8_t *raw = gS.slotVa[slot];
    cacheInvalidate(raw, gS.streamBytes);
    const uint32_t om = uint32_t(__atomic_load_n(&gS.orientMask, __ATOMIC_RELAXED));
    lapis_isp::debayerRaw10ToYuy2(raw, gS.streamW, gS.streamH, gS.streamStride, camIdx, om, gS.isp, dstYuy2);
    if (camIdx == kLapisCamRear) updateRearAfFromYuy2(dstYuy2);
    if (camIdx == kLapisCamMacro)
        __atomic_store_n(&gS.macroSharp, lapis_isp::yuy2CenterSharpness(dstYuy2), __ATOMIC_RELAXED);
    return 0;
}

extern "C" int tb520fu_cam_stream_close(uint32_t camIdx)
{
    if (!gS.lock) return ENODEV;
    IOLockLock(gS.lock);
    int rc = gS.quarantine ? EIO : 0;
    if (!rc && gS.streamActive && gS.streamCam == camIdx) rc = closeLocked();
    IOLockUnlock(gS.lock);
    return rc;
}

extern "C" int tb520fu_cam_snap_test(int camSel)
{
    if (!gS.lock || camSel < 1 || camSel > 3) return EINVAL;
    const uint32_t camIdx = uint32_t(camSel - 1);
    if (!gS.snapYuy2) {
        gS.snapYuy2 = static_cast<uint8_t *>(IOMallocData(kLapisCamOutYuy2Bytes));
        if (!gS.snapYuy2) return ENOMEM;
    }
    gS.snapBytes = 0;
    int rc = tb520fu_cam_stream_open(camIdx);
    if (rc != 0) return rc;
    uint32_t seq = 0;
    for (int f = 0; f < 16; ++f) {
        rc = tb520fu_cam_stream_grab_yuy2(camIdx, gS.snapYuy2, &seq);
        if (rc != 0) break;
    }
    if (rc == 0) gS.snapBytes = kLapisCamOutYuy2Bytes;
    const int stop = tb520fu_cam_stream_close(camIdx);
    return rc ? rc : stop;
}

extern "C" int tb520fu_cam_copy_yuy2(void *ctx, int (*out)(void *, const void *, size_t))
{
    if (!out) return EINVAL;
    if (!gS.snapYuy2 || !gS.snapBytes) return ENOENT;
    return out(ctx, gS.snapYuy2, gS.snapBytes);
}

extern "C" int tb520fu_cam_get_focus(void) { return __atomic_load_n(&gS.focusPos, __ATOMIC_RELAXED); }
extern "C" int tb520fu_cam_set_focus(int pos)
{
    if (pos < 0 || pos > 1023) return EINVAL;
    __atomic_store_n(&gS.afMode, 0, __ATOMIC_RELAXED);
    gS.afState = 0u;
    __atomic_store_n(&gS.focusPos, pos, __ATOMIC_RELAXED);
    return 0;
}
extern "C" int tb520fu_cam_get_af(void) { return __atomic_load_n(&gS.afMode, __ATOMIC_RELAXED); }
extern "C" int tb520fu_cam_set_af(int mode)
{
    if (mode < 0 || mode > 2) return EINVAL;
    if (mode == 0) {
        __atomic_store_n(&gS.afMode, 0, __ATOMIC_RELAXED);
        gS.afState = 0u;
    } else {
        __atomic_store_n(&gS.afMode, 1, __ATOMIC_RELAXED);
        if (mode == 2 || gS.afState == 0u) startRearAfCoarse();
    }
    return 0;
}
extern "C" int tb520fu_cam_get_orient(void) { return __atomic_load_n(&gS.orientMask, __ATOMIC_RELAXED); }
extern "C" int tb520fu_cam_set_orient(int mask)
{
    __atomic_store_n(&gS.orientMask, mask & 0x3ff, __ATOMIC_RELAXED);
    return 0;
}

extern "C" size_t tb520fu_cam_report(char *dst, size_t cap)
{
    if (!dst || !cap) return 0;
    int n = snprintf(dst, cap,
        "cam: stage=%u err=%d bank=%u present=(%u,%u,%u) ids=(0x%04x,0x%04x/0x%04x,0x%04x) "
        "vcm=%u focus=%d parks=%u parkErrors=%u af=(m=%d st=%u sh=%u best=%d)\n"
        "drains=%u addr=0x%x blocked=%u mapped=%u\nstream: active=%u cam=%u seq=%u ok=%u sof=%u bd=%u exp=%u gain=%u isp=%u awb=(%u,%u) rgb=(%u,%u,%u) y=(%u..%u) orient=0x%x macroSharp=%u\n",
        gS.stage, gS.lastErr, gS.smmuDom.bank,
        unsigned(gS.present[0]), unsigned(gS.present[1]), unsigned(gS.present[2]),
        gS.chipId[0], gS.chipId[1], gS.moduleId[1], gS.chipId[2],
        unsigned(gS.vcmPresent), int(__atomic_load_n(&gS.focusPos, __ATOMIC_RELAXED)),
        gS.parks, gS.parkErrors,
        int(__atomic_load_n(&gS.afMode, __ATOMIC_RELAXED)), gS.afState, gS.afLastSharp, gS.afBestPos,
        gS.drains, gS.drainAddr, unsigned(gS.quarantine), unsigned(gS.smmuMapped),
        unsigned(gS.streamActive), gS.streamCam, gS.streamSeq, gS.streamFramesOk,
        gS.streamSofCnt, gS.streamBdCnt,
        gS.isp.expLines, gS.isp.gainX1024, gS.isp.ispGain, gS.isp.awbRGain, gS.isp.awbBGain,
        gS.isp.meanR, gS.isp.meanG, gS.isp.meanB, gS.isp.yMin, gS.isp.yMax,
        unsigned(__atomic_load_n(&gS.orientMask, __ATOMIC_RELAXED)),
        unsigned(__atomic_load_n(&gS.macroSharp, __ATOMIC_RELAXED)));
    size_t used = n > 0 ? (size_t(n) < cap ? size_t(n) : cap - 1) : 0;
    if (used + 1 < cap) used += tb520fu_uvc_report(dst + used, cap - used);
    return used;
}
