// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8650 sequences adapted from UniXNU-tb710fu@4c507c1 Tb710fuCamera.cpp.
// Apertures and board routes: lapis live.dtb. No physical-address DMA.
#include "Controller.h"
#include "BoardPolicy.h"

#ifdef LAPIS_CAMERA_DIAGNOSTIC
extern "C" void lapis_cam_cap_fail(unsigned step, unsigned val, unsigned aux);
static bool rxFail(unsigned step, unsigned val = 0, unsigned aux = 0) {
    lapis_cam_cap_fail(step, val, aux);
    return false;
}
#else
static bool rxFail(unsigned, unsigned = 0, unsigned = 0) { return false; }
#endif

namespace lapis_camera {
namespace {
constexpr unsigned cam = 0xade0000, titan = cam + 0x132bc, cpas = 0xac13000;
constexpr unsigned powerOn = 1u << 31;
unsigned mclkRoot(unsigned i) { return cam + 0x15000 + 0x1c*i; }
unsigned phyBase(unsigned i) { return 0xace4000 + 0x2000*i; }
}

bool Controller::poll(unsigned addr, unsigned mask, unsigned target)
{
    for (unsigned i = 0; i < 2000; ++i) {
        if ((hw.read32(addr) & mask) == target) return true;
        hw.waitUs(10);
    }
    return false;
}

void Controller::update(unsigned addr, unsigned mask, unsigned value)
{
    hw.write32(addr, (hw.read32(addr) & ~mask) | (value & mask));
}

bool Controller::acquire(const Profile &v)
{
    constexpr unsigned routes[][5] = {{0,0,4,0,7}, {1,0,0,3,109}, {0,1,1,1,15}};
    if (p || v.slot >= 3) return false;
    const auto &r = routes[v.slot];
    if (v.cci != r[0] || v.master != r[1] || v.phy != r[2] ||
        v.mclk != r[3] || v.reset != r[4] || !hw.claim(v)) return false;
    full=hw.usesIfe2();
    p = &v;
    port.base = 0xac15000 + p->cci * 4096;
    return true;
}

bool Controller::prepare()
{
    // Require collapsed, unowned Titan. The provider holds GCC and GDSC clocks.
    if (!hw.permitted() || !hw.powerUp()) return false;
    savedTitan = hw.read32(titan);
    if ((savedTitan & (powerOn | 1)) != 1) return false;
    domain = true;
    update(titan, 0x801, 0x800);
    if (!poll(titan, powerOn, powerOn) || !hw.fabric(p->cci, 37500000)) return false;
    if (full && (hw.read32(cpas+0x5c) || (hw.read32(cpas+0x60)&3))) return false;
    handshake = true;
    hw.write32(cpas + 0x5c, 1);
    if (!poll(cpas + 0x60, 3, 1)) return false;
    unsigned sda = 113 + 4*p->cci + 2*p->master;
    if (!hw.cciPins(sda, sda+1) || !reset(p->reset, false)) return false;
    port.put(0xc04, 0x7fff7ff7);
    port.put(0xc10, 0xdd0000);
    port.put(0xc08, ~0u);
    port.put(0xc14, ~0u);
    port.put(0xc00, 1);
    if (port.get(0xc0c) & 0x1000000) return false;
    port.put(4, 0xf73f3f7);
    if (!poll(port.base + 0xc0c, 0x1000000, 0x1000000)) return false;
    port.put(0xc08, 0x1000000);
    port.put(0xc00, 1);
    if (!cci.configureAfterReset(p->master)) return false;
    pmic = true;
    if (!hw.permitted() || !hw.output(5, true)) return false;
    hw.waitUs(20000);
    return identifyPmic();
}

bool Controller::release(bool keepFrame)
{
    if (mapped || phyOn || writing) return false;
    if (pmic && !hw.output(5, false)) return false;
    pmic = false;
    if (handshake) {
        hw.write32(cpas + 0x5c, 0);
        if (!poll(cpas + 0x60, 3, 0)) return false;
        handshake = false;
    }
    if (domain) {
        if (!hw.stopFabric()) return false;
        update(titan, 1, 1);
        if (!poll(titan, powerOn, 0)) return false;
        update(titan, 0x800, savedTitan);
        domain = false;
    }
    if (!hw.relinquish(keepFrame && completed)) return false;
    completed = false;
    p = nullptr;
    return true;
}

bool Controller::reset(unsigned pin, bool high)
{
    return p && pin == p->reset && hw.output(pin, high);
}

bool Controller::clock(unsigned index, unsigned hz)
{
    if (!p || index != p->mclk || (hz && hz != 19200000)) return false;
    const unsigned root = mclkRoot(index), gate = root + 0x18;
    if (!hz) {
        update(gate, 1, 0);
        return poll(gate, 1, 0) && hw.muxMclk(100+index, false);
    }
    update(root, 2, 2);
    bool ready = poll(root, powerOn, 0);
    if (ready) {
        update(root+4, 0x10371f, 1); // BI_TCXO, HID /1
        update(root, 1, 1);
        ready = poll(root, 1, 0);
    }
    update(root, 2, 0);
    if (!ready || !hw.muxMclk(100+index, true)) return false;
    update(gate, 1, 1);
    return poll(gate, powerOn | 1, 1);
}

bool Controller::startPhy(unsigned base, const Buffer &b)
{
    Port phy{hw, base};
    // Do not reset a PHY with IRQ enables left by another owner.
    for (unsigned i=0;i<11;++i)
        if (phy.get(0x102c+4*i)) return false;
    phyOn=true;
    phy.put(0x1000, 1);
    hw.waitUs(5);
    phy.put(0x1014, b.laneMask);
    phy.put(0x1084, 0);
    phy.put(0x108c, 0);
    hw.waitUs(2);
    phy.put(0x101c, 0x7a);
    phy.put(0x1018, 1);
    // v2.2.0 D-PHY. Clock lane first, then only the selected data lanes.
    constexpr unsigned lanes[] = {0xe00, 0, 0x400, 0x800, 0xc00};
    for (unsigned i = 0; i <= p->lanes(); ++i) {
        unsigned o = lanes[i];
        phy.put(o+0x94, 0);
        phy.put(o+0xa0, 0);
        phy.put(o+0x90, 15);
        phy.put(o+0x98, 8);
        phy.put(o+0x94, 7);
        hw.waitUs(209);
    }
    for (unsigned i = 0; i <= p->lanes(); ++i) {
        unsigned o = lanes[i];
        phy.put(o+0x30, 0);
        if (!i) phy.put(o+0x28, 4);
        phy.put(o, i ? 0x8e : 0x80);
        if (!i) phy.put(o+0xc, 255);
        phy.put(o+0x38, i ? 0xfe : 0x1f);
        phy.put(o+0x2c, 1);
        phy.put(o+0x34, 15);
        phy.put(o+0x1c, 10);
        phy.put(o+0x14, 0x60);
        phy.put(o+0x3c, 0xb8);
        phy.put(o+4, 12);
        phy.put(o+0x20, 0);
        phy.put(o+8, b.settle);
        phy.put(o+0x10, 0x52);
    }
    for (unsigned i = 1; i <= p->lanes(); ++i) {
        unsigned o = lanes[i];
        phy.put(o+0x94, 0);
        phy.put(o+0x5c, 0);
        phy.put(o+0x60, 0);
        phy.put(o+0x64, 0);
    }
    // cam_csiphy_config_dev programs the v2.2.0 event enables before
    // reset release. Keep the SPI masked at the GIC and poll the latches.
    for (unsigned i=0;i<11;++i)
        phy.put(0x102c+4*i,BoardPolicy::phyEnable(i));
    hw.waitUs(100);
    for (unsigned i=0;i<11;++i)
        if (phy.get(0x102c+4*i)!=BoardPolicy::phyEnable(i)) return rxFail(430, i, phy.get(0x102c+4*i));
    phy.put(0x1000, 2);
    hw.waitUs(5);
    return true;
}

bool Controller::routeMatches()
{
    // CSID_TOP[2]: internal input 1, IFE output enabled, no dual sync.
    // Shared crossbar programming belongs to the fabric owner.
    return !full || (hw.read32(0xacb6008)==0x101 && !hw.read32(0xacb6014));
}

bool Controller::writerFault(Port &bus, unsigned status)
{
    // A single WM is leased. Any other group or secondary interrupt
    // (including full VFE early done) invalidates this capture.
    if (full && ((hw.read32(vfeBase()+0x44)&0x7f1d0) ||
                 (hw.read32(vfeBase()+0x48)&~0x300u))) return true;
    return (status & ~doneMask()) || (full && bus.get(0x2c)) ||
           bus.get(0x70) || bus.get(0x64) || bus.get(0x68);
}

bool Controller::receiver(const Profile &v, bool arm)
{
    if (&v != p) return false;
    Port f{hw, csidBase()}, busPort{hw, busBase()}, wm{hw, writerBase()}, phy{hw, phyBase(v.phy)};
    if (!arm) {
        bool lateFault = false;
        if (writing) {
            wm.put(0x00, 0);
            f.put(0x208, 0);
            f.put(0x204, 0);
            f.put(0x200, 0);
            f.put(0x500, 0);
            if (!poll(wm.base, 1, 0)) return false;
            lateFault = completed && (hw.faulted() || !routeMatches() ||
                                      writerFault(busPort,busPort.get(0x28)) || (f.get(0xec) & 16));
            writing = false;
        }
        if (phyOn) {
            // Quiesce this receiver only. Preserve status until the final
            // inspection. No global GIC pending clear or peer PHY writes.
            for (unsigned i=0;i<11;++i) phy.put(0x102c+4*i,0);
            for (unsigned i=0;i<11;++i)
                if (phy.get(0x102c+4*i)) { completed=false; return false; }
            if (completed && hw.faulted()) lateFault=true;
            phy.put(0x1014, 0);
            phy.put(0x1000, 1);
            hw.waitUs(2);
            phy.put(0x1018, 0);
            phyOn = false;
        }
        if (mapped && !hw.drain()) { completed = false; return false; }
        if (lateFault) completed = false;
        mapped = false;
        return !lateFault;
    }
    const auto format=Raw10::mode(v.slot);
    const unsigned stride=format.stride();
    // WM frame increment is in 256-byte units. Reserve the complete final unit.
    const unsigned bytes=format.bytes();
    Buffer b{};
    if (mapped || !hw.route(v.phy, v.mclk) || !routeMatches() ||
        !hw.mapFrame(stride, v.height(), bytes, b)) return rxFail(431, mapped, 0);
    mapped = true;
    if (v.slot>=3 || b.settle!=BoardPolicy::settle(v.slot) || b.laneMask!=BoardPolicy::lanes(v.slot) ||
        b.iova<0x100000 || (b.iova & 255) || b.iova > (1ull<<36)-0x100000-bytes ||
        b.capacity < bytes || hw.faulted() || (wm.get(0x00) & 1)) return rxFail(432, wm.get(0x00), hw.faulted());
    if (!startPhy(phy.base,b)) return false;
    f.put(0x200, 0);
    f.put(0x204, 0);
    f.put(0x84, ~0u);
    f.put(0x14, 1);
    if (f.get(0x7c) & 1) return rxFail(433, f.get(0x7c), 0);
    f.put(0xc, 0x11);
    f.put(0x10, 2);
    if (!poll(f.base+0x7c, 1, 1)) return rxFail(433, f.get(0x7c), 1);
    // Disarm the previous capture and reset only the long-packet strobe.
    f.put(0x208,0);
    f.put(0x20c,1);
    constexpr unsigned clear[] = {0x84, 0x94, 0xa4, 0xf4};
    for (unsigned a : clear) f.put(a, ~0u);
    f.put(0x14, 1);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // SM8650 CSID-Lite0 *_IRQ_CLEAR registers are not self-clearing: zero them
    // after IRQ_CMD_CLEAR so later 0x14=1 strobes do not wipe RX_IRQ_STATUS (0x9c).
    for (unsigned a : clear) f.put(a, 0);
#endif
    Port vfe{hw, vfeBase()};
    if (full) {
        // The resource owner supplies clocks, GDSC and CSID_TOP routing.
        // Never clear another client's completion on the shared VFE.
        if (busPort.get(0x28) || writerFault(busPort,0) || vfe.get(0x44) || vfe.get(0x48))
            return false;
        busPort.put(0x20,doneMask());
    } else {
        constexpr unsigned init[] = {0x14,0x18,0x208,0x2c,0x30};
        for (unsigned a : init) vfe.put(a, ~0u);
        vfe.put(0x38, 1);
        vfe.put(0x24, ~0u);
        busPort.put(0x20, ~0u);
    }
    busPort.put(0x30, 1);
    busPort.put(0x18, full ? doneMask()|0xdc000000u : ~0u);
    if (!full) busPort.put(0x60, ~0u);
    if (f.get(0xec) || busPort.get(0x28) || f.get(0x8c) || (f.get(0x9c)&0x100))
        return rxFail(434, f.get(0xec), busPort.get(0x28));
    completed = false;
    writing = true;
    // CSID880 and Lite880 RDI0 support MIPI packing. Decode RAW10 (2), not
    // payload-only (15). Count lines and pixels before accepting WM done.
    constexpr unsigned cfg0=(1u<<31)|(0x2bu<<16)|(2u<<12)|(2u<<8)|(1u<<6);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // Enable BIT(1) FORMAT_MEASURE_EN alongside MIPI packing (BIT(15)) and timestamp (BIT(3)).
    constexpr unsigned cfg1=(1u<<15)|(1u<<3)|(1u<<1);
#else
    constexpr unsigned cfg1=(1u<<15)|(1u<<3);
#endif
    expectedFrame=(format.height<<16)|format.width;
    wmAddress=uint32_t(b.iova>>8);
    f.put(0x500, cfg0);
    f.put(0x510, cfg1);
    f.put(0x514, 9);
    f.put(0x584, expectedFrame);
    f.put(0x580, 3);
    f.put(0x504, 1);
    wm.put(0x04, wmAddress);
    wm.put(0x70, 0);
    wm.put(0x08, bytes >> 8);
    wm.put(0x0c, (v.height()<<16) | (stride/16));
    wm.put(0x10, 0);
    wm.put(0x14, stride);
    wm.put(0x18, 0); // no second pack at WM
    wm.put(0x30, 0);
    wm.put(0x34, 1);
    wm.put(0x60, 0);
    // VC0, DT 0x2b. Latch one RAW10 long packet until frame validation.
    constexpr unsigned capture=(0x2bu<<4)|1;
    f.put(0x208,capture);
    if (f.get(0x208)!=capture || !routeMatches()) return false;
    wm.put(0x00, 1);
    if (wm.get(0x00)!=1) return rxFail(435, wm.get(0x00), 0);
    constexpr unsigned masks[] = {0x80,0x90,0xa0,0xf0};
    for (unsigned a : masks) f.put(a, ~0u);
    f.put(0x18, 0x100010);
    f.put(0x200, ((v.phy+1u)<<20) | (v.lanes()==4 ? 0x32100u : 0u) | (v.lanes()-1));
    f.put(0x204, 0x41);
    f.put(0x18, 0x100010);
    return true;
}

bool Controller::rawPacket(Port &f)
{
    // CSID RX bit 8, independent of the CSIPHY common interrupt bank.
    // WC excludes the WM padding. The footer compares one packet only.
    unsigned rx=f.get(0x9c);
    if (rx==~0u || !(rx&0x100)) return false;
    unsigned header=f.get(0x220), footer=f.get(0x228);
    unsigned bytes=(expectedFrame&0xffff)/4*5;
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // On live streaming SM8650 silicon, 0x228 updates on each incoming line
    // (~21 us/line), so a second read of 0x228 observes the next line's CRC.
    return (header&0x07ffffff)==((0x2bu<<16)|bytes) &&
           (footer>>16)==(footer&0xffff) && !hw.faulted();
#else
    return (header&0x07ffffff)==((0x2bu<<16)|bytes) &&
           (footer>>16)==(footer&0xffff) && f.get(0x220)==header &&
           f.get(0x228)==footer && !hw.faulted();
#endif
}

Result Controller::waitFrame()
{
    Port f{hw, csidBase()}, busPort{hw, busBase()}, wm{hw, writerBase()};
    bool sof = false, eof = false, done = false;
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    for (unsigned i = 0; i < 2000; ++i) {
#else
    for (unsigned i = 0; i < 500; ++i) {
#endif
        const unsigned rdi = f.get(0xec), bus = busPort.get(0x28);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
        const unsigned bd = full ? 0u : f.get(0x8c);
#else
        const unsigned bd = 0u;
#endif
        if (hw.faulted() || !routeMatches() || writerFault(busPort,bus)) {
            rxFail(436, rdi, bus);
            return Result::fault;
        }
        bool secondSof = false;
        if (rdi & 16) {
            if (sof) secondSof = true;
            else sof = true;
        }
        if (!sof && ((rdi & 8) || (bus & doneMask()) || bd)) {
            rxFail(437, rdi, bus | bd);
            return Result::fault;
        }
        eof |= (rdi & 8) != 0;
        // VFE bus v3 returns the consumed image base in ADDR_STATUS_0.
        // Read before W1C. A completion for a different target is invalid.
        if ((bus & doneMask()) || bd) {
            unsigned addrSt = wm.get(0x78);
            if (done || addrSt!=wmAddress) {
                rxFail(438, addrSt, wmAddress);
                return Result::fault;
            }
            done=true;
        }
        if (rdi) { f.put(0xf4, rdi); f.put(0x14, 1);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
            f.put(0xf4, 0);
#endif
        }
        if (bd)  { f.put(0x94, bd);  f.put(0x14, 1);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
            f.put(0x94, 0);
#endif
        }
        if (bus) { busPort.put(0x20, bus); busPort.put(0x30, 1); }
        if (sof && eof && done) {
            unsigned meas = f.get(0x588);
#ifdef LAPIS_CAMERA_DIAGNOSTIC
            if (meas && meas!=expectedFrame) { rxFail(439, meas, expectedFrame); return Result::fault; }
#else
            if (meas!=expectedFrame) { rxFail(439, meas, expectedFrame); return Result::fault; }
#endif
            if (!rawPacket(f)) { rxFail(440, f.get(0x220), f.get(0x228)); return Result::fault; }
            completed = true;
            return Result::ok;
        }
        if (secondSof) {
            rxFail(437, rdi, bus | bd);
            return Result::fault;
        }
#ifdef LAPIS_CAMERA_DIAGNOSTIC
        hw.waitUs(250);
#else
        hw.waitUs(1000);
#endif
    }
    rxFail(441, (sof?1u:0u)|(eof?2u:0u)|(done?4u:0u), f.get(0x240));
    return Result::timeout;
}
}
