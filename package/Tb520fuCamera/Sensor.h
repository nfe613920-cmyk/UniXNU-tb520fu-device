// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include "Raw10.h"

namespace lapis_camera {
struct Power { uint8_t kind; uint32_t value; uint8_t ms; };
struct Write { uint16_t reg; uint8_t value; uint32_t us; };
template<class T> struct Span {
    const T *data;
    unsigned count;
    const T *begin() const { return data; }
    const T *end() const { return data + count; }
};
template<class T, unsigned N> constexpr Span<T> span(const T (&a)[N]) { return {a, N}; }
struct Profile {
    uint8_t slot, cci, master, phy, mclk, reset, sid;
    uint16_t idReg, moduleId;
    Span<Power> up, down;
    Span<Write> config, start, stop;
    unsigned width() const { return Raw10::mode(slot).width; }
    unsigned height() const { return Raw10::mode(slot).height; }
    unsigned lanes() const { return slot == 2 ? 1 : 4; }
};

// Only returned after a matching chip/module ID and successful shutdown.
struct Identity {
    uint16_t chip, module;
    uint8_t slot, vendor;
};

enum class Result { ok, invalid, busy, power, read, identity, configure, receiver, stream, timeout, fault, cleanup };

// Caller serializes operations. acquire() must also exclude other clients of the
// camera power domain and provide the privacy indicator. prepare() verifies
// the PMIC under this lease. Even failed preparation requires release().
// The board's ldo() backend must lock lapis_qup::lock() across each SE6 RMW.
struct Io {
    virtual bool acquire(const Profile &) = 0;
    virtual bool prepare() = 0;
    virtual bool release(bool keepFrame) = 0;
    virtual Result waitFrame() = 0;
    virtual bool ldo(unsigned index, bool on) = 0;
    virtual bool clock(unsigned mclk, unsigned hz) = 0;
    virtual bool reset(unsigned pin, bool high) = 0;
    virtual void delayUs(unsigned us) = 0;
    // Per-transfer 7-bit SID. The sensor and EEPROM share a CCI controller.
    virtual bool read(uint8_t sid, uint16_t reg, uint8_t *bytes, unsigned n) = 0;
    virtual bool write(uint8_t sid, uint16_t reg, uint8_t value) = 0;
    virtual bool receiver(const Profile &, bool arm) = 0;
protected:
    ~Io() = default;
};

class Sensor {
    Io &io;
    const Profile *p = nullptr;
    unsigned touched = 0;
    bool armed = false, streaming = false;
    bool power(Power step, bool on);
    bool send(Span<Write> table);
    Result identity(Identity *out);
    Result powerAndIdentify(unsigned slot, Identity *out=nullptr);
    Result unwind(Result status, bool captureDone = false);
public:
    explicit Sensor(Io &backend) : io(backend) {}
    Sensor(const Sensor &) = delete;
    Sensor &operator=(const Sensor &) = delete;
    ~Sensor() { stop(); }
    // Powers the selected module, reads IDs only, then powers it down.
    Result probe(unsigned slot, Identity *out=nullptr);
    Result start(unsigned slot);
    Result capture(unsigned slot);
    Result stop() { return unwind(Result::ok); }
};
}
