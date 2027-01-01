// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace lapis_uvc {
// Called on the camera boot thread, never under a USB workloop gate.
// Hold all ports awake together. A slow first port must not block its peers.
template <typename Bus>
void enumerate(Bus &bus, unsigned count)
{
    constexpr unsigned tickMs = 10, maxTicks = 200;
    constexpr unsigned retryTicks[] = { 16, 32, 64, 64 };
    struct State {
        unsigned next = 0, tries = 0, ready = 0;
        bool held = false;
    } state[3]{};
    if (count > 3) return;

    for (unsigned i = 0; i < count; ++i) {
        if (bus.present(i)) state[i].held = bus.hold(i);
    }
    for (unsigned t = 0; t < maxTicks; ++t) {
        bool done = true, sent = false;
        for (unsigned i = 0; i < count; ++i) {
            if (!bus.present(i) || bus.attached(i)) continue;
            done = false;
            auto &s = state[i];
            if (!bus.awake(i)) {
                s.ready = 0;
                continue;
            }
            // Require two consecutive observations after the PM transition.
            if (++s.ready < 2 || sent || t < s.next || s.tries >= 4 || bus.creating(i)) continue;
            if (bus.attached(i)) continue;
            s.next = t + retryTicks[s.tries++];
            bus.reset(i);
            sent = true;
        }
        if (done) break;
        bus.sleep(tickMs);
    }
    for (unsigned i = 0; i < count; ++i) {
        if (bus.present(i)) bus.activate(i);
    }
    bus.sleep(80);
    for (unsigned i = 0; i < count; ++i) {
        if (state[i].held) bus.release(i);
    }
}
} // namespace lapis_uvc
