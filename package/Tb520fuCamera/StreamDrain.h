// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
namespace lapis_camera {
// Lite0 reports BUF_DONE through CSID or BUS. Reject floating reads and
// completions from another WM. ADDRESS_STATUS and the two targets use 256 B units.
constexpr bool ownFrameDone(unsigned bd, unsigned bus, unsigned addr,
                            unsigned first, unsigned second)
{
    return bd != ~0u && bus != ~0u && (bd || (bus & 2u)) &&
           (addr == first || addr == second);
}

// Only after the capture worker has relinquished CCI. Use the same 10-bit
// DAC as focus moves, without assuming DW9768 power-control semantics.
template<class Write, class Sleep>
bool parkGt9772b(int &pos, Write write, Sleep sleep)
{
    if (pos < 0 || pos > 1023) return false;
    while (pos) {
        const int next = pos > 32 ? pos - 32 : 0;
        if (!write(next)) return false;
        pos = next;
        sleep(3);
    }
    sleep(10);
    return true;
}

template<class Io> int drainStream(Io &io)
{
    if (!io.join()) return -50; // The writer still owns IFE, CCI and the DMA domain.
    const bool done = io.awaitFrame();
    const bool sensor = io.stopSensor();
    const bool writer = io.stopWriter();
    io.settle();
    if (!done) return -51;
    if (!sensor) return -52;
    if (!writer) return -53;
    if (!io.detach()) return -54;
    return 0;
}
}
