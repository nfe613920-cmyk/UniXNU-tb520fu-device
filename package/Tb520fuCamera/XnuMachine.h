// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Hardware.h"

class IOMemoryMap;
namespace lapis_camera {
inline bool cameraTtbr(unsigned context, size_t off)
{
    return context && !(context & 4095) && context<=SM8550_APPS_SMMU_SIZE-4096 &&
           (off==context+0x20 || off==context+0x28);
}
class XnuMachine final : public Machine {
    struct Window { unsigned base, bytes; volatile uint8_t *ptr; IOMemoryMap *map; };
    Window windows[14]{};
    unsigned count=0, contextOffset=0;
    uint8_t *db=nullptr;
    void *locks[2]{};
    volatile uint8_t *at(unsigned a, unsigned n);
    bool open(unsigned a, unsigned n) final;
    void close() final;
    unsigned get(unsigned a) final;
    void put(unsigned a, unsigned v) final;
    void delay(unsigned us) final;
    bool lock(Shared s) final;
    void unlock(Shared s) final;
    unsigned irq(unsigned mask, unsigned value) final;
    bool lookup(const char *name, QcomRpmhResource &res) final;
    bool allocate(Memory &, unsigned bytes, unsigned bits) final;
    void freeMemory(Memory &) final;
    void sync(Memory &, bool forCpu) final;
    ArmSmmu4KIo registers(unsigned) final;
public:
    XnuMachine() = default;
    XnuMachine(const XnuMachine &)=delete;
    XnuMachine &operator=(const XnuMachine &)=delete;
};
}
