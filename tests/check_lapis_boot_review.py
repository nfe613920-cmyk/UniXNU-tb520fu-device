# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run against a generated single-overlay. No USB or process execution."""
import contextlib
import hashlib
import io
from pathlib import Path
import runpy
import subprocess
import sys
from types import SimpleNamespace
from unittest.mock import patch

overlay = Path(sys.argv[1]).resolve()
scope = runpy.run_path(str(overlay / "scripts/lapis_boot_check.py"))
install = runpy.run_path(str(overlay / "scripts/install_tb520fu_dualboot.py"))
run = install["cmd_install_single"]
error = install["InstallerError"]
parse = scope["parse_var"]
keys = scope["KEYS"]
assert not parse("current-slot", "current-slot: a\ncurrent-slot: b")
assert parse("partition-size:boot_a", "(bootloader) partition-size:boot_a: 0x6000000\r\n") == "0x6000000"
assert parse("product", "product: lapis\nFinished. Total time: 0.001s") == "lapis"
assert hashlib.sha256((overlay / "boot/macos-single-boot.img").read_bytes()).hexdigest() == (
    install["EXPECTED_SHA256"]["boot/macos-single-boot.img"])
state = {"product": "lapis", "is-userspace": "no", "unlocked": "yes", "slot-count": "2",
         "current-slot": "a", "slot-successful:a": "yes", "slot-unbootable:a": "no",
         "slot-retry-count:a": "5", "snapshot-update-status": "none",
         "partition-size:boot_a": "0x6000000", "partition-size:userdata": "0x345e653000"}
assert not scope["problems"](state)
for k in state:
    assert scope["problems"]({**state, k: ""}), k

# Verify B-189 faulty user state (no/yes/6) and post-set_active state (no/no/7)
# are rejected for fresh install but accepted for lossless boot-only recovery.
b189_failed = {**state, "slot-successful:a": "no", "slot-unbootable:a": "yes", "slot-retry-count:a": "6"}
b189_reactivated = {**state, "slot-successful:a": "no", "slot-unbootable:a": "no", "slot-retry-count:a": "7"}
assert scope["problems"](b189_failed, mode="install")
assert scope["problems"](b189_reactivated, mode="install")
assert not scope["problems"](b189_failed, mode="recover")
assert not scope["problems"](b189_reactivated, mode="recover")
# Post-flash state produced by ABL CmdFlash (0x624b4): successful=no, unbootable=no, retry=7
post_flash_ok = {**state, "slot-successful:a": "no", "slot-unbootable:a": "no", "slot-retry-count:a": "7"}
assert not scope["problems"](post_flash_ok, mode="post_flash")
assert scope["problems"]({**post_flash_ok, "slot-unbootable:a": "yes"}, mode="post_flash")
assert scope["problems"]({**post_flash_ok, "slot-retry-count:a": "0"}, mode="post_flash")


def exercise(base_state=None, change=None, when=1, requested=None, update=False, stop=False,
             devices=("mock",), valid=False, simulate_abl_flash=True):
    cmds = []
    checks = []
    samples = 0
    flashed_slots = set()

    def invoke(cmd, **kw):
        nonlocal samples
        assert cmd[:-1] == ["mock-fb", "-s", "mock", "getvar"] and cmd[-1] in keys
        key = cmd[-1]
        if key == keys[0]:
            samples += 1
        values = (base_state or state).copy()
        if simulate_abl_flash:
            for sl in flashed_slots:
                # Model real TB520FU ABL CmdFlash (0x624b4): clears successful & unbootable, sets retry=7.
                values[f"slot-successful:{sl}"] = "no"
                values[f"slot-unbootable:{sl}"] = "no"
                values[f"slot-retry-count:{sl}"] = "7"
        if samples >= when:
            values.update(change or {})
        if key not in values:
            return SimpleNamespace(returncode=1, stdout="FAILED")
        return SimpleNamespace(returncode=0, stdout=f"{key}: {values[key]}\n")

    args = SimpleNamespace(slot=requested, serial=None, skip_macos_root=update,
                           yes=False, no_reboot=stop, verify_all=False)
    def record(cmd):
        assert cmd[:3] == ["mock-fb", "-s", "mock"]
        if len(cmd) >= 5 and cmd[3] == "flash" and cmd[4].startswith("boot_"):
            flashed_slots.add(cmd[4].split("_", 1)[1])
        cmds.append(cmd[3:5])
    fake = dict(find_tool=lambda name: "mock-fb", list_fastboot_devices=lambda fb: devices,
                run_fastboot_stream=record, verify_release_files=lambda **kw: checks.append(kw),
                _confirm_or_abort=lambda *a: None)
    with patch.dict(run.__globals__, fake), patch.object(subprocess, "run", invoke), \
            patch.object(subprocess, "Popen", side_effect=AssertionError("no subprocess")), \
            contextlib.redirect_stdout(io.StringIO()):
        try:
            run(args)
        except error:
            assert not valid, f"Unexpected failure (cmds={cmds})"
        else:
            assert valid, f"Expected failure (cmds={cmds})"
    assert checks[0]["include_large"] and checks[0]["require_macos_root"] == (not update)
    return cmds


# Fresh install strict rejections
for k, v in (("slot-unbootable:a", "yes"), ("slot-successful:a", "no"), ("slot-retry-count:a", "8"),
             ("product", "other"), ("is-userspace", "yes"), ("unlocked", "no"), ("slot-count", "1"),
             ("current-slot", "c"), ("snapshot-update-status", "merging"),
             ("partition-size:boot_a", "0x5000000"), ("partition-size:userdata", "0xc00000000")):
    assert not exercise(change={k: v})
assert not exercise(requested="b")
assert not exercise(devices=("mock", "other"))
assert not exercise(devices=())
assert not exercise(change={"slot-unbootable:a": "yes"}, when=2)
assert not exercise(change={"current-slot": "b"}, when=3, update=True)

# Post-flash vetoes (unbootable still yes or retry=0 after flash -> must NOT reboot)
assert exercise(change={"slot-unbootable:a": "yes"}, when=4, update=True) == [["flash", "boot_a"]]
assert exercise(change={"slot-retry-count:a": "0"}, when=4, update=True) == [["flash", "boot_a"]]

# Realistic ABL post-flash state (successful=no, unbootable=no, retry=7) MUST succeed and reboot
assert exercise(update=True, stop=True, valid=True) == [["flash", "boot_a"]]
assert exercise(update=True, valid=True) == [["flash", "boot_a"], ["reboot"]]
assert exercise(valid=True) == [["erase", "metadata"], ["erase", "userdata"], ["flash", "userdata"],
                                ["flash", "boot_a"], ["reboot"]]
assert exercise(base_state={**state, "current-slot": "_b", "slot-successful:b": "yes",
                            "slot-unbootable:b": "no", "slot-retry-count:b": "3",
                            "partition-size:boot_b": "100663296"},
                requested="b", update=True, valid=True) == [["flash", "boot_b"], ["reboot"]]

# Lossless boot-only recovery on exact B-189 failed states: ONLY flashes boot_a + reboot (no erase/userdata/set_active)
assert exercise(base_state=b189_failed, update=True, valid=True) == [["flash", "boot_a"], ["reboot"]]
assert exercise(base_state=b189_reactivated, update=True, valid=True) == [["flash", "boot_a"], ["reboot"]]
assert exercise(base_state=b189_failed, update=True, stop=True, valid=True) == [["flash", "boot_a"]]

# Recovery mode STILL refuses 19-partition, locked, userspace fastboot, wrong slot, snapshot merging, missing state
for k, v in (("partition-size:userdata", "0xc00000000"), ("unlocked", "no"), ("is-userspace", "yes"),
             ("product", "other"), ("snapshot-update-status", "merging"),
             ("slot-unbootable:a", ""), ("slot-successful:a", ""), ("slot-retry-count:a", "8")):
    assert not exercise(base_state=b189_failed, change={k: v}, update=True)
assert not exercise(base_state=b189_failed, requested="b", update=True)
print("PASS: parser, missing fields, mismatches, A/B, 19 partitions, OTA, state drift, post-flash ABL model, lossless B-189 recovery, no reboot")

# Test read-only report entry point (must omit serial and query all 17 keys).
def report_run(cmd, **kw):
    assert kw["stdin"] == subprocess.DEVNULL
    if cmd[1:] == ["devices"]:
        return SimpleNamespace(returncode=0, stdout="test-private-serial\tfastboot\n")
    assert cmd[1:4] == ["-s", "test-private-serial", "getvar"] and len(cmd) == 5
    assert cmd[4] in keys
    seen.append(cmd[4])
    return SimpleNamespace(returncode=0, stdout=cmd[4]+": "+state.get(cmd[4], "unknown"))


seen = []
captured = io.StringIO()
with patch.object(subprocess, "run", report_run), patch.object(subprocess, "Popen", side_effect=AssertionError()), \
        contextlib.redirect_stdout(captured):
    scope["report"](Path(sys.argv[2]))
assert tuple(seen) == keys and "test-private-serial" not in captured.getvalue()
print("PASS: read-only report, devices and", len(seen), "getvar calls, serial omitted")
