#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-reference stock XBL labels, live DT and the final outside map. All ends exclusive."""
import csv
import re
import struct
import sys
from pathlib import Path

if len(sys.argv) != 5 or not __debug__:
    raise SystemExit("usage: audit_lapis_reservations.py FRAMEWORK DUMP XBL_DTS CHOSEN_IOREG")
framework, dump, xbl, chosen = map(Path, sys.argv[1:])
sys.path.insert(0, str(framework / 'scripts'))
from unixnu.devicetree import read_fdt, registers


def walk(node):
    yield node
    for child in node.children:
        yield from walk(child)


dt = read_fdt((dump / 'live.dtb').read_bytes())
root = {n.name: n for n in dt.children}
mss, = [n for n in walk(dt) if 'qcom,pineapple-modem-pas' in n.strings('compatible')]
assert mss.enabled()
regions = root['reserved-memory'].children
refs = {n.scalar('phandle'): n for n in regions if 'phandle' in n.properties}
for key in ['memory-region', 'mpss_dsm_mem_reg']:
    names = [refs[x].name for x, in struct.iter_unpack('>I', mss.properties[key])]
    print(key, names, file=sys.stderr)

banks = [(0x80000000, 0x100000000), (0x880000000, 0xb00000000)]
entries = []
dynamic = []
for n in regions:
    if 'reg' not in n.properties:
        dynamic.append(n.name)
        continue
    for a, length in registers(n):
        if length:
            entries.append((a, a + length, 'DT', n.name))
        if 'mpss' in n.name:
            assert 'no-map' in n.properties
print('No fixed reg, not counted:', ', '.join(dynamic), file=sys.stderr)
for a, length in registers(root['memory']):
    entries.append((a, a + length, 'DT', 'RAM'))
for a, length, label in re.findall(
        r'reg = <0x00 (0x\w+) 0x00 (0x\w+)>;\s*MemLabel = "([^"]+)"', xbl.read_text()):
    entries.append((int(a, 0), int(a, 0) + int(length, 0), 'XBL', label))
assert (0x8bc00000, 0xa2b80000, 'XBL', 'PIL_Reserved') in entries
for a, last, label in re.findall(r'^ *([\da-f]+)-([\da-f]+) : (.+)$', (dump / 'iomem.txt').read_text(), re.M):
    entries.append((int(a, 16), int(last, 16) + 1, 'Android', label.strip()))
for key in ('outside', 'outside-kept', 'excluded'):
    data, = re.findall(r'"darwinboot-memory-' + key + r'"\s*=\s*<([0-9a-f]+)>', chosen.read_text())
    for a, length in struct.iter_unpack('<QQ', bytes.fromhex(data)):
        if length:
            entries.append((a, a + length, 'Loader', key))
for a, b, label in [(0x8c1004000, 0xaed004000, 'main'), (0x880000000, 0x8af900000, 'mid'),
                    (0x8b0000000, 0x8ba300000, 'mid'), (0xb8000000, 0xce000000, 'DXE')]:
    entries.append((a, b, 'B216', label))
for a, b in [(0x84a00000, 0x86a00000), (0xaa400000, 0xafe00000), (0xb0200000, 0xb6e00000)]:
    entries.append((a, b, 'B216', 'extra'))
writer = csv.writer(sys.stdout, lineterminator='\n')
cols = ['DT', 'XBL', 'Android', 'Loader', 'B216']
writer.writerow(['start', 'end', 'KiB', *cols])
total = extra = managed = 0
for first, last in banks:
    cuts = sorted({first, last} | {x for a, b, _, _ in entries for x in (a, b) if first < x < last})
    for a, b in zip(cuts, cuts[1:]):
        tags = ['|'.join(sorted({k for x, y, t, k in entries if t == col and x <= a and b <= y})) for col in cols]
        writer.writerow([hex(a), hex(b), (b-a)//1024, *tags])
        total += b-a
        if tags[-1]:
            managed += b-a
            assert tags[0] == 'RAM' and tags[2] == 'System RAM', (hex(a), tags)
            if tags[-1] != 'main':
                assert tags[3] == 'outside'
        if tags[-1] == 'extra':
            assert tags[0] == 'RAM' and tags[1] == ('DDR' if a < 0x86a00000 else 'DDR|Kernel')
            assert tags[2:4] == ['System RAM', 'outside'], (hex(a), tags)
            extra += b-a
        if 'mpss' in tags[0]:
            assert 'outside' not in tags[3]
assert total == 12 << 30 and extra == 230 << 20 and managed == 10402 << 20
