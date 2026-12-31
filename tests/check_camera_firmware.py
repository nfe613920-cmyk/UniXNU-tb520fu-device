# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Optional offline cross-check with the ZUXOS image directory from B-161."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys


def check(ok, reason):
    if not ok:
        raise SystemExit(reason)


def image(name, digest):
    data = (Path(sys.argv[1]) / name).read_bytes()
    check(hashlib.sha256(data).hexdigest() == digest, "Unexpected " + name)
    return data


def cells(path, node, prop):
    data = subprocess.check_output(["fdtget", "-t", "u", path, node, prop])
    return [int(x) for x in data.split()]


if len(sys.argv) != 2:
    raise SystemExit("Pass the ZUXOS 1.5.10.186 image directory")
xbl = image("xbl_config.elf", "13a43b802350a6f83745dd379458a654bee888ce35a7223c45c740622ea19558")
aop = image("aop_devcfg.mbn", "89b2c6fb7aea4f8d312572f1e0a970916b7bcc27099ee00e78854bf7cb606568")
cfg = image("devcfg.mbn", "1fb327f3fef7870b5c59b60cd8e9826c114747bb99091d5d068b8a5c4452b9de")
# LOAD file 0x4000 -> VA 0x81c83000. No feedback channel inferred from adjacent strings.
check(struct.unpack_from("<6I", aop, 0x2880) ==
      (0x81c83281, 0, 0x81c83287, 0, 0x81c8328d, 0x81c83293), "AOP LDOI pointers")
check(aop[0x4281:0x429c] == b"ldoi1\0ldoi2\0ldoi3\0vrm.qlnk\0", "AOP LDOI names")
check(b"/ac/xpu\0" in cfg and b"/ac/smmu\0" in cfg, "Access-control nodes")
# Virtual CB numbers and the secure camera S2 domain are not an APSS ACL.
hyp = image("hypvm.mbn", "1cee71516185bc1dbbc27aa84838fa109e6a43ae6149718bf0ece450c5ce81e6")
check(b"SMMU_HYP_VirtualizeCBARWrite: cb virt to phys failed" in hyp and
      b"SMMUSecureModeSwitch: Unable to get S2 domain for Camera Preview" in hyp,
      "SMMU virtualization diagnostics")
# Read only the pinned IORT tree. Do not infer XPU permissions from physical
# spans, IRQ count, names in devcfg or earlier use by a different driver.
pos = 0x13b30
magic, length = struct.unpack_from(">II", xbl, pos)
check(magic == 0xd00dfeed and length == 73258 and pos + length <= len(xbl), "IORT FDT")
node = "/soc/iort/APPS_MMU500_SMMU_APP"
props = ["BaseAddress", "Span", "NumContextInterrupts", "ContextInterrupts"]
args = [arg for prop in props for arg in (node, prop)]
rows = subprocess.check_output(["fdtget", "-t", "u", "-", *args], input=xbl[pos:pos+length])
base, span, count, interrupts = [[int(v) for v in row.split()] for row in rows.splitlines()]
dt = "inputs/tb520fu/device-dump/live.dtb"
smmu = "/soc/apps-smmu@15000000"
check(base == cells(dt, smmu, "reg")[:1] and span == [0x80000], "IORT geometry")
check(count == [96] and len(interrupts) == 96 and
      interrupts == [spi+32 for spi in cells(dt, smmu, "interrupts")[4::3]], "IORT IRQ mismatch")
print("ZUXOS AOP names, devcfg nodes and 96 IORT IRQs verified. No rail or XPU grants inferred.")

# Catalogue only the channels actually described by this lapis DT.
def children(path):
    return subprocess.check_output(["fdtget", "-l", dt, path], text=True).split()


adc = "/soc/qcom,spmi@c42d000/qcom,pmk8550@0/vadc@9000"
channels = {name: cells(dt, adc + "/" + name, "reg")[0] for name in children(adc)}
check(len(channels) == 34 and {k: v for k, v in channels.items() if v >> 8 == 8} ==
      {"pm8550ve_die_temp": 0x803}, "Review PM8550VE ADC feedback sources")
glink = "/soc/qcom,pmic_glink_log"
check(set(children(glink + "/qcom,glink-adc")) ==
      {f"smb1396_{i}_{name}" for i in (1, 2) for name in ("iin", "ichg", "die_temp")},
      "Review GLINK ADC channels")
check(children(glink + "/qcom,pmic_glink_debug/spmi@0") == ["qcom,pm8550b-debug@7"],
      "Review GLINK debug bus")
print("34 VADC and 6 GLINK channels checked. SID 8 exposes die temperature, no named LDOI2 monitor.")


def xbl_props(path, *keys):
    query = [item for key in keys for item in (path, key)]
    return list(map(int, subprocess.check_output(["fdtget", "-t", "u", "-", *query],
                                                input=xbl[pos:pos+length]).split()))


def xbl_children(path):
    return subprocess.check_output(["fdtget", "-l", "-", path], input=xbl[pos:pos+length]).decode().split()


camera = "/soc/iort/NAMEDNODE_Camera"
check(xbl_props(camera, "NumberofMappings", "DeviceMemAddressSize") == [16, 36], "Camera IORT")
root = camera + "/SIDMappings"
targets = {}
for name in xbl_children(root):
    source, num, dest, ref, flags = xbl_props(root + "/" + name, "InputBase", "NumIDs",
                                             "OutputBase", "OutputReference", "Flags")
    check(num == 1 and [ref] == xbl_props(node, "phandle") and flags == 0 and source not in targets,
          "Camera IORT routing")
    targets[source] = dest
# The first packed OutputBase agrees with live.dtb. Do not treat other
# mappings (notably 0x10200808) as camera permissions or extra IFE SIDs.
ife = "/soc/qcom,cam_smmu/msm_cam_smmu_ife"
provider, sid, mask = cells(dt, ife, "iommus")
check(len(targets) == 16 and [provider] == cells(dt, smmu, "phandle") and
      (sid, mask) == (0x800, 0x20) and targets.get(0x3000000) == (mask << 16 | sid),
      "Camera SID and mask cross-check")
boot_adc = "/sw/pmic/adc/vadc/spmi-vadc/vadc_ch_cfg"
sources = [xbl_props(boot_adc + "/" + child, "adc-sid")[0] for child in xbl_children(boot_adc)]
check(sorted(sources) == [1] + [7]*16, "Review boot ADC sources")
print("16 XBL camera mappings, 36-bit address size and IFE 0x800/0x20 verified. Boot ADC uses SID 1/7.")
debug = "/soc/qcom,spmi-debug@10b14000"
check(cells(dt, debug, "qcom,fuse-enable-bit") == [18] and
      cells(dt, debug + "/qcom,pm8550ve-debug@8", "reg") == [8, 0],
      "PM8550VE SID 8 debug bus fuse selector")
