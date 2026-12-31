// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lenovo TB520FU (lapis, SM8650) USB 2.0 SNPS eUSB2 HSPHY (0x088e3000) and
// PM8550B eUSB2 Repeater (SPMI PPID 0x7fd, 0xfd00) host/device re-initialization.
//
// Implements Linux tb520fu-linux qcom,host-usb2-phy-reinit-quirk (dwc3-qcom.c)
// with exact hardware tuning from inputs/tb520fu/device-dump/live.dts:
//   qcom,eusb2-repeater@fd00: qcom,param-override-seq =
//     <0x0d 0x51 0x02 0x54 0x07 0x57 0x06 0x53 0x00 0x59>;
//   hsphy@88e3000: vdd=ldoi1 (880 mV), vdda12=ldoi3 (1200 mV), reset=0x00112000;
//   repeater@fd00: vdd18=ldob15 (1800 mV), vdd3=ldob5 (3104 mV).
#pragma once
#include <stdint.h>

namespace tb520fu_usb2 {

constexpr uint64_t kGccUsb30Base   = 0x00139000ULL;
constexpr uint64_t kGccHsphyReset  = 0x00112000ULL;
constexpr uint64_t kTcsrClkrefBase = 0x01ff1000ULL;
constexpr uint64_t kSnpsHsphyBase  = 0x088e3000ULL;
constexpr uint32_t kTcsrWrapperXo  = 0x108u;
constexpr uint32_t kTcsrPhyXo      = 0x118u;

constexpr uint32_t kRepeaterPpid   = 0x7fdu;
constexpr uint8_t  kRptrStatusReg  = 0x08u;
constexpr uint8_t  kRptrReadyBit   = 0x80u;
constexpr uint8_t  kRptrEnableReg  = 0x46u;
constexpr uint8_t  kRptrEnableVal  = 0x80u;
constexpr uint8_t  kRptrForceEn5   = 0xe8u;
constexpr uint8_t  kRptrForceVal5  = 0xedu;
constexpr uint8_t  kRptrHostClkBit = 0x40u;

struct RegByte {
    uint8_t reg;
    uint8_t val;
};

// Exact TB520FU live.dts line 12608 qcom,param-override-seq (value, reg) -> (reg, val).
static constexpr RegByte kTb520fuRepeaterTune[] = {
    {0x51u, 0x0du}, // TUNE_IUSB2 (amplitude)
    {0x54u, 0x02u}, // TUNE_SQUELCH_U
    {0x57u, 0x07u}, // TUNE_HS_PREEMPHASIS
    {0x53u, 0x06u}, // TUNE_HSDISC (disconnect threshold)
    {0x59u, 0x00u}, // TUNE_USB2_RES
};

struct MaskedWrite {
    uint16_t offset;
    uint32_t mask;
    uint32_t value;
};

// Linux phy-snps-eusb2.c QCOM SM8650 sequence for 38.4 MHz ref clock.
static constexpr MaskedWrite kSnpsHsphyInit[] = {
    {0x094u, 0x02u, 0x02u}, {0x050u, 0x02u, 0x02u}, {0x054u, 0x09u, 0x09u},
    {0x130u, 0x04u, 0x04u}, {0x098u, 0x40u, 0x00u}, {0x0b8u, 0x01u, 0x01u},
    {0x054u, 0x70u, 0x40u}, {0x05cu, 0xffu, 0xc8u}, {0x060u, 0x0fu, 0x00u},
    {0x058u, 0xfeu, 0x00u}, {0x068u, 0xfcu, 0x20u}, {0x068u, 0x03u, 0x01u},
    {0x06cu, 0x1fu, 0x10u}, {0x070u, 0x07u, 0x00u}, {0x06cu, 0xc0u, 0x40u},
    {0x064u, 0x10u, 0x10u}, {0x07cu, 0x07u, 0x00u}, {0x07cu, 0x60u, 0x40u},
    {0x07cu, 0x18u, 0x08u}, {0x078u, 0x38u, 0x18u}, {0x078u, 0xc0u, 0x00u},
    {0x064u, 0x0cu, 0x0cu}, {0x03cu, 0x01u, 0x01u}, {0x054u, 0x02u, 0x02u},
    {0x054u, 0x04u, 0x00u}, {0x050u, 0x02u, 0x00u}, {0x064u, 0x08u, 0x00u},
    {0x094u, 0x02u, 0x00u},
};

struct RailSpec {
    const char *name;
    uint32_t millivolts;
};

static constexpr RailSpec kUsb2Rails[] = {
    {"ldoi1",  880u},
    {"ldoi3",  1200u},
    {"ldob15", 1800u},
    {"ldob5",  3104u},
};

// Pure host-testable PM8550B eUSB2 repeater full reinit sequence:
//   disable (0x46=0) -> 1ms -> enable (0x46=0x80) -> poll 0x08 bit7 ->
//   write TB520FU live.dts tuning -> set host/device 19.2 MHz clock force (0xe8/0xed).
template <class SpmiRead, class SpmiWrite, class DelayUs>
bool reinitRepeater(SpmiRead rd, SpmiWrite wr, DelayUs delayUs,
                    bool host, bool powerCycle, uint8_t *statusOut = nullptr)
{
    if (powerCycle) {
        if (!wr(kRptrEnableReg, 0x00u)) return false;
        delayUs(1000u);
    }
    if (!wr(kRptrEnableReg, kRptrEnableVal)) return false;
    bool ready = false;
    uint8_t status = 0;
    for (unsigned attempt = 0; attempt < 100u; ++attempt) {
        if (!rd(kRptrStatusReg, status)) return false;
        if (status & kRptrReadyBit) {
            ready = true;
            break;
        }
        delayUs(100u);
    }
    if (statusOut) *statusOut = status;
    if (!ready) return false;

    for (const auto &entry : kTb520fuRepeaterTune) {
        if (!wr(entry.reg, entry.val)) return false;
    }
    const uint8_t force = host ? kRptrHostClkBit : 0x00u;
    return wr(kRptrForceEn5, force) && wr(kRptrForceVal5, force);
}

// Pure host-testable SNPS eUSB2 HSPHY reset + 28-step SM8650 init + state check.
template <class RdRst, class WrRst, class RdXo, class WrXo, class RdPhy, class WrPhy, class DelayUs>
bool reinitSnpsHsphy(RdRst rdRst, WrRst wrRst,
                     RdXo rdXo, WrXo wrXo,
                     RdPhy rdPhy, WrPhy wrPhy,
                     DelayUs delayUs,
                     uint32_t *stateSummaryOut = nullptr)
{
    uint32_t xo = rdXo(kTcsrPhyXo);
    if (xo == 0xffffffffu) return false;
    if (!(xo & 1u)) {
        wrXo(kTcsrPhyXo, xo | 1u);
        delayUs(10u);
        xo = rdXo(kTcsrPhyXo);
    }
    if (!(xo & 1u)) return false;

    const uint32_t rst = rdRst(0u);
    if (rst == 0xffffffffu) return false;
    wrRst(0u, rst | 1u);
    delayUs(125u);
    wrRst(0u, rdRst(0u) & ~1u);
    delayUs(10u);
    if (rdRst(0u) & 1u) return false;

    for (const auto &w : kSnpsHsphyInit) {
        const uint32_t cur = rdPhy(w.offset);
        if (cur == 0xffffffffu) return false;
        wrPhy(w.offset, (cur & ~w.mask) | (w.value & w.mask));
        (void)rdPhy(w.offset);
    }
    delayUs(2000u);

    const uint32_t c0 = rdPhy(0x3cu);
    const uint32_t c5 = rdPhy(0x50u);
    const uint32_t cm0 = rdPhy(0x54u);
    const uint32_t c2 = rdPhy(0x64u);
    if (stateSummaryOut) {
        *stateSummaryOut = ((c0 & 0xffu) << 0) | ((c5 & 0xffu) << 8) |
                           ((cm0 & 0xffu) << 16) | ((c2 & 0xffu) << 24);
    }
    return (cm0 & 9u) == 9u && !(cm0 & 4u) && !(c5 & 2u) &&
           (c0 & 1u) && !(c0 & (3u << 3)) && (!(c2 & 8u) || (c2 & 4u));
}

} // namespace tb520fu_usb2
