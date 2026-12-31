// SPDX-License-Identifier: BSD-2-Clause-Patent
// Fail-closed LUN 4 A/B active boot slot PART_ATT_SUCCESSFUL_BOOT (bit 54) marker
// for TB520FU single-OS macOS boots.
//
// Invariants:
//   - Only inspects and updates a single 4 KiB-block GPT disk (intended: UFS LUN 4).
//   - Validates both Primary and Backup GPT headers, entry arrays, CRC32s, and exact
//     byte-for-byte equality between primary and backup entry tables before any write.
//   - Requires unique "boot_a" and "boot_b" entries, with strictly one active (bit 50)
//     and not unbootable (bit 55).
//   - If bit 54 (PART_ATT_SUCCESSFUL_BOOT) is already set, returns AlreadySuccessful
//     with zero writes.
//   - Otherwise sets ONLY bit 54 on the active boot_<slot> entry, recomputes entry and
//     header CRC32s for primary and backup GPT, writes only the four affected 4 KiB
//     sectors (primary entry block, primary header, backup entry block, backup header),
//     syncs cache, and reads back all four sectors to confirm exact persistence.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace lapis_slot_success {

constexpr uint32_t kBlockBytes = 4096U;
constexpr uint32_t kGptHeaderMinBytes = 92U;
constexpr uint32_t kGptEntryBytes = 128U;
constexpr uint32_t kMaxEntries = 128U;  // 16 KiB = 4 blocks (TB520FU LUN 4 has 96 entries)
constexpr uint32_t kMaxEntryBlocks = (kMaxEntries * kGptEntryBytes) / kBlockBytes;

constexpr uint64_t kAttrActive = 1ULL << 50;
constexpr uint64_t kAttrSuccessful = 1ULL << 54;
constexpr uint64_t kAttrUnbootable = 1ULL << 55;

enum class Status : uint32_t {
  AlreadySuccessful = 0,
  MarkedSuccessful = 1,
  InvalidPrimaryHeader = 2,
  InvalidPrimaryEntries = 3,
  InvalidBackupHeader = 4,
  InvalidBackupEntries = 5,
  TableMismatch = 6,
  MissingBootSlots = 7,
  AmbiguousActiveSlot = 8,
  ActiveSlotUnbootable = 9,
  IoReadFailed = 10,
  IoWriteFailed = 11,
  IoSyncFailed = 12,
  ReadbackMismatch = 13,
};

struct Result {
  Status status = Status::IoReadFailed;
  char slot = '?';
  uint64_t oldAttr = 0;
  uint64_t newAttr = 0;
  uint32_t writes = 0;
};

static inline const char *statusName(Status s) {
  switch (s) {
    case Status::AlreadySuccessful: return "already-ok";
    case Status::MarkedSuccessful: return "marked-ok";
    case Status::InvalidPrimaryHeader: return "bad-primary-hdr";
    case Status::InvalidPrimaryEntries: return "bad-primary-entries";
    case Status::InvalidBackupHeader: return "bad-backup-hdr";
    case Status::InvalidBackupEntries: return "bad-backup-entries";
    case Status::TableMismatch: return "table-mismatch";
    case Status::MissingBootSlots: return "missing-boot-slots";
    case Status::AmbiguousActiveSlot: return "ambiguous-active";
    case Status::ActiveSlotUnbootable: return "active-unbootable";
    case Status::IoReadFailed: return "io-read-fail";
    case Status::IoWriteFailed: return "io-write-fail";
    case Status::IoSyncFailed: return "io-sync-fail";
    case Status::ReadbackMismatch: return "readback-mismatch";
  }
  return "unknown";
}

namespace detail {

static inline uint32_t loadLe32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static inline uint64_t loadLe64(const uint8_t *p) {
  return uint64_t(loadLe32(p)) | (uint64_t(loadLe32(p + 4)) << 32);
}

static inline void storeLe32(uint8_t *p, uint32_t v) {
  p[0] = uint8_t(v);
  p[1] = uint8_t(v >> 8);
  p[2] = uint8_t(v >> 16);
  p[3] = uint8_t(v >> 24);
}

static inline void storeLe64(uint8_t *p, uint64_t v) {
  storeLe32(p, uint32_t(v));
  storeLe32(p + 4, uint32_t(v >> 32));
}

static inline uint32_t crc32(const uint8_t *data, size_t len) {
  uint32_t c = 0xFFFFFFFFU;
  for (size_t i = 0; i < len; ++i) {
    c ^= data[i];
    for (unsigned b = 0; b < 8; ++b) {
      c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
  }
  return ~c;
}

static inline uint32_t computeHeaderCrc(const uint8_t *hdr, uint32_t hdrSize) {
  uint32_t c = 0xFFFFFFFFU;
  for (uint32_t i = 0; i < hdrSize; ++i) {
    const uint8_t byte = (i >= 16U && i < 20U) ? 0U : hdr[i];
    c ^= byte;
    for (unsigned b = 0; b < 8; ++b) {
      c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
  }
  return ~c;
}

struct ParsedHeader {
  uint32_t headerSize = 0;
  uint64_t myLba = 0;
  uint64_t altLba = 0;
  uint64_t firstUsable = 0;
  uint64_t lastUsable = 0;
  uint64_t entriesLba = 0;
  uint32_t entryCount = 0;
  uint32_t entrySize = 0;
  uint32_t entriesCrc = 0;
};

static inline bool parseHeader(const uint8_t *blk, ParsedHeader &out) {
  static const uint8_t kSig[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
  if (memcmp(blk, kSig, 8) != 0) return false;
  const uint32_t hdrSize = loadLe32(blk + 12);
  if (hdrSize < kGptHeaderMinBytes || hdrSize > kBlockBytes) return false;
  if (loadLe32(blk + 16) != computeHeaderCrc(blk, hdrSize)) return false;
  if (loadLe32(blk + 20) != 0) return false;
  out.headerSize = hdrSize;
  out.myLba = loadLe64(blk + 24);
  out.altLba = loadLe64(blk + 32);
  out.firstUsable = loadLe64(blk + 40);
  out.lastUsable = loadLe64(blk + 48);
  out.entriesLba = loadLe64(blk + 72);
  out.entryCount = loadLe32(blk + 80);
  out.entrySize = loadLe32(blk + 84);
  out.entriesCrc = loadLe32(blk + 88);
  if (out.entrySize != kGptEntryBytes) return false;
  if (out.entryCount == 0 || out.entryCount > kMaxEntries) return false;
  if (out.firstUsable > out.lastUsable) return false;
  return true;
}

static inline bool entryHasType(const uint8_t *entry) {
  for (unsigned i = 0; i < 16; ++i) {
    if (entry[i] != 0) return true;
  }
  return false;
}

static inline bool entryNameEqualsAscii(const uint8_t *entry, const char *name) {
  if (!entryHasType(entry)) return false;
  size_t i = 0;
  for (; name[i] != '\0'; ++i) {
    if (i >= 36) return false;
    if (entry[56 + 2 * i] != static_cast<uint8_t>(name[i]) || entry[57 + 2 * i] != 0) return false;
  }
  return i == 36 || (entry[56 + 2 * i] == 0 && entry[57 + 2 * i] == 0);
}

}  // namespace detail

// Scratch workspace (40 KiB) passed by caller to avoid large kernel stack frames.
struct Workspace {
  uint8_t priHdr[kBlockBytes];
  uint8_t bakHdr[kBlockBytes];
  uint8_t priEntries[kMaxEntryBlocks * kBlockBytes];
  uint8_t bakEntries[kMaxEntryBlocks * kBlockBytes];
  uint8_t verifyBlk[kBlockBytes];
};

// Io concept:
//   bool readBlock(uint64_t lba, uint8_t *dst4k);
//   bool writeBlock(uint64_t lba, const uint8_t *src4k);
//   bool sync();
template <typename Io>
static inline Result markActiveBootSlotSuccessful(Io &io, Workspace &ws) {
  Result res{};

  if (!io.readBlock(1ULL, ws.priHdr)) {
    res.status = Status::IoReadFailed;
    return res;
  }
  detail::ParsedHeader pri{};
  if (!detail::parseHeader(ws.priHdr, pri) || pri.myLba != 1ULL || pri.entriesLba != 2ULL) {
    res.status = Status::InvalidPrimaryHeader;
    return res;
  }
  const uint32_t entryBytes = pri.entryCount * kGptEntryBytes;
  const uint32_t entryBlocks = (entryBytes + kBlockBytes - 1U) / kBlockBytes;
  if (entryBlocks == 0 || entryBlocks > kMaxEntryBlocks ||
      pri.entriesLba + entryBlocks > pri.firstUsable ||
      pri.altLba <= pri.lastUsable + entryBlocks) {
    res.status = Status::InvalidPrimaryHeader;
    return res;
  }

  for (uint32_t b = 0; b < entryBlocks; ++b) {
    if (!io.readBlock(pri.entriesLba + b, ws.priEntries + b * kBlockBytes)) {
      res.status = Status::IoReadFailed;
      return res;
    }
  }
  if (detail::crc32(ws.priEntries, entryBytes) != pri.entriesCrc) {
    res.status = Status::InvalidPrimaryEntries;
    return res;
  }

  if (!io.readBlock(pri.altLba, ws.bakHdr)) {
    res.status = Status::IoReadFailed;
    return res;
  }
  detail::ParsedHeader bak{};
  if (!detail::parseHeader(ws.bakHdr, bak) ||
      bak.headerSize != pri.headerSize ||
      bak.myLba != pri.altLba ||
      bak.altLba != 1ULL ||
      bak.firstUsable != pri.firstUsable ||
      bak.lastUsable != pri.lastUsable ||
      bak.entryCount != pri.entryCount ||
      bak.entrySize != pri.entrySize ||
      bak.entriesLba <= pri.lastUsable ||
      bak.entriesLba + entryBlocks > bak.myLba ||
      memcmp(ws.priHdr + 56, ws.bakHdr + 56, 16) != 0) {
    res.status = Status::InvalidBackupHeader;
    return res;
  }

  for (uint32_t b = 0; b < entryBlocks; ++b) {
    if (!io.readBlock(bak.entriesLba + b, ws.bakEntries + b * kBlockBytes)) {
      res.status = Status::IoReadFailed;
      return res;
    }
  }
  if (detail::crc32(ws.bakEntries, entryBytes) != bak.entriesCrc) {
    res.status = Status::InvalidBackupEntries;
    return res;
  }
  if (memcmp(ws.priEntries, ws.bakEntries, entryBytes) != 0) {
    res.status = Status::TableMismatch;
    return res;
  }

  int bootA = -1;
  int bootB = -1;
  for (uint32_t i = 0; i < pri.entryCount; ++i) {
    const uint8_t *e = ws.priEntries + i * kGptEntryBytes;
    if (detail::entryNameEqualsAscii(e, "boot_a")) {
      if (bootA >= 0) {
        res.status = Status::MissingBootSlots;
        return res;
      }
      bootA = static_cast<int>(i);
    } else if (detail::entryNameEqualsAscii(e, "boot_b")) {
      if (bootB >= 0) {
        res.status = Status::MissingBootSlots;
        return res;
      }
      bootB = static_cast<int>(i);
    }
  }
  if (bootA < 0 || bootB < 0) {
    res.status = Status::MissingBootSlots;
    return res;
  }

  const uint64_t attrA = detail::loadLe64(ws.priEntries + bootA * kGptEntryBytes + 48);
  const uint64_t attrB = detail::loadLe64(ws.priEntries + bootB * kGptEntryBytes + 48);
  const bool activeA = (attrA & kAttrActive) != 0;
  const bool activeB = (attrB & kAttrActive) != 0;
  if (activeA == activeB) {
    res.status = Status::AmbiguousActiveSlot;
    return res;
  }

  const uint32_t activeIdx = static_cast<uint32_t>(activeA ? bootA : bootB);
  const uint64_t oldAttr = activeA ? attrA : attrB;
  res.slot = activeA ? 'a' : 'b';
  res.oldAttr = oldAttr;
  res.newAttr = oldAttr;

  if ((oldAttr & kAttrUnbootable) != 0) {
    res.status = Status::ActiveSlotUnbootable;
    return res;
  }
  if ((oldAttr & kAttrSuccessful) != 0) {
    res.status = Status::AlreadySuccessful;
    return res;
  }

  const uint64_t newAttr = oldAttr | kAttrSuccessful;
  res.newAttr = newAttr;
  detail::storeLe64(ws.priEntries + activeIdx * kGptEntryBytes + 48, newAttr);
  detail::storeLe64(ws.bakEntries + activeIdx * kGptEntryBytes + 48, newAttr);

  const uint32_t newEntriesCrc = detail::crc32(ws.priEntries, entryBytes);
  detail::storeLe32(ws.priHdr + 88, newEntriesCrc);
  detail::storeLe32(ws.priHdr + 16, detail::computeHeaderCrc(ws.priHdr, pri.headerSize));
  detail::storeLe32(ws.bakHdr + 88, newEntriesCrc);
  detail::storeLe32(ws.bakHdr + 16, detail::computeHeaderCrc(ws.bakHdr, bak.headerSize));

  const uint32_t dirtyBlock = (activeIdx * kGptEntryBytes) / kBlockBytes;
  const uint64_t priDirtyLba = pri.entriesLba + dirtyBlock;
  const uint64_t bakDirtyLba = bak.entriesLba + dirtyBlock;
  const uint8_t *priDirtyPtr = ws.priEntries + dirtyBlock * kBlockBytes;
  const uint8_t *bakDirtyPtr = ws.bakEntries + dirtyBlock * kBlockBytes;

  const uint64_t writeLbas[4] = {priDirtyLba, 1ULL, bakDirtyLba, bak.myLba};
  const uint8_t *writePtrs[4] = {priDirtyPtr, ws.priHdr, bakDirtyPtr, ws.bakHdr};
  for (unsigned i = 0; i < 4; ++i) {
    if (!io.writeBlock(writeLbas[i], writePtrs[i])) {
      res.status = Status::IoWriteFailed;
      return res;
    }
    ++res.writes;
  }
  if (!io.sync()) {
    res.status = Status::IoSyncFailed;
    return res;
  }

  for (unsigned i = 0; i < 4; ++i) {
    if (!io.readBlock(writeLbas[i], ws.verifyBlk)) {
      res.status = Status::IoReadFailed;
      return res;
    }
    if (memcmp(ws.verifyBlk, writePtrs[i], kBlockBytes) != 0) {
      res.status = Status::ReadbackMismatch;
      return res;
    }
  }

  res.status = Status::MarkedSuccessful;
  return res;
}

}  // namespace lapis_slot_success
