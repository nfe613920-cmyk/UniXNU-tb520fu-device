// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <cassert>
struct Model {
    unsigned cells[1024] = {}, words[5] = {}, count = 0, waited = 0;
    bool error = false, timeout = false, shortRead = false;
    unsigned get(unsigned addr) {
        assert(addr % 4 == 0 && addr < 4096);
        if (addr == 0x118 || addr == 0x218) cells[(addr+4)/4] = 0;
        return cells[addr/4];
    }
    void put(unsigned addr, unsigned value) {
        assert(addr % 4 == 0 && addr < 4096);
        cells[addr/4] = value;
        if (addr == 0xc08) cells[0xc0c/4] &= ~value;
        if (addr >= 0x310 && addr <= 0x610 && (addr & 255) == 16) {
            assert(count < 5);
            words[count++] = value;
            cells[(addr-12)/4] = count;
        }
        if (addr != 8) return;
        assert(value == 1 || value == 2 || value == 4 || value == 8);
        unsigned q = __builtin_ctz(value), base = 0x300 + 256*q;
        assert(get(base) == 5 && get(base+4) == 5 && count == 5);
        assert(words[0] == 6 && words[4] == 7);
        count = cells[(base+4)/4] = 0;
        if (timeout) return;
        unsigned status = (q & 1) ? 1 : 16;
        if (error) status |= 2;
        cells[0xc0c/4] = status << (q / 2 * 12);
        if (q & 1) {
            unsigned rx = q == 1 ? 0x118 : 0x218;
            cells[rx/4] = 0xa21372;
            cells[(rx+4)/4] = shortRead ? 0 : 1;
        }
    }
    void waitUs(unsigned n) { waited += n; }
};
