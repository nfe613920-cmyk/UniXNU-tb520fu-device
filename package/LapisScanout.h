// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB520FU 2944x1840 GOP handoff. Qualify the linear path before the first
// register write. Both VIGs use the same base, with a source-X split.
#pragma once
#include <stdint.h>
namespace lapis_scan {
constexpr uint32_t base = 0xd5100000, stride = 2944 * 4;
template<class Read> inline bool linear(Read read)
{
    if (read(0)!=0xa0000000 || read(0x150f4)!=6) return false;
    for (unsigned i=0;i<2;++i) {
        unsigned p=0x4000+i*0x2000;
        if (read(p)!=((1840u<<16)|1472u) || read(p+8)!=i*1472 ||
            read(p+16)!=i*1472 || read(p+20)!=base || read(p+36)!=stride ||
            read(p+0x30)!=0x237ff || read(p+0x170)) return false;
    }
    return true;
}
inline bool ready(const volatile uint32_t *mdp)
{
    return mdp && linear([mdp](unsigned offset) { return mdp[offset/4]; });
}
}
