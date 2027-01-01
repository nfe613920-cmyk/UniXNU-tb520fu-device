// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Controller.h"
#include "CaptureLease.h"
#include "../Tb520fuIris/Sm8550AppsSmmu.h"
#include "../Tb520fuA750/QcomRpmh.h"
#include "ArmSmmu4KProgram.h"

namespace lapis_camera {
// Supplied by the camera service. No default grants. Hold privacy indicator,
// both IFE/SFE masters idle, clock/pin ownership and IRQ policy through leave.
// The shared voter supplies aggregate ARC/BCM words with and without this
// client (mxc, mmcx, mx, MM1, MM0). LDOI3 stays on at 1200 mV throughout.
// LDOI2 must be exclusively available and initially off.
struct Owner {
    virtual bool enter(const Profile &, uint8_t &settle, uint8_t &laneMask) = 0;
    virtual Ife2Authority *ife2() const { return nullptr; }
    virtual unsigned ife2Lease() const { return 0; }
    virtual bool resources(unsigned mm, unsigned ldo) = 0;
    virtual bool ownsRailVote(unsigned address) const = 0;
    virtual bool physicalRail(bool on) = 0;
    virtual unsigned grantedBank() const = 0;
    virtual bool routes(unsigned first,unsigned second) const = 0;
    virtual bool geometry(unsigned id1) = 0;
    virtual bool aggregate(unsigned mm0, const uint32_t minimum[5], uint32_t active[5], uint32_t idle[5]) = 0;
    virtual bool bankIrq(unsigned bank, bool install) = 0;
    virtual bool fenceWriters() = 0;
    virtual bool indicated() = 0;
    virtual void receiverArmed() {}
    virtual bool receiverError() = 0;
    virtual void leave() = 0;
protected:
    ~Owner() = default;
};

struct Memory { void *va; uint64_t pa; unsigned bytes; void *handle; };
enum class Shared { rpmh, smmu };
struct Machine {
    virtual bool open(unsigned base, unsigned bytes) = 0;
    virtual void close() = 0;
    virtual uint32_t get(unsigned addr) = 0;
    virtual void put(unsigned addr, uint32_t v) = 0;
    virtual void delay(unsigned us) = 0;
    virtual bool lock(Shared) = 0;
    virtual void unlock(Shared) = 0;
    virtual unsigned irq(unsigned mask, unsigned value) = 0;
    virtual bool lookup(const char *name, QcomRpmhResource &) = 0;
    virtual bool allocate(Memory &, unsigned bytes, unsigned bits) = 0;
    virtual bool segment(const Memory &mem, unsigned offset, uint64_t &pa, unsigned &len) {
        if (offset >= mem.bytes) return false;
        pa = mem.pa + offset;
        len = mem.bytes - offset;
        return true;
    }
    virtual void freeMemory(Memory &) = 0;
    virtual void sync(Memory &, bool forCpu) = 0;
    virtual ArmSmmu4KIo registers(unsigned contextOffset,unsigned bank) = 0;
protected:
    ~Machine() = default;
};

class FrameDomain {
    Machine &m;
    Owner &owner;
    sm8550_apps_smmu_domain d{};
    ArmSmmu4KConfig config{};
    ArmSmmu4KResult result{};
    ArmSmmu4KContextConfig context{};
    Memory tables{}, frame{};
    unsigned cb = 0, oldActlr = 0, payload = 0;
    ArmSmmu4KContextImage parked{};
    unsigned parkedBank=~0u;
    bool checkSlots = false, claimed = false, programmed = false, irq = false, exposed = false;
    bool authorized();
    bool routesIntact();
    bool isolatedLocked();
    bool contextIntact(bool retiring);
    bool retire();
public:
    FrameDomain(Machine &bus, Owner &o) : m(bus), owner(o) {}
    FrameDomain(const FrameDomain &) = delete;
    FrameDomain &operator=(const FrameDomain &) = delete;
    bool readyToWrite();
    bool attach(Raw10 format, Buffer &);
    bool fault();
    bool detach(Raw10 format, bool ownDone);
    bool pending() const { return claimed || tables.va; }
    unsigned capacity() const { return frame.bytes; }
    const void *data() const { return exposed ? frame.va : nullptr; }
    void discard();
};

class Hardware final : public Platform {
    Machine &m;
    Owner &owner;
    FrameDomain dma;
    Receiver rx{};
    bool usesIfe2() const final { return rx.full; }
    bool domain2=false, clocks2=false, top2=false;
    bool startFull();
    bool stopFull();
    bool fullLive() const;
    Raw10 format{};
    const Profile *p = nullptr;
    uint8_t settle = 0, lanes = 0;
    struct Change { unsigned addr, mask, old; bool root; } saved[96]{};
    unsigned count = 0, boundary = 0;
    uint32_t addr[6]{}, active[5]{}, idle[5]{};
    unsigned wmTarget=0, checks=0;
    bool outstanding = false, ownDone = false;
    bool votes = false, rail = false, waitingDischarge = false, poisoned = false;
    bool poll(unsigned a, unsigned mask, unsigned expected);
    bool change(unsigned a, unsigned mask, unsigned value);
    bool snapshot(unsigned a, unsigned mask, bool root = false);
    bool restore(unsigned limit);
    bool source(unsigned offset, unsigned value);
    bool gate(unsigned offset);
    bool pll();
    unsigned savedMode=0, savedMv=0;
    bool restoreRail=false;
    bool railSettingsLocked(bool restore);
    bool railReady();
    bool setRail(bool on);
    bool sendLocked(const unsigned *, const unsigned *, unsigned n);
    unsigned pendingRead=0, savedWait=0;
    bool finishReadLocked();
    bool recoverRead();
    bool readLocked(unsigned address, unsigned &data);
    bool readMm0Locked(unsigned &vote);
    bool raiseLocked(const unsigned *minimum, const unsigned *levels);
    bool restoreVotes();
    bool allowed(unsigned a) const;
    bool claim(const Profile &) final;
    bool powerUp() final;
    bool stopFabric() final;
    bool relinquish(bool keepFrame) final;
    unsigned read32(unsigned a) final;
    void write32(unsigned a, unsigned v) final;
    void waitUs(unsigned us) final { m.delay(us); }
    bool output(unsigned pin, bool high) final;
    bool muxMclk(unsigned pin, bool on) final;
    bool cciPins(unsigned sda, unsigned scl) final;
    bool fabric(unsigned cci, unsigned hz) final;
    bool route(unsigned phy, unsigned mclk) final;
    bool mapFrame(unsigned stride, unsigned height, unsigned bytes, Buffer &) final;
    bool permitted() final { return p && !poisoned && owner.indicated(); }
    bool faulted() final { return poisoned || dma.fault() || owner.receiverError(); }
    bool drain() final;
public:
    unsigned voteChecks() const { return checks; }
    Hardware(Machine &bus, Owner &o) : m(bus), owner(o), dma(bus,o) {}
    // Call only after capture returned ok. Pointer valid until discard().
    const void *data() const { return p ? nullptr : dma.data(); }
    bool readRow(unsigned row,uint16_t *dst,unsigned pixels) const {
        return format.unpack(data(),dma.capacity(),row,dst,pixels);
    }
    void discard() { if (!p) dma.discard(); }
};
}
