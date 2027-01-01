#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the HA2437CC contiguous XNU window against captured and firmware maps."""
import re
import struct
import subprocess
import sys
import tomllib
from pathlib import Path

device = Path(__file__).resolve().parents[1]
if not __debug__:
    raise SystemExit('Run without -O to enable validation')
if len(sys.argv) != 4:
    raise SystemExit('usage: check_memory_window.py FRAMEWORK DEVICE_DUMP KERNEL_ADT')
framework, dump, adt = map(Path, sys.argv[1:])
sys.path.insert(0, str(framework / 'scripts'))
from unixnu.devicetree import read_fdt, registers

board = tomllib.loads((device / 'board.toml').read_text())
assert 'window-auto=0' in board['payload']['kernel_args']
assert board['payload']['adt']['owned_memory_excluded_ranges'] == 64
size = int(board['payload']['adt']['owned_memory_size'], 0)
assert size % (2 << 20) == 0 and size >= 256 << 20
base = 0x8C0000000
# DarwinBoot places the kernel at the virtual base's residue modulo 32 MiB.
# HA2437CC B-210: __TEXT 0xfffffff007004000, outside table ends at 0x8c1004000.
start = base + (0xfffffff007004000 % (32 << 20))
end = start + size
dt = read_fdt(subprocess.check_output(['dtc', '-q', '-I', 'dts', '-O', 'dtb',
                                     str(device / 'dts/tb520fu.dts')]))
memory, = [n for n in dt.children if n.name.startswith('memory@')]
assert registers(memory) == [(base, size)]
live = read_fdt((dump / 'live.dtb').read_bytes())
ram, = [n for n in live.children if n.name == 'memory']
reserved, = [n for n in live.children if n.name == 'reserved-memory']
cursor = start
for addr, length in sorted(registers(ram)):
    if addr <= cursor < addr + length:
        cursor = addr + length
assert cursor >= end
for node in reserved.children:
    if 'reg' in node.properties:
        for addr, length in registers(node):
            assert not length or end <= addr or start >= addr + length, node.name
iomem = (dump / 'iomem.txt').read_text()
ranges = [(int(a,16), int(b,16)+1, k.strip()) for a,b,k in
          re.findall(r'^ *([\da-f]+)-([\da-f]+) : (.+)$', iomem, re.M)]
assert any(a <= start and end <= b and k == 'System RAM' for a,b,k in ranges)
top = min(a for a,b,k in ranges if k == 'reserved' and b > base)
assert top == 0xAEFA60000 and end <= top
mm, = (device / 'firmware/overlay').rglob('MemoryMapLib.c')
a, n = re.search(r'"RAM_High",\s*(0x\w+),\s*(0x\w+),\s*AddMem, SYS_MEM, SYS_MEM_CAP, Conv,', mm.read_text()).groups()
cap = int(a,0) + int(n,0)
assert int(a,0) == base and end <= cap <= top
blob = adt.read_bytes()
for name, value in [('dram-size', size), ('dram-base', base), ('darwinboot-memory-size', size)]:
    key = struct.pack('<32s', name.encode())
    assert blob.count(key) == 1, name
    prop = key + struct.pack('<IQ', 8, value)
    assert blob.count(prop) == 1, name
print(f'PASS expected [{start:#x},{end:#x}), EFI end {cap:#x}, reserved {top:#x}, margins {cap-end:#x}/{top-end:#x}')
