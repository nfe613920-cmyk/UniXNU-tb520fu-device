# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Repackage only known B-148 single and B-157 mini inputs for .186 lab testing."""
from pathlib import Path
import runpy
import shutil
import struct
import sys
import tomllib
from types import SimpleNamespace

here = Path(__file__).resolve().parent
review = runpy.run_path(str(here / "build-lapis-boot-review.py"))
require, sha, pinned = (review[k] for k in ("require", "sha", "pinned"))
hook = review["hook"]
base = Path("build/tb520fu-dev").resolve()


def build(release, stock, dest):
    require(dest.is_relative_to(base) and not dest.exists(), "Require a fresh dev directory")
    board = tomllib.loads((here.parent / "board.toml").read_text())
    cfg = board["bootimg"]["image"]
    ref = pinned(stock / "boot.img", "754a0703491e2a58417db60d8d96d00f4d90305a13cbef66d37d73c886c4af52")
    props = hook["parse_avb_footer"](ref)["props"]
    for field, key in (("os_version", "os_version"), ("os_patch_level", "security_patch")):
        require(cfg[field] == props["com.android.build.boot." + key], field)
    original = pinned(release / "boot/macos-single-boot.img", review["check"]["SINGLE"])
    avb = hook["parse_avb_footer"](original)
    tool = release / "scripts/avbtool.py"
    pinned(tool, "14dc8d6ec533f551ec05ffd9a986ced0fd1290a201f62c91dad329dd51dfe3ed")
    mini = base / "B157/mini"
    old = pinned(mini / "boot.img", "b559cfeb530e8e415f6bb7e2cfff6a60533adcdeed7df8565948c0ee6f7b3267")
    dest.mkdir(parents=True)
    sys.path.insert(0, str(Path("work/dev/scripts").resolve()))
    from unixnu import bootimg
    uefi = base / "dual/uefi-sheng"
    feed = base / "dual/feeds/mu_basecore-8f10084c"
    ctx = SimpleNamespace(work=dest, tree=feed, board=board)
    fd = uefi / "Build/tb520fuPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = Path("inputs/tb520fu/device-dump/live.dtb").resolve()
    tmp = dest / "mini/boot.img"
    bootimg.build(ctx, uefi, fd, dtb, mini / "diag.fat", tmp)
    new = tmp.read_bytes()
    expected = struct.pack("<I", (14 << 25) | (26 << 4) | 4)
    require(new == old[:16] + expected + old[20:], "mini changed outside the version field")
    output = dest / "single/boot/macos-single-boot.img"
    body = original[:16] + expected + original[20:avb["original_size"]]
    hook["seal_avb"](body, avb, tool, output)
    result = output.read_bytes()
    require(hook["parse_avb_footer"](result) == avb and result[:len(body)] == body and
            review["decode"](result) == review["decode"](original), "unexpected single change")
    src = pinned(release / "scripts/install_tb520fu_dualboot.py",
                 "58044eeb0f424819c716faa8b30c3e51819b630c0115f2c9a516f5b4924176f6")
    scripts = dest / "single/scripts"
    scripts.mkdir()
    (scripts / "install_tb520fu_dualboot.py").write_text(review["installer"](src, sha(result)))
    shutil.copyfile(here / "lapis_boot_check.py", scripts / "lapis_boot_check.py")
    lines = [f"{sha(p.read_bytes())}  {p.relative_to(dest)}" for p in sorted(dest.rglob("*")) if p.is_file()]
    (dest / "SHA256SUMS").write_text("\n".join(lines)+"\n")
    print("\n".join(lines))


if __name__ == "__main__":
    release, stock, dest = (Path(arg).resolve() for arg in sys.argv[1:])
    build(release, stock, dest)
