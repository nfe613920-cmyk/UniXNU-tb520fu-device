# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Standalone lossless boot-only recovery tool for TB520FU single-OS macOS.

This script ONLY inspects Fastboot bootloader variables and, when confirmed,
flashes `boot_<active_slot>` with the bundled verified single-OS boot image.
It intentionally does not support erasing metadata/userdata, flashing macos.simg,
switching active slots, or invoking ADB/TWRP.
"""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
SCRIPTS_DIR = ROOT / "scripts"
BOOT_IMG = ROOT / "boot" / "macos-single-boot.img"
MANIFEST_PATH = SCRIPTS_DIR / "patch_manifest.json"
FASTBOOT_REL = Path("tools") / "platform-tools" / "fastboot.exe"


class RecoveryError(RuntimeError):
    """Controlled abort for safety or verification failure."""


def sha256_file(path):
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_manifest(root):
    manifest_path = root / "scripts" / "patch_manifest.json"
    if not manifest_path.is_file():
        raise RecoveryError(f"缺少补丁清单文件: {manifest_path}")
    try:
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise RecoveryError(f"读取补丁清单失败: {exc}") from exc
    for key in ("build_id", "variant", "boot_sha256", "fastboot_sha256",
                "os_version_encoded", "slot_success_builtin"):
        if key not in data:
            raise RecoveryError(f"补丁清单缺少字段: {key}")
    return data


def verify_boot_image(boot_path, expected_sha256, expected_os_ver, expected_size):
    if not boot_path.is_file():
        raise RecoveryError(f"缺少 boot 镜像: {boot_path}")
    size = boot_path.stat().st_size
    if size != expected_size:
        raise RecoveryError(f"boot 镜像大小异常: {size} != {expected_size}")
    digest = sha256_file(boot_path)
    if digest != expected_sha256:
        raise RecoveryError(
            f"boot 镜像 SHA-256 校验失败: 实际 {digest} != 预期 {expected_sha256}"
        )
    with boot_path.open("rb") as fh:
        hdr = fh.read(64)
        fh.seek(-64, 2)
        footer = fh.read(64)
    if hdr[:8] != b"ANDROID!":
        raise RecoveryError("boot 镜像头魔数不是 ANDROID!")
    header_ver = struct.unpack_from("<I", hdr, 40)[0]
    os_ver = struct.unpack_from("<I", hdr, 16)[0]
    if header_ver != 4:
        raise RecoveryError(f"boot 镜像头版本异常: {header_ver} != 4")
    if os_ver != expected_os_ver:
        raise RecoveryError(
            f"boot 镜像版本字段异常: 0x{os_ver:08x} != 0x{expected_os_ver:08x}"
        )
    if footer[:4] != b"AVBf":
        raise RecoveryError("boot 镜像缺少尾部 AVB footer (AVBf)")
    return digest


def verify_fastboot(root, expected_fastboot_sha256, guard_fastboot_sha256):
    fb = root / FASTBOOT_REL
    if not fb.is_file():
        raise RecoveryError(f"缺少 fastboot 工具: {fb}")
    if expected_fastboot_sha256 != guard_fastboot_sha256:
        raise RecoveryError("补丁清单与校验脚本中的 fastboot 哈希不一致，已停止")
    digest = sha256_file(fb)
    if digest != expected_fastboot_sha256:
        raise RecoveryError(
            f"fastboot.exe SHA-256 校验失败: 实际 {digest} != 预期 {expected_fastboot_sha256}"
        )
    return fb


def find_single_fastboot_device(fb, requested_serial=None):
    try:
        res = subprocess.run(
            [str(fb), "devices"],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=10,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise RecoveryError("执行 fastboot devices 失败或超时，请确认驱动与 USB 连接") from exc
    if res.returncode != 0:
        raise RecoveryError("fastboot devices 返回非零退出码，请检查 Fastboot 连接")
    devices = []
    for line in res.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[1] == "fastboot":
            devices.append(parts[0])
    if len(devices) != 1:
        raise RecoveryError(
            f"需要恰好 1 台已处于 Bootloader Fastboot 的设备（当前检测到 {len(devices)} 台）。不会自动重启。"
        )
    serial = devices[0]
    if requested_serial and serial != requested_serial:
        raise RecoveryError("指定序列号与当前已连接的 Fastboot 设备不匹配，已停止")
    return serial


def run_fastboot_cmd(fb, serial, fb_args, timeout=120):
    cmd = [str(fb), "-s", serial] + list(fb_args)
    try:
        res = subprocess.run(
            cmd,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise RecoveryError(f"执行 fastboot {' '.join(fb_args)} 失败或超时") from exc
    output = (res.stdout or "").strip()
    if output:
        print(output)
    if res.returncode != 0:
        raise RecoveryError(
            f"fastboot {' '.join(fb_args)} 失败（退出码 {res.returncode}），已停止"
        )
    return output


def print_header(manifest, boot_digest):
    print("=" * 66)
    print(f"TB520FU 单系统 macOS 仅更新 boot 无损恢复补丁 ({manifest['build_id']})")
    print("=" * 66)
    print(f"补丁变体       : {manifest['variant']}")
    print(f"boot SHA-256   : {boot_digest}")
    print(f"v4 版本字段    : 0x{manifest['os_version_encoded']:08x} (os_version=14 / 2026-04-05)")
    if manifest["slot_success_builtin"]:
        print("长久启动保护   : 已内置 LapisSlotSuccess (单系统 LUN 4 slot-successful 标记)")
    else:
        print("长久启动保护   : 最小版本头变体（不含自动 slot-successful 标记）")
    print("操作范围       : 仅刷写当前活动槽 boot_<slot>，不擦除 metadata/userdata，不切槽")
    print("-" * 66)


def main(argv=None, root=None):
    parser = argparse.ArgumentParser(
        description="TB520FU single-OS lossless boot-only recovery tool"
    )
    parser.add_argument("--check-only", action="store_true",
                        help="只读采集 17 项 Fastboot 状态并检查恢复条件，不执行刷写或重启")
    parser.add_argument("--serial", default=None,
                        help="可选：限定特定 Fastboot 设备序列号")
    parser.add_argument("--slot", choices=("a", "b"), default=None,
                        help="可选：校验当前活动槽必须为指定槽位（不自动切槽）")
    parser.add_argument("--yes", action="store_true",
                        help="跳过交互式 YES 确认（仅用于明确自动化场景）")
    parser.add_argument("--no-reboot", action="store_true",
                        help="刷写并复检通过后停留在 Fastboot，不自动重启")
    args = parser.parse_args(argv)

    pkg_root = Path(root).resolve() if root is not None else ROOT
    checks = runpy.run_path(str(pkg_root / "scripts" / "lapis_boot_check.py"))
    manifest = load_manifest(pkg_root)
    fb = verify_fastboot(pkg_root, manifest["fastboot_sha256"], checks["FASTBOOT"])
    boot_path = pkg_root / "boot" / "macos-single-boot.img"
    boot_digest = verify_boot_image(
        boot_path,
        manifest["boot_sha256"],
        manifest["os_version_encoded"],
        checks["BOOT"],
    )
    print_header(manifest, boot_digest)

    serial = find_single_fastboot_device(fb, requested_serial=args.serial)

    if args.check_only:
        print("[只读采集] 正在读取 Bootloader Fastboot 状态（输出不包含设备序列号）：")
        slot = checks["guard"](fb, serial, args.slot, RecoveryError, mode="recover")
        print("-" * 66)
        print(f"[通过] 设备符合单系统仅更新 boot 无损恢复条件（当前活动槽: {slot}）。")
        print("说明：未对设备执行任何写入、擦除、切槽或重启操作。")
        return 0

    print("[1/4] 刷前安全与容量校验（拒绝 19 分区双系统/未解锁/fastbootd/OTA 合并中）：")
    slot = checks["guard"](fb, serial, args.slot, RecoveryError, mode="recover")

    print("-" * 66)
    print(f"即将仅更新当前活动槽: boot_{slot}")
    print("承诺：不擦除 metadata，不擦除/重写 userdata (macos.simg)，不切换槽位。")
    print("适用对象：仅限已刷入 256GB 单系统 macOS 的 TB520FU；严禁用于 19 分区双系统设备。")
    if not args.yes:
        try:
            answer = input(f"确认仅刷写 boot_{slot} 请输入 YES 后回车（其他任意输入取消）: ").strip()
        except EOFError:
            answer = ""
        if answer != "YES":
            print("已取消，未对设备执行任何写入操作。")
            return 1

    print("[2/4] 刷前二次复检 Fastboot 状态：")
    slot = checks["guard"](fb, serial, slot, RecoveryError, mode="recover")

    print(f"[3/4] 正在刷写 boot_{slot} ...")
    run_fastboot_cmd(fb, serial, ["flash", f"boot_{slot}", str(boot_path)], timeout=120)

    print("[4/4] 刷后槽位状态复检（校验 unbootable=no 且 retry=1..7；successful=no 属 ABL 正常重置）：")
    checks["guard"](fb, serial, slot, RecoveryError, mode="post_flash")

    print("=" * 66)
    print(f"[成功] boot_{slot} 已更新并通过刷后复检（未触碰 userdata/metadata）。")
    print("开机引导提示：")
    print("  1. 如果此前从未进入过 5 秒启动菜单，首次看到菜单时请选 [2] First Boot / Reset Data。")
    print("  2. 如果此前已经初始化过 macOS 数据盘，直接让 [1] Boot macOS 自动启动即可。")
    print("  3. 如果启动后仍直接返回 Fastboot，请勿循环重试，立即运行“只读状态采集.bat”并反馈输出。")
    if manifest["slot_success_builtin"]:
        print("  4. 首次成功进入 macOS 后，LapisSlotSuccess 会自动在 LUN 4 标记当前槽 successful。")
    print("=" * 66)

    if args.no_reboot:
        print("已指定 --no-reboot，设备保留在 Fastboot 模式。")
        return 0

    print("正在重启设备进入 macOS ...")
    run_fastboot_cmd(fb, serial, ["reboot"], timeout=30)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except RecoveryError as exc:
        print(f"\n[错误] {exc}", file=sys.stderr)
        raise SystemExit(1)
