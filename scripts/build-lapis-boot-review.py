# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline B-188 candidates. No device operations, no release edits."""
import hashlib
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import zlib

here = Path(__file__).resolve().parent
hook = runpy.run_path(str(here / "lapis-stage0-hook.py"))
check = runpy.run_path(str(here / "lapis_boot_check.py"))
cap = check["BOOT"]


def require(ok, why):
    if not ok:
        raise ValueError(why)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def pinned(path, digest):
    data = path.read_bytes()
    require(sha(data) == digest, f"Input changed: {path}")
    return data


def decode(b):
    require(b[:8] == b"ANDROID!" and struct.unpack_from("<I", b, 40)[0] == 4, "not v4")
    n, ram, _, header = struct.unpack_from("<4I", b, 8)
    sig, = struct.unpack_from("<I", b, 1580)
    end = (4096 + n + 4095) & ~4095
    require(header == 1584 and not ram and sig == 4096 and end + sig <= len(b), "v4 geometry")
    require(not any(b[4096+n:end+sig]), "unexpected nonempty signature or padding")
    z = zlib.decompressobj(31)
    raw = z.decompress(b[4096:4096+n])
    dt = z.unused_data
    require(z.eof and dt[:4] == bytes.fromhex("d00dfeed") and
            struct.unpack_from(">I", dt, 4)[0] == len(dt), "gzip / DTB")
    require(raw[56:60] == b"ARMd" and struct.unpack_from("<Q", raw, 16)[0] == len(raw)
            and raw[3146032:3146040] == b"UNXNFAT1", "ARM64 / payload")
    return raw, dt, b[4096:4096+n-len(dt)]


def installer(src, candidate, slot_success_builtin=False):
    # Preserve the original UI and normal dual-boot flow. Load the local guard
    # by path since the bundled Python uses an isolated ._pth search path.
    s = src.decode("utf-8")
    i = s.index("def cmd_install_single(")
    j = s.index("def cmd_hook_boot(", i)
    f = s[i:j].replace("include_large=args.verify_all", "include_large=True")
    note = (
        "本候选含单系统 LUN 4 slot-successful 自动标记（待实机验证）；写入 boot 后 slot-successful 暂为 no、retry=7 属 ABL 正常行为。"
        if slot_success_builtin else
        "本候选为最小版本头修复（未内置自动 slot-successful 标记，连续重启 7 次后需注意 retry 计数耗尽）；写入 boot 后 slot-successful 暂为 no、retry=7 属 ABL 正常行为。"
    )
    f = f[:f.index("    adb = find_tool")] + f'''    import runpy
    checks = runpy.run_path(str(SCRIPTS_DIR / "lapis_boot_check.py"))
    guard = checks["guard"]
    devices = list_fastboot_devices(fb)
    if len(devices) != 1 or (args.serial and devices[0] != args.serial):
        raise InstallerError("需要唯一且已确认的 Bootloader Fastboot 设备。不会自动重启。")
    fb_serial = devices[0]
    pre_mode = "recover" if args.skip_macos_root else "install"
    slot = guard(fb, fb_serial, args.slot, InstallerError, mode=pre_mode)
    print("开发候选版，未完成实机启动验证。失败后禁止循环重试。")
    print({note!r})
    if args.skip_macos_root:
        print("无损恢复/仅更新 boot 模式：不擦除 metadata/userdata，不切槽，仅重写当前活动槽 boot。")
        print("若此前从未进入过 5 秒菜单，首次开机请选第 2 项 First Boot / Reset Data；若曾初始化过数据盘则直接进第 1 项。")
''' + f[f.index("    update_only ="):]
    pre_verify = '    guard(fb, fb_serial, slot, InstallerError, mode=pre_mode)\n'
    post_verify = '    guard(fb, fb_serial, slot, InstallerError, mode="post_flash")\n'
    f = f.replace("    if not update_only:", pre_verify + "    if not update_only:", 1)
    f = f.replace('    run_fastboot_stream(fb_base + ["flash", f"boot_', pre_verify +
                  '    run_fastboot_stream(fb_base + ["flash", f"boot_')
    f = f.replace("    if not args.no_reboot:", post_verify + "    if not args.no_reboot:")
    f = f[:f.index('        print("  - 以后想换回')] + f[f.index('        run_fastboot_stream(fb_base + ["reboot"])'):]
    require(f.count("guard(fb,") == 4, "incomplete guards")
    text = (s[:i] + f + s[j:]).replace(check["SINGLE"], candidate)
    require(text.count(candidate) == 1, "installer digest pin")
    compile(text, "install_tb520fu_dualboot.py", "exec")
    return text


def generate(release, mini_path, out):
    tool = release / "scripts/avbtool.py"
    pinned(tool, "14dc8d6ec533f551ec05ffd9a986ced0fd1290a201f62c91dad329dd51dfe3ed")
    source = pinned(release / "scripts/install_tb520fu_dualboot.py",
                    "58044eeb0f424819c716faa8b30c3e51819b630c0115f2c9a516f5b4924176f6")
    single = pinned(release / "boot/macos-single-boot.img", check["SINGLE"])
    mini = pinned(mini_path, "b559cfeb530e8e415f6bb7e2cfff6a60533adcdeed7df8565948c0ee6f7b3267")
    meta = hook["parse_avb_footer"](single)
    raw, dt, compressed = decode(single)
    mini_raw, full, _ = decode(mini)
    require(sha(full) == "b3bb59d1444a438e3e0f4c792091048e424ac8d28177d227cf4ded8bbd03030c", "live DTB")
    out.mkdir(parents=True, exist_ok=False)
    # Do not ship the live tree. Copy only the two public hardware ID arrays.
    tree = out / "lapis.dtb"
    tree.write_bytes(dt)
    for key, expected in (("qcom,msm-id", "22d 20000 22d 10000 241 20000 241 10000"),
                          ("qcom,board-id", "2000b 0")):
        def cells(path):
            return subprocess.check_output(["fdtget", "-t", "x", path, "/", key], text=True).strip()
        live = out / "reference.dtb"
        live.write_bytes(full)
        try:
            require(cells(live) == expected, key)
        finally:
            live.unlink()
        subprocess.run(["fdtput", "-t", "x", tree, "/", key, *expected.split()], check=True)
        require(cells(tree) == expected, "wrong cells")
    board = tree.read_bytes()
    # Single-variable controls. The full-size mini is deliberately not a flash image.
    controls = out / "controls"
    controls.mkdir()
    padded = mini.ljust(cap, b"\0")
    require(decode(padded)[0] == mini_raw and not any(padded[len(mini):]), "padded mini")
    (controls / "mini-96MiB-not-for-flash.img").write_bytes(padded)
    # Match the raw ARM64 / zero signature-size envelope used by B-146.
    # Keep the existing DTB and the entire diagnostic payload byte-identical.
    page = bytearray(mini[:4096])
    struct.pack_into("<I", page, 8, len(mini_raw) + len(full))
    struct.pack_into("<I", page, 1580, 0)
    raw_mini = (bytes(page) + mini_raw + full).ljust(cap, b"\0")
    require(len(raw_mini) == cap, "oversize raw mini")
    (controls / "mini-raw-96MiB-not-for-flash.img").write_bytes(raw_mini)
    overlay = out / "single-overlay"
    (overlay / "boot").mkdir(parents=True)
    (overlay / "scripts").mkdir()
    target = overlay / "boot/macos-single-boot.img"
    for path, body, sig in ((controls / "single-id-only.img", compressed, 4096), (target, raw, 0)):
        page = bytearray(single[:4096])
        struct.pack_into("<I", page, 8, len(body)+len(board))
        struct.pack_into("<I", page, 1580, sig)
        payload = bytes(page) + body + board
        payload += bytes((-len(payload)) % 4096 + sig)
        hook["seal_avb"](payload, meta, tool, path)
        image = path.read_bytes()
        info = hook["parse_avb_footer"](image)
        require(len(image) == cap and image[:len(payload)] == payload and
                info == dict(meta, original_size=len(payload)), "footer or body")
        if sig:
            require(decode(image) == (raw, board, compressed), "compressed control")
        else:
            require(image[4096:4096+len(raw)] == raw and image[4096+len(raw):4096+len(body)+len(board)] == board,
                    "raw payload drift")
    text = installer(source, sha(target.read_bytes()))
    (overlay / "scripts/install_tb520fu_dualboot.py").write_text(text)
    shutil.copyfile(here / "lapis_boot_check.py", overlay / "scripts/lapis_boot_check.py")
    lines = [f"{sha(p.read_bytes())}  {p.relative_to(out)}" for p in sorted(out.rglob("*")) if p.is_file()]
    (out / "SHA256SUMS").write_text("\n".join(lines)+"\n")
    print("\n".join(lines))


if __name__ == "__main__":
    dest = Path(sys.argv[3]).resolve()
    require(dest.is_relative_to(Path("build/tb520fu-dev").resolve()), "dev output only")
    generate(Path(sys.argv[1]).resolve(), Path(sys.argv[2]), dest)
