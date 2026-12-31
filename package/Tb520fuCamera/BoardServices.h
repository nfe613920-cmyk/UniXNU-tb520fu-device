// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include "Session.h"
#include "BoardPolicy.h"

namespace lapis_camera {
struct ReceiverReport {
    unsigned slot, rx, rdi, violation, overflow, phy[11];
    unsigned maskedPhy[11], unknownPhy[11], errorPhy[11], benignPhy[11];
    unsigned vfeStatus, vfeTiming, secondary, busStatus, imageSizeViolation;
    unsigned top, topErrors, laneSot, laneEot, unexpectedLanes;
    unsigned laneOverflow, crc, ecc, eccWarning, unknownRx, unknownRdi;
    bool fault;
};
class BoardServices {
    Machine &m;
    const BoardPolicy policy;
    unsigned token=0, slot=0, mx=0, arc=0;
    unsigned saved[256]{}, pixels[256]{};
    ReceiverReport report{};
    unsigned railLease=0, fabricLease=0;
    const char *stage="idle";
    bool held=false, probe=false;
    bool quiet(bool initial);
    bool acquire(unsigned index,Grant &grant);
    void release();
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
    const char *lastStage() const { return stage; }
    static unsigned dependencies();
    bool preflight(unsigned index);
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
    static void *operator new(size_t, void *p) noexcept { return p; }
    bool preflight(unsigned slot) { return services.preflight(slot); }
    const char *lastStage() const { return services.lastStage(); }
    unsigned voteChecks() const { return session.voteChecks(); }
    Result probe(unsigned slot, Identity *out=nullptr) { return session.probe(slot,out); }
    Result capture(unsigned slot,const void *&raw) { return session.capture(slot,raw); }
    bool readRow(unsigned row,uint16_t *dst,unsigned pixels) const {
        return session.readRow(row,dst,pixels);
    }
    Result close() { return session.close(); }
    const ReceiverReport &errors() const { return services.errors(); }
};
}
