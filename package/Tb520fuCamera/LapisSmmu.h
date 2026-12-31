// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace lapis_camera {
// HA2437CC, B-039 wifi2/boot2.log and boot3.log. The 96 DT fault
// lines are not a bank count. Geometry never confers an XPU grant.
struct LapisSmmu {
    static constexpr unsigned id0=0x4c017e6b, id1=0x60000047, id2=0x5111;
    static constexpr unsigned slots=id0&255, banks=id1&255, pages=128;
    static constexpr bool candidate(unsigned bank) {
        return bank>=5 && bank<banks-8;
    }
    static constexpr unsigned offset(unsigned bank) { return (pages+bank)*4096; }
};
}
