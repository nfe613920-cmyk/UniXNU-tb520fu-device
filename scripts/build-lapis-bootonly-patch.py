# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Assemble a clean standalone boot-only recovery patch ZIP for TB520FU single-OS macOS.

Reads platform-tools (fastboot only) and bundled Windows Python strictly read-only
from the original release directory, combines them with a verified B-191/B-192
single-OS boot image and dedicated boot-only recovery scripts, and produces a
deterministic standalone ZIP with SHA256SUMS.txt.
"""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import shutil
import struct
import zipfile

HERE = Path(__file__).resolve().parent
CHECKS = runpy.run_path(str(HERE / "lapis_boot_check.py"))

RELEASE_FASTBOOT_FILES = (
    "fastboot.exe",
    "AdbWinApi.dll",
    "AdbWinUsbApi.dll",
    "NOTICE.txt",
    "source.properties",
)
EXPECTED_OS_VER = 0x1C0001A4
ZIP_TIME = (2026, 1, 1, 0, 0, 0)


def sha256_file(path):
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_input_boot(path, expected_sha256=None):
    data_size = path.stat().st_size
    if data_size != CHECKS["BOOT"]:
        raise ValueError(f"Boot image size mismatch: {data_size} != {CHECKS['BOOT']}")
    digest = sha256_file(path)
    if expected_sha256 and digest != expected_sha256:
        raise ValueError(f"Boot image SHA-256 mismatch: {digest} != {expected_sha256}")
    with path.open("rb") as fh:
        hdr = fh.read(64)
        fh.seek(-64, 2)
        footer = fh.read(64)
    if hdr[:8] != b"ANDROID!":
        raise ValueError("Boot image magic is not ANDROID!")
    if struct.unpack_from("<I", hdr, 40)[0] != 4:
        raise ValueError("Boot image header_version is not 4")
    os_ver = struct.unpack_from("<I", hdr, 16)[0]
    if os_ver != EXPECTED_OS_VER:
        raise ValueError(f"Boot image os_version is 0x{os_ver:08x}, expected 0x{EXPECTED_OS_VER:08x}")
    if footer[:4] != b"AVBf":
        raise ValueError("Boot image missing AVBf footer")
    return digest


def write_bat(path, lines):
    # UTF-8 without BOM and CRLF line endings for Windows cmd.exe with chcp 65001.
    content = "\r\n".join(lines) + "\r\n"
    path.write_bytes(content.encode("utf-8"))


def build_readme(build_id, variant, boot_sha256, slot_success_builtin):
    slot_note = (
        "本包内置 opt-in fail-closed LapisSlotSuccess（单系统启动后自动在 LUN 4 标记当前槽 successful），"
        "用于解决刷写 boot 后 retry-count 仅剩 7 次导致的长期重启掉回 Fastboot 问题。"
        if slot_success_builtin else
        "本包为最小版本头修复变体（不含自动 slot-successful 标记），仅用于最小变量对照验证。"
    )
    return "\r\n".join([
        f"TB520FU 单系统 macOS 仅更新 boot 无损恢复补丁包 ({build_id} / {variant})",
        "=" * 70,
        "",
        "【适用范围】",
        "1. 仅适用于 Lenovo YOGA Pad Pro (TB520FU / lapis) 256GB 机型，且已经按原发布包",
        "   将单系统 macOS 镜像 (macos.simg) 刷入 userdata，但因 B-148 缺少 boot v4 版本头",
        "   导致首次启动或重启直接返回 Fastboot（典型症状：slot-successful=no、",
        "   slot-unbootable=yes、slot-retry-count=6）的设备。",
        "2. 严禁用于 19 分区双系统设备！脚本会自动检查 partition-size:userdata == 256GB 原厂",
        "   容量，若检测到 19 分区双系统会立即拒绝执行。",
        "3. 本补丁包完全独立，无需覆盖原发布包 E:\\TB520FU-macOS27.3-Dualboot-Release\\。",
        "",
        "【本包做什么 / 不做什么】",
        "- 只做：校验镜像与 fastboot 哈希 -> 校验 17 项 Bootloader Fastboot 状态 ->",
        "        仅刷写当前活动槽 boot_<slot> -> 刷后复检 unbootable=no & retry=1..7 -> 重启。",
        "- 不做：不擦除 metadata、不擦除/不重刷 userdata (macos.simg)、不切换槽位、",
        "        不调用 ADB/TWRP、不修改分区表。",
        "",
        "【技术说明与验证状态】",
        f"- 补丁 boot SHA-256 : {boot_sha256}",
        f"- boot v4 版本字段  : 0x{EXPECTED_OS_VER:08x} (os_version=14 / os_patch_level=2026-04-05)",
        f"- 槽位成功标记      : {slot_note}",
        "- 已完成实机验证    : ① v4 版本头 0x1c0001a4 通过 ZUXOS 1.5.10.186 / PixelOS ABL 校验",
        "                      （HA2437CC B-192 实测通过）；② 外部 ZUXOS 1.5.10.186 单系统故障机",
        "                      仅更新 boot 无损恢复后已实机进入 macOS 登录界面（B-193）。",
        "- 体积说明          : 本包仅含单系统 96 MiB boot 镜像与内置 Python/Fastboot（无需重新下载",
        "                      12 GB 完整发布包），解压即用。",
        "",
        "【使用步骤】",
        "1. 将本压缩包完整解压到一个本地目录（请勿直接在压缩包内双击运行）。",
        "2. 保持平板处于 Bootloader Fastboot 界面（不要进入 fastbootd），用数据线连接电脑。",
        "3. （可选）先双击“只读状态采集.bat”，确认设备已识别且显示符合无损恢复条件。",
        "4. 双击“仅更新单系统boot恢复.bat”，核对屏幕上的 17 项状态后，输入 YES 回车。",
        "5. 脚本刷写 boot_<slot> 并复检通过后会自动重启平板：",
        "   - 若此前从未进入过 5 秒启动菜单：首次看到菜单时，请按音量键/电源键选择",
        "     [2] First Boot / Reset Data（只需选这一次，不会重刷整个 userdata）。",
        "   - 若此前已初始化过数据盘：等待 [1] Boot macOS 自动进入即可。",
        "   - 若重启后仍直接退回 Fastboot：请不要反复重启或切槽，立即运行“只读状态采集.bat”，",
        "     把完整文字输出发回排查。",
        "",
        "【校验】",
        "全部文件 SHA-256 见同目录 SHA256SUMS.txt。",
        "",
    ])


def copy_release_tools(release_dir, pkg_dir):
    src_pt = release_dir / "tools" / "platform-tools"
    dst_pt = pkg_dir / "tools" / "platform-tools"
    dst_pt.mkdir(parents=True, exist_ok=True)

    fb_src = src_pt / "fastboot.exe"
    if not fb_src.is_file():
        raise FileNotFoundError(f"Missing release fastboot.exe: {fb_src}")
    fb_sha = sha256_file(fb_src)
    if fb_sha != CHECKS["FASTBOOT"]:
        raise ValueError(f"Release fastboot.exe SHA-256 mismatch: {fb_sha} != {CHECKS['FASTBOOT']}")

    for name in RELEASE_FASTBOOT_FILES:
        src = src_pt / name
        if not src.is_file():
            raise FileNotFoundError(f"Missing required platform-tools file: {src}")
        shutil.copy2(src, dst_pt / name)

    src_py = release_dir / "tools" / "python"
    dst_py = pkg_dir / "tools" / "python"
    if not (src_py / "python.exe").is_file():
        raise FileNotFoundError(f"Missing bundled python.exe: {src_py}")
    shutil.copytree(
        src_py,
        dst_py,
        ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "*.pyo"),
    )
    return fb_sha


def pack_deterministic_zip(pkg_dir, zip_path, root_name):
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    files = sorted(p for p in pkg_dir.rglob("*") if p.is_file())
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for file_path in files:
            rel = file_path.relative_to(pkg_dir).as_posix()
            info = zipfile.ZipInfo(f"{root_name}/{rel}", date_time=ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 0
            info.external_attr = 0o100644 << 16
            zf.writestr(info, file_path.read_bytes())
    with zipfile.ZipFile(zip_path, "r") as zf:
        bad = zf.testzip()
        if bad is not None:
            raise RuntimeError(f"ZIP integrity check failed on member: {bad}")
    return sha256_file(zip_path)


def build_package(release_dir, boot_img, out_dir, build_id, variant,
                  boot_sha256=None, zip_out=None, root_name=None):
    if variant not in ("slot-ok", "minimal"):
        raise ValueError(f"Unsupported variant: {variant}")
    slot_success_builtin = variant == "slot-ok"
    verified_boot_sha = verify_input_boot(boot_img, expected_sha256=boot_sha256)

    if out_dir.exists():
        raise FileExistsError(f"Refusing to overwrite existing out_dir: {out_dir}")
    pkg_name = root_name or (
        f"TB520FU-{build_id}-BootOnly-Recovery"
        if slot_success_builtin else
        f"TB520FU-{build_id}-BootOnly-Minimal"
    )
    pkg_dir = out_dir / pkg_name
    (pkg_dir / "boot").mkdir(parents=True, exist_ok=False)
    (pkg_dir / "scripts").mkdir(parents=True, exist_ok=False)

    fb_sha = copy_release_tools(release_dir, pkg_dir)
    shutil.copy2(boot_img, pkg_dir / "boot" / "macos-single-boot.img")
    shutil.copy2(HERE / "lapis_boot_check.py", pkg_dir / "scripts" / "lapis_boot_check.py")
    shutil.copy2(HERE / "recover_single_boot.py", pkg_dir / "scripts" / "recover_single_boot.py")

    manifest = {
        "build_id": build_id,
        "variant": variant,
        "boot_sha256": verified_boot_sha,
        "fastboot_sha256": fb_sha,
        "os_version_encoded": EXPECTED_OS_VER,
        "slot_success_builtin": slot_success_builtin,
    }
    (pkg_dir / "scripts" / "patch_manifest.json").write_text(
        json.dumps(manifest, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
    )

    write_bat(pkg_dir / "仅更新单系统boot恢复.bat", [
        "@echo off",
        "setlocal",
        "chcp 65001 >nul",
        'set "PYTHONUTF8=1"',
        'set "PYTHONIOENCODING=utf-8"',
        'set "ROOT=%~dp0"',
        'if not exist "%ROOT%tools\\python\\python.exe" goto :missing_py',
        '"%ROOT%tools\\python\\python.exe" -B "%ROOT%scripts\\recover_single_boot.py" %*',
        'set "RC=%ERRORLEVEL%"',
        "echo.",
        "pause",
        "exit /b %RC%",
        ":missing_py",
        "echo [错误] 找不到 tools\\python\\python.exe，请先完整解压本压缩包后再运行。",
        "pause",
        "exit /b 1",
    ])
    write_bat(pkg_dir / "只读状态采集.bat", [
        "@echo off",
        "setlocal",
        "chcp 65001 >nul",
        'set "PYTHONUTF8=1"',
        'set "PYTHONIOENCODING=utf-8"',
        'set "ROOT=%~dp0"',
        'if not exist "%ROOT%tools\\python\\python.exe" goto :missing_py',
        '"%ROOT%tools\\python\\python.exe" -B "%ROOT%scripts\\recover_single_boot.py" --check-only %*',
        'set "RC=%ERRORLEVEL%"',
        "echo.",
        "pause",
        "exit /b %RC%",
        ":missing_py",
        "echo [错误] 找不到 tools\\python\\python.exe，请先完整解压本压缩包后再运行。",
        "pause",
        "exit /b 1",
    ])

    (pkg_dir / "README.txt").write_bytes(
        build_readme(build_id, variant, verified_boot_sha, slot_success_builtin).encode("utf-8")
    )

    files = sorted(p for p in pkg_dir.rglob("*") if p.is_file())
    sums = [f"{sha256_file(p)}  {p.relative_to(pkg_dir).as_posix()}" for p in files]
    (pkg_dir / "SHA256SUMS.txt").write_bytes(("\n".join(sums) + "\n").encode("utf-8"))

    result = {
        "pkg_dir": str(pkg_dir),
        "boot_sha256": verified_boot_sha,
        "fastboot_sha256": fb_sha,
        "file_count": len(files) + 1,
    }
    if zip_out is not None:
        zip_sha = pack_deterministic_zip(pkg_dir, zip_out, pkg_name)
        result["zip_path"] = str(zip_out)
        result["zip_sha256"] = zip_sha
        result["zip_size"] = zip_out.stat().st_size
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description="Build TB520FU standalone boot-only recovery ZIP")
    parser.add_argument("--release", type=Path, required=True,
                        help="Read-only path to original release directory")
    parser.add_argument("--boot-img", type=Path, required=True,
                        help="Verified single-OS 96 MiB boot image")
    parser.add_argument("--boot-sha256", default=None,
                        help="Optional expected SHA-256 pin for --boot-img")
    parser.add_argument("--variant", choices=("slot-ok", "minimal"), default="slot-ok")
    parser.add_argument("--build-id", default="B192")
    parser.add_argument("--out-dir", type=Path, required=True,
                        help="Output staging directory (must not already exist)")
    parser.add_argument("--zip-out", type=Path, default=None,
                        help="Optional output ZIP file path")
    parser.add_argument("--root-name", default=None,
                        help="Optional top-level folder name inside package/ZIP")
    args = parser.parse_args(argv)

    res = build_package(
        release_dir=args.release.resolve(),
        boot_img=args.boot_img.resolve(),
        out_dir=args.out_dir.resolve(),
        build_id=args.build_id,
        variant=args.variant,
        boot_sha256=args.boot_sha256,
        zip_out=args.zip_out.resolve() if args.zip_out else None,
        root_name=args.root_name,
    )
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
