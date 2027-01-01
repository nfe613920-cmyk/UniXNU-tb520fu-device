#!/usr/bin/env bash
set -euo pipefail
umask 077
case ${1:-} in
  main) device=tb520fu-main; output=tb520fu-main; target=RELEASE ;;
  dev) device=tb520fu; output=tb520fu-dev/dual; target=DEBUG ;;
  *) echo "Usage: $0 main|dev [all|kernel|package|firmware|payload|bootimg|verify]" >&2; exit 2 ;;
esac
[[ $# -le 2 ]] || exit 2
case ${2-all} in
    all|kernel|package|firmware|payload|bootimg|verify) ;;
    *) echo "Unknown stage: $2" >&2; exit 2 ;;
esac
unset UNIXNU_FIRMWARE_DEFINES UNIXNU_UEFI UNIXNU_EDK2 UNIXNU_KERNELCACHE UNIXNU_DTB UNIXNU_IPSW UNIXNU_GPU_BACKEND
unset UNIXNU_KERNEL_SDK UNIXNU_KERNEL_TOOLS UNIXNU_UNIQUE_CHIP_ID UNIXNU_BOOT_MENU_THEME
v=$1
stage=${2:-all}
root=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd -P)
I="$root/inputs/tb520fu"
F="$root/work/$v"
export UNIXNU_OUT="$root/build/$output" UNIXNU_DEVICE="$root/work/$device"
O=$UNIXNU_OUT
D=$UNIXNU_DEVICE
export TMPDIR="$O/next" PYTHONDONTWRITEBYTECODE=1
export UNIXNU_TOOLCHAIN=/opt/unixnu-linux CLANG_BIN=/usr/lib/llvm-18/bin
export CROSS_CLANG="$root/build/linux-mach-o/llvm-arm64e/bin/clang"
export TB520FU_BT_FW="$I/firmware/vendor/bt_firmware/image"
export TB520FU_VPU_FW="$I/firmware/vendor/firmware/vpu33_4v.mbn"
export TB520FU_CAMERA_DIR="${TB520FU_CAMERA_DIR:-$root/repos/proprietary_vendor_lenovo_TB520FU/proprietary/vendor/lib64/camera}"
export TB520FU_LIVE_DTB="${TB520FU_LIVE_DTB:-$I/device-dump/live.dtb}"
CFG="$I/unixnu.$v.toml"
cd "$F"
for tree in "$F" "$D"; do
    [[ $(git -C "$tree" branch --show-current) == "$v" ]] || {
        echo "$tree must be on $v" >&2; exit 1;
    }
done
python3 - "$CFG" "$target" <<'PYTHON'
import os, sys, tomllib
from pathlib import Path

cfg = Path(sys.argv[1])
settings = tomllib.loads(cfg.read_text())['build']
out = Path(os.environ['UNIXNU_OUT'])
for key, path in [('device', Path(os.environ['UNIXNU_DEVICE'])), ('out', out), ('uefi', out / 'uefi-sheng')]:
    if (cfg.parent / settings[key]).resolve() != path:
        sys.exit(f'{cfg}: wrong {key} path')
if not settings.get('unique_chip_id'):
    sys.exit(f'{cfg}: supply your local platform seed')
if settings['target'] != sys.argv[2]:
    sys.exit(f'{cfg}: wrong target')
PYTHON
mkdir -p "$TMPDIR"
exec 9>"$O/.build.lock"
flock -n 9 || { echo "$v build already running" >&2; exit 1; }
run() {
    echo "[$v] $1"
    local log="$O/$1.log"
    shift
    ./unixnu "$@" --config "$CFG" >"$log" 2>&1 || { tail -12 "$log" >&2; exit 1; }
    tail -1 "$log"
}
case "$stage" in
    all|kernel)
        run def defconfig tb520fu_macos_defconfig -D "$D" --os macos-27.3-26C5035r
        run kernel kernel ;;
esac
case "$stage" in all|package) run package build package ;; esac
case "$stage" in all|firmware) run firmware build firmware ;; esac
case "$stage" in all|payload) run payload payload ;; esac
case "$stage" in all|bootimg) run bootimg bootimg ;; esac

case "$stage" in
    all|verify) python3 "$D/scripts/verify-tb520fu-image.py" "$v" "$CFG" ;;
esac
