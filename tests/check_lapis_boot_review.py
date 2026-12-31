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


def exercise(change=None, when=1, requested=None, update=False, stop=False, devices=("mock",), valid=False):
    cmds = []
    checks = []
    samples = 0

    def invoke(cmd, **kw):
        nonlocal samples
        assert cmd[:-1] == ["mock-fb", "-s", "mock", "getvar"] and cmd[-1] in keys
        key = cmd[-1]
        if key == keys[0]:
            samples += 1
        values = state.copy()
        if samples >= when:
            values.update(change or {})
        if key not in values:
            return SimpleNamespace(returncode=1, stdout="FAILED")
        return SimpleNamespace(returncode=0, stdout=f"{key}: {values[key]}\n")

    args = SimpleNamespace(slot=requested, serial=None, skip_macos_root=update,
                           yes=False, no_reboot=stop, verify_all=False)
    def record(cmd):
        assert cmd[:3] == ["mock-fb", "-s", "mock"]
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
            assert not valid
        else:
            assert valid
    assert checks[0]["include_large"] and checks[0]["require_macos_root"] == (not update)
    return cmds


for k, v in (("slot-unbootable:a", "yes"), ("slot-successful:a", "no"), ("slot-retry-count:a", "8"),
             ("product", "other"), ("is-userspace", "yes"), ("unlocked", "no"), ("slot-count", "1"),
             ("current-slot", "c"), ("snapshot-update-status", "merging"),
             ("partition-size:boot_a", "0x5000000"), ("partition-size:userdata", "0xc00000000")):
    assert not exercise({k: v})
assert not exercise(requested="b")
assert not exercise(devices=("mock", "other"))
assert not exercise(devices=())
assert not exercise({"slot-unbootable:a": "yes"}, when=2)
assert not exercise({"current-slot": "b"}, when=3, update=True)
assert exercise({"slot-successful:a": "no"}, when=4, update=True) == [["flash", "boot_a"]]
assert exercise({"slot-unbootable:a": "yes"}, when=4, update=True) == [["flash", "boot_a"]]
assert exercise(update=True, stop=True, valid=True) == [["flash", "boot_a"]]
assert exercise(update=True, valid=True) == [["flash", "boot_a"], ["reboot"]]
assert exercise(valid=True) == [["erase", "metadata"], ["erase", "userdata"], ["flash", "userdata"],
                                ["flash", "boot_a"], ["reboot"]]
assert exercise({"current-slot": "_b", "slot-successful:b": "yes", "slot-unbootable:b": "no",
                 "slot-retry-count:b": "3", "partition-size:boot_b": "100663296"},
                requested="b", update=True, valid=True) == [["flash", "boot_b"], ["reboot"]]
print("PASS: parser, missing fields, mismatches, A/B, 19 partitions, OTA, state drift, post-write veto, no reboot")

# Test exactly the public report entry point, including the tool hash and
# device listing. Intercept the entire subprocess boundary.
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
