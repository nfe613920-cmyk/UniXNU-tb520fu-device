// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <string.h>

namespace lapis_diag {
// Check the actual UPIU, before making the request visible to the controller.
// No data-out, RPMB, write query, cache flush, unmap or unknown command.
inline bool allowed(const uint8_t *p, unsigned direction, uint32_t bytes) {
    if (!p || p[10] || p[11]) return false;
    const bool none = !direction && !bytes && !p[1];
    if (!p[0]) return none; // NOP
    if (p[0] == 0x16)
        return none && p[5] == 1 && (p[12] == 1 || p[12] == 3 || p[12] == 5);
    if (p[0] != 1 || p[4] || p[5]) return false;
    const uint32_t expected = (uint32_t(p[12]) << 24) | (uint32_t(p[13]) << 16) |
                              (uint32_t(p[14]) << 8) | p[15];
    if (expected != bytes) return false;
    if (p[2] == 0xd0) { // Only the normal wake to ACTIVE.
        const uint8_t wake[] = {0x1b, 0, 0, 0, 0x10, 0};
        return none && !memcmp(p + 16, wake, sizeof wake);
    }
    if (p[2]) return false;
    if (!p[16]) return none; // TEST UNIT READY
    return p[16] == 0x28 && direction == 2 && p[1] == 0x40 && bytes &&
           bytes == ((uint32_t(p[23]) << 8) | p[24]) * 4096;
}

// Serialized by NativeRamBlock's gate. Each leaf covers 2 MiB. Charge the
// entire index as well as private pages against a fixed 3072 MiB budget
// (B-199 live boot proved 512 MiB exhausts during bootinstalld and 1536 MiB
// exhausts during idle background writes on 12 GiB TB520FU).
struct Cow {
    static constexpr uint64_t size = 128ULL << 30;
    static constexpr unsigned roots = size >> 21;
    static constexpr unsigned indexBytes = roots * sizeof(uint8_t **);
    static constexpr unsigned limit = 3072U << 20;
    uint8_t ***root = nullptr;
    unsigned used = 0;
    bool exhausted = false;

    template<class Ops> void clear(Ops &ops) {
        if (!root) { *this = {}; return; }
        for (unsigned i = 0; i < roots; ++i) {
            if (!root[i]) continue;
            for (unsigned k = 0; k < 512; ++k)
                if (root[i][k]) ops.release(root[i][k], 4096);
            ops.release(root[i], 4096);
        }
        ops.release(root, indexBytes);
        *this = {};
    }

    template<class Ops> void *allocate(Ops &ops, unsigned n) {
        void *p = used <= limit - n ? ops.zeroed(n) : nullptr;
        if (p) used += n;
        else exhausted = true;
        return p;
    }

    // Short transfers report their completed prefix. After allocation failure
    // no write is accepted until reboot, even to an existing private page.
    template<class Seed, class Ops>
    uint64_t io(const Seed &seed, bool write, uint64_t at, uint64_t len, Ops &ops) {
        static_assert(sizeof(void *) == 8, "arm64");
        if (seed.bytes != size || at >= size || len > size - at || (write && exhausted)) return 0;
        static const uint8_t zero[4096] = {};
        uint64_t done = 0;
        while (done < len) {
            unsigned i = at >> 21, k = (at >> 12) & 511, skip = at & 4095;
            uint64_t n = 4096 - skip;
            if (n > len - done) n = len - done;
            if (write && !root) {
                root = static_cast<uint8_t ***>(allocate(ops, indexBytes));
                if (!root) break;
            }
            if (write && !root[i]) {
                root[i] = static_cast<uint8_t **>(allocate(ops, 4096));
                if (!root[i]) break;
            }
            uint8_t *page = root && root[i] ? root[i][k] : nullptr;
            const uint8_t *src = page ? page : seed.find(at >> 12);
            if (!src) src = zero;
            if (write && !page) {
                page = static_cast<uint8_t *>(allocate(ops, 4096));
                if (!page) break;
                memcpy(page, src, 4096);
                root[i][k] = page;
            }
            uint64_t got = write ? ops.read(done, page + skip, n) : ops.copy(done, src + skip, n);
            if (got > n) break;
            done += got;
            if (got != n) break;
            at += n;
        }
        return done;
    }
};
}
