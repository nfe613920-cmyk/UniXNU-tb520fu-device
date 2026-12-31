# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Regression matrix for the local, unmodified ZUXOS .186 ABL metadata path."""
from pathlib import Path
import hashlib
import struct
import sys

from check_lapis_abl import loader, footer, replay

if not __debug__:
    raise SystemExit("Run without -O")
stock, release, out = map(Path, sys.argv[1:])
pe = loader(stock / "abl.elf")
top = (stock / "vbmeta.img").read_bytes()
assert hashlib.sha256(top).hexdigest() == "151cade8c2338db7a5f75e5a124be6b24053d3abcd4fe5e406a31afa6d0b4bb2"
vendor = (stock / "vendor_boot.img").read_bytes()
assert hashlib.sha256(vendor).hexdigest() == "a1a498b554849f02deec15fb5db4dd93af4d02c9d2950ab3cba9931f708bfe70"
base = Path("build/tb520fu-dev")
review = base / "B188/final"
old = release / "boot/macos-single-boot.img"
fixed = out / "single/boot/macos-single-boot.img"
for name, path, normal, fallback in [
    ("stock", stock / "boot.img", "AVB", "reject"),
    ("PixelOS", Path("build/PixelOS-1128/boot.img"), "AVB", "header"),
    ("B148-ZUX-dual", release / "work/boot_a_dualboot_sealed.img", "AVB", "reject"),
    ("B148-Pixel-dual", Path("build/B148-v3/boot-dualboot-sealed.img"), "AVB", "header"),
    ("B148-single", old, "reject", "reject"),
    ("B117", Path("build/B117/B116-diag.img"), "reject", "reject"),
    ("B153-A", Path("build/B153/A/boot.img"), "reject", "reject"),
    ("B157", base / "B157/mini/boot.img", "reject", "reject"),
    ("B188-id", review / "controls/single-id-only.img", "reject", "reject"),
    ("B188-raw", review / "single-overlay/boot/macos-single-boot.img", "reject", "reject"),
    ("B188-pad", review / "controls/mini-96MiB-not-for-flash.img", "reject", "reject"),
    ("B188-mini-raw", review / "controls/mini-raw-96MiB-not-for-flash.img", "reject", "reject"),
    ("B190-mini", out / "mini/boot.img", "header", "header"),
    ("B190-single", fixed, "header", "header"),
]:
    b = path.read_bytes()
    for attr in (0x6f000000000000, 0x37000000000000):
        for vb, expected in ((footer(b), normal), (None, fallback)):
            route, values = replay(pe, b, top, vb, attr, vendor)
            assert route == expected, (name, route, expected)
            if name.startswith("B190"):
                assert values == (14 << 14, (26 << 4) | 4)
    print(name, hashlib.sha256(b).hexdigest()[:16], normal, fallback)

a, b = old.read_bytes(), fixed.read_bytes()
length = struct.unpack_from(">Q", a, len(a)-52)[0]
assert len(a) == len(b) == 96 << 20
assert a[:16] == b[:16] and a[20:length] == b[20:length]
assert struct.unpack_from("<I", b, 16)[0] == 0x1c0001a4
for img in (a, b):
    v = footer(img)
    assert len(v) == 512 and v[28:32] == bytes(4)
    desc = v[272:]
    assert desc[116:120] == b"boot" and struct.unpack_from(">Q", desc)[0] == length
    assert hashlib.sha256(desc[120:152] + img[:length]).digest() == desc[152:184]
    assert not any(img[length+len(v):-64])
for bad in (0, 14 << 25, 0x1a4):
    negative = b[:16] + struct.pack("<I", bad) + b[20:4096]
    assert replay(pe, negative, top, None)[0] == "reject"
print("PASS 56 metadata replays + 3 negative controls, synthetic GPT, payload and AVB hash checks")
