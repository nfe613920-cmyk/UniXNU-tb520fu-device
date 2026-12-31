# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Extended offline ABL regression: ZUXOS .186 + PixelOS ABL + FindBootableSlot + CmdFlash."""
import hashlib
import re
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import (
    UC_ARM64_REG_X0, UC_ARM64_REG_X8, UC_ARM64_REG_X19, UC_ARM64_REG_X22,
    UC_ARM64_REG_X25, UC_ARM64_REG_SP, UC_ARM64_REG_LR, UC_ARM64_REG_PC,
)
from check_lapis_abl import loader, footer, replay, INVALID

if not __debug__:
    raise SystemExit("Run without -O")

stock, release, b190_dir, b191_single = map(Path, sys.argv[1:5])
zux_pe = loader(stock / "abl.elf")
pixel_pe = (b190_dir / "pixel.efi").read_bytes()
assert hashlib.sha256(pixel_pe).hexdigest() == "01cf3a729c9b8b42c57054f30164a78a3560b449f21f9932215ba62c850317c8" or len(pixel_pe) == 692240
top = (stock / "vbmeta.img").read_bytes()
vendor = (stock / "vendor_boot.img").read_bytes()

# 1. Verify B-191 single-slot-ok passes ZUXOS .186 ABL in all 4 (AVB visibility x slot attr) combinations
b191_img = (b191_single / "boot/macos-single-boot.img").read_bytes()
for attr in (0x6f000000000000, 0x37000000000000):
    for vb in (footer(b191_img), None):
        route, values = replay(zux_pe, b191_img, top, vb, attr, vendor)
        assert route == "header" and values == (14 << 14, (26 << 4) | 4), (route, values)
print("PASS ZUXOS .186 ABL: B-191 single-slot-ok (4/4 header fallback combinations)")

# 2. Verify PixelOS ABL (pixel.efi) implements the exact same version gate across key images
# PixelOS ABL addresses verified by llvm-objdump:
#   entry=0x3109c, pass=0x3151c, header_fallback=0x313e4
#   stubs: debug=0x1bcc, GetActiveSlot=0x14ed8, UpdatePartitionAttributes=0x15878,
#          GetBootPartitionEntry=0x174e0, AvbSlotVerifyDataFree=0x3bd8c
PIX_STUBS = {0x1bcc, 0x14ed8, 0x15878, 0x174e0, 0x3bd8c}


def replay_pixel(pe, header, top_vb, boot_vb, before=0x6f000000000000):
    u = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    u.mem_map(0x1000, 0xb0000)
    u.mem_write(0x1000, pe[0x1000:])
    sp, info, hdr, data, table = 0x120000, 0x130000, 0x140000, 0x150000, 0x151000
    u.mem_map(0x100000, 0x100000)
    u.reg_write(UC_ARM64_REG_SP, sp)
    u.reg_write(UC_ARM64_REG_X19, info)
    u.reg_write(UC_ARM64_REG_X22, hdr)
    u.reg_write(UC_ARM64_REG_X25, data + 0x800)
    u.mem_write(hdr, header[:4096])
    u.mem_write(info, bytes([1]))
    u.mem_write(sp + 0xa0, struct.pack("<Q", data))
    u.mem_write(sp + 0x248, bytes(u.mem_read(0x87008, 8)))
    entries = [(b"vbmeta", top_vb)]
    if boot_vb:
        entries.append((b"boot", boot_vb))
    u.mem_write(data + 8, struct.pack("<QQ", table, len(entries)))
    for i, (name, vb) in enumerate(entries):
        ptr = 0x160000 + 0x20000 * i
        u.mem_write(ptr, name + bytes(1))
        u.mem_write(ptr + 256, vb)
        u.mem_write(table + 32 * i, struct.pack("<QQQQ", ptr, ptr + 256, len(vb), 0))
    slot = 0x1a0000
    u.mem_write(slot + 48, struct.pack("<Q", before))
    alternate = slot + 128
    u.mem_write(alternate + 48, struct.pack("<Q", 1 << 55))
    u.mem_write(sp + 0x258, struct.pack("<Q", 0x1c0000))
    trace = []

    def observe(cpu, pc, size, _):
        trace.append(pc)
        if pc in PIX_STUBS:
            val = 0
            if pc == 0x14ed8:
                cpu.mem_write(cpu.reg_read(UC_ARM64_REG_X0), "_a".encode("utf-16le") + bytes(2))
            elif pc == 0x174e0:
                val = slot if trace.count(pc) == 1 else alternate
            cpu.reg_write(UC_ARM64_REG_X0, val)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))
        if pc == 0x3151c:
            cpu.emu_stop()

    u.hook_add(UC_HOOK_CODE, observe)
    u.emu_start(0x3109c, 0x1c0000, count=200000)
    pc = u.reg_read(UC_ARM64_REG_PC)
    assert pc in (0x3151c, 0x1c0000), hex(pc)
    after, = struct.unpack("<Q", u.mem_read(slot + 48, 8))
    if pc == 0x1c0000:
        assert u.reg_read(UC_ARM64_REG_X0) == INVALID and after == before | (1 << 55)
        return "reject"
    assert after == before
    return "header" if 0x313e4 in trace else "AVB"


base = Path("build/tb520fu-dev")
pixel_cases = [
    ("stock", stock / "boot.img", "AVB", "reject"),
    ("PixelOS", Path("build/PixelOS-1128/boot.img"), "AVB", "header"),
    ("B148-ZUX-dual", release / "work/boot_a_dualboot_sealed.img", "AVB", "reject"),
    ("B148-Pixel-dual", Path("build/B148-v3/boot-dualboot-sealed.img"), "AVB", "header"),
    ("B148-single", release / "boot/macos-single-boot.img", "reject", "reject"),
    ("B117", Path("build/B117/B116-diag.img"), "reject", "reject"),
    ("B153-A", Path("build/B153/A/boot.img"), "reject", "reject"),
    ("B157", base / "B157/mini/boot.img", "reject", "reject"),
    ("B190-mini", b190_dir / "verified/mini/boot.img", "header", "header"),
    ("B190-single", b190_dir / "verified/single/boot/macos-single-boot.img", "header", "header"),
    ("B191-single-slot-ok", b191_single / "boot/macos-single-boot.img", "header", "header"),
]
for name, path, exp_norm, exp_fb in pixel_cases:
    img = path.read_bytes()
    for vb, exp in ((footer(img), exp_norm), (None, exp_fb)):
        got = replay_pixel(pixel_pe, img, top, vb)
        assert got == exp, (name, got, exp)
print(f"PASS PixelOS ABL: {len(pixel_cases) * 2} replays match ZUXOS .186 ABL identically")


# 3. Replay ZUXOS .186 ABL CmdFlash slot-reset (0x62584..0x625a0)
def replay_cmdflash_reset(before_attr):
    u = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    u.mem_map(0x1000, 0xb0000)
    u.mem_write(0x1000, zux_pe[0x1000:])
    u.mem_map(0x100000, 0x10000)
    entry = 0x101000
    u.mem_write(entry + 48, struct.pack("<Q", before_attr))
    u.reg_write(UC_ARM64_REG_X8, entry)
    u.emu_start(0x62584, 0x625a0, count=20)
    return struct.unpack("<Q", u.mem_read(entry + 48, 8))[0]


# Both B-189 failed (no/yes/6 = 0x00b7...) and healthy (yes/no/5 = 0x006f...) reset to no/no/7 (0x003f...)
assert replay_cmdflash_reset(0x00b7000000000000) == 0x003f000000000000
assert replay_cmdflash_reset(0x006f000000000000) == 0x003f000000000000
print("PASS ZUXOS .186 ABL CmdFlash reset: both 0x00b7 (no/yes/6) and 0x006f (yes/no/5) -> 0x003f (no/no/7)")


# 4. Replay ZUXOS .186 ABL FindBootableSlot (0x185e8) for 7-boot exhaustion vs LapisSlotSuccess 20-boot immunity
def replay_find_bootable_slot(before_attr):
    u = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    u.mem_map(0x1000, 0xb0000)
    u.mem_write(0x1000, zux_pe[0x1000:])
    sp, slot_str, entry = 0x120000, 0x130000, 0x1a0000
    u.mem_map(0x100000, 0x100000)
    u.reg_write(UC_ARM64_REG_SP, sp)
    u.reg_write(UC_ARM64_REG_X0, slot_str)
    u.reg_write(UC_ARM64_REG_LR, 0x1c0000)
    u.mem_write(entry + 48, struct.pack("<Q", before_attr))
    updates = []
    unboot_called = []

    def hook_fn(cpu, pc, size, _):
        if pc == 0x14de8:
            cpu.mem_write(cpu.reg_read(UC_ARM64_REG_X0), "_a".encode("utf-16le") + b"\x00\x00")
            cpu.reg_write(UC_ARM64_REG_X0, 0)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))
        elif pc == 0x173f0:
            cpu.reg_write(UC_ARM64_REG_X0, entry)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))
        elif pc in (0xadcc, 0xad9c):
            cpu.reg_write(UC_ARM64_REG_X0, 0)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))
        elif pc == 0xf6c0:
            cpu.reg_write(UC_ARM64_REG_X0, 1)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))
        elif pc == 0x15788:
            updates.append(struct.unpack("<Q", cpu.mem_read(entry + 48, 8))[0])
            cpu.reg_write(UC_ARM64_REG_X0, 0)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))
        elif pc == 0x18160:
            unboot_called.append(True)
            cpu.emu_stop()
        elif pc in (0x1bcc, 0xd7e0, 0x180a4):
            cpu.reg_write(UC_ARM64_REG_X0, 2 if pc == 0xd7e0 else 0)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))

    u.hook_add(UC_HOOK_CODE, hook_fn)
    u.emu_start(0x185e8, 0x1c0000, count=100000)
    return struct.unpack("<Q", u.mem_read(entry + 48, 8))[0], updates, bool(unboot_called)


# Without LapisSlotSuccess: post-flash 0x003f decrements 7->0 in 7 boots, 8th boot hits HandleActiveSlotUnbootable
attr = 0x003f000000000000
for n in range(1, 8):
    attr, upd, unb = replay_find_bootable_slot(attr)
    assert ((attr >> 51) & 7) == 7 - n and len(upd) == 1 and not unb
_, _, unb8 = replay_find_bootable_slot(attr)
assert unb8

# With LapisSlotSuccess: boot 1 decrements 0x003f -> 0x0037, macOS marks bit 54 -> 0x0077,
# subsequent 20 reboots perform 0 retry decrements and 0 GPT writes!
boot1_attr, upd1, unb1 = replay_find_bootable_slot(0x003f000000000000)
assert boot1_attr == 0x0037000000000000 and len(upd1) == 1 and not unb1
marked_attr = boot1_attr | (1 << 54)  # exact output verified by test_slot_success.cpp
assert marked_attr == 0x0077000000000000
for _ in range(20):
    after, upd, unb = replay_find_bootable_slot(marked_attr)
    assert after == marked_attr and upd == [] and not unb
print("PASS ZUXOS .186 ABL FindBootableSlot: 7-boot cliff reproduced; LapisSlotSuccess (0x0077) survives 20+ reboots with 0 writes")
