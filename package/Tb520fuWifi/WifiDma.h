// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lapis cnss_pci_iommu_group0, adapted from UniXNU-tb710fu@4c507c1 setupSmmuArena32.
#pragma once
#include "../LapisCameraLease.h"
#include "../Tb520fuUsbCdc/AppsSmmu.h"

namespace LapisWifi {
constexpr uint32_t sid = 0x1401, base = 0x98000000, bytes = 8u << 20, residentBytes = 64u << 20;
constexpr uint32_t contexts = 0x4000, vectors = 0x8000, image = 0x10000;
constexpr uint32_t imageBytes = 6090816, segment = 512u << 10;
constexpr unsigned segments = (imageBytes + segment - 1) / segment;
static_assert(image + imageBytes <= bytes && segments * 16 <= image - vectors, "DMA layout");

// ArmSmmu4KProgram.c and Tb710fuIris/Sm8550AppsSmmu.c. Only SCTLR.M
// reports active translation. Other control bits can be nonzero at reset.
constexpr uint32_t translationEnabled = 1u, faultMask = 0xc00001feu;

struct Route {
    unsigned group, bank, cb;
    uint32_t priorSmr, priorS2cr;
    bool reuse;
};

// Record only values already read for route selection. Do not probe busy CBs.
struct RouteTrace {
    unsigned reason, index, used, configured, enabled, faulted;
    uint32_t smr, cbar, cba2r, sctlr, fsr;
};

template<class Read>
bool selectRoute(const tb710fu_apps_smmu_geometry &g, Read read, Route &out, RouteTrace &trace)
{
    trace = {};
    trace.reason = 2;
    if (!(g.id0 & (1u << 30)) || !(g.id2 & (1u << 12)) || g.address_bits < 36 ||
        g.groups < 2 || g.groups > 128 || g.banks <= 13 || g.banks > 128) return false;
    bool used[128] = {};
    unsigned slot = g.groups;
    uint32_t priorSmr = 0, priorS2cr = 0;
    bool reuse = false;
    for (unsigned i = 0; i < g.groups; ++i) {
        const uint32_t smr = read(0x800 + 4*i);
        if (!(smr >> 31)) {
            if (slot == g.groups && i + 1 < g.groups) {
                slot = i;
                priorSmr = smr;
            }
            continue;
        }
        // B-039: lapis already has an exact SMR for 01:00.0. Follow
        // Tb710fuWifiDriver and Sm8750Wifi/WifiSmmuWindow.h (c5dee36f).
        // Never split a masked route, create duplicate matches or touch its old CB.
        const bool match = !((smr ^ sid) & ~(smr >> 16) & 0x7fff);
        if (match && (reuse || smr != (0x80000000u | sid) || i + 1 == g.groups)) {
            trace.reason = 3;
            trace.index = i;
            trace.smr = smr;
            return false;
        }
        const uint32_t s2cr = read(0xc00 + 4*i);
        if (s2cr == UINT32_MAX) {
            trace.reason = 4;
            trace.index = i;
            trace.smr = smr;
            return false;
        }
        if (match) {
            reuse = true;
            slot = i;
            priorSmr = smr;
            priorS2cr = s2cr;
        }
        if (!(s2cr & 0x30000) && (s2cr & 255) < g.banks) used[s2cr & 255] = true;
    }
    trace.reason = 5;
    if (slot == g.groups) return false;
    if (!reuse) priorS2cr = read(0xc00 + 4*slot);
    if (priorS2cr == UINT32_MAX || (priorS2cr & 0x30000) == 0x30000) {
        trace.reason = 4;
        return false;
    }
    // Keep the stream snapshot even if no context is eligible.
    out = {slot, 0, 0, priorSmr, priorS2cr, reuse};
    trace.reason = 6;
    // Leave the low banks, stage-2-only banks and top eight UFS banks alone.
    for (unsigned b = g.banks - 8; b-- > 5 && b >= ((g.id1 >> 16) & 255);) {
        if (lapis_camera_owns(b)) continue;
        const unsigned cb = (g.pages + b) * 4096;
        // SM8650 XPU: inspect GR1 before touching a candidate CB page.
        // See Tb710fuIris/Sm8550AppsSmmu.c at the same revision.
        if (used[b]) { ++trace.used; continue; }
        const uint32_t cbar = read(0x1000 + 4*b);
        const uint32_t cba2r = cbar ? 0 : read(0x1800 + 4*b);
        if (cbar || cba2r) {
            if (!trace.configured) {
                trace.index = b;
                trace.cbar = cbar;
                trace.cba2r = cba2r;
            }
            ++trace.configured;
            continue;
        }
        trace.sctlr = read(cb);
        if (trace.sctlr & translationEnabled) { ++trace.enabled; continue; }
        trace.fsr = read(cb + 0x58);
        if (trace.fsr & faultMask) { ++trace.faulted; continue; }
        out = {slot, b, cb, priorSmr, priorS2cr, reuse};
        trace.reason = 0;
        return true;
    }
    return false;
}

template<class Page>
bool makeTables(uint64_t *words, Page page, uint64_t &root, uint32_t size = bytes)
{
    if (size != bytes && size != residentBytes) return false;
    const unsigned pages = 2 + (size >> 21); // L1, L2 and one L3 per 2 MiB
    for (unsigned i = 0; i < pages + size / 4096; ++i) {
        const uint64_t pa = page(i);
        if (!pa || pa >= (1ull << 36) || (pa & 4095)) return false;
        if (!i) root = pa;
        else if (i == 1) words[base >> 30] = pa | 3;
        else if (i < pages) words[512 + ((base >> 21) & 511) + i - 2] = pa | 3;
        else words[1024 + i - pages] = pa | (3ull << 53) | (3u << 10) | (2u << 8) | (1u << 6) | 3;
    }
    return true;
}
}
