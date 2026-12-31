# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read a pinned local vendor_boot v4 ramdisk, without loading any modules."""
import ctypes
import hashlib
from pathlib import Path
import struct
import sys


def check(condition, message):
    if not condition:
        raise SystemExit(message)


def modules(path, digest):
    result = {}
    image = Path(path).read_bytes()
    check(hashlib.sha256(image).hexdigest() == digest, "Unknown vendor_boot")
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
        if name in (b"lib/modules/arm_smmu.ko", b"lib/modules/rpmh-regulator.ko",
                    b"lib/modules/qnoc-pineapple.ko", b"lib/modules/camcc-pineapple.ko",
                    b"lib/modules/gdsc-regulator.ko"):
            result[bytes(name).split(b"/")[-1]] = data[pos:pos+size]
            if len(result) == 5:
                return result
        pos += size
    raise SystemExit("Missing SMMU, RPMh, NoC, GDSC or CAMCC module")


images = modules("build/PixelOS-1128/vendor_boot.img",
                 "f5ae604b0d21ad2b9c99f83018add5c394c6053237fc34393366972698ec7944")
if len(sys.argv) == 2:
    zux = modules(sys.argv[1], "a1a498b554849f02deec15fb5db4dd93af4d02c9d2950ab3cba9931f708bfe70")
    for name in (b"arm_smmu.ko", b"rpmh-regulator.ko", b"camcc-pineapple.ko", b"gdsc-regulator.ko"):
        check(images[name] == zux[name], "Different ZUXOS driver: " + name.decode())
    print("PixelOS and ZUXOS arm_smmu and rpmh-regulator are byte-identical.")
gdsc = images[b"gdsc-regulator.ko"]
check(hashlib.sha256(gdsc).hexdigest() ==
      "617a29c111f285d2dfbf7d10ca5eb95b87867b080ccdd25c088875adc4a469e5", "Unexpected GDSC")
for pc, op in ((0x13f0, 0x52800096), (0x1458, 0x12100108), (0x1474, 0x12110108)):
    check(struct.unpack_from("<I", gdsc, 0x13c0+pc)[0] == op, "CFG_GDSCR offset and power completion")
cam = images[b"camcc-pineapple.ko"]
check(hashlib.sha256(cam).hexdigest() ==
      "ed6909b15337d438920fc0c1b12b8d7cd751e76c90c9317f5a3bc69df462afae", "Unexpected CAMCC")
for base, reg in ((0x2098, 0x1208c), (0x3420, 0x13250), (0x34d8, 0x15100),
                  (0x4420, 0x12080), (0x44d8, 0x12098)):
    check(struct.unpack_from("<II", cam, 0x5198+base+0x48) == (reg, 1), "IFE2 gate")
for base, cmd, table, rates in ((0x7f28, 0x13238, 0x1870, (400, 480)),
                                (0x83f0, 0x12068, 0x20c0, (466, 594, 675, 785))):
    check(struct.unpack_from("<I", cam, 0x5198+base)[0] == cmd and
          all(struct.unpack_from("<Q", cam, 0x1400+table+24*i)[0] == rate*1000000
              for i, rate in enumerate(rates)), "IFE2 clock source")
# Parent map 5 selects PLL5-even via mux 6, HID 1. The relocations
# bind this RCG to CRM and the parent to cam_cc_pll5_out_even.hw.
rel = {pc: (info >> 32, add) for pc, info, add in struct.iter_unpack("<QQq", cam[0x107e8:0x13860])}
check(rel[0x2158] == (0x261, 0x62c8) and rel[0x2180] == (0x299, 0) and
      cam[0x1400+0x20b8:0x1400+0x20bc] == bytes((0, 0, 10, 6)) and
      struct.unpack_from("<I", cam, 0x1400+0x20c8)[0] == 0x10a, "IFE2 PLL5 CRM")
for timer, branch, phy, root in ((0x2898, 0x27e0, 0x3590, 0x150e0),
                                 (0x2a20, 0x2968, 0x3648, 0x15104),
                                 (0x2eb8, 0x2e00, 0x3870, 0x15164)):
    check(all(struct.unpack_from("<I", cam, 0x5198+off)[0] == value for off, value in
              ((timer, root), (branch+0x48, root+24), (phy+0x48, root+28))), "PHY timer and gates")
print("Verified CSID and IFE2 gates and rates. No clock ownership inferred.")
rpmh = images[b"rpmh-regulator.ko"]
check(hashlib.sha256(rpmh).hexdigest() ==
      "44185cad5ccbf4bec67e6da43526d7751841e0f04844805562f52fe57cbbd68e", "Unexpected RPMh")
# get_voltage and get_mode also load driver state, not a physical monitor.
check(struct.unpack_from("<I", rpmh, 0x1398+0x2048)[0] == 0xb9415408 and
      struct.unpack_from("<I", rpmh, 0x1398+0x231c)[0] == 0xb9816809, "VRM cached settings")
# rpmh_regulator_is_enabled after rdev_get_drvdata: LDR W8,[X0,#0x158], CMP, CSET.
check(struct.unpack_from("<3I", rpmh, 0x1398+0x21c8) ==
      (0xb9415808, 0x7100011f, 0x1a9f07e0), "Regulator cache access")
noc = images[b"qnoc-pineapple.ko"]
check(hashlib.sha256(noc).hexdigest() ==
      "838e92e68b8f553d8e474ef66aac1ce53c094142866d488a0f5f44cbc716b7f1", "Unexpected NoC")
# Pinned .rela.data, bcm_mm0*.nodes[0] -> qns_mem_noc_hf* in voter order.
nodes = {off: target for off, info, target in struct.iter_unpack("<QQq", noc[0x60e10:0x66dc8])
         if info == 0x18900000101}
check([nodes.get(bcm+0xb0) for bcm in (0x4bab0, 0x4bc58, 0x4bd10, 0x4be98, 0x4c020)] ==
      [0x49a08, 0x49f30, 0x4a610, 0x4aea8, 0x4b740], "MM0 voter nodes")
print("RPMh cached enable and five MM0 nodes verified. Boot rail state and APSS vote unknown.")
ko = images[b"arm_smmu.ko"]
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
