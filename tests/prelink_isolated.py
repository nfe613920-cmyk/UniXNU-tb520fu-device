# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Reuse the dev 26C5035r closure with a verified isolated kernel."""
from pathlib import Path
import hashlib
import shlex
import subprocess
import sys

base = Path("build/tb520fu-dev").resolve()
link = Path(sys.argv[1]).resolve() / "link"
src = link / "kernel.camera.noctf"
if not link.resolve().is_relative_to(base) or hashlib.sha256(src.read_bytes()).hexdigest() != (
        link / "isolated.sha256").read_text().strip():
    raise SystemExit("Need an isolated dev link")
dual = base / "dual"
tool = dual / "tb520fu/macos-27.3-26C5035r/tb520fu_macos/tree/kits/XnuPrelink/emit_prelink.py"
args = shlex.split(next(line for line in (dual / "kernel.log").read_text().splitlines()
                        if "emit_prelink.py --kernel" in line))
if args[:4] != ["+", "python3", str(tool), "--kernel"] or args[-2] != "--output":
    raise SystemExit("Unexpected prelink record")
dest = link / "diagnostic"
dest.mkdir()
subprocess.run([sys.executable, "-B", tool, "--kernel", src, *args[5:-2],
                "--output", dest / "kernel.macho"], check=True)
