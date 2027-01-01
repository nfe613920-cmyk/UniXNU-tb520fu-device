// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/Cci.h"
#include <initializer_list>
#include <cassert>
#include <cstdio>
using namespace lapis_camera;

#include "CameraCciModel.h"

int main() {
    for (unsigned m : {0u, 1u}) {
        Model regs;
        Cci<Model> c(regs);
        uint8_t b[2] = {};
        assert(!c.write(0x39, 0x100, 1));
        assert(c.configureAfterReset(m));
        assert(!c.read(0x39, 0x3f0, b, 3) && !c.read(0x39, 0, nullptr, 1));
        assert(c.read(0x39, 0x3f0, b, 2));
        assert(regs.words[1] == 0x30391 && regs.words[2] == 0xf0032b && regs.words[3] == 0x2a);
        assert(b[0] == 0x13 && b[1] == 0xa2);
        assert(c.write(0x39, 0x0100, 0x80));
        assert(regs.words[2] == 0x80000139 && regs.words[3] == 0x308);
        regs.error = true;
        assert(!c.write(0x39, 0x100, 1));
        regs.error = false;
        assert(!c.write(0x39, 0x100, 1));
        assert(c.configureAfterReset(m));
        regs.shortRead = true;
        assert(!c.read(0x39, 0x3f0, b, 2));
        regs.timeout = true;
        assert(c.configureAfterReset(m) && !c.write(0x39, 0x100, 1));
        assert(regs.waited == 50000);
    }
    puts("CCI master 0/1 queue, endian, error, FIFO and timeout checks passed");
}
