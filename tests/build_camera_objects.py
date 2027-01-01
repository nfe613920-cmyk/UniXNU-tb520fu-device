# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the camera and peer objects using the dev XNU build record. No relink."""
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
flags = set(sys.argv[2:])
if not flags <= {"--probe", "--uvc"}:
    raise SystemExit("Only --probe and --uvc supported")
probe = "--probe" in flags
uvc = "--uvc" in flags
diag = (["-DLAPIS_CAMERA_DIAGNOSTIC"] if probe else []) + (["-DLAPIS_CAMERA_UVC"] if uvc else [])
objects = []
for name in ("CameraService", "Sensor", "Controller", "BoardIo", "Hardware", "FrameDomain", "XnuMachine", "ServiceOwner", "BoardServices", "Session") + (("ProbeDiagnostic",) if probe else ()):
    source = dev / "package/Tb520fuCamera" / (name + ".cpp")
    obj = out / (name + ".o")
    cmd = helper["compile_command"](cpp, source, obj, includes,
                                    ["-include", str(tree / "build/tb520fu-gop-display/macos-target.h"), *diag])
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

if probe:
    obj = out / "ProbeSysctl.o"
    bsd = json.loads((record.parents[2] / "bsd/DEVELOPMENT/bsd_init.o.json").read_text().strip().rstrip(","))
    cmd = helper["compile_command"](bsd, dev / "package/Tb520fuCamera/ProbeSysctl.c", obj,
                                    [*includes, tree / ".cache/xnu-work/bsd"], diag)
    subprocess.run(cmd, cwd=bsd["directory"], check=True)
    objects.append(obj)
if uvc:
    bsd = json.loads((record.parents[2] / "bsd/DEVELOPMENT/bsd_init.o.json").read_text().strip().rstrip(","))
    uvc_mod = runpy.run_path(str(dev / "scripts/build-tb520fu-camera-uvc.py"))
    objects.extend(uvc_mod["build_uvc_objects"](dev, tree, out, cpp, bsd, includes))
camera = objects.copy()
# Recompile every consumer touched by the boot-lifetime reservation and
# display/vote observations. Never reuse those archives as a link test.
pkg = dev / "package"
build = tree / "build"
framework = dev.parent / "dev"
stage = build / "tb520fu-iris/qcom-iris-src"
extra_includes = [
    pkg / "Tb520fuAudio", pkg / "Tb520fuA750", build / "tb520fu-macos27-services",
    tree / ".cache/xnu-work/bsd", stage / "include", stage / "kernel", stage / "shim",
    pkg / "Tb520fuIris/linux-iris", framework / "kits/AdrenoFirmware",
    framework / "kits/AdrenoPM4", framework / "drivers/Adreno740", build / "tb520fu-a750",
    framework / "drivers/ArmCpu",
]
for name in ("Macos27Services.cpp", "LapisVblank.cpp", "LapisRefresh.cpp", "Tb520fuBacklight/Backlight.cpp",
             "Tb520fuAudio/Tb520fuAudio.cpp", "Tb520fuSensors/Tb520fuSensors.cpp",
             "Tb520fuOtg/Tb520fuOtg.cpp", "Tb520fuUsbCdc/CdcXnu.c", "Tb520fuWifi/Wifi.cpp",
             "Tb520fuIris/Tb520fuIrisVideo.cpp", "Tb520fuA750/Tb710fuA750Driver.cpp"):
    source = pkg / name
    obj = out / (source.stem + ".o")
    rec = c if source.suffix == ".c" else cpp
    extra = []
    if name.startswith(("Macos27", "Lapis", "Tb520fuBacklight", "Tb520fuAudio", "Tb520fuWifi")):
        extra = ["-include", str(build / "tb520fu-gop-display/macos-target.h")]
    if name == "Macos27Services.cpp":
        extra.append("-DLAPIS_CAMERA_INVENTORY")
    cmd = helper["compile_command"](rec, source, obj, [source.parent, *includes, *extra_includes], extra)
    subprocess.run(cmd, cwd=rec["directory"], check=True)
    objects.append(obj)

# Rebuild the actual writer, not just the vblank observation side.
gop = tree / "drivers/GopFramebuffer"
source = out / "NativeLegacyDisplay.cpp"
display_text = helper["transform_display"]((gop / source.name).read_text(), camera=True)
if probe and not uvc:
    # Force the existing copy path only in the linear-GOP probe diagnostic kernel.
    anchor = 'unsigned mode=2;PE_parse_boot_argn("dpu-scanout",&mode,sizeof(mode));'
    if display_text.count(anchor) != 2:
        raise SystemExit("Unexpected direct scanout selection")
    display_text = display_text.replace(anchor, "unsigned mode=1;")
source.write_text(display_text)
obj = out / "NativeLegacyDisplay.o"
display = build / "tb520fu-gop-display"
cmd = helper["compile_command"](cpp, source, obj, [display, gop, *includes],
                                ["-include", str(display / "macos-target.h"), "-DNATIVE_LEGACY_MACOS=1"])
subprocess.run(cmd, cwd=cpp["directory"], check=True)
objects.append(obj)
imports = subprocess.check_output(["llvm-nm", "-ju", obj], text=True).splitlines()
for hook in ("_lapis_camera_writer_enter", "_lapis_camera_writer_leave", "_lapis_camera_scanout_ready"):
    if hook not in imports:
        raise SystemExit("Display missing camera hook: "+hook)
for obj in objects:
    info = subprocess.check_output(["file", str(obj)], text=True).strip()
    if "Mach-O 64-bit arm64e" not in info:
        raise SystemExit(info)
    print(info)

# Check the camera's internal C/C++ ABI. XNU and other board services remain external.
def symbols(options):
    return set(subprocess.check_output(["llvm-nm", options, *objects], text=True).splitlines())

refs = {name for name in subprocess.check_output(["llvm-nm", "-ju", *camera], text=True).splitlines()
        if "lapis_camera" in name or name.startswith(("_lapis_panel_", "_lapis_gpu_", "_lapis_iris_", "_lapis_usb_ldoi3_")) or
        name.startswith(("_ArmSmmu4K", "_sm8550_apps_smmu_", "_qcom_"))}
missing = refs - symbols("-jgU")
if not refs or missing:
    raise SystemExit(f"Camera symbol check failed: {sorted(missing)}")
asm = subprocess.check_output(["llvm-objdump", "-d", out / "XnuMachine.o"], text=True)
for insn in (r"dc\s+civac,", r"dc\s+ivac,", r"dsb\s+sy"):
    if not re.search(insn, asm):
        raise SystemExit(f"Missing cache maintenance or barrier: {insn}")
print(f"{len(refs)} internal references resolved; CIVAC, IVAC and DSB present")
detail = subprocess.check_output(["llvm-objdump", "-d", "--demangle", out / "XnuMachine.o"], text=True)
for suffix, op in (("long long*)", "ldr"), ("long long)", "str")):
    bodies = [block for block in detail.split("\n\n") if "XnuMachine::registers(" in block
              and suffix + ">:" in block]
    if len(bodies) != 1 or not re.search(r"\b"+op+r"\s+x\d+,\s*\[x\d+, w\d+, uxtw\]", bodies[0]):
        raise SystemExit("Missing aligned TTBR operation: "+op)
calls = subprocess.check_output(["llvm-objdump", "-r", out / "Macos27Services.o"], text=True)
for name in ("__GLOBAL__sub_I_CameraService.cpp", "_lapis_camera_register"):
    if not re.search(r"ARM64_RELOC_BRANCH26\s+" + re.escape(name) + r"$", calls, re.M):
        raise SystemExit("Missing camera bootstrap call: "+name)
print("TTBR 64-bit load/store and both camera registration calls present")
