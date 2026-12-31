# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Produce a data-only delta. Exercise addition and rollback on a private FAT copy."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import tomllib
import zipfile

dev = Path(__file__).resolve().parents[1]
base = Path("build/tb520fu-dev").resolve()
link = (Path(sys.argv[1]) / "link").resolve()
esp = base.parent / "B148-full/macos_esp.fat"
payload = base / "dual/tb520fu/macos-27.3-26C5035r/tb520fu_macos/payload/payload.img"
prefix = "::/EFI/UniXNU/"
config = "unixnu.toml"
folder = "add/EFI/UniXNU/B186/"
name = "kernel.macho"


def require(ok, why):
    if not ok:
        raise SystemExit(why)


def sha(blob):
    return hashlib.sha256(blob).hexdigest()


def read(image, path):
    return subprocess.check_output(["mtype", "-i", image, prefix + path])


def sums(files):
    return "".join(f"{sha(data)}  {key}\n" for key, data in sorted(files.items())).encode()


def menu(old, source):
    args = tomllib.loads(source.decode())["entry"][0]["args"].split()
    args = ["tb520fu-root-partition=macos", "tb520fu-data-partition=macos_data"] + [
        {"data-persist=2": "data-persist=0", "dpu-scanout=2": "dpu-scanout=1"}.get(a, a)
        for a in args if a not in ("offline-legacy-validate=1", "offline-legacy-pm=1")]
    line = " ".join(args)
    require(len(line.encode("ascii")) <= 1000 and len({a.split("=")[0] for a in args}) == len(args)
            and {"data-persist=0", "native-ufs-root=1", "dpu-scanout=1", "vsync=120", "vsync-fixed=1",
                 "tb710fu-cdc=1"} <= set(args)
            and not any(a.startswith(("log=", "log-reserve=", "data-reset=")) for a in args), "Unsafe args")
    new = old + f"""
[[entry]]
id = "b186"
title = "B186 Camera Diagnostic (RAM)"
type = "xnu"
path = "B186/kernel.macho"
initrd = "B186/scratch-data.img"
confirm = "Start volatile camera diagnostic?"
args = "{line}"
""".encode()
    parsed = tomllib.loads(new.decode())
    require(parsed["boot"] == {"default": "android", "timeout": 10} and
            len(parsed["entry"]) == 7 and parsed["entry"].pop()["args"] == line and
            parsed == tomllib.loads(old.decode()), "Menu changed")
    return new


def rehearse(archive, originals, files):
    with tempfile.TemporaryDirectory(dir=link) as td, zipfile.ZipFile(archive) as z:
        tmp = Path(td)
        image = tmp / "esp.fat"
        shutil.copyfile(esp, image)
        require(z.testzip() is None and set(z.namelist()) == set(files), "ZIP")
        for key, blob in files.items():
            require(z.read(key) == blob, key)

        def put(src, dst):
            item = tmp / "item"
            item.write_bytes(z.read(src))
            subprocess.run(["mcopy", "-o", "-i", image, item, prefix+dst], check=True)
            require(read(image, dst) == files[src], dst)

        subprocess.run(["mmd", "-i", image, prefix+"B186"], check=True)
        added = [n for n in files if n.startswith(folder)]
        require(len(added) == 6, "Incomplete payload")
        for n in added:
            put(n, "B186/" + Path(n).name)
        require(read(image, config) == originals[config], "Premature menu change")
        put("menu/"+config, config)
        for n in added:
            require(read(image, "B186/"+Path(n).name) == files[n], n)
        for n in originals:
            if n != config:
                require(read(image, n) == originals[n], n)
        put("restore/"+config, config)
        for n in added:
            subprocess.run(["mdel", "-i", image, prefix+"B186/"+Path(n).name], check=True)
        subprocess.run(["mrd", "-i", image, prefix+"B186"], check=True)
        for n, data in originals.items():
            require(read(image, n) == data, n)
        require(b"B186" not in subprocess.check_output(["mdir", "-i", image, prefix]), "Residual directory")


require(link.is_relative_to(base), "dev build only")
require(sha(esp.read_bytes()) == "6ee685bb79e1404be1eeb22f30f799d8dcf8035c4dc2b2a60cfd7695219b0c5b", "ESP drift")
require(sha(payload.read_bytes()) == "002402d680547933cb09ca0e0590280769bd7887d68b5c18f219a53e48bef71d", "Payload drift")
kernel = (link / "diagnostic" / name).read_bytes()
report = json.loads((link / "diagnostic/kernel.json").read_text())
require(report["inputs"]["native_sha256"] == (link / "isolated.sha256").read_text().strip() ==
        sha((link / "kernel.camera.noctf").read_bytes()) and report["mapping_complete"] and
        not report["missing"] and not report["stubbed"] and not report["allow_missing"] and
        report["candidate_sha256"] == sha(kernel) and len(kernel) < (256 << 20), "Prelink")
old = read(esp, config)
orig = {config: old, "LapisReboot.efi": read(esp, "LapisReboot.efi"), "Payloads/"+name: read(esp, "Payloads/"+name)}
files = {folder+name: kernel, "menu/"+config: menu(old, read(payload, config)), "restore/"+config: old,
         "RECOVERY.md": (dev / "package/DiagnosticStorage/RECOVERY.md").read_bytes()}
for n in [name+s for s in (".adt", ".trustcache", ".gpuaddon", ".vroot")] + ["scratch-data.img"]:
    orig["Payloads/"+n] = read(esp, "Payloads/"+n)
    files[folder+n] = read(payload, "Payloads/"+n)
    if n != name+".adt":
        require(files[folder+n] == orig["Payloads/"+n], n)
require(b"PackedRAMDisk" in files[folder+name+".adt"], "Missing seed node")
files["BASE.sha256"] = sums(orig)
files["SHA256SUMS"] = sums(files)
target = link / "B186-menu.zip"
with zipfile.ZipFile(target, "x") as z:
    for key, data in sorted(files.items()):
        z.writestr(zipfile.ZipInfo(key), data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)
rehearse(target, orig, files)
print("Seven entries, six files, baseline and rollback verified")
print(sha(kernel), name)
print(sha(target.read_bytes()), target.name)
