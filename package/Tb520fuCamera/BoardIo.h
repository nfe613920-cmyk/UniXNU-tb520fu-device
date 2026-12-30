// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Sensor.h"
#include "Rails.h"
#include "Cci.h"

namespace lapis_camera {
// The platform implements domain acquisition, clocks, GPIO, CCI reset and CSI.
// Only identify after the PMIC enable line has settled.
class BoardIo : public Io {
    struct Registers {
        volatile uint32_t *base = nullptr;
        uint32_t get(unsigned offset);
        void put(unsigned offset, uint32_t value);
        void waitUs(unsigned us);
    } regs;
    Cci<Registers> cci{regs};
    Rails rails;
    bool read(uint8_t sid, uint16_t reg, uint8_t *out, unsigned count) final;
    bool write(uint8_t sid, uint16_t reg, uint8_t value) final;
    bool ldo(unsigned index, bool on) final;
protected:
    bool identifyPmic();
    // Owner supplies its reset, clocked CCI aperture, valid until release().
    bool bindCci(const Profile &, uint64_t physical, volatile uint32_t *base);
};
}
