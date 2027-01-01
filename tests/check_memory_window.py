#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the HA2437CC XNU window and outside runs against captured and firmware maps."""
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
low = 0x880000000
limit = 0xAE0000000
assert registers(memory) == [(low, limit - low)]
assert int(board['payload']['adt']['owned_memory_floor'], 0) == base
live = read_fdt((dump / 'live.dtb').read_bytes())
ram, = [n for n in live.children if n.name == 'memory']
reserved, = [n for n in live.children if n.name == 'reserved-memory']
iomem = (dump / 'iomem.txt').read_text()
ranges = [(int(a,16), int(b,16)+1, k.strip()) for a,b,k in
          re.findall(r'^ *([\da-f]+)-([\da-f]+) : (.+)$', iomem, re.M)]
mid = [(0x880000000, 0x8AF900000), (0x8B0000000, 0x8BA300000)]


def check_ram(start, end):
    cursor = start
    for addr, length in sorted(registers(ram)):
        if addr <= cursor < addr + length:
            cursor = addr + length
    assert cursor >= end
    for node in reserved.children:
        if 'reg' in node.properties:
            for addr, length in registers(node):
                assert not length or end <= addr or start >= addr + length, node.name
    assert any(a <= start and end <= b and k == 'System RAM' for a,b,k in ranges)


check_ram(start, end)
for first, last in mid:
    check_ram(first, last)
top = min(a for a,b,k in ranges if k == 'reserved' and b > base)
assert top == 0xAEFA60000 and end <= top
mm, = (device / 'firmware/overlay').rglob('MemoryMapLib.c')
a, n = re.search(r'"RAM_High",\s*(0x\w+),\s*(0x\w+),\s*AddMem, SYS_MEM, SYS_MEM_CAP, Conv,', mm.read_text()).groups()
cap = int(a,0) + int(n,0)
assert int(a,0) == base and end <= cap <= top
assert cap == limit
for index, (first, last) in enumerate(mid):
    addr, length = re.search(rf'"RAM_Mid{index}",\s*(0x\w+),\s*(0x\w+),\s*AddMem, SYS_MEM, SYS_MEM_CAP, Conv,', mm.read_text()).groups()
    assert int(addr, 0) == first and first + int(length, 0) == last
blob = adt.read_bytes()
kept = [(0xd0000000, 0x10000), (mid[0][1], mid[1][0] - mid[0][1]),
        (mid[1][1], base + (32 << 20) - mid[1][1])]
raw = b''.join(struct.pack('<QQ', *pair) for pair in kept)
assert blob.count(struct.pack('<32sI', b'darwinboot-memory-outside-kept', len(raw)) + raw) == 1
assert blob.count(struct.pack('<32sI', b'darwinboot-memory-outside', 1024) + bytes(1024)) == 1
for name, value in [('dram-size', limit - low), ('dram-base', low), ('darwinboot-memory-floor', base), ('darwinboot-memory-size', size)]:
    key = struct.pack('<32s', name.encode())
    assert blob.count(key) == 1, name
    prop = key + struct.pack('<IQ', 8, value)
    assert blob.count(prop) == 1, name
print(f'PASS expected [{start:#x},{end:#x}), EFI end {cap:#x}, reserved {top:#x}, margins {cap-end:#x}/{top-end:#x}')
