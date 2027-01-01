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
python3 -B "$dev/tests/check_camera_phy.py"
python3 -B "$dev/tests/check_camera_smmu.py"
python3 -B "$dev/scripts/lapis-camera.py" "$vendor" "$dtb" "$out/LapisTables.inc"
flags=(-std=c++17 -DLAPIS_CAMERA_TEST -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -no-pie -fno-sanitize-recover=all -I"$out")
for name in uvc_enumeration scanout camera camera_drain camera_isp camera_cci camera_rails camera_controller; do
    inputs=("$dev/tests/test_$name.cpp")
    if [[ $name == camera ]]; then inputs+=("$src/Sensor.cpp"); fi
    if [[ $name == camera_controller ]]; then inputs+=("$src/Sensor.cpp" "$src/Controller.cpp"); fi
    g++ "${flags[@]}" "${inputs[@]}" -o "$out/$name"
    "$out/$name"
done
kit=${TB520FU_FRAMEWORK:-$dev/../dev}/kits/ArmSmmu4K
# Empty headers are isolated to this host executable. The real arm64e
# compilation never searches the stand-in include directory.
mkdir -p "$out/mock/IOKit"
touch "$out/mock/IOKit/IOService.h" "$out/mock/IOKit/IOLib.h"
g++ "${flags[@]}" -I"$kit" -I"$out/mock" "$dev/tests/test_camera_inventory.cpp" -o "$out/inventory"
"$out/inventory" >"$out/inventory.log"
tail -1 "$out/inventory.log"
objects=()
for unit in "$kit"/ArmSmmu4K{,Context,Program}.c "$src"/../{Tb520fuIris/Sm8550AppsSmmu,Tb520fuA750/QcomRpmh}.c; do
    obj="$out/$(basename "$unit" .c).host.o"
    gcc -std=c11 "${flags[@]:1}" -c "$unit" -o "$obj"
    objects+=("$obj")
done
# The camera and Iris share the stream picker. Verify the non-camera path too.
g++ "${flags[@]}" -I"$src/../Tb520fuIris" "$dev/tests/test_iris_smmu.cpp" "$out/Sm8550AppsSmmu.host.o" -o "$out/iris_smmu"
"$out/iris_smmu"
g++ "${flags[@]}" -I"$kit" "$dev/tests/test_camera_hardware.cpp" \
    "$src"/{Hardware,FrameDomain,Sensor,Controller,ServiceOwner,BoardServices}.cpp "${objects[@]}" -o "$out/camera_hardware"
"$out/camera_hardware"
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
cp "$dtb" "$out/bad-smmu.dtb"
fdtput -t x "$out/bad-smmu.dtb" /soc/qcom,cam_smmu/msm_cam_smmu_ife iommus 51 800 0
if python3 -B "$dev/scripts/lapis-camera.py" "$vendor" "$out/bad-smmu.dtb" "$out/bad.inc" 2>"$out/smmu.err"; then
    exit 1
fi
grep -q 'ValueError: IFE streams' "$out/smmu.err"
cp "$dtb" "$out/bad-irq.dtb"
read -ra irqs <<< "$(fdtget -t u "$dtb" /soc/apps-smmu@15000000 interrupts)"
irqs[217]=0
fdtput -t u "$out/bad-irq.dtb" /soc/apps-smmu@15000000 interrupts "${irqs[@]}"
if python3 -B "$dev/scripts/lapis-camera.py" "$vendor" "$out/bad-irq.dtb" "$out/bad.inc" 2>"$out/irq.err"; then
    exit 1
fi
grep -q 'ValueError: SMMU bank interrupt mismatch' "$out/irq.err"
for case in mm0 crm csid2 ife2 gdsc ldoi2 mode load rails handoff channel tbu peer cci2 sfe extra; do
    bad="$out/bad-$case.dtb"
    cp "$dtb" "$bad"
    case "$case" in
        crm) fdtput -t u "$bad" /soc/crm@add7000 interrupts 0 122 1
             reason="IFE2 CRM" ;;
        csid2) fdtput -t x "$bad" /soc/qcom,csid2@acbb000 reg acbb000 d00 acb6000 1000
               reason="IFE2 receiver windows" ;;
        ife2) fdtput -t u "$bad" /soc/qcom,ife2@ac80000 clock-rates 400000000
              reason="IFE2 clocks" ;;
        gdsc) fdtput -t x "$bad" /soc/qcom,ife2@ac80000 ife2-supply e9
              reason="IFE2 GDSC" ;;
        mode) fdtput -t u "$bad" /soc/rsc@17a00000/drv@2/rpmh-regulator-ldoi2 qcom,mode-threshold-currents 0 33000
              reason="LDOI2 mode policy" ;;
        load) fdtput -t u "$bad" /soc/qcom,csiphy1@ace6000 rgltr-load-current 0 18000 32000
              reason="LDOI2 PHY load" ;;
        rails) fdtput -t s "$bad" /soc/qcom,csiphy4@acec000 regulator-names gdscr csi-vdd-0p9 csi-vdd-1p2
               reason="LDOI2 PHY load" ;;
        peer) fdtput -t u "$bad" /soc/qcom,csiphy5@acee000 interrupts 0 90 1
              reason="Titan peer interrupt mismatch" ;;
        cci2) fdtput -t u "$bad" /soc/qcom,cci2@ac17000 interrupts 0 427 1
              reason="Titan peer interrupt mismatch" ;;
        sfe) fdtput -t u "$bad" /soc/qcom,sfe2@acae000 interrupts 0 430 1
             reason="Titan peer interrupt mismatch" ;;
        extra) fdtput -t x "$bad" /soc unexpected-supply 3aa
               reason="LDOI2 consumer set" ;;
        channel) fdtput -t u "$bad" /soc/rsc@17a00000/drv@2/channel@0 qcom,tcs-config 2 2 0 2 1 2 3 0 4 1
                 reason="APSS TCS2 active channel" ;;
        tbu) fdtput -t x "$bad" /soc/apps-smmu@15000000/cam_hf_qtb@17d2000 qcom,stream-id-range 840 400
             reason="Camera TBU and secure proxy" ;;
        mm0) fdtput -t x "$bad" /soc/interconnect@1780000 qcom,bcm-voters 28 25 29 2a 2b
             reason="MM0 voter routing" ;;
        ldoi2) fdtput -t u "$bad" /soc/rsc@17a00000/drv@2/rpmh-regulator-ldoi2/regulator-pm-v8-l2 qcom,init-voltage 912000
               reason="LDOI2 constraints" ;;
        handoff) fdtput -t x "$bad" /soc/apps-smmu@15000000 qcom,handoff-smrs 800 20
                 reason="SMMU handoff" ;;
    esac
    if python3 -B "$dev/scripts/lapis-camera.py" "$vendor" "$bad" "$out/bad.inc" 2>"$out/$case.err"; then
        exit 1
    fi
    grep -q "ValueError: $reason" "$out/$case.err"
done
echo 'Wrong TCS2 channel, MM0 owner, LDOI2 voltage/mode/load/order, camera TBU and SMMU handoff rejected'
mkdir "$out/bad"
touch "$out/bad/com.qti.sensormodule.lapis_lce_gc13a0_main.bin"
if python3 -B "$dev/scripts/lapis-camera.py" "$out/bad" "$dtb" "$out/bad.inc" 2>"$out/module.err"; then
    exit 1
fi
grep -q 'ValueError: unrecognized module' "$out/module.err"
test ! -e "$out/bad.inc"
echo 'Wrong CCI route, IFE aperture, stream mask, bank IRQ and unknown CamX input rejected'
