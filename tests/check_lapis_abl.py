# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline instruction replay, limited to the lapis .186 OS/SPL metadata gate."""
import hashlib
import lzma
from pathlib import Path
import struct
import sys

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import (UC_ARM64_REG_X0, UC_ARM64_REG_X19, UC_ARM64_REG_X22,
                                 UC_ARM64_REG_X25, UC_ARM64_REG_SP,
                                 UC_ARM64_REG_LR, UC_ARM64_REG_PC)

INVALID = (1 << 63) + 2


def loader(path):
    blob = path.read_bytes()
    assert hashlib.sha256(blob).hexdigest() == "8f8b594e012feb5b1ff7a00fae0f7aa586a38ada63bea44637c0dbdae40984ea"
    pe = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(blob[0x1078:])[184:]
    assert hashlib.sha256(pe).hexdigest() == "5b5f5a20598373b9f7773f755cfa0677b79434bd15611518803f6697ebf955b9"
    return pe


def footer(image):
    if image[-64:-60] != b"AVBf":
        return None
    off, length = struct.unpack_from(">QQ", image, len(image)-44)
    assert image[off:off+4] == b"AVB0" and off + length <= len(image)-64
    return image[off:off+length]


def replay(pe, header, top, boot, before=0x6f000000000000, vendor=None):
    """Input models already-loaded AVB objects. No signature, device or storage emulation."""
    assert header[:8] == b"ANDROID!" and header[40:44] == bytes([4, 0, 0, 0])
    u = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    u.mem_map(0x1000, 0xb0000)
    u.mem_write(0x1000, pe[0x1000:])
    sp, info, hdr, data, table = 0x120000, 0x130000, 0x140000, 0x150000, 0x151000
    u.mem_map(0x100000, 0x100000)
    u.reg_write(UC_ARM64_REG_SP, sp)
    u.reg_write(UC_ARM64_REG_X19, info)
    u.reg_write(UC_ARM64_REG_X22, hdr)
    u.reg_write(UC_ARM64_REG_X25, data+0x800)
    u.mem_write(hdr, header[:4096])
    if vendor is not None:
        u.mem_write(0x1b0000, vendor[:8192])
        u.mem_write(info+0x128, struct.pack("<6Q", 0x6625b, hdr, len(header),
                                          0x6d66f, 0x1b0000, len(vendor)))
        u.mem_write(info+0x428, struct.pack("<Q", 2))
    u.mem_write(info, bytes([1]))
    u.mem_write(sp+0xa0, struct.pack("<Q", data))
    u.mem_write(sp+0x248, bytes(u.mem_read(0x87008, 8)))
    entries = [(b"vbmeta", top)]
    if boot:
        entries.append((b"boot", boot))
    u.mem_write(data+8, struct.pack("<QQ", table, len(entries)))
    for i, (name, vb) in enumerate(entries):
        ptr = 0x160000 + 0x20000*i
        assert vb[:4] == b"AVB0" and len(vb) < 0x1f000
        u.mem_write(ptr, name + bytes(1))
        u.mem_write(ptr+256, vb)
        u.mem_write(table+32*i, struct.pack("<QQQQ", ptr, ptr+256, len(vb), 0))
    trace = []
    # Model the active GPT entry in RAM. Stop before the firmware update
    # routine. No controller, GPT file, USB transport or UEFI services.
    slot = 0x1a0000
    u.mem_write(slot+48, struct.pack("<Q", before))
    alternate = slot + 128
    u.mem_write(alternate+48, struct.pack("<Q", 1 << 55))
    u.mem_write(sp+0x258, struct.pack("<Q", 0x1c0000))  # synthetic return address
    # Model the alternate slot as already unavailable. Intercept the update
    # service at entry, *after* the real attribute calculation, before I/O.
    def observe(cpu, pc, size, _):
        trace.append(pc)
        if pc in (0x1bcc, 0x3bccc, 0x14de8, 0x173f0, 0x15788):
            value = 0
            if pc == 0x14de8:
                cpu.mem_write(cpu.reg_read(UC_ARM64_REG_X0), "_a".encode("utf-16le") + bytes(2))
            if pc == 0x173f0:
                value = slot if trace.count(pc) == 1 else alternate
            cpu.reg_write(UC_ARM64_REG_X0, value)
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))
        if pc == 0x3145c:
            cpu.emu_stop()
    u.hook_add(UC_HOOK_CODE, observe)
    if vendor is not None:
        # First run the boot and vendor_boot lookup and header checks. Skip
        # platform command-line setup between the two independently tested ranges.
        u.emu_start(0x30b30, 0x30fa8, count=100000)
        assert u.reg_read(UC_ARM64_REG_PC) == 0x30fa8 and u.reg_read(UC_ARM64_REG_X22) == hdr
        assert trace.count(0x9a20) == 2 and 0x9b98 in trace
    u.emu_start(0x30fdc, 0x1c0000, count=200000)
    pc = u.reg_read(UC_ARM64_REG_PC)
    assert pc in (0x3145c, 0x1c0000), (hex(pc), list(map(hex, trace[-10:])))
    values = struct.unpack("<II", u.mem_read(sp+0x58, 8))
    after, = struct.unpack("<Q", u.mem_read(slot+48, 8))
    if pc == 0x1c0000:
        assert u.reg_read(UC_ARM64_REG_X0) == INVALID
        assert trace.count(0x15788) == 1 and trace.count(0x173f0) == 2
        assert 0x2fef0 in trace and 0x18160 in trace and 0x18244 in trace
        assert after == before | (1 << 55)
        assert struct.unpack("<Q", u.mem_read(alternate+48, 8))[0] == 1 << 55
        return "reject", values
    assert after == before and 0x18160 not in trace
    return ("header" if 0x31324 in trace else "AVB"), values


if __name__ == "__main__":
    root = Path(sys.argv[1])
    pe = loader(root / "abl.elf")
    for path in map(Path, sys.argv[2:]):
        image = path.read_bytes()
        print(path.name, replay(pe, image, (root / "vbmeta.img").read_bytes(), footer(image)), flush=True)
