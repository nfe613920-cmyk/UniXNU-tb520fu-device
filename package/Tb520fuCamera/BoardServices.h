// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Session.h"

namespace lapis_camera {
// Trusted platform facts that cannot be inferred from idle MMIO. No permissive
// defaults. The boot owner must keep these valid for the entire session.
struct BoardPolicy {
    unsigned mm0;
    uint8_t settle[3], lanes[3];
    bool ldoi2ExclusiveOff, ldoi3At1200, receiverIrqsMasked, linearGopExclusive;
    // Confirmed D-PHY error bits only. Keep all raw status words for diagnosis.
    unsigned phyError[11];
};
struct ReceiverReport {
    unsigned slot, rx, rdi, violation, overflow, phy[11];
    bool fault;
};
class BoardServices {
    Machine &m;
    const BoardPolicy policy;
    unsigned token=0, slot=0, mx=0, arc=0;
    unsigned saved[256]{}, pixels[256]{};
    ReceiverReport report{};
    bool panel(unsigned &edge);
    bool matches();
    bool reserve(unsigned index, Grant &grant);
    bool present(unsigned id,const uint32_t *argb,unsigned side);
    bool visible(unsigned id);
    void dismiss(unsigned id);
    bool inspect(unsigned index);
public:
    BoardServices(Machine &bus,const BoardPolicy &cfg) : m(bus),policy(cfg) {}
    BoardServices(const BoardServices &)=delete;
    BoardServices &operator=(const BoardServices &)=delete;
    Services callbacks();
    const ReceiverReport &errors() const { return report; }
};

// Separate mapping lifetime from Hardware: the indicator comes on before
// Hardware::claim opens its first window and stays until the last one closes.
class BoardCamera final {
    XnuMachine resources;
    BoardServices services;
    Session session;
public:
    explicit BoardCamera(const BoardPolicy &policy)
        : services(resources,policy),session(services.callbacks()) {}
    Result probe(unsigned slot) { return session.probe(slot); }
    Result capture(unsigned slot,const void *&raw) { return session.capture(slot,raw); }
    Result close() { return session.close(); }
    const ReceiverReport &errors() const { return services.errors(); }
};
}
