// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Sensor.h"
namespace lapis_camera {
namespace {
#include "LapisTables.inc"
constexpr const Profile *profiles[] = {&p0, &p1, &p2};
}

bool Sensor::power(Power s, bool on)
{
    if (s.kind == 0) return io.clock(p->mclk, on ? s.value : 0);
    if (s.kind == 8) return io.reset(p->reset, on && s.value);
    if (s.kind < 13 || s.kind > 19) return false;
    // PixelOS camera.ko: cam_sensor_core_power_up subtracts 13. The
    // lapis_wl2868c path selects the rail by type, not by config_val.
    // In particular front type 14 has value 0 yet still enables LDO2.
    return io.ldo(s.kind - 12, on);
}

Result Sensor::identity(Identity *out)
{
    uint8_t bytes[2] = {};
    if (!io.read(p->sid, p->idReg, bytes, 2)) return Result::read;
    unsigned id = (unsigned(bytes[0]) << 8) | bytes[1];
    uint16_t chip=uint16_t(id);
    uint8_t vendor=0;
    if (p->slot == 1) {
        if (id != 0x13a2) return Result::identity;
        // cam_sensor_match_id compares chip ID to module ID minus EEPROM[0x18].
        if (!io.read(0x50, 0x18, &vendor, 1)) return Result::read;
        id += vendor;
    }
    if (id!=p->moduleId) return Result::identity;
    if (out) *out={chip,p->moduleId,p->slot,vendor};
    return Result::ok;
}

bool Sensor::send(Span<Write> table)
{
    for (auto w : table) {
        if (!io.write(p->sid, w.reg, w.value)) return false;
        if (w.us) io.delayUs(w.us);
    }
    return true;
}

Result Sensor::powerAndIdentify(unsigned slot, Identity *out)
{
    if (slot >= sizeof(profiles)/sizeof(*profiles)) return Result::invalid;
    if (p || !io.acquire(*profiles[slot])) return Result::busy;
    p = profiles[slot];
    if (!io.prepare()) return unwind(Result::power);
    for (auto s : p->up) {
        touched |= 1u << s.kind; // a timed-out write may already have landed
        if (!power(s, true)) return unwind(Result::power);
        io.delayUs(s.ms * 1000u);
    }
    Result status = identity(out);
    return status == Result::ok ? status : unwind(status);
}

Result Sensor::probe(unsigned slot, Identity *out)
{
    if (out) *out={};
    Identity verified{};
    Result status=powerAndIdentify(slot,&verified);
    if (status==Result::ok) status=stop();
    if (status==Result::ok && out) *out=verified;
    return status;
}

Result Sensor::start(unsigned slot)
{
    Result status = powerAndIdentify(slot);
    if (status != Result::ok) return status;
    if (!send(p->config)) return unwind(Result::configure);
    armed = true;
    if (!io.receiver(*p, true)) return unwind(Result::receiver);
    streaming = true;
    if (!send(p->start)) return unwind(Result::stream);
    return Result::ok;
}

Result Sensor::capture(unsigned slot)
{
    Result r = start(slot);
    if (r != Result::ok) return r;
    return unwind(io.waitFrame(), true);
}

Result Sensor::unwind(Result status, bool captureDone)
{
    if (!p) return status;
    bool ok = true;
    if (streaming && !send(p->stop)) ok = false;
    streaming = false;
    if (armed && !io.receiver(*p, false)) ok = false;
    else armed = false;
    for (auto s : p->down) {
        if (!(touched & (1u << s.kind))) continue;
        if (power(s, false)) touched &= ~(1u << s.kind);
        else ok = false;
        io.delayUs(s.ms * 1000u);
    }
    if (armed || touched || !io.release(captureDone && ok && status==Result::ok)) return Result::cleanup; // retain lease, allow explicit stop retry
    p = nullptr;
    return ok ? status : Result::cleanup;
}
}
