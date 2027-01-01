// SPDX-License-Identifier: BSD-2-Clause-Patent
// Queue layout: UniXNU-tb710fu@4c507c1 Tb710fuCamera.cpp, SM8650.
// Timing: lapis qcom,i2c_fast_mode. Only use on a powered, exclusively
// owned, reset controller with its 37.5 MHz source and IRQ masks set.
#pragma once
#include <stdint.h>

namespace lapis_camera {
template<class Registers> class Cci {
    Registers &regs;
    unsigned master;
    bool ready = false;

    void ack(uint32_t bits) {
        regs.put(0xc08, bits);
        regs.put(0xc00, 1);
    }
    bool submit(uint8_t sid, uint16_t reg, uint8_t value, uint8_t *bytes, unsigned n) {
        if (!ready || sid >= 128 || n > 2 || (n && !bytes)) return false;
        const unsigned q = master * 2 + (n ? 1 : 0);
        const unsigned fifo = 0x300 + q * 0x100;
        const unsigned rx = 0x118 + master * 0x100;
        const unsigned done = (n ? 1u : 16u) << (master * 12);
        const unsigned errors = master ? 0x60ee6000u : 0x18000ee6u;
        // A failed transaction poisons this session until a fresh controller reset.
        ready = false;
        if (regs.get(fifo + 4) || (n && regs.get(rx + 4))) return false;
        ack(done | errors);
        auto push = [&](unsigned w) { regs.put(fifo + 16, w); };
        push(6); // LOCK
        push(1 | (unsigned(sid) << 4) | (3u << 16));
        const unsigned address = (reg & 0xff00u) | ((reg & 255u) << 16);
        push(address | (n ? 0x2bu : (0x39u | (unsigned(value) << 24))));
        push(n ? (10u | (n << 4)) : 0x308u);
        push(7); // UNLOCK
        if (regs.get(fifo + 4) != 5) return false;
        regs.put(fifo, 5);
        regs.put(8, 1u << q);
        for (unsigned attempt = 0; attempt < 5000; ++attempt) {
            const auto status = regs.get(0xc0c) & (done | errors);
            if (!status) { regs.waitUs(10); continue; }
            ack(status);
            if (status & errors) return false;
            if (n) {
                if (regs.get(rx + 4) != 1) return false;
                unsigned word = regs.get(rx);
                for (unsigned i = 0; i < n; ++i) bytes[i] = uint8_t(word >> (8 + i*8));
            }
            ready = true;
            return true;
        }
        return false;
    }
public:
    explicit Cci(Registers &r) : regs(r), master(0) {}
    bool configureAfterReset(unsigned m) {
        ready = false;
        master = m;
        if (master > 1) return false;
        const unsigned base = 0x100 + master * 0x100;
        regs.put(base, 0x260038);
        regs.put(base + 4, 0x280028);
        regs.put(base + 8, 0x160023);
        regs.put(base + 12, 0x3e);
        regs.put(base + 16, 0x163);
        ready = true;
        return true;
    }
    bool read(uint8_t sid, uint16_t reg, uint8_t *p, unsigned n) {
        return n && submit(sid, reg, 0, p, n);
    }
    bool write(uint8_t sid, uint16_t reg, uint8_t v) {
        return submit(sid, reg, v, nullptr, 0);
    }
};
}
