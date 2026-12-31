// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan test suite for LapisSlotSuccess using real ZUXOS .186 LUN 4 GPT binaries.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "SlotSuccess/LapisSlotSuccess.h"

using namespace lapis_slot_success;

namespace {

std::vector<uint8_t> readFile(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  assert(f.good());
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct MockDisk {
  std::map<uint64_t, std::vector<uint8_t>> blocks;
  uint32_t writeCount = 0;
  uint32_t syncCount = 0;
  int failReadOn = -1;
  int failWriteOn = -1;
  bool failSync = false;
  bool corruptReadback = false;
  int readOps = 0;
  int writeOps = 0;

  bool readBlock(uint64_t lba, uint8_t *dst4k) {
    if (readOps++ == failReadOn) return false;
    auto it = blocks.find(lba);
    if (it == blocks.end()) return false;
    std::memcpy(dst4k, it->second.data(), kBlockBytes);
    if (corruptReadback && writeOps == 4) dst4k[16] ^= 0xff;
    return true;
  }

  bool writeBlock(uint64_t lba, const uint8_t *src4k) {
    if (writeOps++ == failWriteOn) return false;
    blocks[lba].assign(src4k, src4k + kBlockBytes);
    ++writeCount;
    return true;
  }

  bool sync() {
    if (failSync) return false;
    ++syncCount;
    return true;
  }
};

MockDisk makeDiskFromStock(const std::vector<uint8_t> &pri, const std::vector<uint8_t> &bak,
                           uint64_t attrA, uint64_t attrB) {
  assert(pri.size() == 6 * kBlockBytes);
  assert(bak.size() == 5 * kBlockBytes);
  MockDisk d;
  for (uint64_t lba = 0; lba < 6; ++lba) {
    d.blocks[lba].assign(pri.begin() + lba * kBlockBytes, pri.begin() + (lba + 1) * kBlockBytes);
  }
  const uint64_t altLba = detail::loadLe64(pri.data() + kBlockBytes + 32);
  const uint64_t bakEntLba = detail::loadLe64(bak.data() + 4 * kBlockBytes + 72);
  assert(altLba == bakEntLba + 4);
  for (uint64_t i = 0; i < 5; ++i) {
    d.blocks[bakEntLba + i].assign(bak.begin() + i * kBlockBytes, bak.begin() + (i + 1) * kBlockBytes);
  }

  // Patch boot_a (idx 10) and boot_b (idx 40) attributes and recompute valid CRCs.
  const uint32_t entryCount = detail::loadLe32(d.blocks[1].data() + 80);
  const uint32_t entryBytes = entryCount * kGptEntryBytes;
  std::vector<uint8_t> tbl(3 * kBlockBytes, 0);
  for (uint32_t b = 0; b < 3; ++b) {
    std::memcpy(tbl.data() + b * kBlockBytes, d.blocks[2 + b].data(), kBlockBytes);
  }
  assert(detail::entryNameEqualsAscii(tbl.data() + 10 * kGptEntryBytes, "boot_a"));
  assert(detail::entryNameEqualsAscii(tbl.data() + 40 * kGptEntryBytes, "boot_b"));
  detail::storeLe64(tbl.data() + 10 * kGptEntryBytes + 48, attrA);
  detail::storeLe64(tbl.data() + 40 * kGptEntryBytes + 48, attrB);
  const uint32_t crc = detail::crc32(tbl.data(), entryBytes);
  for (uint32_t b = 0; b < 3; ++b) {
    std::memcpy(d.blocks[2 + b].data(), tbl.data() + b * kBlockBytes, kBlockBytes);
    std::memcpy(d.blocks[bakEntLba + b].data(), tbl.data() + b * kBlockBytes, kBlockBytes);
  }
  detail::storeLe32(d.blocks[1].data() + 88, crc);
  detail::storeLe32(d.blocks[1].data() + 16, detail::computeHeaderCrc(d.blocks[1].data(), 92));
  detail::storeLe32(d.blocks[altLba].data() + 88, crc);
  detail::storeLe32(d.blocks[altLba].data() + 16, detail::computeHeaderCrc(d.blocks[altLba].data(), 92));
  return d;
}

}  // namespace

int main(int argc, char **argv) {
  assert(argc == 3);
  const auto pri = readFile(argv[1]);
  const auto bak = readFile(argv[2]);
  Workspace ws{};

  // 1. Active slot A after first boot (retry=6, active=1, successful=0, unbootable=0 = 0x0037000000000000)
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    Result r = markActiveBootSlotSuccessful(d, ws);
    assert(r.status == Status::MarkedSuccessful);
    assert(r.slot == 'a');
    assert(r.oldAttr == 0x0037000000000000ULL);
    assert(r.newAttr == 0x0077000000000000ULL);
    assert(r.writes == 4 && d.writeCount == 4 && d.syncCount == 1);

    // Second run must be idempotent with ZERO writes!
    Result r2 = markActiveBootSlotSuccessful(d, ws);
    assert(r2.status == Status::AlreadySuccessful);
    assert(r2.slot == 'a');
    assert(r2.oldAttr == 0x0077000000000000ULL);
    assert(r2.newAttr == 0x0077000000000000ULL);
    assert(r2.writes == 0 && d.writeCount == 4 && d.syncCount == 1);
  }

  // 2. Active slot B (retry=5, active=1, successful=0) -> marks boot_b only
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0002000000000000ULL, 0x002f000000000000ULL);
    Result r = markActiveBootSlotSuccessful(d, ws);
    assert(r.status == Status::MarkedSuccessful);
    assert(r.slot == 'b');
    assert(r.newAttr == 0x006f000000000000ULL);
    assert(r.writes == 4 && d.syncCount == 1);
    // Verify boot_a untouched
    assert(detail::loadLe64(d.blocks[2].data() + 10 * kGptEntryBytes + 48) == 0x0002000000000000ULL);
  }

  // 3. Already successful slot A (0x006f...) -> 0 writes
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x006f000000000000ULL, 0x0002000000000000ULL);
    Result r = markActiveBootSlotSuccessful(d, ws);
    assert(r.status == Status::AlreadySuccessful && r.slot == 'a' && d.writeCount == 0);
  }

  // 4. Negative controls: ambiguous active (both active or neither active) -> 0 writes
  for (auto pair : std::vector<std::pair<uint64_t, uint64_t>>{
           {0x003f000000000000ULL, 0x003f000000000000ULL},
           {0x0000000000000000ULL, 0x0000000000000000ULL}}) {
    MockDisk d = makeDiskFromStock(pri, bak, pair.first, pair.second);
    Result r = markActiveBootSlotSuccessful(d, ws);
    assert(r.status == Status::AmbiguousActiveSlot && d.writeCount == 0);
  }

  // 5. Negative: active slot already marked unbootable -> refuse, 0 writes
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x00b7000000000000ULL, 0x0080000000000000ULL);
    Result r = markActiveBootSlotSuccessful(d, ws);
    assert(r.status == Status::ActiveSlotUnbootable && d.writeCount == 0);
  }

  // 6. Negative: corrupt primary header CRC / primary entries CRC / backup header / backup entries / mismatch
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    d.blocks[1][24] ^= 1;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::InvalidPrimaryHeader && d.writeCount == 0);
  }
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    d.blocks[2][0] ^= 1;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::InvalidPrimaryEntries && d.writeCount == 0);
  }
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    const uint64_t altLba = detail::loadLe64(pri.data() + kBlockBytes + 32);
    d.blocks[altLba][24] ^= 1;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::InvalidBackupHeader && d.writeCount == 0);
  }
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    const uint64_t altLba = detail::loadLe64(pri.data() + kBlockBytes + 32);
    d.blocks[altLba - 4][0] ^= 1;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::InvalidBackupEntries && d.writeCount == 0);
  }
  {
    // Primary and backup both have valid CRCs, but differ in an entry -> TableMismatch
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    MockDisk d2 = makeDiskFromStock(pri, bak, 0x003f000000000000ULL, 0x0080000000000000ULL);
    const uint64_t altLba = detail::loadLe64(pri.data() + kBlockBytes + 32);
    for (uint64_t l = altLba - 4; l <= altLba; ++l) d.blocks[l] = d2.blocks[l];
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::TableMismatch && d.writeCount == 0);
  }

  // 7. Negative: I/O failures (read, write, sync, readback mismatch)
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    d.failReadOn = 0;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::IoReadFailed && d.writeCount == 0);
  }
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    d.failWriteOn = 2;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::IoWriteFailed && d.writeCount == 2);
  }
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    d.failSync = true;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::IoSyncFailed && d.writeCount == 4);
  }
  {
    MockDisk d = makeDiskFromStock(pri, bak, 0x0037000000000000ULL, 0x0080000000000000ULL);
    d.corruptReadback = true;
    assert(markActiveBootSlotSuccessful(d, ws).status == Status::ReadbackMismatch);
  }

  std::printf("PASS test_slot_success: 14 positive/negative LUN4 GPT cases (real ZUXOS gpt_main4/gpt_backup4)\n");
  return 0;
}
