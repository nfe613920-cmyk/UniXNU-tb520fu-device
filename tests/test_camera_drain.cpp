// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/StreamDrain.h"
#include <cassert>
#include <cstdio>
using lapis_camera::ownFrameDone;
static_assert(ownFrameDone(1,0,0x2000,0x2000,0x8000));
static_assert(ownFrameDone(0,2,0x8000,0x2000,0x8000));
static_assert(!ownFrameDone(0,0,0x8000,0x2000,0x8000));
static_assert(!ownFrameDone(1,0,0x8100,0x2000,0x8000));
static_assert(!ownFrameDone(~0u,0,0x8000,0x2000,0x8000));
static_assert(!ownFrameDone(0,~0u,0x8000,0x2000,0x8000));

struct Mock {
    unsigned fault, step = 0;
    bool join() { assert(step++ == 0); return !(fault & 1); }
    bool awaitFrame() { assert(step++ == 1); return !(fault & 2); }
    bool stopSensor() { assert(step++ == 2); return !(fault & 4); }
    bool stopWriter() { assert(step++ == 3); return !(fault & 8); }
    void settle() { assert(step++ == 4); }
    bool detach() { assert(step++ == 5); return !(fault & 16); }
};
int main() {
    for (int start = -1; start <= 1024; ++start) {
        const int steps = (start + 31) / 32;
        for (int fail = 0; fail <= steps; ++fail) {
            int pos = start, writes = 0, ms = 0;
            const bool ok = lapis_camera::parkGt9772b(pos, [&](int next) {
                assert(next >= 0 && next < pos && pos - next <= 32);
                return ++writes != fail;
            }, [&](int delay) { ms += delay; });
            if (start < 0 || start > 1023) assert(!ok && !writes && !ms);
            else if (fail) assert(!ok && writes == fail && pos == start - 32*(fail-1) && ms == 3*(fail-1));
            else assert(ok && !pos && writes == steps && ms == 3*steps + 10);
        }
    }
    puts("GT9772B 1024 positions, invalid bounds and every failed step passed");
    for (unsigned faults = 0; faults < 32; ++faults) {
        Mock io{faults};
        int result = lapis_camera::drainStream(io);
        assert(result == (faults ? -50 - __builtin_ctz(faults) : 0));
        assert(io.step == ((faults & 1) ? 1u : (faults & 14) ? 5u : 6u));
    }
    puts("Camera drain ownership, stop order and 32 fault combinations passed");
}
