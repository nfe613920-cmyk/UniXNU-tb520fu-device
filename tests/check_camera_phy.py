# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify local CamX/CSIPHY evidence. No module execution or external downloads."""
from pathlib import Path
from hashlib import sha256
import struct
import sys


def verify(path, digest):
    data = Path(path).read_bytes()
    if sha256(data).hexdigest() != digest:
        raise SystemExit("Unexpected camera input: " + path)
    return data


def section(elf, name):
    # Pinned AArch64 ELF64 LE module, section-relative symbol offsets.
    off, = struct.unpack_from("<Q", elf, 40)
    stride, count, names = struct.unpack_from("<HHH", elf, 58)
    def read(i):
        pos, size = struct.unpack_from("<QQ", elf, off + stride*i + 24)
        return elf[pos:pos+size]
    strings = read(names)
    for i in range(count):
        key, = struct.unpack_from("<I", elf, off + stride*i)
        if strings[key:].split(b"\0", 1)[0] == name:
            return read(i)
    raise SystemExit("Missing camera section")


def require(condition, reason):
    if not condition:
        raise SystemExit(reason)


hal = verify("repos/proprietary_vendor_lenovo_TB520FU/proprietary/vendor/lib64/hw/camera.qcom.so",
             "3a231193c90cb69f52059c1da78d140713e397d5e44c408ed3052031cfcc11c8")
ko = verify("build/tb520fu-dev/B165/dlkm/lib/modules/camera.ko",
            "f9e09ac1521392651e56a934690e83bd1b715ab52f8cd1caef9b3721c99d3d56")
data, ro = section(ko, b".data"), section(ko, b".rodata")
require(struct.unpack_from("<III", data, 0x7d6f0) == (0x1028, 0x10b0, 0x1058),
        "CSIPHY v2.2.0 status/clear layout")
require(struct.unpack_from("<II", data, 0x7d70c) == (11, 20), "IRQ and common status counts")
text = section(ko, b".text")
# Lane BIST status and the common IRQ status array are separate namespaces.
require(struct.unpack_from("<5I2H", data, 0x75c50) ==
        (0x340, 0xc0, 0x358, 0x758, 0xb58, 24, 20), "PHY lane status")
require(struct.unpack_from("<9I", data, 0x7bef8) ==
        (0x10, 0x10, 0x240, 0x50, 0x344, 0xc0, 0x340, 0x348, 0xc8), "PHY BIST")
require(struct.unpack_from("<II", text, 0x7bd78) == (0x5280014b, 0x5280004c),
        "RDI RAW10 depth and decode format")


def fields(base, expected):
    for off, value in expected.items():
        require(struct.unpack_from("<I", data, base + off)[0] == value,
                f"camera register descriptor at {base + off:#x}")


# VFE880 output 0 selects line-based WM23, composite group 12. Its
# completion bit is NOT the group number. Check both bus status lanes.
require(data[0x2ad9c:0x2aef8] == data[0x321c4:0x32320], "CSID880 CSI2 RX layout")
fields(0x2aef8, {0: 0xec, 8: 0xf4, 0x10: 0x500, 0x20: 0x510, 0xa8: 0x580,
                 0xac: 0x584, 0xb4: 0x588, 0x15c: 1, 0x160: 15, 0x194: 3,
                 0x1fc: 16, 0x200: 8, 0x20c: 0x100010})
fields(0x2bed4, {8: 8, 0x28: 0x14, 0x48: 8})
fields(0x2c194, {4: 1})
require(ro[0x5628:0x5bf8] == ro[0x8cd0:0x92a0], "CSID880 RX and path IRQ bit tables")
require([struct.unpack_from("<I", ro, 0x5c00+32*i)[0] for i in range(4)] ==
        [2, 1 << 18, 1 << 19, 1 << 20], "CSID880 TOP IRQ masks")
fields(0x4c180, {0x14: 0x7f1d0})
fields(0x3c158, {4: 0x100, 0x10: 0x200})
fields(0x4a188, {0x80: 27})
fields(0x4a210, {i*0x90: 0xe00+i*256 for i in range(27)})
fields(0x49e50, {8: 0x44, 0x20: 0x48})
fields(0x49e80, {0: 0xc18, 4: 0xc20, 8: 0xc28, 0x20: 0xc2c})
fields(0x4a188, {0x38: 0xc64, 0x3c: 0xc68, 0x40: 0xc70, 0x70: 0xc30})
fields(0x4b1d8, {0x18: 1, 0x1c: 1, 0x20: 1, 0x24: 23})
fields(0x4af00, {0: 0x2500, 4: 0x2504, 8: 0x2508, 12: 0x250c, 16: 0x2510, 20: 0x2514,
                 24: 0x2518, 0x2c: 0x2530, 0x30: 0x2534, 0x3c: 0x2560, 0x44: 0x2570,
                 0x60: 0x2578, 0x88: 12})
fields(0x4c11c, {12*4: 1 << 14})
fields(0x4a0e0, {i*24: 1 << bit for i, bit in enumerate((26, 27, 28, 30, 31))})
print("CSID880 RX, TOP2, RDI0 and VFE880 WM23 group 12 / bit 14 verified")

# Lite880 RDI0 packing, format measurement, and lite88x WM0 consumption.
# lite880 CSI-2 RX capture, strobe, long header/footer and bit fields.
fields(0x321c4, {0: 0x9c, 0x10: 0xa4, 0x28: 0x208, 0x2c: 0x20c,
                 0x48: 0x220, 0x4c: 0x224, 0x50: 0x228, 0xa8: 0, 0xb4: 4,
                 0xb8: 10, 0xe8: 0x7c00000, 0xec: 0xffff, 0xf0: 0x3f0000,
                 0xf4: 22, 0xf8: 16, 0xfc: 0, 0x100: 0xffff, 0x104: 0xffff,
                 0x108: 16, 0x124: 0})
fields(0x32320, {0x20: 0x510, 0xa8: 0x580, 0xac: 0x584, 0xb4: 0x588,
                 0x15c: 1, 0x160: 15, 0x194: 3, 0x1fc: 16, 0x200: 8})
fields(0x31f10, {0xa0: 12, 0xa4: 16, 0xac: 15, 0xb8: 31, 0xc0: 22,
                 0xc8: 16, 0x26c: 16, 0x270: 0xffff, 0x278: 12, 0x27c: 3})
fields(0x3a5f8, {0: 0xd0000000, 4: 0})
fields(0x59520, {0: 0x1218, 4: 0x1220, 8: 0x1228})
fields(0x59598, {0x38: 0x1264, 0x3c: 0x1268, 0x40: 0x1270, 0x88: 0x1400, 0x8c: 0x1404, 0x90: 0x1408, 0x94: 0x140c,
                 0x9c: 0x1414, 0xa0: 0x1418, 0xb4: 0x1430, 0xb8: 0x1434,
                 0xcc: 0x1470, 0xe8: 0x1478})
require(struct.unpack_from("<I", text, 0x154708)[0] == 0xb9402319 and
        struct.unpack_from("<I", text, 0x154790)[0] == 0xb9401f08,
        "CSIPHY common status read count vs clear count")
# Do not transpose CSID RX bit names onto CSIPHY common status.
strings = section(ko, b".rodata.str1.1")
desc = {pc-8: strings[t:strings.index(0, t)] for pc, info, t in
        struct.iter_unpack("<QQq", section(ko, b".rela.rodata"))
        if info == 0x39d700000101 and 0x8cd0 <= pc < 0x9320}
for i, (bit, name) in enumerate(((1, b"FATAL_SENSOR_SWITCHING_IRQ"), (18, b"ERROR_NO_VOTE_DN"),
                                 (19, b"ERROR_VOTE_UP_LATE"), (20, b"ERROR_RDI_LINE_BUFFER_CONFLICT"))):
    base = 0x92a8 + 32*i
    require(struct.unpack_from("<I", ro, base)[0] == 1 << bit and desc[base] == name,
            "CSID top IRQ classification")
require([desc[0x8cd0 + 24*i] for i in range(11)] ==
        [f"DL{i}_{event}".encode() for event in ("EOT", "SOT") for i in range(4)] +
        [b"LONG_PKT", b"SHORT_PKT", b"CPHY_PKT_HDR"], "CSID lane transitions")
for base, count, mask in ((0x8cd0, 27, 0x03fff800), (0x8fd0, 30, 0x3f1c61e7)):
    errors = 0
    for i in range(count):
        offset = base + 24*i
        bit, = struct.unpack_from("<I", ro, offset)
        require(bit == 1 << i, "CSID descriptor mask")
        name = desc[offset]
        if name.startswith((b"ERROR_", b"EROOR_", b"WARNING_", b"ILLEGAL_", b"FRAME_DROP",
                            b"OVERFLOW_", b"BATCH_END_", b"HEIGHT_", b"WIDTH_", b"SENSOR_SWITCH_", b"CCIF_")):
            errors |= bit
    require(errors == mask, "CSID RX/path fault classification")
require([desc[0x8cd0 + i*24] for i in range(14, 21)] ==
        [b"WARNING_ECC"] + [f"ERROR_LANE{i}_FIFO_OVERFLOW".encode() for i in range(4)] +
        [b"ERROR_CRC", b"ERROR_ECC"], "CSID lane, CRC and ECC semantics")
print("Verified 4 CSID top, 27 RX and 30 path descriptor bits, 20 PHY status and 11 clear words")
# cam_csiphy_irq delegates status processing and acknowledges the interrupt.
sym, names = section(ko, b".symtab"), section(ko, b".strtab")
calls = {}
for pc, info, _ in struct.iter_unpack("<QQq", section(ko, b".rela.text")):
    if info & 0xffffffff != 283:  # R_AARCH64_CALL26
        continue
    if 0x1546ac <= pc < 0x154830 or 0x158104 <= pc < 0x1581ac or pc in (
            0x146414, 0x146474, 0x158660, 0x158678, 0x15b45c):
        pos, = struct.unpack_from("<I", sym, (info >> 32)*24)
        calls[pc] = names[pos:names.index(0, pos)]
require(calls == {0x146414: b"cam_cpas_start", 0x146474: b"cam_soc_util_enable_platform_resource",
                  0x154718: b"cam_print_log", 0x15476c: b"cam_print_log", 0x15478c: b"cam_io_r",
                  0x1547a8: b"cam_io_w_mb", 0x154804: b"cam_print_log",
                  0x158138: b"cam_csiphy_common_status_reg_dump", 0x15814c: b"cam_io_w_mb",
                  0x15815c: b"cam_io_w_mb", 0x158184: b"cam_print_log", 0x158660: b"cam_io_w_mb",
                  0x158678: b"usleep_range_state", 0x15b45c: b"cam_csiphy_config_dev"}, "CSIPHY IRQ dispatch")
# Local BL from core_cfg to cam_csiphy_release_from_reset_state follows config_dev.
require(struct.unpack_from("<I", text, 0x15b498)[0] == 0x94000000 | ((0x15ce4c-0x15b498)//4),
        "PHY reset release order")
# These enable events, including potentially benign transitions. Never copy
# these words to the error classifier.
irq = list(struct.iter_unpack("<4I", data[0x75cf8:0x75da8]))
require([r[0] for r in irq] == list(range(0x102c, 0x1058, 4)) and
        [r[2] for r in irq] == [0]*10 + [100] and
        bytes(r[1] for r in irq) == bytes.fromhex("fffffbff7fffffefffffff"), "IRQ enable table")
require(ro[0x10ef8:0x10efc] == bytes((0, 41, 43, 47)), "D-PHY lane switch")
rows = struct.iter_unpack("<4I", data[0x75da8:0x76418])
require([r[0] for r in rows if r[3] == 4] == [0xe08, 8, 0x408, 0x808, 0xc08], "settle registers")
# camera.qcom.so 0x360a14..64 writes the scaled count at command offset 8.
# camera.ko 0x1576dc stores it at 0x268. 0x158498 uses UMULH then LSR 27.
lo, hi = struct.unpack_from("<II", hal, 0x360a14)
scale = ((lo >> 5) & 65535) | (((hi >> 5) & 65535) << 16)
require(scale == 200000000, "CamX settle scale")
for count in (20, 26):
    require((scale*count*0xabcc77118461cefd) >> 91 == count, "settle conversion")
print("CSIPHY v2.2.0 lane, settle, status and 11 IRQ enable words verified. Error meanings unresolved.")

# OCP logs describe fault events. Neither their presence nor their absence
# qualifies an output-voltage sample or an exclusive VRM vote.
ocp = verify("build/tb520fu-dev/B165/dlkm/lib/modules/qti-ocp-notifier.ko",
             "91cbf99a44e0ae3bab7b7ea310d8344d5205aa59ea24eda3568fde6b37458ecd")
ocp_sym, ocp_names = section(ocp, b".symtab"), section(ocp, b".strtab")
ocp_calls = {}
for pc, info, _ in struct.iter_unpack("<QQq", section(ocp, b".rela.text")):
    if info & 0xffffffff == 283:
        pos, = struct.unpack_from("<I", ocp_sym, (info >> 32)*24)
        ocp_calls[pc] = ocp_names[pos:ocp_names.index(0, pos)]
require(ocp_calls[0x488] == b"nvmem_cell_read" and
        ocp_calls[0x7a8] == ocp_calls[0x858] == b"regulator_notifier_call_chain",
        "PixelOS OCP event path")
print("OCP log read and regulator notifications verified. No physical voltage inferred.")

# A SID 8 child in the DT does not prove that the debug bus probes.
debug = verify("build/tb520fu-dev/B165/dlkm/lib/modules/spmi-pmic-arb-debug.ko",
               "b899a61396e0c2d5934e091601da8ba67b1fedfea093a43966803f96c39524ef")
probe = section(debug, b".text")
require(struct.unpack_from("<5I", probe, 0xf8) ==
        (0x9ac82528, 0xf240011f, 0x1a9f17e8, 0x6b0802ff, 0x54000b61) and
        struct.unpack_from("<I", probe, 0x284) == (0x12800256,) and
        b"SPMI PMIC arbiter debug bus disabled by fuse" in section(debug, b".rodata.str1.1"),
        "SPMI debug fuse check and ENODEV path")
print("SPMI debug fuse gate verified offline. Actual fuse state unknown.")

if len(sys.argv) == 2:
    # Optional, extracted ZUXOS vendor_dlkm. Whole module hashes differ.
    root = Path(sys.argv[1])
    other = verify(str(root / "camera.ko"), "df9829fe5156410c276701b958b8afa5b602ec6d2abbba617f96cbf9203a4798")
    for name in (b".text", b".rodata", b".rodata.str1.1", b".rela.text", b".rela.rodata", b".rela.data"):
        require(section(ko, name) == section(other, name), "ZUXOS section " + name.decode())
    # Cover the complete CSIPHY, bus and CSID tables. Exclude trailing build strings.
    require(section(other, b".data")[:0x8fb00] == data[:0x8fb00], "ZUXOS camera register data")
    for name in ("qti-ocp-notifier", "qcom-spmi-adc5-gen3", "pmic-glink-debug",
                 "spmi-pmic-arb-debug", "smmu_proxy_dlkm", "qcom_iommu_debug"):
        file = name + ".ko"
        require((root / file).read_bytes() == (Path("build/tb520fu-dev/B165/dlkm/lib/modules") / file).read_bytes(),
                "ZUXOS module " + name)
    print("ZUXOS camera code and register tables match PixelOS, as do six power and IOMMU modules.")
