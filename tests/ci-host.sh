#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
export PYTHONPYCACHEPREFIX="$out/pycache"
export TB520FU_TARGET="${TB520FU_TARGET:-$(git branch --show-current)}"

echo "Checking board inputs for $TB520FU_TARGET"
python3 -m compileall -q scripts tests
while IFS= read -r -d '' script; do bash -n "$script"; done < <(find . -name '*.sh' -type f -print0)
dtc -I dts -O dtb -o "$out/tb520fu.dtb" dts/tb520fu.dts
python3 -B tests/ci-board.py
python3 -B -m unittest discover -s tests -p 'test_*.py' -v

flags=(-O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie)
run_test() {
    local name=$1
    shift
    echo "Building and running $name"
    "$@" "${flags[@]}" -o "$out/$name"
    "$out/$name"
}

for name in battery display_timing backlight_spec; do
    run_test "$name" gcc -std=c11 "tests/test_$name.c"
done
run_test touch gcc -std=c11 tests/test_touch.c package/Tb520fuTouch/TouchProtocol.c
bt=package/Tb520fuBluetooth
run_test bluetooth gcc -std=c11 -I"$bt" tests/test_bluetooth.c "$bt"/Tb520fuBluetooth{Clock,Geni,Power,Hci,Qca}.c
cases=(otg_host refresh scanout wifi_dma wifi_scan physical_keys pogo cpu_policy)
if [[ -f scripts/build-tb520fu-cdc-log.py ]]; then cases+=(pm_capabilities typec_sleep); fi
for name in "${cases[@]}"; do
    run_test "$name" g++ -std=c++17 "tests/test_$name.cpp"
done
for name in uvc_enumeration camera_drain camera_isp camera_rails; do
    run_test "$name" g++ -std=c++17 -DLAPIS_CAMERA_TEST "tests/test_$name.cpp"
done
