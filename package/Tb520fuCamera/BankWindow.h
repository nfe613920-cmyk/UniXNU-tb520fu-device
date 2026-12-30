// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Hardware.h"

namespace lapis_camera {
// Restrict the shared picker's actual MMIO reads even if the global
// reservation hook is absent or ID1 changes between checks.
class BankWindow {
    Machine &bus;
    const unsigned layout, bank;
    unsigned read(unsigned off) {
        constexpr unsigned base=SM8550_APPS_SMMU_BASE;
        if (off==0x24) return bus.get(base+off)==layout ? layout : ~0u;
        unsigned page=((1u<<(((layout>>28)&7)+1))+bank)*4096;
        if (off==0 || off==0x20 || off==0x28 ||
            (off>=0x800 && off<0xa00) || (off>=0xc00 && off<0xe00) ||
            off==0x1000+4*bank || off==0x1800+4*bank ||
            off==page || off==page+0x58) return bus.get(base+off);
        return ~0u;
    }
public:
    BankWindow(Machine &m,unsigned id1,unsigned index) : bus(m),layout(id1),bank(index) {}
    bool pick(sm8550_apps_smmu_domain &domain) {
        const uint16_t streams[]={0x800,0x820};
        const sm8550_apps_smmu_io io{this,
            [](void *c,unsigned off) { return static_cast<BankWindow *>(c)->read(off); },
            [](void *,unsigned,unsigned) { __builtin_trap(); }};
        return bank>=5 && bank<96 && bank+8<(layout&255) &&
               !sm8550_apps_smmu_pick(&io,streams,2,&domain) &&
               domain.id1==layout && domain.bank==bank;
    }
};
}
