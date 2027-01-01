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
