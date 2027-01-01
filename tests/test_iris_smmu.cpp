// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Sm8550AppsSmmu.h"
#include "Tb520fuIrisInputs.h"
#include <cassert>
#include <cerrno>
#include <cstring>
#include <unordered_map>

namespace {
struct FakeSmmu {
    std::unordered_map<uint32_t, uint32_t> regs;
    static uint32_t rd(void *ctx, uint32_t off) {
        auto *s = static_cast<FakeSmmu *>(ctx);
        auto it = s->regs.find(off);
        return it == s->regs.end() ? 0u : it->second;
    }
    static void wr(void *ctx, uint32_t off, uint32_t val) {
        auto *s = static_cast<FakeSmmu *>(ctx);
        s->regs[off] = val;
    }
};
} // namespace

int main() {
    FakeSmmu smmu;
    // SM8650 Apps SMMU geometry: 128 SMR slots, 96 banks, 16 global pages (NUMPAGENDXB=3), 36-bit OAS.
    smmu.regs[0x00] = 0x002b0406u & ~1u; // CLIENTPD=0, USFCFG=1 (bit 10)
    smmu.regs[0x20] = (1u << 30) | (1u << 27) | 128u;
    smmu.regs[0x24] = (3u << 28) | 96u;
    smmu.regs[0x28] = (1u << 12) | (1u << 4); // 4K granule, 36-bit OAS
    // Pretend slot 0 (USB Host) uses bank 87, slot 1 (Wi-Fi) uses bank 86.
    smmu.regs[0x800 + 0 * 4] = (1u << 31) | 0x00c0u;
    smmu.regs[0xc00 + 0 * 4] = 87u;
    smmu.regs[0x800 + 1 * 4] = (1u << 31) | 0x1400u;
    smmu.regs[0xc00 + 1 * 4] = 86u;

    const sm8550_apps_smmu_io io = {&smmu, FakeSmmu::rd, FakeSmmu::wr};
    const uint16_t sids[2] = {TB520FU_IRIS_COMMAND_SID, TB520FU_IRIS_PIXEL_SID};
    sm8550_apps_smmu_domain dom = {};
    assert(sm8550_apps_smmu_pick(&io, sids, 2, &dom) == 0);
    assert(dom.count == 2);
    assert(dom.slots[0] == 16 && dom.slots[1] == 17);
    assert(dom.bank == 85); // top-down from 96 - 9 = 87, skipping 87 and 86
    assert(dom.asid == 128u + 85u);
    assert(sm8550_apps_smmu_route(&io, &dom) == 0);
    assert(dom.routed);
    assert(smmu.regs[0x800 + 16 * 4] == ((1u << 31) | TB520FU_IRIS_COMMAND_SID));
    assert(smmu.regs[0xc00 + 16 * 4] == 85u);
    assert(smmu.regs[0x800 + 17 * 4] == ((1u << 31) | TB520FU_IRIS_PIXEL_SID));
    assert(smmu.regs[0xc00 + 17 * 4] == 85u);

    // Second pick for same SIDs must reject with -EBUSY.
    sm8550_apps_smmu_domain dup = {};
    assert(sm8550_apps_smmu_pick(&io, sids, 2, &dup) == -EBUSY);

    sm8550_apps_smmu_unroute(&io, &dom);
    assert(!dom.routed);
    assert(smmu.regs[0x800 + 16 * 4] == 0u);
    assert(smmu.regs[0xc00 + 16 * 4] == (2u << 16));
    return 0;
}
