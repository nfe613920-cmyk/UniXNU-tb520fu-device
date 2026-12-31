# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build private B-186 objects against the existing dev kernel records only."""
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import sys

dev = Path(__file__).resolve().parents[1]
base = Path("build/tb520fu-dev").resolve()
tree = base / "dual/tb520fu/macos-27.3-26C5035r/tb520fu_macos/tree"
out = Path(sys.argv[1]).resolve()
if not out.is_relative_to(base) or not (out / "ProbeSysctl.o").is_file():
    raise SystemExit("Require dev --probe build")
helper = runpy.run_path(str(dev / "scripts/build-tb520fu-source-storage.py"))
stage = out / "isolation"
if stage.exists():
    raise SystemExit("Use a fresh output directory")
helper["stage_ufs"](tree / "refer/ShengUfsPort", stage, [dev / p for p in helper["UFS_PATCHES"]])
ram = tree / "drivers/RamBlock"


def pinned(path, digest):
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != digest:
        raise SystemExit(f"Re-audit {path} before staging")
    return raw.decode()


def splice(s, start, end, value):
    i = s.index(start)
    return s[:i] + value + s[s.index(end, i):]


inc = '#include "DiagnosticStorage/Isolation.h"\n'
# Disable both legacy raw doorbells. Restrict the pooled path at hostIssue,
# before DMA preparation, independently of all higher-level boot options.
u = pinned(stage / "NativeUfs.cpp", "a0494af73c7b4b40161fe9b95b2ca1d7d79f3879bf13fd88643472d025449cf6")
u = u.replace('write32 (hc, 0x58, 1);          // ring slot 0', 'return { 15, 255, 255, 0, 0, 0 };')
u = u.replace('write32 (hc, 0x58, 1);', 'return 15;')
u = u.replace('hostConfigureWriteBooster ();', '(void)hostConfigureWriteBooster;')
for name in ["storeMode", "logMode"]:
    sig = f"static unsigned {name} (void)\n{{"
    u = splice(u, sig, "\n}", sig + "\n  return 0;")
for name, fn in [("scsi", "Scsi"), ("transfer", "Transfer"), ("info", "Info")]:
    sig = 'extern "C" int native_ufs_rpmb_' + name
    i = u.index("\n{", u.index(sig))
    u = u[:i] + '\n{\n  (void)hostRpmb' + fn + ';\n  return -1;' + u[u.index("\n}", i):]
u = u.replace('gRootPartitionName = "userdata"', 'gRootPartitionName = "macos"')
u = u.replace('gDataPartitionName = nullptr', 'gDataPartitionName = "macos_data"')
u = splice(u, '  static char rootPartition[32];', '  native_ufs_probe_requested', """
  char root[32] = {}, data[32] = {};
  if (probe || !PE_parse_boot_arg_str ("tb520fu-root-partition", root, sizeof root) ||
      !PE_parse_boot_arg_str ("tb520fu-data-partition", data, sizeof data) ||
      strcmp (root, "macos") || strcmp (data, "macos_data")) return false;
""")
(stage / "NativeUfs.cpp").write_text(inc + u)
h = pinned(stage / "RootCommands.h", "67f4f42f342c0c91bfc51f97ec03fba6bb38b5e812564578c64e1da06dcb5601")
h = h.replace("  if (prds > kMaxPrds", """  if (!lapis_diag::allowed(slot.ucd, direction, dataBytes)) return kIOReturnNotPermitted;
  if (prds > kMaxPrds""", 1)
(stage / "RootCommands.h").write_text(h)

r = pinned(ram / "NativeRamBlock.cpp", "ff0d0beb7d01d66326e68b4f32603de5982b4f1f74d2ae3d00e6d92976424280")
r = r.replace("  SeedDisk big", "  lapis_diag::Cow cow = {};\n  SeedDisk big")
r = r.replace("  if(packedInput){", "  if (!packedInput) return false;\n  if(packedInput){")
r = r.replace("  capacity = logical / 512;", """  if (!isBig || logical != lapis_diag::Cow::size) return false;
  capacity = logical / 512;""")
r = r.replace("      ram->attachStore();", "      // No persistent Data attachment in the diagnostic kernel.")
r = splice(r, "  if (direct) {\n    ++inflight;", "  uint64_t actual;bool noMemory", "")
r = splice(r, "// A direct-mode request,", "void NativeRamBlock::stop(", "")
r = splice(r, "    // Write through: every", "  }\n  IOReturn doSynchronize(", """    IOLockLock(gate);
    IOReturn status = online && !cow.exhausted ? kIOReturnSuccess : kIOReturnIOError;
    IOLockUnlock(gate);
    return status;
""")
r = r.replace("    if (bitLock && flushMutex && flushRw) flushStore(false);", "")
r = splice(r, "  if(isBig && !direct)", "    bool write=buffer", """
  {
    struct Operations {
      IOMemoryDescriptor *buffer;
      void *zeroed(unsigned n) { return IOMallocZero(n); }
      uint64_t read(uint64_t at,void *p,uint64_t n){return buffer->readBytes(at,p,n);}
      uint64_t copy(uint64_t at,const void *p,uint64_t n){return buffer->writeBytes(at,p,n);}
    } ops={buffer};
""")
r = splice(r, "    {\n    actual=ramSparseIO", "  IOReturn status = actual", """    actual = cow.io(big, write, block * 512, bytes, ops);
    noMemory = write && cow.exhausted;
    __atomic_fetch_add(write ? &native_ram_block_writes : &native_ram_block_reads, 1, __ATOMIC_RELAXED);
    native_ram_block_resident_bytes = big.resident + cow.used;
  }
""")
r = r.replace("  if (isBig) {\n    for", """  struct Release {
    void release(void *p, unsigned n) { IOFree(p, n); }
  } releasePages;
  cow.clear(releasePages);
  if (isBig) {
    for""")
if any(k not in r for k in ("cow.clear(", "cow.io(", "logical != lapis_diag::Cow::size")):
    raise SystemExit("RAM integration incomplete")
(stage / "NativeRamBlock.cpp").write_text(inc + r)
storage = tree / "build/tb520fu-source-storage"
rec = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
cpp = json.loads(rec.read_text().strip().rstrip(","))
includes = [dev / "package", storage, storage / "headers/include", tree / "kits/VerifiedRoot/include",
            tree / "drivers/VirtioMmioBlock", tree / ".cache/xnu-work/osfmk", ram]
flags = ["-DNATIVE_UFS_SOURCE_API=1", "-DNATIVE_VERIFIED_BLOCK=1", "-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1",
         "-DNATIVE_VERIFIED_POLICY_HANDOFF=1", "-include", str(storage / "macos-target.h")]
for unit in ["NativeUfs", "NativeRamBlock"]:
    cmd = helper["compile_command"](cpp, stage / (unit+".cpp"), out / (unit+".o"), includes, flags)
    subprocess.run(cmd, cwd=cpp["directory"], check=True)
