# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile just the camera objects using the dev XNU build record. No relink."""
import json
from pathlib import Path
import runpy
import subprocess
import sys

dev = Path(__file__).resolve().parents[1]
base = Path("build/tb520fu-dev").resolve()
out = Path(sys.argv[1]).resolve()
if not out.is_relative_to(base) or not (out / "LapisTables.inc").is_file():
    raise SystemExit("Pass a check_camera.sh output directory under build/tb520fu-dev")
tree = base / "dual/tb520fu/macos-27.3-26C5035r/tb520fu_macos/tree"
helper = runpy.run_path(str(dev / "scripts/build-tb520fu-gop-display.py"))
record = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
cpp = json.loads(record.read_text().strip().rstrip(","))
includes = [out, dev / "package", tree / "build/storage-abi/include",
            tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
for name in ("Sensor", "Controller", "BoardIo"):
    source = dev / "package/Tb520fuCamera" / (name + ".cpp")
    obj = out / (name + ".o")
    cmd = helper["compile_command"](cpp, source, obj, includes,
                                    ["-include", str(tree / "build/tb520fu-gop-display/macos-target.h")])
    subprocess.run(cmd, cwd=cpp["directory"], check=True)
    print(subprocess.check_output(["file", str(obj)], text=True).strip())
