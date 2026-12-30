// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace lapis_camera {
// Kernel-owned provider. Pin all six CSIPHY consumers and foreign voters
// until release. A sample must be fresh physical feedback for this lease,
// independent of the APSS request. No user input or voltage assumptions.
struct RailAuthority {
    virtual unsigned acquire(unsigned ppid, unsigned consumers) = 0;
    virtual bool physical(unsigned lease, bool enabled) = 0;
    virtual void release(unsigned lease) = 0;
protected:
    ~RailAuthority() = default;
};
}
