# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify local CamX/CSIPHY evidence. No module execution or external downloads."""
from pathlib import Path
from hashlib import sha256
import struct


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
require(struct.unpack_from("<I", text, 0x154708)[0] == 0xb9402319 and
        struct.unpack_from("<I", text, 0x154790)[0] == 0xb9401f08,
        "CSIPHY common status read count vs clear count")
# Do not transpose CSID RX bit names onto CSIPHY common status.
strings = section(ko, b".rodata.str1.1")
desc = {pc-8: strings[t:strings.index(0, t)] for pc, info, t in
        struct.iter_unpack("<QQq", section(ko, b".rela.rodata"))
        if info == 0x39d700000101 and 0x8cd0 <= pc < 0x92a0}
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
print("Verified 27 CSID RX and 30 path descriptor bits, 20 PHY status and 11 clear words")
# cam_csiphy_irq delegates status processing and acknowledges the interrupt.
sym, names = section(ko, b".symtab"), section(ko, b".strtab")
calls = {}
for pc, info, _ in struct.iter_unpack("<QQq", section(ko, b".rela.text")):
    if info & 0xffffffff != 283:  # R_AARCH64_CALL26
        continue
    if 0x1546ac <= pc < 0x154830 or 0x158104 <= pc < 0x1581ac or pc in (0x146414, 0x146474):
        pos, = struct.unpack_from("<I", sym, (info >> 32)*24)
        calls[pc] = names[pos:names.index(0, pos)]
require(calls == {0x146414: b"cam_cpas_start", 0x146474: b"cam_soc_util_enable_platform_resource",
                  0x154718: b"cam_print_log", 0x15476c: b"cam_print_log", 0x15478c: b"cam_io_r",
                  0x1547a8: b"cam_io_w_mb", 0x154804: b"cam_print_log",
                  0x158138: b"cam_csiphy_common_status_reg_dump", 0x15814c: b"cam_io_w_mb",
                  0x15815c: b"cam_io_w_mb", 0x158184: b"cam_print_log"}, "CSIPHY IRQ dispatch")
# These enable events, including potentially benign transitions. Never copy
# these words to the error classifier.
irq = list(struct.iter_unpack("<4I", data[0x75cf8:0x75da8]))
require([r[0] for r in irq] == list(range(0x102c, 0x1058, 4)) and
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
