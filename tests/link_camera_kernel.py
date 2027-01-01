# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline development kernel link. Never repack or update the cached kernel."""
import hashlib
from pathlib import Path
import re
import runpy
import shlex
import shutil
import subprocess
import sys

base = Path("build/tb520fu-dev").resolve()
tree = base / "dual/tb520fu/macos-27.3-26C5035r/tb520fu_macos/tree"
j = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
out = Path(sys.argv[1]).resolve()
if not out.is_relative_to(base) or not (out / "CameraService.o").is_file():
    raise SystemExit("Supply the output of build_camera_objects.py")
dest = out / "link"
dest.mkdir()
kernel = dest / "kernel.camera.noctf"
otg = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/build-tb520fu-otg.py"))


def output(*args):
    return subprocess.check_output(args, text=True).splitlines()


def stage(name):
    src = out / name
    if name.endswith(".late.o"):
        unit = name.removesuffix(".late.o")
        otg["defer_constructor"](out / (unit+".o"), dest / name, "__GLOBAL__sub_I_"+unit+".cpp")
    else:
        shutil.copyfile(src, dest / name)
    if name != "NativeLegacyDisplay.late.o":
        otg["relocate_text_rodata"](dest / name)
    return dest / name


# Preserve the cached target's kernel-only flags (not the static KC flags).
flags = shlex.split((j / ".LDFLAGS").read_text().strip("\0\n"))[1:]
args = [base.parent / "linux-mach-o/apple-ld64/bin/aarch64-apple-darwin-ld",
        "-platform_version", "ios", "27.0", "27.0", "-o", kernel]
for arg in flags:
    if arg.startswith("-Wl,"):
        args.extend(arg.split(",")[1:])
    elif arg not in ("-nostdlib", "-fapple-kext", "-miphoneos-version-min=27.0", "-DXNU_TARGET_OS_OSX"):
        args.append(arg)
if "-kernel" not in args or "-add_split_seg_info" not in args:
    raise SystemExit("Unexpected XNU link profile")
args.extend(["-filelist", j / "link.filelist", j / "lastkerneldataconst.o",
             j / "lastkernelconstructor.o", j / "version.o"])
for unit in ("CameraService.late", "BoardServices", "ServiceOwner", "Session", "BoardIo",
             "Controller", "FrameDomain", "Hardware", "Sensor", "XnuMachine"):
    args.append(stage(unit+".o"))

cam_imports = output("llvm-nm", "-ju", out / "CameraService.o")
probe = "__Z15lapisProbeReadyv" in cam_imports
uvc = "_tb520fu_cam_uvc_boot" in cam_imports
if probe:
    for unit in ("ProbeDiagnostic.o", "ProbeSysctl.o"):
        args.append(stage(unit))
if uvc:
    for unit in ("Tb520fuVirtualUvc.late.o", "Tb520fuStream.o", "Tb520fuUvcSysctl.o",
                 "uvc-bindings.o", "uvc-addresses.o"):
        args.append(stage(unit))

# Use each common implementation once, replacing members of private copies.
replace = set(("NativeLegacyDisplay.late Macos27Services LapisVblank LapisRefresh Backlight Tb520fuAudio Tb520fuSensors "
               "Tb520fuOtg.late CdcXnu Wifi Tb520fuIrisVideo Tb710fuA750Driver Sm8550AppsSmmu "
               "ArmSmmu4K ArmSmmu4KProgram ArmSmmu4KContext QcomRpmh").split())
isolated = sys.argv[2:] == ["--isolated"]
if sys.argv[2:] and not (isolated and probe):
    raise SystemExit("Only --isolated on a probe build is supported")
if (out / "isolation").exists() != isolated:
    raise SystemExit("Storage staging and --isolated must agree")
if isolated:
    replace.update(("NativeUfs.late", "NativeRamBlock.late"))
archives = next(j.glob("*.link/*.linkarchives"))
for arg in shlex.split(archives.read_text()):
    if not arg.startswith("-Wl,-force_load,"):
        args.append(arg)
        continue
    lib = Path(arg.split(",")[2])
    members = set(output("llvm-ar", "t", lib))
    names = sorted(unit for unit in replace if unit+".o" in members)
    if names:
        copy = dest / lib.name
        shutil.copyfile(lib, copy)
        subprocess.run(["llvm-ar", "--format=darwin", "rcs", copy,
                        *(stage(n+".o") for n in names)], check=True)
        replace.difference_update(names)
        lib = copy
    args.extend(["-force_load", lib])
if replace:
    raise SystemExit(f"Unmatched archive members: {replace}")
subprocess.run(args, check=True)
info = output("file", kernel)[0]
symbols = set(output("llvm-nm", "-jU", kernel))
for sym in ("_lapis_camera_register", "__GLOBAL__sub_I_CameraService.cpp",
            "_lapis_camera_reserved_bank", "_native_tb520fu_services_start",
            "_lapis_camera_writer_enter", "_lapis_camera_scanout_ready", "_lapis_panel_edge", "_lapis_gpu_mx_plus_one", "_lapis_iris_arc_pair"):
    if sym not in symbols:
        raise SystemExit("Missing "+sym)
all_symbols = set(output("llvm-nm", "-j", kernel))
for sym in ("_lapis_probe_request", "___startup_SYSCTL_entry_sysctl__hw__tb520fu_camera_status",
            "___startup_SYSCTL_entry_sysctl__kern__tb520fu_camera_probe"):
    if (sym in all_symbols) != probe:
        raise SystemExit("Camera diagnostic link mismatch: "+sym)
if isolated:
    if not any("lapis_diag3Cow2io" in name for name in all_symbols):
        raise SystemExit("Missing diagnostic RAM overlay")
    if any("native_ufs_store_" in name for name in output("llvm-nm", "-ju", out / "NativeRamBlock.o")):
        raise SystemExit("RAM driver still references persistent storage")
    dis = "\n".join(output("llvm-objdump", "-d", "--no-show-raw-insn", kernel))
    for fn in ("store_mode", "store_write", "store_write_cached", "store_sync", "log_write",
               "export_write", "rpmb_scsi", "rpmb_info", "rpmb_transfer"):
        value = "-0x1" if fn.startswith("rpmb") else "0x0"
        if not re.search(r"<_native_ufs_" + fn + r">:\n[^\n]*\bmov\s+w0, #" + value +
                         r"\s*;[^\n]*\n[^\n]*\bret\b", dis):
            raise SystemExit("Unexpected UFS entry: " + fn)
    print("COW linked, no RAM store references, nine UFS stubs verified")
print("Probe diagnostic:", probe, "Virtual UVC:", uvc)
if "arm64e" not in info or "NOUNDEFS" not in info or output("llvm-nm", "-ju", kernel):
    raise SystemExit("Invalid kernel link")
print(info)
print("SHA-256", hashlib.sha256(kernel.read_bytes()).hexdigest())
if isolated:
    (dest / "isolated.sha256").write_text(hashlib.sha256(kernel.read_bytes()).hexdigest()+"\n")
