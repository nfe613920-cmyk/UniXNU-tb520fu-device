// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace lapis_camera {
// Private camera session only. Bus must hold the shared QUP1 lock and
// restore its mux on every exit. Never claim a rail already active on entry.
class Rails {
    uint8_t owned = 0;
    uint8_t chip = 0;
public:
    template<class Bus> bool identify(Bus &bus) {
        if (owned) return false;
        uint8_t id, state;
        chip = 0;
        if (!bus.read(0, id) || (id != 0x33 && id != 0x82) ||
            !bus.read(0x0e, state) || (state & 0x7f)) return false;
        chip = id;
        return true;
    }

    template<class Bus> bool set(Bus &bus, unsigned rail, bool on) {
        if (!chip || !rail || rail > 7) return false;
        const uint8_t bit = 1u << (rail-1);
        if (!on && !(owned & bit)) return true;
        uint8_t id, state;
        if (!bus.read(0, id) || id != chip || !bus.read(0x0e, state)) return false;
        if (on) {
            if ((state & 0x7f) != owned || (state & bit)) return false;
            // Raw selectors in lapis_wl2868c_camera_power_up, not millivolts.
            constexpr uint8_t selectors[] = {0x5a,0x5a,0xa2,0xa2,0xa2,0xa2,0x2c};
            if (!bus.writeChecked(rail + 2, selectors[rail-1])) return false;
            owned |= bit; // even a failed enable may have reached the PMIC
        }
        const uint8_t next = on ? (state | bit) : (state & ~bit);
        if (state != next && !bus.writeChecked(0x0e, next)) return false;
        if (!on) owned &= ~bit;
        return true;
    }
};
}
