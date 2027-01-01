// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "XnuMachine.h"
#include "BoardIo.h"
#include "ServiceOwner.h"

namespace lapis_camera {
// Service-owned, serialized, long-lived storage. No automatic probe or capture.
// Only destroy after close() succeeds. A failed close retains the lease.
class Session final {
    XnuMachine machine;
    ServiceOwner owner;
    Hardware hardware;
    BoardIo board;
    Sensor sensor;
public:
    explicit Session(const Services &services);
    unsigned voteChecks() const { return hardware.voteChecks(); }
    Result probe(unsigned slot, Identity *out=nullptr);
    Result capture(unsigned slot, const void *&raw);
    bool readRow(unsigned row,uint16_t *dst,unsigned pixels) const;
    Result close();
};
}
