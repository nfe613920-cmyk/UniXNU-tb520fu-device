# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile just the camera objects using the dev XNU build record. No relink."""
import json
from pathlib import Path
import re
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
includes = [out, dev.parent / "dev/kits/ArmSmmu4K", dev / "package", tree / "build/storage-abi/include",
            tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
objects = []
for name in ("Sensor", "Controller", "BoardIo", "Hardware", "FrameDomain", "XnuMachine", "ServiceOwner", "Session"):
    source = dev / "package/Tb520fuCamera" / (name + ".cpp")
    obj = out / (name + ".o")
    cmd = helper["compile_command"](cpp, source, obj, includes,
                                    ["-include", str(tree / "build/tb520fu-gop-display/macos-target.h")])
    subprocess.run(cmd, cwd=cpp["directory"], check=True)
    objects.append(obj)

# Compile the same C implementations exercised by the host model.
c_record = record.parents[2] / "osfmk/DEVELOPMENT/startup.o.json"
c = json.loads(c_record.read_text().strip().rstrip(","))
kit = dev.parent / "dev/kits/ArmSmmu4K"
for source in [kit / (name + ".c") for name in ("ArmSmmu4K", "ArmSmmu4KContext", "ArmSmmu4KProgram")] + [
        dev / "package/Tb520fuIris/Sm8550AppsSmmu.c", dev / "package/Tb520fuA750/QcomRpmh.c"]:
    obj = out / (source.stem + ".o")
    cmd = helper["compile_command"](c, source, obj, includes, [])
    subprocess.run(cmd, cwd=c["directory"], check=True)
    objects.append(obj)

for obj in objects:
    info = subprocess.check_output(["file", str(obj)], text=True).strip()
    if "Mach-O 64-bit arm64e" not in info:
        raise SystemExit(info)
    print(info)

# Check the camera's internal C/C++ ABI. XNU and other board services remain external.
def symbols(options):
    return set(subprocess.check_output(["llvm-nm", options, *objects], text=True).splitlines())

refs = {name for name in symbols("-ju") if "lapis_camera" in name or
        name.startswith(("_ArmSmmu4K", "_sm8550_apps_smmu_", "_qcom_"))}
missing = refs - symbols("-jgU")
if not refs or missing:
    raise SystemExit(f"Camera symbol check failed: {sorted(missing)}")
asm = subprocess.check_output(["llvm-objdump", "-d", out / "XnuMachine.o"], text=True)
for insn in (r"dc\s+civac,", r"dc\s+ivac,", r"dsb\s+sy"):
    if not re.search(insn, asm):
        raise SystemExit(f"Missing cache maintenance or barrier: {insn}")
print(f"{len(refs)} internal references resolved; CIVAC, IVAC and DSB present")
