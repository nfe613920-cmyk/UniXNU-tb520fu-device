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

}
