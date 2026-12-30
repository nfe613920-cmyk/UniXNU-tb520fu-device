# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Optional offline cross-check with the ZUXOS image directory from B-161."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys


def check(ok, reason):
    if not ok:
        raise SystemExit(reason)


def image(name, digest):
    data = (Path(sys.argv[1]) / name).read_bytes()
    check(hashlib.sha256(data).hexdigest() == digest, "Unexpected " + name)
    return data


def cells(path, node, prop):
    data = subprocess.check_output(["fdtget", "-t", "u", path, node, prop])
    return [int(x) for x in data.split()]


if len(sys.argv) != 2:
    raise SystemExit("Pass the ZUXOS 1.5.10.186 image directory")
xbl = image("xbl_config.elf", "13a43b802350a6f83745dd379458a654bee888ce35a7223c45c740622ea19558")
aop = image("aop_devcfg.mbn", "89b2c6fb7aea4f8d312572f1e0a970916b7bcc27099ee00e78854bf7cb606568")
cfg = image("devcfg.mbn", "1fb327f3fef7870b5c59b60cd8e9826c114747bb99091d5d068b8a5c4452b9de")
# LOAD file 0x4000 -> VA 0x81c83000. No feedback channel inferred from adjacent strings.
check(struct.unpack_from("<6I", aop, 0x2880) ==
      (0x81c83281, 0, 0x81c83287, 0, 0x81c8328d, 0x81c83293), "AOP LDOI pointers")
check(aop[0x4281:0x429c] == b"ldoi1\0ldoi2\0ldoi3\0vrm.qlnk\0", "AOP LDOI names")
check(b"/ac/xpu\0" in cfg and b"/ac/smmu\0" in cfg, "Access-control nodes")
# Read only the pinned IORT tree. Do not infer XPU permissions from physical
# spans, IRQ count, names in devcfg or earlier use by a different driver.
pos = 0x13b30
magic, length = struct.unpack_from(">II", xbl, pos)
check(magic == 0xd00dfeed and length == 73258 and pos + length <= len(xbl), "IORT FDT")
node = "/soc/iort/APPS_MMU500_SMMU_APP"
props = ["BaseAddress", "Span", "NumContextInterrupts", "ContextInterrupts"]
args = [arg for prop in props for arg in (node, prop)]
rows = subprocess.check_output(["fdtget", "-t", "u", "-", *args], input=xbl[pos:pos+length])
base, span, count, interrupts = [[int(v) for v in row.split()] for row in rows.splitlines()]
dt = "inputs/tb520fu/device-dump/live.dtb"
smmu = "/soc/apps-smmu@15000000"
check(base == cells(dt, smmu, "reg")[:1] and span == [0x80000], "IORT geometry")
check(count == [96] and len(interrupts) == 96 and
      interrupts == [spi+32 for spi in cells(dt, smmu, "interrupts")[4::3]], "IORT IRQ mismatch")
print("ZUXOS AOP names, devcfg nodes and 96 IORT IRQs verified. No rail or XPU grants inferred.")
