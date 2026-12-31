// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DiagnosticStorage/Isolation.h"
#include "SeedDisk.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

struct Ops {
    unsigned char buffer[8192] = {};
    int fail = -1;
    bool shortCopy = false;
    unsigned live = 0;
    uint8_t *allocate() { return new uint8_t[4096]; }
    void *zeroed(unsigned n) {
        if (fail-- == 0) return nullptr;
        live += n;
        return calloc(1, n);
    }
    void release(void *p, unsigned n) { live -= n; free(p); }
    uint64_t read(uint64_t at, void *p, uint64_t n) {
        if (shortCopy) --n;
        memcpy(p, buffer + at, n);
        return n;
    }
    uint64_t copy(uint64_t at, const void *p, uint64_t n) {
        memcpy(buffer + at, p, n);
        return n;
    }
};

static void transport() {
    using lapis_diag::allowed;
    uint8_t p[32] = {};
    assert(allowed(p, 0, 0));
    p[0] = 0x16;
    for (unsigned op = 0; op < 256; ++op) {
        p[12] = op;
        p[5] = 1;
        assert(allowed(p, 0, 0) == (op == 1 || op == 3 || op == 5));
        p[5] = 0x81;
        assert(!allowed(p, 0, 0));
    }
    memset(p, 0, sizeof p);
    p[0] = 1;
    assert(allowed(p, 0, 0));
    p[2] = 0xd0; p[16] = 0x1b; p[20] = 0x10;
    assert(allowed(p, 0, 0));
    p[20] = 0;
    assert(!allowed(p, 0, 0));
    p[2] = 0;
    for (unsigned op = 0; op < 256; ++op) {
        p[16] = op;
        p[1] = p[14] = p[24] = 0;
        assert(allowed(p, 0, 0) == (op == 0));
        p[14] = 16; p[24] = 1; p[1] = 0x20;
        assert(!allowed(p, 1, 4096));
        p[1] = 0x40;
        assert(allowed(p, 2, 4096) == (op == 0x28));
        p[2] = 0xc4;
        assert(!allowed(p, 2, 4096));
        p[2] = 0;
    }
    p[16] = 0x28;
    assert(!allowed(p, 2, 8192));
    p[24] = 2;
    assert(!allowed(p, 2, 4096));
}

int main(int argc, char **argv) {
    using lapis_diag::Cow;
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    std::vector<uint8_t> raw(std::istreambuf_iterator<char>(file), {});
    SeedDisk seed;
    Ops ops;
    seed.bytes = Cow::size;
    assert(seedCountNonzero(raw.data(), raw.size(), &seed.capacity) && seed.capacity);
    seed.index = new uint64_t[seed.capacity];
    seed.page = new uint8_t *[seed.capacity];
    assert(seedImportSparse(seed, raw.data(), raw.size(), ops));
    Cow c;
    uint8_t saved[4096];
    memcpy(saved, seed.page[0], sizeof saved);
    auto base = seed.index[0] * 4096;
    assert(c.io(seed, false, base, 4096, ops) == 4096 && !memcmp(saved, ops.buffer, 4096) && !c.used);
    memset(ops.buffer, 0xac, sizeof ops.buffer);
    assert(c.io(seed, true, base+512, 512, ops) == 512);
    assert(c.io(seed, false, base, 4096, ops) == 4096);
    assert(!memcmp(saved, ops.buffer, 512) && !memcmp(saved+1024, ops.buffer+1024, 3072));
    for (int i=512; i<1024; ++i) assert(ops.buffer[i] == 0xac);
    assert(!memcmp(saved, seed.page[0], 4096));
    for (uint64_t at : {Cow::size/2-512, Cow::size-8192}) {
        memset(ops.buffer, 0x37, 8192);
        assert(c.io(seed, true, at, 8192, ops) == 8192);
        memset(ops.buffer, 0, 8192);
        assert(c.io(seed, false, at, 8192, ops) == 8192);
        for (auto v : ops.buffer) assert(v == 0x37);
    }
    assert(!c.io(seed, true, Cow::size-1, 2, ops));
    assert(!c.io(seed, false, UINT64_MAX, 512, ops));
    ops.shortCopy = true;
    assert(c.io(seed, true, base, 512, ops) == 511);
    ops.shortCopy = false;
    assert(c.used == ops.live);
    c.clear(ops);
    assert(!ops.live && c.io(seed, false, base, 4096, ops) == 4096 && !memcmp(saved, ops.buffer, 4096));
    assert(c.io(seed, false, Cow::size/2, 4096, ops) == 4096);
    for (int i=0; i<4096; ++i) assert(!ops.buffer[i]);
    for (int i=0; i<=3; ++i) {
        ops.fail = i;
        assert(c.io(seed, true, 0, 8192, ops) == (i == 3 ? 4096 : 0));
        assert(c.exhausted && !c.io(seed, true, 0, 4096, ops));
        c.clear(ops);
        assert(!ops.live);
    }
    memset(ops.buffer, 0xd5, 4096);
    uint64_t pages = 0;
    while (c.io(seed, true, pages * 4096, 4096, ops) == 4096) ++pages;
    assert(c.exhausted && c.used == Cow::limit && c.used == ops.live);
    assert(pages * 4096 + Cow::indexBytes + ((pages + 511) / 512) * 4096 == Cow::limit);
    assert(!c.io(seed, true, 0, 4096, ops));
    memset(ops.buffer, 0, 4096);
    assert(c.io(seed, false, (pages - 1) * 4096, 4096, ops) == 4096);
    for (int i=0; i<4096; ++i) assert(ops.buffer[i] == 0xd5);
    assert(!memcmp(saved, seed.page[0], 4096));
    printf("%u MiB exhausted after %llu pages, writes refused and reads retained\n",
           Cow::limit >> 20, (unsigned long long)pages);
    c.clear(ops);
    assert(!ops.live && !c.exhausted);
    transport();
    printf("128 GiB seed (%llu pages), COW, restart, bounds, OOM, short I/O, UPIU opcode sweeps passed\n",
           (unsigned long long)seed.count);
    for (uint64_t i=0; i<seed.count; ++i) delete[] seed.page[i];
    delete[] seed.page;
    delete[] seed.index;
}
