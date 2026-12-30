#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Invoke from workspace root. No device tools or live MMIO.
set -euo pipefail
out=$(realpath -m "${1:?supply a fresh build/tb520fu-dev subdirectory}")
[[ "$out" == "$PWD"/build/tb520fu-dev/* && ! -e "$out" ]] || exit 2
mkdir "$out"
dev=$(cd "$(dirname "$0")"/.. && pwd)
src=$dev/package/Tb520fuCamera
vendor=repos/proprietary_vendor_lenovo_TB520FU/proprietary/vendor/lib64/camera
dtb=inputs/tb520fu/device-dump/live.dtb
python3 -B "$dev/scripts/lapis-camera.py" "$vendor" "$dtb" "$out/LapisTables.inc"
flags=(-std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -no-pie -fno-sanitize-recover=all -I"$out")
for name in camera camera_cci camera_rails camera_controller; do
    inputs=("$dev/tests/test_$name.cpp")
    if [[ $name == camera ]]; then inputs+=("$src/Sensor.cpp"); fi
    if [[ $name == camera_controller ]]; then inputs+=("$src/Sensor.cpp" "$src/Controller.cpp"); fi
    g++ "${flags[@]}" "${inputs[@]}" -o "$out/$name"
    "$out/$name"
done
# Negative controls use only the local copies in this run's output directory.
cp "$dtb" "$out/bad.dtb"
fdtput -t u "$out/bad.dtb" /soc/qcom,cci1@ac16000/qcom,cam-sensor1 cci-master 1
if python3 -B "$dev/scripts/lapis-camera.py" "$vendor" "$out/bad.dtb" "$out/bad.inc" 2>"$out/dtb.err"; then
    exit 1
fi
grep -q 'ValueError: .*cci-master' "$out/dtb.err"
cp "$dtb" "$out/bad-ife.dtb"
fdtput -t x "$out/bad-ife.dtb" /soc/qcom,ife-lite0@acca000 reg acca000 2800
if python3 -B "$dev/scripts/lapis-camera.py" "$vendor" "$out/bad-ife.dtb" "$out/bad.inc" 2>"$out/ife.err"; then
    exit 1
fi
grep -q 'ValueError: .*ife-lite0' "$out/ife.err"
mkdir "$out/bad"
touch "$out/bad/com.qti.sensormodule.lapis_lce_gc13a0_main.bin"
if python3 -B "$dev/scripts/lapis-camera.py" "$out/bad" "$dtb" "$out/bad.inc" 2>"$out/module.err"; then
    exit 1
fi
grep -q 'ValueError: unrecognized module' "$out/module.err"
test ! -e "$out/bad.inc"
echo 'Wrong CCI route, IFE aperture and unknown CamX input rejected'
