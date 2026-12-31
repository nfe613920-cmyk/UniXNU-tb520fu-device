# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Independently round-trip all B-188 candidates with upstream bootimg.verify."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib
import zlib

sys.path.insert(0, str(Path("work/dev/scripts").resolve()))
from unixnu import bootimg, ramdisk

release, out = map(Path, sys.argv[1:])
control = out / "controls"
original = release / "boot/macos-single-boot.img"
mini = Path("build/tb520fu-dev/B157/mini/boot.img")
tree = (out / "lapis.dtb").read_bytes()


def unpack(path):
    data = path.read_bytes()
    z = zlib.decompressobj(31)
    raw = z.decompress(data[4096:4096+struct.unpack_from("<I", data, 8)[0]])
    assert z.eof
    return raw, z.unused_data


raw, old_tree = unpack(original)
small, live = unpack(mini)
assert len(old_tree) == 2016 and len(live) == 1123124
assert raw[:3146032] == unpack(next(Path("build/tb520fu-main").glob("*9c0b*.img")))[0][:3146032]
with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
    d = Path(tmp)
    (d / "empty").write_bytes(b"")
    for path, body, dt, compression in (
        (control / "mini-96MiB-not-for-flash.img", small, live, "gzip"),
        (control / "mini-raw-96MiB-not-for-flash.img", small, live, "none"),
        (control / "single-id-only.img", raw, tree, "gzip"),
        (out / "single-overlay/boot/macos-single-boot.img", raw, tree, "none"),
    ):
        bootimg.verify(path, body, dt, d / "empty", {"header_version": 4, "pagesize": 4096}, compression)
        b = path.read_bytes()
        assert len(b) == 96 << 20
        n, = struct.unpack_from("<I", b, 8)
        sig, = struct.unpack_from("<I", b, 1580)
        assert sig == (4096 if compression == "gzip" else 0)
        if dt == live:
            assert not any(b[4096+n:])
        else:
            assert b[-64:-60] == b"AVBf"
            length, offset, size = struct.unpack_from(">QQQ", b, len(b)-52)
            assert length == offset == ((4096+n+4095)//4096)*4096 + sig
            assert not any(b[4096+n:offset]) and not any(b[offset+size:-64])
            v = b[offset:offset+size]
            assert v[:4] == b"AVB0" and v[28:32] == bytes(4)
            assert struct.unpack_from(">Q", v, 256)[0] == 2
            desc = v[272:]
            assert struct.unpack_from(">Q", desc)[0] == length
            assert desc[8:15] == b"sha256\0" and struct.unpack_from(">III", desc, 40) == (4, 32, 32)
            assert desc[116:120] == b"boot"
            assert hashlib.sha256(desc[120:152] + b[:length]).digest() == desc[152:184]
        print(path.name, "verified")
    (d / "packed").write_bytes(raw[3146032:])
    ramdisk.decode(d / "packed", d / "fat", next(Path("build/tb520fu-dev/dual/feeds").glob("mu_basecore-*")))
    entries = tomllib.loads(subprocess.check_output(
        ["mtype", "-i", d / "fat", "::/EFI/UniXNU/unixnu.toml"]).decode())
    assert entries["boot"] == {"timeout": 5, "default": "macos"}
    for i, e in enumerate(entries["entry"][:2]):
        args = e["args"].split()
        assert "vsync=120" in args and ("data-reset=1" in args) == bool(i)
    print("Single payload: B-110 shim/FD, 120 Hz, standard default, reset entry separate")
