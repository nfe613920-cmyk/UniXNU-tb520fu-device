// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/Sensor.h"
#include <cassert>
#include <cstdio>
using namespace lapis_camera;

struct Fake final : Io {
    unsigned fail = 0, calls = 0, rails = 0, writes = 0, reads = 0;
    bool held = false, enabled = false, high = false, armed = false, active = false;
    bool wrongId = false, wrongModule = false;
    const Profile *p = nullptr;
    bool tick() { return ++calls != fail; }
    bool acquire(const Profile &v) override {
        if (held || !tick()) return false;
        held = true;
        p = &v;
        assert(p->cci == (p->slot == 1) && p->master == (p->slot == 2));
        assert(p->phy == (p->slot == 0 ? 4 : p->slot == 1 ? 0 : 1));
        assert(p->lanes() == (p->slot == 2 ? 1 : 4));
        return true;
    }
    bool prepare() override { return held; }
    Result waitFrame() override { return Result::ok; }
    bool release(bool) override {
        assert(held && !enabled && !active && !rails && !high && !armed);
        held = false;
        return true;
    }
    bool ldo(unsigned i, bool on) override {
        assert(held && i >= 1 && i <= 7);
        if (on) rails |= 1u << (i-1);
        else rails &= ~(1u << (i-1));
        return tick();
    }
    bool clock(unsigned clk, unsigned hz) override {
        assert(held && clk == (p->slot == 0 ? 0 : p->slot == 1 ? 3 : 1));
        assert(!hz || hz == 19200000);
        enabled = hz != 0;
        if (!enabled) active = false;
        return tick();
    }
    bool reset(unsigned pin, bool state) override {
        assert(held && pin == (p->slot == 0 ? 7 : p->slot == 1 ? 109 : 15));
        high = state;
        return tick();
    }
    void delayUs(unsigned us) override { assert(held && us <= 10000); }
    bool read(uint8_t sid, uint16_t reg, uint8_t *b, unsigned n) override {
        assert(held && enabled && high && !writes);
        assert(rails == (p->slot == 0 ? 0x59 : p->slot == 1 ? 0x46 : 0x60));
        ++reads;
        if (sid == 0x50) {
            assert(p->slot == 1 && reg == 0x18 && n == 1);
            b[0] = wrongModule ? 10 : 11;
        } else {
            assert(n == 2 && sid == (p->slot == 0 ? 0x11 : p->slot == 1 ? 0x39 : 0x36));
            assert(reg == (p->slot == 2 ? 0x3107 : 0x03f0));
            unsigned id = p->slot == 0 ? 0x13a0 : p->slot == 1 ? 0x13a2 : 0xeb52;
            b[0] = id >> 8;
            b[1] = (id & 255) ^ wrongId;
        }
        return tick();
    }
    bool write(uint8_t sid, uint16_t reg, uint8_t val) override {
        assert(held && high && enabled && sid == p->sid && reads);
        ++writes;
        if (reg == 0x100) {
            if (val == 1) assert(armed);
            else assert(val == (p->slot == 1 ? 128 : 0));
            active = val == 1;
        }
        return tick();
    }
    bool receiver(const Profile &v, bool on) override {
        assert(held && &v == p);
        if (on) assert(!active && writes == (p->slot == 0 ? 497 : p->slot == 1 ? 872 : 117));
        armed = on;
        return tick();
    }
};

int main()
{
    unsigned injected = 0;
    for (unsigned slot = 0; slot < 3; ++slot) {
        Fake id;
        Sensor probeOnly(id);
        assert(probeOnly.probe(slot) == Result::ok);
        assert(!id.held && !id.writes && !id.armed && !id.rails && !id.active);
        assert(id.reads == (slot == 1 ? 2 : 1));
        Fake bus;
        Sensor s(bus), other(bus);
        assert(s.start(3) == Result::invalid && !bus.calls);
        assert(s.start(slot) == Result::ok && bus.active);
        assert(s.start(slot) == Result::busy && other.start(slot) == Result::busy);
        assert(s.probe(slot) == Result::busy && bus.active);
        assert(s.stop() == Result::ok && !bus.held);
        for (unsigned step = 1; step <= bus.calls; ++step) {
            Fake test;
            test.fail = step;
            Sensor probe(test);
            Result r = probe.start(slot);
            if (r == Result::ok) r = probe.stop();
            assert(r != Result::ok);
            assert(probe.stop() == Result::ok && !test.held && !test.active);
            ++injected;
        }
        Fake wrong;
        wrong.wrongId = true;
        Sensor reject(wrong);
        Identity stale{1,2,3,4};
        assert(reject.probe(slot,&stale)==Result::identity && !stale.chip && !stale.module &&
               !stale.slot && !stale.vendor && !wrong.held && !wrong.writes);
        assert(reject.start(slot) == Result::identity && !wrong.writes && !wrong.held);
        if (slot == 1) {
            wrong.wrongId = false;
            wrong.wrongModule = true;
            assert(reject.start(slot) == Result::identity && !wrong.writes && !wrong.held);
        }
    }
    printf("3 sensor paths, 4 rejected IDs, %u injected failures passed\n", injected);
}
