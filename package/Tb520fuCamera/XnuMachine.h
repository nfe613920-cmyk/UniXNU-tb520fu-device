// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Hardware.h"
#include "LapisSmmu.h"

class IOMemoryMap;
namespace lapis_camera {
inline bool cameraTtbr(unsigned context, size_t off)
{
    return !(context & 4095) && LapisSmmu::candidate((context>>12)-LapisSmmu::pages) &&
           (off==context+0x20 || off==context+0x28);
}
// Reject a Stage-2 transition at the XNU register boundary as well.
inline bool cameraStageWord(unsigned bank,size_t off,unsigned value)
{
    if (off==0x1000+bank*4) return value==0x1f300;
    if (off==0x1800+bank*4) return value==1;
    return true;
}
// ArmSmmu4KProgram uses these words only. A full controller mapping does
// not authorize 32-bit TTBR halves, adjacent banks, or writes to ID registers.
inline bool cameraBankWord(unsigned context,unsigned bank,size_t off,bool write)
{
    if (!LapisSmmu::candidate(bank) || context!=LapisSmmu::offset(bank) ||
        off>=SM8550_APPS_SMMU_SIZE || (off&3)) return false;
    if (off==0x20 || off==0x24 || off==0x28) return !write;
    if (off==0x1000+4*bank || off==0x1800+4*bank) return true;
    if (off<context || off-context>=4096) return false;
    switch (off-context) {
    case 0: case 0x10: case 0x30: case 0x38: case 0x3c: case 0x58: return true;
    case 0x610: case 0x7f0: return write;
    case 0x7f4: return !write;
    default: return false;
    }
}
class XnuMachine final : public Machine {
    struct Window { unsigned base, bytes; volatile uint8_t *ptr; IOMemoryMap *map; };
    Window windows[16]{};
    unsigned count=0, contextOffset=0, bankIndex=~0u;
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
    bool segment(const Memory &, unsigned offset, uint64_t &pa, unsigned &len) final;
    void freeMemory(Memory &) final;
    void sync(Memory &, bool forCpu) final;
    ArmSmmu4KIo registers(unsigned,unsigned) final;
public:
    XnuMachine() = default;
    XnuMachine(const XnuMachine &)=delete;
    XnuMachine &operator=(const XnuMachine &)=delete;
};
}
