# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build a clean RELEASE single-OS macOS boot.img with 0x1c0001a4 header + LapisSlotSuccess.

Reads build/tb520fu-main strictly read-only, replaces only NativeUfs.late.o (with
0003-single-os-slot-success.patch) in a private archive copy, prelinks a clean RELEASE
kernel.macho (zero CDC/SSH/diag), appends tb520fu-mark-slot-ok=1 to both single-OS menu
entries, repacks the 208 MiB FAT deterministically, seals 96 MiB AVB NONE/SHA-256, and
emits the phase-aware lossless recovery installer.
"""
import gzip
import hashlib
import json
import os
from pathlib import Path
import runpy
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib

here = Path(__file__).resolve().parent
dev = here.parent
review = runpy.run_path(str(here / "build-lapis-boot-review.py"))
storage_helper = runpy.run_path(str(here / "build-tb520fu-source-storage.py"))
require, sha, pinned = (review[k] for k in ("require", "sha", "pinned"))
hook = review["hook"]
base = Path("build/tb520fu-dev").resolve()


def compile_slot_ok_ufs(main_root, out_dir):
    tree = main_root / "tb520fu/macos-27.3-26C5035r/tb520fu_macos/tree"
    storage = tree / "build/tb520fu-source-storage"
    rec_path = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    cpp = json.loads(rec_path.read_text().strip().rstrip(","))
    stage = out_dir / "stage-ufs"
    patches = [dev / p for p in storage_helper["PROD_UFS_PATCHES"]]
    storage_helper["stage_ufs"](tree / "refer/ShengUfsPort", stage, patches)
    storage_helper["run_ufs_host_tests"](stage, out_dir)
    includes = [dev / "package", storage, storage / "headers/include",
                tree / "kits/VerifiedRoot/include", tree / "drivers/VirtioMmioBlock",
                tree / ".cache/xnu-work/osfmk"]
    flags = ["-DNATIVE_UFS_SOURCE_API=1", "-DNATIVE_VERIFIED_BLOCK=1",
             "-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1", "-DNATIVE_VERIFIED_POLICY_HANDOFF=1",
             f"-ffile-prefix-map={stage}=/lapis-ufs", f"-fdebug-prefix-map={stage}=/lapis-ufs",
             "-include", str(storage / "macos-target.h")]
    obj = out_dir / "NativeUfs.o"
    cmd = storage_helper["compile_command"](cpp, stage / "NativeUfs.cpp", obj, includes, flags)
    res = subprocess.run(cmd, cwd=cpp["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out_dir / "NativeUfs.compile.log").write_text(res.stdout)
    require(res.returncode == 0, f"NativeUfs.cpp compile failed:\n{res.stdout[-3000:]}")
    late = out_dir / "NativeUfs.late.o"
    storage_helper["defer_constructor"](obj, late, "__GLOBAL__sub_I_NativeUfs.cpp")
    storage_helper["require_no_eager_constructors"](late.read_bytes(), late.name)
    env = dict(os.environ, UNIXNU_XNU_ARCH="arm64e", UNIXNU_IOS_VERSION="27.0")
    old_env = {k: os.environ.get(k) for k in ("UNIXNU_XNU_ARCH", "UNIXNU_IOS_VERSION")}
    os.environ.update(env)
    try:
        target = storage_helper["load_helper"]("kernel_target", tree / "scripts/kernel_target.py")
        target.check_object(late.read_bytes(), late.name)
    finally:
        for k, v in old_env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    raw = late.read_bytes()
    require(b"tb520fu-mark-slot-ok" in raw and b"single-os slot-success" in raw, "slot-success markers missing")
    return late


def relink_and_prelink(main_root, late_obj, out_dir):
    tree = main_root / "tb520fu/macos-27.3-26C5035r/tb520fu_macos/tree"
    j = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    link_dir = out_dir / "link"
    link_dir.mkdir(parents=True)
    kernel_noctf = link_dir / "kernel.slotok.noctf"

    flags = shlex.split((j / ".LDFLAGS").read_text().strip("\0\n"))[1:]
    ld = base.parent / "linux-mach-o/apple-ld64/bin/aarch64-apple-darwin-ld"
    args = [str(ld), "-platform_version", "ios", "27.0", "27.0",
            "-oso_prefix", str(out_dir) + "/", "-o", str(kernel_noctf)]
    for arg in flags:
        if arg.startswith("-Wl,"):
            args.extend(arg.split(",")[1:])
        elif arg not in ("-nostdlib", "-fapple-kext", "-miphoneos-version-min=27.0", "-DXNU_TARGET_OS_OSX"):
            args.append(arg)
    require("-kernel" in args and "-add_split_seg_info" in args, "unexpected main XNU link profile")
    args.extend(["-filelist", str(j / "link.filelist"), str(j / "lastkerneldataconst.o"),
                 str(j / "lastkernelconstructor.o"), str(j / "version.o")])

    replaced = False
    archives = next(j.glob("*.link/*.linkarchives"))
    for arg in shlex.split(archives.read_text()):
        if not arg.startswith("-Wl,-force_load,"):
            args.append(arg)
            continue
        lib = Path(arg.split(",")[2])
        members = set(subprocess.check_output(["llvm-ar", "t", str(lib)], text=True).splitlines())
        if "NativeUfs.late.o" in members:
            require(not replaced, "duplicate NativeUfs.late.o archive")
            copy = link_dir / lib.name
            shutil.copyfile(lib, copy)
            subprocess.run(["llvm-ar", "--format=darwin", "rcsD", str(copy), str(late_obj)], check=True)
            lib = copy
            replaced = True
        args.extend(["-force_load", str(lib)])
    require(replaced, "NativeUfs.late.o not found in main linkarchives")
    res = subprocess.run(args, cwd=j, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (link_dir / "link.log").write_text(res.stdout)
    require(res.returncode == 0, f"XNU link failed:\n{res.stdout[-3000:]}")

    undef = subprocess.check_output(["llvm-nm", "-ju", str(kernel_noctf)], text=True).strip()
    require(undef == "", f"Undefined symbols in linked kernel: {undef[:500]}")
    syms = subprocess.check_output(["llvm-nm", "--defined-only", str(kernel_noctf)])
    for forbidden in (b"_cdc_", b"_tb710fu_cdc_", b"_tb520fu_ssh_"):
        require(forbidden not in syms, f"dev debug symbol leaked into RELEASE kernel: {forbidden}")

    prelink_line = next(l for l in (main_root / "kernel.log").read_text().splitlines()
                        if "emit_prelink.py --kernel" in l)
    pargs = shlex.split(prelink_line)
    require(pargs[:4] == ["+", "python3", str(tree / "kits/XnuPrelink/emit_prelink.py"), "--kernel"]
            and pargs[-2] == "--output", "unexpected main prelink command")
    kernel_macho = link_dir / "kernel.macho"
    pres = subprocess.run([sys.executable, "-B", pargs[2], "--kernel", str(kernel_noctf),
                           *pargs[5:-1], str(kernel_macho)],
                          text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (link_dir / "prelink.log").write_text(pres.stdout)
    require(pres.returncode == 0, f"prelink failed:\n{pres.stdout[-3000:]}")
    km = kernel_macho.read_bytes()
    require(b"tb520fu-mark-slot-ok" in km and b"single-os slot-success" in km, "slot-success missing in kernel.macho")
    for forbidden in (b"tb710fu-cdc", b"TB710FUCDC001", b"_tb520fu_ssh_"):
        require(forbidden not in km, f"dev marker leaked into kernel.macho: {forbidden}")
    return kernel_macho


def rebuild_fat_deterministic(old_fat, kernel_macho, new_fat):
    # Extract every file from old_fat, replace Payloads/kernel.macho and update unixnu.toml,
    # then create a clean deterministic 208 MiB FAT32 volume via upstream payload.write_volume.
    sys.path.insert(0, str(Path("work/dev/scripts").resolve()))
    from unixnu import payload as payload_mod

    with tempfile.TemporaryDirectory(prefix="lapis-fat-") as td:
        stage = Path(td) / "tree"
        stage.mkdir()
        # Copy entire ::/EFI tree out of old_fat
        subprocess.run(["mcopy", "-s", "-i", str(old_fat), "::/EFI", str(stage)], check=True)
        toml_path = stage / "EFI/UniXNU/unixnu.toml"
        toml_text = toml_path.read_text(encoding="utf-8")
        cfg = tomllib.loads(toml_text)
        updated_lines = []
        patched_entries = 0
        for line in toml_text.splitlines():
            if line.startswith('args = "') and "tb520fu-mark-slot-ok=1" not in line:
                require(line.endswith('"'), "unexpected args line")
                new_line = line[:-1] + ' tb520fu-mark-slot-ok=1"'
                patched_entries += 1
                updated_lines.append(new_line)
            else:
                updated_lines.append(line)
        require(patched_entries == 2, f"expected 2 xnu menu entries, patched {patched_entries}")
        new_toml = "\n".join(updated_lines) + "\n"
        new_cfg = tomllib.loads(new_toml)
        require(len(new_cfg["entry"]) == len(cfg["entry"]), "entry count changed")
        for e in new_cfg["entry"]:
            if e.get("type") == "xnu":
                words = e["args"].split()
                require(len(e["args"]) <= 1023, f"args overflow: {len(e['args'])}")
                require("vsync=120" in words and "vsync-fixed=1" in words, "120Hz lost")
                require("data-persist=2" in words and "tb520fu-mark-slot-ok=1" in words, "required single-OS flags lost")
                require(("data-reset=1" in words) == (e["id"] == "macos-reset"), "data-reset mismatch")
        toml_path.write_text(new_toml, encoding="utf-8")
        shutil.copyfile(kernel_macho, stage / "EFI/UniXNU/Payloads/kernel.macho")
        # Normalize timestamps so FAT directory entries are deterministic
        for p in stage.rglob("*"):
            os.utime(p, (1704067200, 1704067200))
        payload_mod.write_volume(stage, new_fat, "TB520FU", 208)
        # Normalize FAT32 volume label directory entry timestamps and zero unallocated
        # trailing sectors beyond FAT data clusters so independent builds match byte-for-byte.
        raw_fat = bytearray(new_fat.read_bytes())
        require(len(raw_fat) == 208 << 20, "unexpected FAT size")
        bps, spc, rsvd, nfats = struct.unpack_from("<HBHB", raw_fat, 11)
        fatsz, = struct.unpack_from("<I", raw_fat, 36)
        totsec, = struct.unpack_from("<I", raw_fat, 32)
        root_clus, = struct.unpack_from("<I", raw_fat, 44)
        data_start = rsvd + nfats * fatsz
        root_off = (data_start + (root_clus - 2) * spc) * bps
        if raw_fat[root_off + 11] == 0x08:
            raw_fat[root_off + 13:root_off + 26] = bytes(13)
        clusters = (totsec - data_start) // spc
        used_end = (data_start + clusters * spc) * bps
        if used_end < len(raw_fat):
            raw_fat[used_end:] = bytes(len(raw_fat) - used_end)
        new_fat.write_bytes(bytes(raw_fat))


def build(release, stock, dest):
    require(dest.is_relative_to(base) and not dest.exists(), "Require a fresh dev directory")
    board = tomllib.loads((dev / "board.toml").read_text())
    cfg = board["bootimg"]["image"]
    ref = pinned(stock / "boot.img", "754a0703491e2a58417db60d8d96d00f4d90305a13cbef66d37d73c886c4af52")
    props = hook["parse_avb_footer"](ref)["props"]
    for field, key in (("os_version", "os_version"), ("os_patch_level", "security_patch")):
        require(cfg[field] == props["com.android.build.boot." + key], field)
    original = pinned(release / "boot/macos-single-boot.img", review["check"]["SINGLE"])
    avb = hook["parse_avb_footer"](original)
    tool = release / "scripts/avbtool.py"
    pinned(tool, "14dc8d6ec533f551ec05ffd9a986ced0fd1290a201f62c91dad329dd51dfe3ed")
    src_installer = pinned(release / "scripts/install_tb520fu_dualboot.py",
                           "58044eeb0f424819c716faa8b30c3e51819b630c0115f2c9a516f5b4924176f6")

    main_root = Path("build/tb520fu-main").resolve()
    dest.mkdir(parents=True)
    work = dest / "work"
    work.mkdir()
    late_obj = compile_slot_ok_ufs(main_root, work)
    kernel_macho = relink_and_prelink(main_root, late_obj, work)

    raw_orig, dtb, _ = review["decode"](original)
    shim_fd = raw_orig[:3146032]
    require(raw_orig[3146032:3146040] == b"UNXNFAT1", "unexpected UNXNFAT1 offset")

    sys.path.insert(0, str(Path("work/dev/scripts").resolve()))
    from unixnu import bootimg, ramdisk
    feed = base / "dual/feeds/mu_basecore-8f10084c"
    old_packed = work / "old.packed"
    old_fat = work / "old.fat"
    new_fat = work / "new.fat"
    new_packed = work / "new.packed"
    old_packed.write_bytes(raw_orig[3146032:])
    ramdisk.decode(old_packed, old_fat, feed)
    rebuild_fat_deterministic(old_fat, kernel_macho, new_fat)
    ramdisk.encode(new_fat, new_packed, base / "dual/uefi-sheng", feed)

    payload_bytes = new_packed.read_bytes()
    pad = (-len(payload_bytes)) & 0xfff
    if pad:
        payload_bytes += b"\x00" * pad
    combined = bytearray(shim_fd + payload_bytes)
    struct.pack_into("<Q", combined, 0x10, len(combined))
    compressed = gzip.compress(bytes(combined), mtime=0)
    kernel_stream = compressed + dtb

    page = bytearray(original[:4096])
    struct.pack_into("<I", page, 8, len(kernel_stream))
    struct.pack_into("<I", page, 16, (14 << 25) | (26 << 4) | 4)  # 0x1c0001a4
    struct.pack_into("<I", page, 1580, 4096)
    body = bytes(page) + kernel_stream
    body += bytes((-len(body)) % 4096 + 4096)

    single_dir = dest / "single"
    output = single_dir / "boot/macos-single-boot.img"
    hook["seal_avb"](body, avb, tool, output)
    result = output.read_bytes()
    info = hook["parse_avb_footer"](result)
    require(len(result) == (96 << 20) and info == dict(avb, original_size=len(body)), "AVB seal mismatch")
    require(struct.unpack_from("<I", result, 16)[0] == 0x1c0001a4, "os_version header mismatch")
    dec_raw, dec_dt, _ = review["decode"](result)
    require(dec_raw == bytes(combined) and dec_dt == dtb, "decode round-trip mismatch")
    empty = work / "empty"
    empty.write_bytes(b"")
    bootimg.verify(output, bytes(combined), dtb, empty, {"header_version": 4, "pagesize": 4096}, "gzip")

    scripts = single_dir / "scripts"
    scripts.mkdir()
    (scripts / "install_tb520fu_dualboot.py").write_text(
        review["installer"](src_installer, sha(result), slot_success_builtin=True)
    )
    shutil.copyfile(here / "lapis_boot_check.py", scripts / "lapis_boot_check.py")

    # Publish clean output manifest (excluding intermediate work/ build artifacts)
    lines = [
        f"{sha(p.read_bytes())}  {p.relative_to(single_dir)}"
        for p in sorted(single_dir.rglob("*")) if p.is_file()
    ]
    lines.append(f"{sha(kernel_macho.read_bytes())}  ../work/link/kernel.macho")
    (single_dir / "SHA256SUMS").write_text("\n".join(lines[:3]) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    release, stock, dest = (Path(arg).resolve() for arg in sys.argv[1:])
    build(release, stock, dest)
