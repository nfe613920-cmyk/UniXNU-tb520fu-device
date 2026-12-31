// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Hardware.h"
#include "LapisSmmu.h"

namespace lapis_camera {
// Restrict the shared picker's actual MMIO reads even if the global
// reservation hook is absent or ID1 changes between checks.
class BankWindow {
    Machine &bus;
    const unsigned layout, bank;
    unsigned read(unsigned off) {
        constexpr unsigned base=SM8550_APPS_SMMU_BASE;
        if (off==0x20) return bus.get(base+off)==LapisSmmu::id0 ? LapisSmmu::id0 : ~0u;
        if (off==0x28) return bus.get(base+off)==LapisSmmu::id2 ? LapisSmmu::id2 : 0;
        if (off==0x24) return bus.get(base+off)==layout ? layout : ~0u;
        unsigned page=LapisSmmu::offset(bank);
        if (off==0 ||
            (off>=0x800 && off<0x800+4*LapisSmmu::slots) || (off>=0xc00 && off<0xc00+4*LapisSmmu::slots) ||
            off==0x1000+4*bank || off==0x1800+4*bank ||
            off==page || off==page+0x58) return bus.get(base+off);
        return ~0u;
    }
public:
    BankWindow(Machine &m,unsigned id1,unsigned index) : bus(m),layout(id1),bank(index) {}
    bool pick(sm8550_apps_smmu_domain &domain,bool resume=false) {
        const sm8550_apps_smmu_io io{this,
            [](void *c,unsigned off) { return static_cast<BankWindow *>(c)->read(off); },
            [](void *,unsigned,unsigned) { __builtin_trap(); }};
        return layout==LapisSmmu::id1 && LapisSmmu::candidate(bank) &&
               read(0x20)==LapisSmmu::id0 && read(0x24)==layout && read(0x28)==LapisSmmu::id2 &&
               !sm8550_apps_smmu_pick_camera(&io,bank,resume,&domain) &&
               domain.id0==LapisSmmu::id0 && domain.id1==layout &&
               domain.id2==LapisSmmu::id2 && domain.bank==bank;
    }
};
}
