// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/Rails.h"
#include <cassert>
#include <cstdio>
using namespace lapis_camera;

struct Bus {
    uint8_t reg[15] = {};
    unsigned writes = 0;
    bool lostAck = false;
    bool read(uint8_t index, uint8_t &value) {
        assert(index == 0 || index == 14);
        value = reg[index];
        return true;
    }
    bool writeChecked(uint8_t index, uint8_t value) {
        assert((index >= 3 && index <= 9) || index == 14);
        reg[index] = value;
        ++writes;
        return !(index == 14 && lostAck);
    }
};
int main()
{
    Bus bus;
    Rails power;
    assert(!power.identify(bus) && !power.set(bus, 7, true));
    bus.reg[0] = 0x82;
    bus.reg[14] = 0x81;
    assert(!power.identify(bus) && !bus.writes);
    bus.reg[14] = 0x80;
    assert(power.identify(bus));
    assert(!power.set(bus, 0, true) && !power.set(bus, 8, false));
    for (unsigned rail = 1; rail <= 7; ++rail) {
        assert(power.set(bus, rail, true));
        assert(bus.reg[rail+2] == (rail <= 2 ? 0x5a : rail == 7 ? 0x2c : 0xa2));
        assert(!power.set(bus, rail, true));
    }
    assert(bus.reg[14] == 0xff);
    for (unsigned rail = 7; rail; --rail) assert(power.set(bus, rail, false));
    assert(bus.reg[14] == 0x80);
    bus.reg[0] = 0x33;
    assert(!power.set(bus, 1, true) && power.identify(bus));
    bus.lostAck = true;
    assert(!power.set(bus, 2, true) && bus.reg[14] == 0x82);
    bus.lostAck = false;
    bus.reg[14] |= 0x40;
    assert(power.set(bus, 2, false) && bus.reg[14] == 0xc0);
    assert(power.set(bus, 7, false) && bus.reg[14] == 0xc0);
    puts("PMIC identity, seven rails, foreign bits and lost ACK passed");
}
