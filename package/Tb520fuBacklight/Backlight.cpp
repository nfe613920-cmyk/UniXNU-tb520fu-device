// SPDX-License-Identifier: BSD-2-Clause-Patent
// Internal display ranges and worker pattern: UniXNU-tb710fu@4c507c1.
// Open-drain transport: onepluspad-2pro-macos@c5dee36f Sm8750BitI2c.h.
// SM8650 pin pairs from lapis live.dts. Keep firmware power and bias untouched.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include "Level.h"
#include "../LapisQup1.h"

IOLock *lapis_qup::lock()
{
    static IOLock *shared;
    IOLock *value = __atomic_load_n(&shared, __ATOMIC_ACQUIRE);
    if (value) return value;
    auto *fresh = IOLockAlloc();
    if (!fresh) return nullptr;
    if (__atomic_compare_exchange_n(&shared, &value, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return fresh;
    IOLockFree(fresh);
    return value;
}

namespace {
using namespace lapis_bl;
using namespace lapis_i2c;

struct Bus : lapis_qup::Bus {
    bool read(Dac &v)
    {
        uint8_t lo = TB520FU_KTZ8866_REG_LSB, hi = TB520FU_KTZ8866_REG_MSB;
        return master.writeRead(TB520FU_KTZ8866_I2C_ADDR, &lo, 1, &v.lo, 1) == I2c::ok &&
               master.writeRead(TB520FU_KTZ8866_I2C_ADDR, &hi, 1, &v.hi, 1) == I2c::ok;
    }

    bool setVerified(Dac v)
    {
        const uint8_t lo[] = {TB520FU_KTZ8866_REG_LSB, v.lo};
        const uint8_t hi[] = {TB520FU_KTZ8866_REG_MSB, v.hi};
        Dac got;
        return master.write(TB520FU_KTZ8866_I2C_ADDR, lo, 2) == I2c::ok &&
               master.write(TB520FU_KTZ8866_I2C_ADDR, hi, 2) == I2c::ok &&
               read(got) && got.lo == v.lo && got.hi == v.hi;
    }
};

// One boot-lifetime internal panel. Lock covers mux save/restore and both DACs.
IOLock *pairLock;
thread_call_t worker;
unsigned requested, current;
bool fault, suspended;
unsigned saved;

Result transfer(unsigned target, bool transition=false)
{
    Bus bus[2];
    if (!bus[0].open(0) || !bus[1].open(1)) return Result::unavailable;
    return apply(bus, target, current, transition);
}

void update(thread_call_param_t context, thread_call_param_t)
{
    auto *display = static_cast<IOService *>(context);
    IOLockLock(pairLock);
    unsigned target = __atomic_load_n(&requested, __ATOMIC_ACQUIRE);
    if (!suspended && !fault && target != current) {
        Result result = transfer(target);
        if (result == Result::ok) {
            display->setProperty("LapisBacklightLevel", current, 32);
        } else {
            fault = result == Result::uncertain;
            display->setProperty("LapisBacklightError", unsigned(result), 32);
            IOLog("lapis: dual KTZ8866 update failed (%u)\n", unsigned(result));
        }
    }
    IOLockUnlock(pairLock);
}

static bool add_brightness_range(OSDictionary *parameters, const char *name,
                                 uint32_t min, uint32_t max, uint32_t value)
{
    OSDictionary *range = OSDictionary::withCapacity(3);
    if (!range) return false;
    OSNumber *minimum = OSNumber::withNumber(min, 32);
    OSNumber *maximum = OSNumber::withNumber(max, 32);
    OSNumber *initial = OSNumber::withNumber(value, 32);
    const bool ok = minimum && maximum && initial &&
                    range->setObject("min", minimum) && range->setObject("max", maximum) &&
                    range->setObject("value", initial) && parameters->setObject(name, range);
    OSSafeReleaseNULL(minimum);
    OSSafeReleaseNULL(maximum);
    OSSafeReleaseNULL(initial);
    range->release();
    return ok;
}
}

extern "C" void lapis_backlight_register(IOService *display)
{
    if (pairLock) return;
    pairLock = lapis_qup::lock();
    if (!pairLock) return;
    IOLockLock(pairLock);
    Result result = transfer(0);
    IOLockUnlock(pairLock);
    IOLog("lapis: dual KTZ8866 probe=%u level=%u\n", unsigned(result), current);
    if (result != Result::ok) return;
    auto *params = OSDictionary::withCapacity(2);
    if (!params) return;
    constexpr unsigned ceiling = maxNits * 1000;
    auto call = thread_call_allocate_with_options(update, display, THREAD_CALL_PRIORITY_KERNEL,
                                                  THREAD_CALL_OPTIONS_ONCE);
    if (call && add_brightness_range(params, "brightness", minimum, maximum, current) &&
        add_brightness_range(params, "BrightnessMilliNits", 1, ceiling, current * ceiling / maximum) &&
        display->setProperty("IODisplayParameters", params) &&
        display->setProperty("external", false) && display->setProperty("backlight-control", true)) {
        display->retain();
        display->setProperty("LapisBacklightLevel", current, 32);
        __atomic_store_n(&worker, call, __ATOMIC_RELEASE);
    } else if (call) {
        thread_call_free(call);
    }
    params->release();
}

extern "C" void lapis_backlight_submit(uint64_t bits)
{
    auto call = __atomic_load_n(&worker, __ATOMIC_ACQUIRE);
    unsigned level = swapLevel(bits);
    if (call && level && __atomic_exchange_n(&requested, level, __ATOMIC_ACQ_REL) != level)
        thread_call_enter(call);
}

extern "C" int lapis_backlight_is_off(void)
{
    return __atomic_load_n(&suspended, __ATOMIC_ACQUIRE) ? 1 : 0;
}

// Sleep changes only the paired DACs under the existing SE6/SE7 lock.
extern "C" void lapis_backlight_standby(bool sleep)
{
    if (!__atomic_load_n(&worker,__ATOMIC_ACQUIRE)) return;
    IOLockLock(pairLock);
    if (sleep!=suspended && !fault) {
        if (sleep) saved=current;
        unsigned level=__atomic_load_n(&requested,__ATOMIC_ACQUIRE);
        auto rc=transfer(sleep?0:(level?level:saved),true);
        if (rc==Result::ok) suspended=sleep;
        else IOLog("lapis standby: DAC transition error %u\n",unsigned(rc));
    }
    IOLockUnlock(pairLock);
}

// Consult the verified DAC cache, without initiating a transaction.
extern "C" bool lapis_panel_lit()
{
    if (!__atomic_load_n(&worker,__ATOMIC_ACQUIRE) || !IOLockTryLock(pairLock)) return false;
    bool lit=!suspended && !fault && current>=minimum;
    IOLockUnlock(pairLock);
    return lit;
}
