# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read-only TB520FU bootloader report and phase-aware single-OS installer guards."""
from pathlib import Path
import hashlib
import re
import subprocess
import sys

STOCK = (60884986 - 5972392 + 1) * 4096
BOOT = 96 << 20
SINGLE = "8c37a3544e06834fb9a296541c08083b832a09778c23f01d1179f9e93be93dce"
FASTBOOT = "1dd7b2c68d9a7196388fcb8e8394c3bc4c2a04139cd46696c5f89af032a3cc2c"
KEYS = ("product", "is-userspace", "unlocked", "slot-count", "current-slot",
        "snapshot-update-status", "partition-size:userdata", "partition-size:boot_a",
        "partition-size:boot_b", "max-download-size", "version-bootloader") + tuple(
    f"slot-{field}:{slot}" for slot in "ab" for field in ("successful", "unbootable", "retry-count"))


def parse_var(key, text):
    matches = re.findall(r"^\s*(?:\(bootloader\)\s*)?" + re.escape(key) + r":\s*([^\r\n]+)$",
                         text.replace("\r", ""), re.M | re.I)
    return matches[0].strip() if len(matches) == 1 else ""


def collect(fb, serial):
    state = {}
    for key in KEYS:
        result = subprocess.run([str(fb), "-s", serial, "getvar", key], stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=10, text=True, encoding="utf-8", errors="replace")
        state[key] = parse_var(key, result.stdout) if result.returncode == 0 else ""
    return state


def problems(state, requested=None, mode="install"):
    if mode not in ("install", "recover", "post_flash"):
        raise ValueError(f"Unknown guard mode: {mode}")
    errors = []
    for key, expected in (("product", "lapis"), ("is-userspace", "no"), ("unlocked", "yes"),
                          ("slot-count", "2"), ("snapshot-update-status", "none")):
        if state.get(key) != expected:
            errors.append(f"{key} 预期 {expected}")
    slot = state.get("current-slot", "").removeprefix("_")
    if slot not in ("a", "b"):
        return errors + ["无法确定当前槽"]
    if requested is not None and requested != slot:
        errors.append("指定目标与当前槽不同")
    for key, expected in (("partition-size:userdata", STOCK), ("partition-size:boot_"+slot, BOOT)):
        value = state.get(key, "")
        if not re.fullmatch(r"0[xX][0-9a-fA-F]+|[0-9]+", value) or int(value, 16 if value.lower().startswith("0x") else 10) != expected:
            errors.append(f"{key} 容量未知或不匹配")
    unboot = state.get("slot-unbootable:"+slot, "")
    succ = state.get("slot-successful:"+slot, "")
    retry = state.get("slot-retry-count:"+slot, "")
    if mode == "install":
        if unboot != "no":
            errors.append("当前槽不可启动或状态未知")
        if succ != "yes":
            errors.append("当前槽未确认成功，全量安装前请确认原槽健康；若已刷入单系统请使用仅更新 boot 恢复模式")
        if not re.fullmatch("[0-7]", retry):
            errors.append("当前槽重试计数异常或未知")
    elif mode == "recover":
        # Lossless boot-only recovery for an already-flashed single-OS device (e.g. B-148
        # failure leaving active slot successful=no, unbootable=yes, retry=6 or no/no/7).
        # ABL CmdFlash (0x624b4) clears unbootable and resets retry=7 when flashing boot_<slot>.
        if unboot not in ("no", "yes"):
            errors.append("当前槽 unbootable 状态未知")
        if succ not in ("no", "yes"):
            errors.append("当前槽 successful 状态未知")
        if not re.fullmatch("[0-7]", retry):
            errors.append("当前槽重试计数异常或未知")
    elif mode == "post_flash":
        # ABL CmdFlash (0x6258c..0x62640) unconditionally clears slot-successful to "no",
        # clears slot-unbootable to "no", and sets slot-retry-count to "7" on boot_<slot>.
        if unboot != "no":
            errors.append("写入 boot 后当前槽仍为 unbootable，禁止重启")
        if succ not in ("no", "yes"):
            errors.append("写入 boot 后 successful 状态未知")
        if not re.fullmatch("[1-7]", retry):
            errors.append("写入 boot 后重试计数未恢复到 1-7，禁止重启")
    return errors


def guard(fb, serial, requested, error, mode="install"):
    try:
        state = collect(fb, serial)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise error("读取 Fastboot 状态失败，停止操作") from exc
    slot = state["current-slot"].removeprefix("_")
    for key in KEYS:
        print(key, state[key] or "?")
    issues = problems(state, requested, mode=mode)
    if issues:
        raise error("已停止，不自动切槽、重启或重试。 " + " / ".join(issues))
    return slot


def report(root):
    fb = root / "tools/platform-tools/fastboot.exe"
    if hashlib.sha256(fb.read_bytes()).hexdigest() != FASTBOOT:
        raise SystemExit("Fastboot 工具版本不匹配，停止")
    img = root / "boot/macos-single-boot.img"
    if img.is_file():
        digest = hashlib.sha256(img.read_bytes()).hexdigest()
        print("本地单系统 boot SHA-256", digest, "原版匹配" if digest == SINGLE else "与原版不同")
    result = subprocess.run([str(fb), "devices"], capture_output=True, timeout=10,
                            stdin=subprocess.DEVNULL, text=True)
    devices = [x.split() for x in result.stdout.splitlines() if x.strip()]
    if result.returncode or len(devices) != 1 or len(devices[0]) != 2 or devices[0][1] != "fastboot":
        raise SystemExit("需要恰好一台已经处于 Fastboot 的设备。未执行重启。")
    guard(fb, devices[0][0], None, SystemExit, mode="install")
    print("槽位和容量符合单系统基础条件。未读取实机 boot 内容，不能证明镜像可启动。")


if __name__ == "__main__":
    try:
        report(Path(sys.argv[1]) if len(sys.argv) == 2 else Path(__file__).resolve().parent)
    except (OSError, subprocess.TimeoutExpired):
        raise SystemExit("找不到原包文件或查询超时，停止")
