// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "BoardIo.h"
#include "../LapisQup1.h"

namespace lapis_camera {
namespace {
struct Pmic : lapis_qup::Bus {
    bool read(uint8_t reg, uint8_t &value) {
        return master.writeRead(0x2f, &reg, 1, &value, 1) == lapis_i2c::I2c::ok;
    }
    bool writeChecked(uint8_t reg, uint8_t value) {
        uint8_t msg[] = {reg, value}, confirm;
        return master.write(0x2f, msg, 2) == lapis_i2c::I2c::ok &&
               read(reg, confirm) && confirm == value;
    }
};

template<class Action> bool locked(Action action)
{
    auto *mutex = lapis_qup::lock();
    if (!mutex) return false;
    IOLockLock(mutex);
    bool result;
    {
        Pmic bus;
        result = bus.open(0) && action(bus);
    } // restore SE6 before unlocking; no sleeps or CCI traffic in this scope
    IOLockUnlock(mutex);
    return result;
}
}

bool BoardIo::identifyPmic()
{
    return locked([this](Pmic &bus) { return rails.identify(bus); });
}

bool BoardIo::ldo(unsigned index, bool on)
{
    return locked([this, index, on](Pmic &bus) { return rails.set(bus, index, on); });
}

uint32_t BoardIo::Registers::get(unsigned offset)
{
    uint32_t v = base[offset / 4];
    __asm__ volatile("dmb osh" ::: "memory");
    return v;
}

void BoardIo::Registers::put(unsigned offset, uint32_t value)
{
    base[offset / 4] = value;
    __asm__ volatile("dmb osh" ::: "memory");
}

void BoardIo::Registers::waitUs(unsigned us) { IODelay(us); }

bool BoardIo::bindCci(const Profile &p, uint64_t physical, volatile uint32_t *base)
{
    regs.base = nullptr;
    if (!base || p.cci > 1 || physical != 0xac15000u + p.cci * 4096u) return false;
    regs.base = base;
    return cci.configureAfterReset(p.master);
}

bool BoardIo::read(uint8_t sid, uint16_t reg, uint8_t *out, unsigned count)
{
    return regs.base && cci.read(sid, reg, out, count);
}

bool BoardIo::write(uint8_t sid, uint16_t reg, uint8_t value)
{
    return regs.base && cci.write(sid, reg, value);
}
}
