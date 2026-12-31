# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build private sensor tables from the lapis CamX files. No device access."""
import argparse
import hashlib
import re
from pathlib import Path
import struct
import subprocess

# Slot, CCI, master, PHY, MCLK, reset GPIO, 7-bit SID, ID register, CamX ID.
PROFILES = {
    "lce_gc13a0_main": (0, 0, 0, 4, 0, 7, 0x11, 0x03f0, 0x13a0),
    "txd_gc13a2_front": (1, 1, 0, 0, 3, 109, 0x39, 0x03f0, 0x13ad),
    "lce_sc202cs_macro": (2, 0, 1, 1, 1, 15, 0x36, 0x3107, 0xeb52),
}
SHA = {
    "lce_gc13a0_main": "2b0768c3c13e49780f918301941524f7bd4084ab0c96322fab7e087e743eaa6e",
    "txd_gc13a2_front": "762cbffbf3c3d241da79de59984a13b270d08d4da9a5701035cb47d60bf1c209",
    "lce_sc202cs_macro": "c21d7cf021046b524f4c411fd3de6f46d2f5e646c18fa0b826e8ac8be2986136",
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def check_tree(dtb):
    def get(node, prop, kind="u"):
        s = subprocess.check_output(["fdtget", "-t", kind, dtb, node, prop], text=True)
        return s.split() if kind == "s" else list(map(int, s.split()))

    for device, address, length in (("clock-controller@ade0000", 0xade0000, 0x20000),
                                    ("qcom,cam-cpas@ac13000", 0xac13000, 0x1000),
                                    ("qcom,ife-lite0@acca000", 0xaccb000, 0x2800)):
        path = "/soc/" + device
        require(get(path, "reg")[:2] == [address, length], path)
    require(get("/soc/qcom,ife-lite0@acca000", "status", "s") == ["ok"], "IFE-lite0")
    require(get("/soc/qcom,ife-lite0@acca000", "compatible", "s") == ["qcom,vfe-lite880"], "IFE version")
    # HA2437CC Android preview uses separate CSID2, shared TOP and VFE2
    # windows. In particular the CSID2 unit address is not its RX base.
    rx = "/soc/qcom,csid2@acbb000"
    vfe = "/soc/qcom,ife2@ac80000"
    domain = "/soc/qcom,gdsc@adf2054"
    cc = get("/soc/clock-controller@ade0000", "phandle")
    crm = "/soc/crm@add7000"
    crmc = "/soc/syscon@adda000"
    require(get(crm, "compatible", "s") == ["qcom,cam-crm"] and
            get(crm, "interrupts") == [0, 121, 1] and get(crm, "qcom,sw-drv-ids") == [0] and
            get(crm, "qcom,hw-drv-ids") == [0, 1, 2] and
            get(crm, "reg")[4:6] == get(crmc, "reg") == [0xadda000, 0x2000] and
            get("/soc/clock-controller@ade0000", "qcom,cam_crm-crmc") == get(crmc, "phandle"),
            "IFE2 CRM")
    require(get(domain, "qcom,support-cfg-gdscr") == [] and
            get(domain, "qcom,retain-regs") == [], "IFE2 GDSC flags")
    for node, version, windows, clocks, rates in (
            (rx, "csid880", [0xacbc000, 0xd00, 0xacb6000, 0x1000], [51, 50, 52],
             [400000000, 0, 0] + [480000000, 0, 0]*4),
            (vfe, "vfe880", [0xac80000, 0xf000, 0xac19000, 0xac80], [78, 77, 76, 23],
             [v for rate in (466, 594, 675, 785, 785) for v in (0, rate*1000000, 0, 0)])):
        require(get(node, "compatible", "s") == ["qcom," + version] and
                get(node, "cell-index") == [2] and get(node, "status", "s") == ["ok"] and
                get(node, "reg") == windows and get(node, "rt-wrapper-base") == [0x62000],
                "IFE2 receiver windows")
        require(get(node, "clocks") == [v for index in clocks for v in (*cc, index)] and
                get(node, "clock-rates") == rates, "IFE2 clocks")
    require(get(domain, "reg") == [0xadf2054, 4] and get(domain, "status", "s") == ["ok"] and
            get(domain, "regulator-name", "s") == ["cam_cc_ife_2_gdsc"] and
            get(vfe, "ife2-supply") == get(domain, "phandle") and
            get(domain, "parent-supply") == get(vfe, "gdsc-supply") == get(rx, "gdsc-supply"),
            "IFE2 GDSC")
    cpas = "/soc/qcom,cam-cpas@ac13000"
    require(get(cpas, "clock-names-option", "s")[0] == "cam_icp_clk" and
            get(cpas, "clock-rates-option")[0] == 400000000, "CPAS ICP clock")
    smmu = "/soc/apps-smmu@15000000"
    require(get(smmu, "compatible", "s") == ["qcom,qsmmu-v500"], "Apps SMMU profile")
    irq = get(smmu, "interrupts")
    require(get(smmu, "#global-interrupts") == [1] and len(irq) == 291 and
            irq[3::3] == [0]*96 and irq[5::3] == [4]*96, "SMMU IRQ layout")
    header = Path(__file__).resolve().parents[1] / "package/Tb520fuIris/Tb520fuIrisInputs.h"
    bank_ids = header.read_text().split("#define TB520FU_IRIS_CB_INTIDS")[1].split("}")[0]
    require([int(i) for i in re.findall(r"[0-9]+", bank_ids)] == [i+32 for i in irq[4::3]],
            "SMMU bank interrupt mismatch")
    ife = "/soc/qcom,cam_smmu/msm_cam_smmu_ife"
    require(get(smmu, "reg")[:2] == [0x15000000, 0x100000], smmu)
    require(get(ife, "iommus") == get(smmu, "phandle") + [0x800, 0x20], "IFE streams")
    require(get(smmu, "qcom,actlr")[:3] == [0x800, 0x20, 1], "IFE ACTLR")
    require(get(ife, "qcom,iommu-dma-addr-pool") == [0, 0x100000, 15, 0xffe00000], "IFE IOVA")
    require(get("/reserved-memory/aop_cmd_db_region@81c60000", "reg") ==
            [0, 0x81c60000, 0, 0x20000], "CMD DB")
    require(get("/soc/rsc@17a00000", "reg")[-2:] == [0x17a20000, 0x10000], "RPMh")
    require(get("/soc/interrupt-controller@17100000", "reg")[:2] == [0x17100000, 0x10000], "GICD")
    peers = ["cci0@ac15000", "cci1@ac16000", "cci2@ac17000", "cam-cpas@ac13000"]
    peers += [f"csiphy{i}@{0xace4000+i*8192:x}" for i in range(6)]
    peers += ["csid0@acb7000", "ife0@ac62000", "csid1@acb9000", "ife1@ac71000",
              "csid2@acbb000", "ife2@ac80000", "csid-lite0@acca000", "ife-lite0@acca000",
              "csid-lite1@accf000", "ife-lite1@accf000", "sfe0@ac9e000", "sfe1@aca6000",
              "sfe2@acae000"]
    board = header.parents[1] / "Tb520fuCamera/BoardServices.cpp"
    ids = board.read_text().split("constexpr unsigned ids[]={")[1].split("}")[0]
    intids = [int(i) for i in ids.split(",")]
    require(len(peers) == len(set(intids)) == len(intids) and max(intids) == 720 and
            all(get("/soc/qcom," + node, "interrupts") == [0, irq-32, 1]
                for node, irq in zip(peers, intids)), "Titan peer interrupt mismatch")
    for node, spi in (("csid-lite0", 605), ("ife-lite0", 606)):
        require(get(f"/soc/qcom,{node}@acca000", "interrupts") == [0, spi, 1], "receiver SPI")
    require(get(ife, "cam-smmu-label", "s") == ["ife", "sfe"] and
            get(smmu, "qcom,handoff-smrs") == [0x1c00, 2], "SMMU handoff")
    # The camera HF TBU routes these SIDs. Its range and the separate
    # secure proxy do not confer APSS context bank access.
    tbu = smmu + "/cam_hf_qtb@17d2000"
    secure = "/soc/qcom,cam_smmu/msm_cam_smmu_secure"
    require(get(tbu, "qcom,stream-id-range") == [0x800, 0x400] and
            get(tbu, "qcom,iova-width") == [36] and
            get(secure, "cam-smmu-label", "s") == ["cam-secure"] and
            get(secure, "qti,smmu-proxy-cb-id") == [0], "Camera TBU and secure proxy")
    drv = "/soc/rsc@17a00000/drv@2"
    noc = "/soc/interconnect@1780000"
    require(get(drv + "/channel@0", "qcom,tcs-config") == [2, 3, 0, 2, 1, 2, 3, 0, 4, 1],
            "APSS TCS2 active channel")
    voters = get(noc, "qcom,bcm-voters")
    require(get(drv, "qcom,drv-id") == [2] and get(drv, "qcom,tcs-offset") == [0xd00] and
            get(noc, "qcom,bcm-voter-names", "s") == ["hlos", "disp", "cam_ife_0", "cam_ife_1", "cam_ife_2"]
            and len(voters) == len(set(voters)) == 5 and
            voters[:1] == get(drv + "/bcm_voter", "phandle"), "MM0 voter routing")
    supplies = {}
    for index, volts, prop in ((2, 880000, "csi-vdd-0p9-supply"), (3, 1200000, "csi-vdd-1p2-supply")):
        rail = f"/soc/rsc@17a00000/drv@2/rpmh-regulator-ldoi{index}"
        child = rail + f"/regulator-pm-v8-l{index}"
        require(get(rail, "qcom,resource-name", "s") == [f"ldoi{index}"], rail)
        require(get(child, "regulator-min-microvolt") == [volts], child)
        supplies[prop] = get(child, "phandle")
        if index == 2:
            require(get(rail, "qcom,supported-modes") == [2, 4] and
                    get(rail, "qcom,mode-threshold-currents") == [0, 30000] and
                    get(child, "qcom,init-mode") == [4], "LDOI2 mode policy")
            require(get(child, "regulator-name", "s") == ["pm_v8_l2"] and
                    get(child, "regulator-max-microvolt") == [912000] and
                    get(child, "qcom,init-voltage") == [volts] and get(child, "qcom,set") == [3] and
                    get("/soc/regulator-ocp-notifier", "periph-8c2-supply") == supplies[prop],
                    "LDOI2 constraints")
    # OCP PPID 0x8c2 identifies SID 8, peripheral 0xc2. An OCP binding
    # does not grant observer access or certify physical discharge.
    spmi = "/soc/qcom,spmi@c42d000"
    require(get(spmi, "qcom,bus-id") == [0] and get(spmi, "qcom,ee") == [0] and
            get(spmi + "/qcom,pm8550ve@8", "reg") == [8, 0], "LDOI2 PMIC")
    l2 = supplies["csi-vdd-0p9-supply"]
    for phy, spi in enumerate((477, 478, 479, 448, 122, 89)):
        path = f"/soc/qcom,csiphy{phy}@{0xace4000+0x2000*phy:x}"
        require(get(path, "cell-index") == [phy] and get(path, "interrupts") == [0, spi, 1]
                and get(path, "csi-vdd-0p9-supply") == l2, "LDOI2 shared PHY")
        # The Android request is indexed by regulator name. It explains
        # fast mode, but cannot establish physical current or ownership.
        load = (32000, 32200, 32200, 32200, 37900, 32200)[phy]
        require(get(path, "regulator-names", "s") == ["gdscr", "csi-vdd-1p2", "csi-vdd-0p9"] and
                get(path, "rgltr-load-current") == [0, 18600 if phy == 4 else 18000, load],
                "LDOI2 PHY load")
    tree = subprocess.check_output(["dtc", "-q", "-q", "-q", "-I", "dtb", "-O", "dts", dtb], text=True)
    users = [name for name, value in re.findall(r"([\w,.-]+-supply) = <(0x[0-9a-f]+)>;", tree)
             if int(value, 16) == l2[0]]
    require(sorted(users) == ["csi-vdd-0p9-supply"]*6 + ["periph-8c2-supply"], "LDOI2 consumer set")
    pmic = "/soc/qcom,qupv3_1_geni_se@ac0000/i2c@a98000/wl2868c@2F"
    enable = get(pmic, "en-gpio")
    require(enable[1:] == [5, 0] and get(pmic, "reg") == [0x2f]
            and get(pmic, "compatible", "s") == ["qcom,ic_wl2868c"], pmic)
    for slot, cci, master, phy, clk, reset, *_ in PROFILES.values():
        base = 0xac15000 + 0x1000 * cci
        parent = f"/soc/qcom,cci{cci}@{base:x}"
        node = f"{parent}/qcom,cam-sensor{slot}"
        addr = 0xace4000 + 0x2000 * phy
        receiver = f"/soc/qcom,csiphy{phy}@{addr:x}"
        require(get(parent, "reg") == [base, 4096] and get(receiver, "reg") == [addr, 8192], node)
        require(get(receiver, "compatible", "s")[0] == "qcom,csiphy-v2.2.0", receiver)
        require(get(parent, "interrupts") == [0, 426+cci, 1] and
                get(receiver, "interrupts") == [0, (122, 477, 478)[slot], 1], "camera SPI")
        require(get(parent, "clock-rates")[0] == 37500000, parent)
        for prop, expected in supplies.items():
            require(get(receiver, prop) == expected, prop)
        timing = parent + "/qcom,i2c_fast_mode"
        for prop, value in {"cci-clk-src": 37500000, "hw-tsp": 3, "hw-trdhld": 6,
                            "hw-tbuf": 62, "hw-thd-sta": 35, "hw-thd-dat": 22,
                            "hw-tsu-sta": 40, "hw-tsu-sto": 40, "hw-tlow": 56,
                            "hw-thigh": 38}.items():
            require(get(timing, prop) == [value], f"{timing} {prop}")
        for path in (parent, node, receiver):
            require(get(path, "status", "s") in (["ok"], ["okay"]), path)
        for prop, expected in {"cell-index": [slot], "cci-master": [master],
                               "csiphy-sd-index": [phy], "clock-rates": [19200000],
                               "gpio-reset": [1], "gpios": [enable[0], 100+clk, 0, enable[0], reset, 0]}.items():
            require(get(node, prop) == expected, f"{node} {prop}")


def decode(name, data):
    # Camera-module schema pinned to these specific QTI Parameter Parser V5 inputs.
    require(hashlib.sha256(data).hexdigest() == SHA[name], "unrecognized module: " + name)
    def words(offset, count):
        return struct.unpack_from(f"<{count}I", data, offset)

    index, length, _, _, _, _, base, size = words(0xb8, 8)
    require(data.startswith(b"QTI Chromatix Header") and base + size == len(data)-4, name)
    def obj(key):
        require(0 < key <= length//16, "object ID")
        number, off, n, _ = words(index+16*(key-1), 4)
        require(key == number and off+n <= size and not n%4, "object bounds")
        return words(base+off, n//4)

    root = words(base, 124)
    slot, _, _, _, _, _, sid, reg, code = PROFILES[name]
    require(root[11] == sid*2 and root[14:16] == (reg, code), "sensor identity")
    width, height = (1600, 1200) if slot == 2 else (2104, 1560)
    modes = obj(root[67])
    table = obj(modes[3])
    require(len(table) == 75*modes[2], "mode count")
    matches = []
    for i in range(0, len(table), 75):
        mode = table[i:i+75]
        stream = obj(mode[8])
        if stream[2] == 0x2b and stream[5:8] == (width, height, 10):
            matches.append(mode)
    require(len(matches) == 1, "RAW10 preview")
    mode = matches[0]
    require(mode[22] == (1 if slot == 2 else 4), "lane count")

    require(mode[23] == 1 and mode[25:27] == (20 if slot == 2 else 26, 0),
            "unexpected D-PHY settle field")

    # In these exact V5 modules laneAssign is a uint16 followed by
    # a separate combo-mode byte. Only lane_count low nibbles are used.
    assignment = (2661, 4926, 597)[slot]
    def scalar(key, width):
        number, off, n, _ = words(index+16*(key-1), 4)
        require(number == key and n == width and off+n <= size, "CSI object")
        return int.from_bytes(data[base+off:base+off+n], "little")
    lanes = scalar(assignment, 2)
    require(lanes == (0x10 if slot == 2 else 0x3210) and scalar(assignment+1, 1) == 0,
            "CSI lane assignment or combo mode")
    mask = 0x80
    for lane in range(mode[22]):
        mask |= 1 << (2*((lanes >> (4*lane)) & 15))
    require(mask == (0x81 if slot == 2 else 0xd5), "CSI lane enable")
    print(name, "laneAssign", hex(lanes), "enable", hex(mask), "settle", mode[25])

    def writes(count, key):
        rows = obj(key)
        require(len(rows) == count*10, "register count")
        for i in range(0, len(rows), 10):
            r = rows[i:i+10]
            require(r[0] == 0 and r[3] == 1 and r[5:9] == (2, 1, 0, 1), "unsupported transaction")
            val, = obj(r[4])
            delay, = obj(r[9])
            require(r[2] <= 65535 and val <= 255 and delay <= 100000, "register bounds")
            yield r[2], val, delay

    init = list(writes(*obj(root[121])[1:]))
    preview = list(writes(*mode[29:31]))
    require(not any(reg == 0x100 and val == 1 for reg, val, _ in init+preview), "early stream")
    on, off = [list(writes(*root[i:i+2])) for i in (104, 106)]
    require(on[0][:2] == (0x100, 1) and off[0][:2] == (0x100, 128 if slot == 1 else 0), name)
    result = {}
    for label, i in (("up", 22), ("down", 24)):
        rows = obj(root[i+1])
        require(len(rows) == 3*root[i], "power count")
        steps = [rows[j:j+3] for j in range(0, len(rows), 3)]
        for kind, value, ms in steps:
            require(kind in (0, 8, 13, 14, 15, 16, 17, 18, 19) and ms <= 20, "power type")
            require(value in ((0, 19200000) if not kind else (0, 1)), "power value")
        result[label] = steps
    print(name, width, height, "init", len(init), "preview", len(preview), result)
    result.update(config=init+preview, start=on, stop=off)
    return result


def generate(directory, dtb):
    check_tree(dtb)
    lines = ["// Generated from local lapis camera modules. Do not commit."]
    for name, (slot, cci, master, phy, clk, reset, sid, reg, code) in PROFILES.items():
        src = directory / f"com.qti.sensormodule.lapis_{name}.bin"
        tables = decode(name, src.read_bytes())
        for label, rows in tables.items():
            typ = "Power" if label in ("up", "down") else "Write"
            lines.append(f"static constexpr {typ} {label}{slot}[] = {{")
            lines.extend("    {%d, %d, %d}," % row for row in rows)
            lines.append("};")
        args = [slot, cci, master, phy, clk, reset, sid, reg, code]
        arrays = ", ".join(f"span({label}{slot})" for label in tables)
        lines.append(f"static constexpr Profile p{slot} = {{" + ", ".join(map(str, args)) + ", " + arrays + "};")
    return "\n".join(lines)+"\n"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("camera_dir", type=Path)
    parser.add_argument("dtb", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    contents = generate(args.camera_dir, args.dtb)
    with args.output.open("x", encoding="utf-8") as stream:
        stream.write(contents)
