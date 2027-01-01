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
if len(sys.argv) not in (4, 5, 6):
    raise SystemExit('usage: check_memory_window.py FRAMEWORK DEVICE_DUMP KERNEL_ADT [CHOSEN_IOREG [UEFI_BUILD]]')
framework, dump, adt = map(Path, sys.argv[1:4])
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
limit = 0xAEE000000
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
assert cap == limit and top - cap >= 0x1A60000 and cap - base - size >= 32 << 20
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

if len(sys.argv) >= 5:
    chosen = Path(sys.argv[4]).read_text()

    def pairs(name):
        data, = re.findall(r'"darwinboot-memory-' + name + r'"\s*=\s*<([0-9a-f]+)>', chosen)
        return [(a, n) for a, n in struct.iter_unpack('<QQ', bytes.fromhex(data)) if n]

    outside = pairs('outside')
    assert pairs('outside-kept') == kept and not pairs('excluded')
    high_runs = sorted((a, a + n) for a, n in outside if a >= low)
    # DarwinBoot's conventional-only scan rounds free ranges inward to 64 KiB.
    strict = mid + [(base, start & ~65535), ((end + 65535) & ~65535, cap)]
    assert high_runs in (mid + [(base, start), (end, cap)], strict)
    if high_runs == strict:
        print("Rounded outside map. Verify strict boot arguments separately.")

    # Inventory only. Even EFI-reported runs can overlap a display surface or
    # Android reservations. Never convert this estimate into an allowlist.
    def pages(a, b):
        return set(range((a + 16383) >> 14, b >> 14))

    candidates = set()
    for addr, length in outside:
        if addr + length <= 1 << 32:
            candidates.update(pages(addr, addr + length))
    for pattern in ('RAM_Low[0-9]', 'DXE_Heap'):
        for a, n in re.findall(rf'"{pattern}",\s*(0x\w+),\s*(0x\w+),\s*AddMem, SYS_MEM, SYS_MEM_CAP, Conv,', mm.read_text()):
            first = int(a, 0)
            pool = candidates & pages(first, first + int(n, 0))
            for source in [registers(ram), [(x, y - x) for x, y, k in ranges if k == 'System RAM']]:
                pool &= set().union(*(pages(x, x + y) for x, y in source if x < 1 << 32))
            deny = kept + [(x, y - x) for x, y, k in ranges if k == 'reserved']
            for node in reserved.children:
                if 'reg' in node.properties:
                    deny.extend(registers(node))
            for x, y in deny:
                if y:
                    pool.difference_update(range(x >> 14, (x + y + 16383) >> 14))
            # A changed EFI descriptor must not qualify for the extra runs.
            if high_runs == strict and first in (0x84a00000, 0xa8000000):
                expected = 0x2100000 if first == 0x84a00000 else 0xf1a0000
                windows = ([(0x84a00000, 0x86a00000)] if first == 0x84a00000 else
                           [(0xaa400000, 0xafe00000), (0xb0200000, 0xb6e00000)])
                assert outside.count((first, expected)) == 1
                for left, right in windows:
                    assert pages(left, right) <= pool
                    print(f'PASS candidate [{left:#x},{right:#x})')
            if first == 0xb8000000 and high_runs == strict:
                size_mib = 0
                for step in range(32, 353, 32):
                    if not pages(first, first + (step << 20)) <= pool:
                        break
                    size_mib = step
                print(f'DXE contiguous candidate prefix up to {size_mib} MiB')
            print(f'{first:#x}: {len(pool) / 64} MiB low candidates, NOT approved')


if len(sys.argv) == 6:
    # The firmware checkout can predate the device overlay. Check linked
    # modules too, since verifying the ADT alone misses a stale EFI limit.
    checked = 0
    for module in Path(sys.argv[5]).rglob('*.efi'):
        binary = module.read_bytes()
        pos = binary.find(struct.pack('<32s', b'RAM_High'))
        if pos >= 0:
            assert struct.unpack_from('<QQ', binary, pos + 32) == (base, cap - base), module
            checked += 1
    assert checked, 'No linked RAM_High descriptors'
    print(f'PASS {checked} linked EFI modules')
