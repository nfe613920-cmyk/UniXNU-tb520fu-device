// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Sensor.h"
#include "Cci.h"

namespace lapis_camera {
// A single route is fixed by the trusted grant until teardown.
struct Receiver {
    bool full;
    constexpr unsigned csidBase() const { return full ? 0xacbc000 : 0xaccb000; }
    constexpr unsigned vfeBase() const { return full ? 0xac80000 : 0xaccc000; }
    constexpr unsigned busBase() const { return vfeBase()+(full ? 0xc00 : 0x200); }
    constexpr unsigned writerBase() const { return vfeBase()+(full ? 0x2500 : 0x400); }
    constexpr unsigned doneMask() const { return full ? 1u<<14 : 2u; }
    template<class M> bool open(M &m) const {
        if (!full) return m.open(csidBase(),0x2800);
        return m.open(csidBase(),0xd00) && m.open(vfeBase(),0x3000) && m.open(0xacb6000,0x1000);
    }
};
struct Buffer {
    uint64_t iova;
    unsigned capacity;
    uint8_t laneMask, settle; // validated for this mode by the owner, no cross-board default
};

// Operations are synchronous and serialized. No implicit camera activation.
struct Platform {
    // claim acquires an idle camera and privacy indicator. powerUp then applies
    // RPMh votes and GCC/CAM_CC clocks under a retryable lease.
    // PMIC enable must be low. Pin/clock state must be saved and restored by relinquish, even on failure.
    virtual bool claim(const Profile &) = 0;
    virtual bool usesIfe2() const { return false; }
    virtual bool powerUp() = 0;
    virtual bool stopFabric() = 0;
    virtual bool relinquish(bool keepFrame) = 0;
    // Ordered MMIO (including ARM outer-shareable barriers) in owned windows only.
    virtual uint32_t read32(unsigned address) = 0;
    virtual void write32(unsigned address, uint32_t value) = 0;
    virtual void waitUs(unsigned us) = 0;
    virtual bool output(unsigned pin, bool high) = 0;
    virtual bool muxMclk(unsigned pin, bool on) = 0;
    virtual bool cciPins(unsigned sda, unsigned scl) = 0;
    // PLL0, AHB, CAMNOC and CCI at the DT rate, with dedicated CCI IRQ masked at GIC.
    virtual bool fabric(unsigned cci, unsigned hz) = 0;
    // CSI supplies and clocks, PHY timer, IFE-lite and exclusive AON routing.
    virtual bool route(unsigned phy, unsigned mclk) = 0;
    // Pin a fresh isolated IFE-only mapping and prepare caches. False owns nothing.
    virtual bool mapFrame(unsigned stride, unsigned height, unsigned bytes, Buffer &) = 0;
    // Include sticky PHY, RX, RDI, VFE and SMMU faults for this session.
    virtual bool permitted() = 0;
    virtual bool faulted() = 0;
    // Fence DMA, check late faults, sync caches and unmap. On failure keep ownership for retry.
    // Owner may consume the RAW10 bytes only after Sensor::capture returns ok.
    virtual bool drain() = 0;
protected:
    ~Platform() = default;
};

class Controller : public Io, private Receiver {
    Platform &hw;

    const Profile *p = nullptr;
    struct Port {
        Platform &hw;
        unsigned base;
        uint32_t get(unsigned off) { return hw.read32(base + off); }
        void put(unsigned off, uint32_t value) { hw.write32(base + off, value); }
        void waitUs(unsigned us) { hw.waitUs(us); }
    } port;
    bool routeMatches();
    bool writerFault(Port &bus, unsigned status);
    Cci<Port> cci{port};
    unsigned savedTitan = 0, wmAddress = 0, expectedFrame = 0;
    bool domain = false, pmic = false, handshake = false;
    bool mapped = false, phyOn = false, writing = false, completed = false;
    bool poll(unsigned addr, unsigned mask, unsigned target);
    void update(unsigned addr, unsigned mask, unsigned value);
    bool acquire(const Profile &) final;
    bool prepare() final;
    bool release(bool keepFrame) final;
    bool clock(unsigned index, unsigned hz) final;
    bool reset(unsigned pin, bool high) final;
    void delayUs(unsigned us) final { hw.waitUs(us); }
    bool read(uint8_t sid, uint16_t reg, uint8_t *out, unsigned n) final {
        return p && hw.permitted() && cci.read(sid, reg, out, n);
    }
    bool write(uint8_t sid, uint16_t reg, uint8_t v) final {
        // Always permit the stop command during revocation.
        bool stop = reg==0x100 && (v==0 || v==0x80);
        return p && (stop || hw.permitted()) && cci.write(sid, reg, v);
    }
    bool receiver(const Profile &, bool arm) final;
    bool startPhy(unsigned base, const Buffer &buffer);
    bool rawPacket(Port &ife);
    Result waitFrame() final;
    virtual bool identifyPmic() = 0;
protected:
    explicit Controller(Platform &h) : Receiver{false}, hw(h), port{h, 0} {}
    Controller(const Controller &) = delete;
    Controller &operator=(const Controller &) = delete;
};
}
