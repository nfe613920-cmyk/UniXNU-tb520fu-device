// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8650 QMP USB3 Combo PHY (0x088e8000) + ldog3 RPMh supply + PS5169 redriver for TB520FU.
// Addresses verified in inputs/tb520fu/device-dump/live.dts:
//   ssphy@88e8000 (0x3000), vdd-supply = ldog3 (880 mV), orientation GPIO 29 (0x1d).
#pragma once

namespace Usb3Phy {

constexpr uint64_t kGccUsb = 0x00139000ULL;
constexpr uint64_t kGccPhy = 0x00150000ULL;
constexpr uint64_t kQmpBase = 0x088e8000ULL;
constexpr uint64_t kOrientation = 0x0f100000ULL + 29ULL * 0x1000ULL; // live.dts ssusb gpios = <0xc4 0x1d 0>
constexpr uint64_t kRscBase = 0x17a20000ULL;
constexpr uint64_t kCmdDbBase = 0x81c60000ULL;
constexpr uint32_t kCmdDbSize = 0x00020000u;
constexpr unsigned kAux = 0x60, kCommonAux = 0x64, kPipe = 0x68, kPipeSource = 0x6c;
constexpr unsigned kAuxCommand = 0x70, kAuxConfiguration = 0x74;
constexpr unsigned kPhyReset = 0, kCommonReset = 8, kPower = 0x18, kPowerStatus = 0x1c;
constexpr unsigned kPcsReset = 0x1c00, kPcsStatus = 0x1c14, kPcsPower = 0x1c40, kPcsStart = 0x1c44;
constexpr uint32_t kPhyBusy = 1u << 6;
constexpr uint32_t kPowerUpComplete = 1u << 16;
constexpr uint32_t kAuxMask = 0x71fu;

struct Setting {
    uint16_t offset;
    uint8_t value;
};

static constexpr Setting kSm8650QmpInit[] = {
    {0x1000, 0xc0}, {0x1004, 0x01}, {0x1010, 0x02}, {0x1014, 0x16}, {0x1018, 0x36},
    {0x101c, 0x04}, {0x1020, 0x16}, {0x1024, 0x41}, {0x1028, 0x41}, {0x102c, 0x00},
    {0x1030, 0x55}, {0x1034, 0x75}, {0x1038, 0x01}, {0x103c, 0x01}, {0x1048, 0x25},
    {0x104c, 0x02}, {0x1050, 0x5c}, {0x1054, 0x0f}, {0x1058, 0x5c}, {0x105c, 0x0f},
    {0x1060, 0xc0}, {0x1064, 0x01}, {0x1070, 0x02}, {0x1074, 0x16}, {0x1078, 0x36},
    {0x1080, 0x08}, {0x1084, 0x1a}, {0x1088, 0x41}, {0x108c, 0x00}, {0x1090, 0x55},
    {0x1094, 0x75}, {0x1098, 0x01}, {0x10a8, 0x25}, {0x10ac, 0x02}, {0x10bc, 0x0a},
    {0x10c0, 0x01}, {0x10cc, 0x62}, {0x10d0, 0x02}, {0x10e8, 0x0c}, {0x1110, 0x1a},
    {0x1124, 0x14}, {0x1140, 0x04}, {0x1170, 0x20}, {0x1174, 0x16}, {0x11a4, 0xb6},
    {0x11a8, 0x4b}, {0x11ac, 0x37}, {0x11b4, 0x0c}, {0x1234, 0x00}, {0x1238, 0x00},
    {0x123c, 0x1f}, {0x1240, 0x09}, {0x1284, 0xf5}, {0x128c, 0x3f}, {0x1290, 0x3f},
    {0x1294, 0x5f}, {0x12a4, 0x12}, {0x12e4, 0x21}, {0x1408, 0x0a}, {0x1414, 0x06},
    {0x1430, 0x2f}, {0x1434, 0x7f}, {0x143c, 0xff}, {0x1440, 0x0f}, {0x1444, 0x99},
    {0x144c, 0x08}, {0x1450, 0x08}, {0x1454, 0x00}, {0x1458, 0x0a}, {0x1460, 0xa0},
    {0x14d4, 0x54}, {0x14d8, 0x0f}, {0x14dc, 0x13}, {0x14ec, 0x0f}, {0x14f0, 0x4a},
    {0x14f4, 0x0a}, {0x14f8, 0x07}, {0x14fc, 0x00}, {0x1510, 0x47}, {0x151c, 0x04},
    {0x1524, 0x0e}, {0x155c, 0x3f}, {0x1560, 0xbf}, {0x1564, 0xff}, {0x1568, 0xdf},
    {0x156c, 0xed}, {0x1570, 0xdc}, {0x1574, 0x5c}, {0x1578, 0x9f}, {0x157c, 0x1d},
    {0x1580, 0x3d}, {0x15a0, 0x04}, {0x15a4, 0x38}, {0x15a8, 0x0c}, {0x15b0, 0x10},
    {0x15e4, 0x14}, {0x15f8, 0x08}, {0x1634, 0x00}, {0x1638, 0x00}, {0x163c, 0x1f},
    {0x1640, 0x09}, {0x1684, 0xf5}, {0x168c, 0x3f}, {0x1690, 0x3f}, {0x1694, 0x5f},
    {0x16a4, 0x12}, {0x16e4, 0x05}, {0x1808, 0x0a}, {0x1814, 0x06}, {0x1830, 0x2f},
    {0x1834, 0x7f}, {0x183c, 0xff}, {0x1840, 0x0f}, {0x1844, 0x99}, {0x184c, 0x08},
    {0x1850, 0x08}, {0x1854, 0x00}, {0x1858, 0x0a}, {0x1860, 0xa0}, {0x18d4, 0x54},
    {0x18d8, 0x0f}, {0x18dc, 0x13}, {0x18ec, 0x0f}, {0x18f0, 0x4a}, {0x18f4, 0x0a},
    {0x18f8, 0x07}, {0x18fc, 0x00}, {0x1910, 0x47}, {0x191c, 0x04}, {0x1924, 0x0e},
    {0x195c, 0xbf}, {0x1960, 0xbf}, {0x1964, 0xbf}, {0x1968, 0xdf}, {0x196c, 0xfd},
    {0x1970, 0xdc}, {0x1974, 0x5c}, {0x1978, 0x9f}, {0x197c, 0x1d}, {0x1980, 0x3d},
    {0x19a0, 0x04}, {0x19a4, 0x38}, {0x19a8, 0x0c}, {0x19b0, 0x10}, {0x19e4, 0x14},
    {0x19f8, 0x08}, {0x1cc4, 0xc4}, {0x1cc8, 0x89}, {0x1ccc, 0x20}, {0x1cd8, 0x13},
    {0x1cdc, 0x21}, {0x1d88, 0x99}, {0x1d90, 0xe7}, {0x1d94, 0x03}, {0x1db0, 0x0a},
    {0x1dc0, 0x88}, {0x1dc4, 0x13}, {0x1dd0, 0x0c}, {0x1ddc, 0x4b}, {0x1dec, 0x10},
    {0x1f00, 0x68}, {0x1f18, 0xf8}, {0x1f3c, 0x07}, {0x1f40, 0x40}, {0x1f44, 0x00},
};

struct State {
    MmioRegion gcc, domain, phy;
    uint32_t power, aux, commonAux, pipe, pipeSource, auxConfig, phyReset, commonReset;
    uint32_t savedClock, savedExtra, savedGen1, savedLfpsTim, savedSparse;
    bool sparseControl, suspendAfterStart, guardEnumeration;
    bool rail, domainChanged, clocksChanged, started, ready, reverse;
    bool linkConfigured;
};

static State state = {};
static tb520fu_ps5169::KernelPs5169 gPs5169;
static uint32_t gLdog3Addr = 0;
static uint32_t gLdoi3Addr = 0;

static uint32_t read(const MmioRegion &region, unsigned offset)
{
    return region.va[offset / 4u];
}

static void write(const MmioRegion &region, unsigned offset, uint32_t value)
{
    region.va[offset / 4u] = value;
    barrier();
}

static void change(const MmioRegion &region, unsigned offset, uint32_t mask, uint32_t value)
{
    write(region, offset, (read(region, offset) & ~mask) | (value & mask));
}

static bool waitBits(const MmioRegion &region, unsigned offset, uint32_t mask,
                     uint32_t expected, unsigned attempts, unsigned interval)
{
    for (unsigned attempt = 0; attempt < attempts; ++attempt) {
        const uint32_t value = read(region, offset);
        if (value == UINT32_MAX) return false;
        if ((value & mask) == expected) return true;
        IODelay(interval);
    }
    return false;
}

static bool voteRailByName(const char *name, uint32_t &cachedAddr, uint32_t millivolts, bool enable)
{
    if (!cachedAddr) {
        MmioRegion db = {};
        if (mapMmio(db, kCmdDbBase, kCmdDbSize)) {
            QcomRpmhResource res{};
            if (qcom_cmd_db_find(reinterpret_cast<const uint8_t *>(db.map->getVirtualAddress()), kCmdDbSize, name, &res) == QcomRpmhOk) {
                cachedAddr = res.address;
            }
            unmapMmio(db);
        }
    }
    if (!cachedAddr || !tb710fu_rpmh_irq_update) return false;
    IOLock *lock = lapis_rpmh_tcs2_lock ? lapis_rpmh_tcs2_lock() : nullptr;
    if (!lock) return false;

    MmioRegion rsc = {};
    if (!mapMmio(rsc, kRscBase, 0x2000)) return false;

    bool ok = false;
    IOLockLock(lock);
    const QcomRscLayout layout = qcom_rsc_layout(read(rsc, 0));
    if (layout.tcs_stride) {
        const uintptr_t irqReg = reinterpret_cast<uintptr_t>(rsc.va) + 0xd00u + 0x0u; // DRV0 IRQ_ENABLE
        const uint32_t mask = 1u << 2; // TCS 2
        const uint32_t prev = read(rsc, 0xd00u);
        if (prev != UINT32_MAX && tb710fu_rpmh_irq_update(irqReg, mask, mask) != UINT32_MAX) {
            const uint32_t addrs[3] = {cachedAddr + 8u, cachedAddr, cachedAddr + 4u};
            const uint32_t vals[3]  = {7u, millivolts, enable ? 1u : 0u};
            const unsigned first = enable ? 0u : 2u;
            QcomRpmhWrite writes[32];
            const unsigned nw = qcom_rpmh_active_request(&layout, 2u, addrs + first, vals + first,
                                                         3u - first, writes, 32u);
            for (unsigned i = 0; i < nw; ++i) write(rsc, 0xd00u + writes[i].offset, writes[i].value);
            for (unsigned i = 0; i < 1000u; ++i) {
                if (read(rsc, 0xd00u + layout.irq_status) & mask) {
                    ok = true;
                    break;
                }
                IODelay(10);
            }
            QcomRpmhWrite fin[8];
            const unsigned nf = qcom_rpmh_finish(&layout, 2u, fin, 8u);
            for (unsigned i = 0; i < nf; ++i) write(rsc, 0xd00u + fin[i].offset, fin[i].value);
            (void)tb710fu_rpmh_irq_update(irqReg, mask, prev & mask);
        }
    }
    IOLockUnlock(lock);
    unmapMmio(rsc);
    return ok;
}

static bool voteLdog3(bool enable)
{
    // sm8650-lenovo-tb520fu.dts: usb_dp_qmpphy needs vdda-pll=l3g (910 mV) + vdda-phy=l3i (1200 mV).
    // Only release ldog3 on stop (ldoi3 is shared with USB2 HSPHY).
    if (enable && !voteRailByName("ldoi3", gLdoi3Addr, 1200u, true)) return false;
    return voteRailByName("ldog3", gLdog3Addr, 910u, enable);
}

static bool setAuxSource(uint32_t configuration)
{
    if ((read(state.gcc, kAuxConfiguration) & kAuxMask) == (configuration & kAuxMask)) return true;
    change(state.gcc, kAuxConfiguration, kAuxMask, configuration);
    change(state.gcc, kAuxCommand, 1u, 1u);
    return waitBits(state.gcc, kAuxCommand, 1u, 0, 100, 10);
}

static bool orientation(bool &reverse)
{
    MmioRegion pin = {};
    if (!mapMmio(pin, kOrientation, 0x1000)) return false;
    const uint32_t first = read(pin, 4);
    IODelay(100);
    const uint32_t second = read(pin, 4);
    unmapMmio(pin);
    if (first == UINT32_MAX || second == UINT32_MAX || ((first ^ second) & 1u)) return false;
    reverse = (first & 1u) != 0;
    return true;
}

static void stop()
{
    if (state.started) {
        change(state.phy, kPcsReset, 1, 1);
        change(state.phy, kPcsStart, 3, 0);
        change(state.phy, kPcsPower, 1, 0);
    }
    (void)gPs5169.applyUsb3(false, false);
    if (state.clocksChanged) {
        change(state.domain, kPhyReset, 1, 1);
        change(state.domain, kCommonReset, 1, 1);
        IODelay(10);
        change(state.gcc, kPipe, 1, 0);
        change(state.gcc, kPipeSource, 3, state.pipeSource);
        change(state.gcc, kCommonAux, 1, state.commonAux);
        change(state.gcc, kAux, 1, state.aux);
        if (!setAuxSource(state.auxConfig)) printf("TB520FU OTG: USB3 AUX restore timeout\n");
        change(state.domain, kCommonReset, 1, state.commonReset);
        change(state.domain, kPhyReset, 1, state.phyReset);
        if (!(state.pipe & 0x80000000u)) change(state.gcc, kPipe, 1, state.pipe);
        IODelay(10);
    }
    if (state.domainChanged) change(state.domain, kPower, 1u | (1u << 11), state.power);
    unmapMmio(state.phy);
    unmapMmio(state.domain);
    unmapMmio(state.gcc);
    if (state.rail && !voteLdog3(false)) printf("TB520FU OTG: USB3 ldog3 release failed\n");
    state = {};
}

static bool fail(const char *stage)
{
    printf("TB520FU OTG: USB3 unavailable stage=%s, retaining USB2\n", stage);
    stop();
    return false;
}

static bool start(volatile uint32_t *qs, bool invertPolarity, bool combo = false)
{
    if (state.ready) return true;
    if (!orientation(state.reverse)) return fail("orientation");
    if (invertPolarity) state.reverse = !state.reverse;
    if (!mapMmio(state.gcc, kGccUsb, 0x1000) || !mapMmio(state.domain, kGccPhy, 0x1000) ||
        !mapMmio(state.phy, kQmpBase, 0x3000)) return fail("map");
    state.power = read(state.domain, kPower);
    state.aux = read(state.gcc, kAux);
    state.commonAux = read(state.gcc, kCommonAux);
    state.pipe = read(state.gcc, kPipe);
    state.pipeSource = read(state.gcc, kPipeSource);
    state.auxConfig = read(state.gcc, kAuxConfiguration);
    state.phyReset = read(state.domain, kPhyReset);
    state.commonReset = read(state.domain, kCommonReset);
    if (state.power == UINT32_MAX || state.auxConfig == UINT32_MAX || state.pipeSource == UINT32_MAX ||
        state.phyReset == UINT32_MAX || state.commonReset == UINT32_MAX || state.aux == UINT32_MAX ||
        state.commonAux == UINT32_MAX || state.pipe == UINT32_MAX) return fail("clock registers");
    const bool inheritedAux = ((state.aux | state.commonAux) & 1u) != 0;
    const bool pipeRunning = (state.pipe & 0x80000001u) == 1u;
    if (pipeRunning || (inheritedAux && (state.auxConfig & 0x700u))) return fail("clock ownership");
    if (!voteLdog3(true)) return fail("ldog3");
    state.rail = true;
    state.domainChanged = true;
    change(state.domain, kPower, 1u, 0);
    if (!waitBits(state.domain, kPowerStatus, kPowerUpComplete, kPowerUpComplete, 200, 10))
        return fail("GDSC");
    change(state.domain, kPower, 1u << 11, 1u << 11);
    state.clocksChanged = true;
    if (state.pipe & 1u) change(state.gcc, kPipe, 1, 0);
    change(state.domain, kPhyReset, 1, 1);
    change(state.domain, kCommonReset, 1, 1);
    IODelay(10);
    change(state.domain, kCommonReset, 1, 0);
    change(state.domain, kPhyReset, 1, 0);
    if (!inheritedAux && !setAuxSource(1)) return fail("AUX source");
    change(state.gcc, kAux, 1, 1);
    change(state.gcc, kCommonAux, 1, 1);
    if (!waitBits(state.gcc, kAux, 0x80000001u, 1, 100, 10) ||
        !waitBits(state.gcc, kCommonAux, 0x80000001u, 1, 100, 10)) return fail("AUX gates");
    change(state.gcc, kPipeSource, 3, 0);
    change(state.gcc, kPipe, 1, 1);
    IODelay(10);
    if (!(read(state.gcc, kPipe) & 1u)) return fail("PIPE");
    const MmioRegion &phy = state.phy;
    change(phy, 0x08, 1, 1);
    change(phy, 0x1c, 0xf, 0xf);
    write(phy, 0x10, state.reverse ? 3u : 2u);
    write(phy, 0x00, combo ? 3u : 1u);
    change(phy, 0x1c, combo ? 0xfu : 0xcu, 0);
    change(phy, 0x0c, 3, 0);
    change(phy, 0x04, 1, 0);
    change(phy, kPcsPower, 1, 1);
    state.started = true;
    for (const auto &setting : kSm8650QmpInit) write(phy, setting.offset, setting.value);
    IODelay(20);
    (void)gPs5169.applyUsb3(true, state.reverse);
    if (!selectPipeClock(qs, true)) {
        (void)selectPipeClock(qs, false);
        return fail("PIPE selection");
    }
    change(phy, kPcsReset, 1, 0);
    change(phy, kPcsStart, 3, 3);
    IODelay(200);
    const bool ready = waitBits(phy, kPcsStatus, kPhyBusy, 0, 50, 200) &&
                       waitBits(state.gcc, kPipe, 0x80000001u, 1u, 100, 10);
    printf("TB520FU OTG: USB3 reverse=%u inv=%u status=%08x pipe=%08x ps5169=%u ready=%u\n",
           state.reverse ? 1u : 0u, invertPolarity ? 1u : 0u, read(phy, kPcsStatus),
           read(state.gcc, kPipe), gPs5169.present ? 1u : 0u, ready ? 1u : 0u);
    if (!ready || (read(phy, kPcsStart) & 3u) != 3u) {
        (void)selectPipeClock(qs, false);
        return fail("PCS");
    }
    state.ready = true;
    return true;
}

} // namespace Usb3Phy
