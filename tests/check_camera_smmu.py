# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read a pinned local vendor_boot v4 ramdisk, without loading any modules."""
import ctypes
import hashlib
from pathlib import Path
import struct


def check(condition, message):
    if not condition:
        raise SystemExit(message)


def module():
    image = Path("build/PixelOS-1128/vendor_boot.img").read_bytes()
    check(hashlib.sha256(image).hexdigest() ==
          "f5ae604b0d21ad2b9c99f83018add5c394c6053237fc34393366972698ec7944", "Unknown vendor_boot")
    pos = 4096
    end = pos + struct.unpack_from("<I", image, 24)[0]
    lz = ctypes.CDLL("liblz4.so.1").LZ4_decompress_safe
    block = ctypes.create_string_buffer(8 << 20)
    data = bytearray()
    while pos < end:
        size, = struct.unpack_from("<I", image, pos)
        pos += 4
        if size == 0x184c2102:
            continue
        check(0 < size <= end-pos, "Bad legacy LZ4 block")
        written = lz(image[pos:pos+size], block, size, len(block))
        check(written > 0, "LZ4 decode failed")
        data.extend(block.raw[:written])
        pos += size
    pos = 0
    while (pos := data.find(b"070701", pos)) >= 0:
        size = int(data[pos+54:pos+62], 16)
        length = int(data[pos+94:pos+102], 16)
        name = data[pos+110:pos+109+length]
        pos = (pos+110+length+3) & ~3
        if name == b"lib/modules/arm_smmu.ko":
            return data[pos:pos+size]
        pos += size
    raise SystemExit("No arm_smmu.ko")


ko = module()
check(hashlib.sha256(ko).hexdigest() ==
      "f7a63e54f2a01e8438aa917ec4ef5d2df762b370885815648eeb660f8f072531", "Unexpected arm_smmu")
# Pinned .text and .rodata offsets from llvm-readelf -S. The normal V500
# implementation (not Adreno or virtual) leaves the first four IO hooks null.
ro = 0x16120 + 0x1018
check(ko[ro:ro+32] == bytes(32), "Unexpected V500 IO hooks")
rel = struct.iter_unpack("<QQq", ko[0x2aab0:0x2aab0+0xa20])
check(not any(0x1018 <= offset < 0x1038 for offset, _, _ in rel), "Relocated IO hooks")
# arm_smmu_write_context_bank: add x1, x8, #offset; bl writeq_relaxed.
for pc, offset in ((0x16bc, 0x20), (0x16f8, 0x28)):
    add, call = struct.unpack_from("<II", ko, 0x4160+pc)
    check(add == (0x91000101 | offset << 10) and call == (0x94000000 | ((0x1d4c-pc-4)//4)),
          "Unexpected TTBR access")
check(struct.unpack_from("<I", ko, 0x4160+0x1d94)[0] == 0xf9000274, "Missing STR X20,[X19]")
# arm_smmu_context_fault reads both TTBRs with readq_relaxed.
for pc, offset in ((0x78b0, 0x20), (0x7900, 0x28)):
    add, call = struct.unpack_from("<II", ko, 0x4160+pc)
    delta = ((0x6818-pc-4)//4) & 0x3ffffff
    check(add == (0x91000100 | offset << 10) and call == (0x94000000 | delta), "Unexpected TTBR read")
check(struct.unpack_from("<I", ko, 0x4160+0x685c)[0] == 0xf9400275, "Missing LDR X21,[X19]")
print("PixelOS V500 native TTBR0/1 read and write paths verified; XPU bank permissions unresolved")
