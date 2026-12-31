# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline regression suite for the standalone TB520FU boot-only recovery patch package.

Runnable with both WSL Python and the bundled Windows Python inside the extracted
patch package (isolated ._pth safe). Performs zero real USB / Fastboot operations.
"""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

STOCK_USERDATA = (60884986 - 5972392 + 1) * 4096
DUALBOOT_USERDATA = 0xC00000000
BOOT_SIZE = 96 << 20


def sha256_file(path):
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def make_state(**overrides):
    state = {
        "product": "lapis",
        "is-userspace": "no",
        "unlocked": "yes",
        "slot-count": "2",
        "current-slot": "a",
        "snapshot-update-status": "none",
        "partition-size:userdata": hex(STOCK_USERDATA),
        "partition-size:boot_a": hex(BOOT_SIZE),
        "partition-size:boot_b": hex(BOOT_SIZE),
        "max-download-size": "0x30000000",
        "version-bootloader": "lapis-test",
        "slot-successful:a": "no",
        "slot-unbootable:a": "yes",
        "slot-retry-count:a": "6",
        "slot-successful:b": "no",
        "slot-unbootable:b": "yes",
        "slot-retry-count:b": "0",
    }
    state.update(overrides)
    return state


class FakeFastboot:
    """Simulates Bootloader Fastboot including realistic ABL CmdFlash slot reset."""

    def __init__(self, state, devices=("TESTSERIAL01",), post_flash_overrides=None):
        self.state = dict(state)
        self.devices = list(devices)
        self.post_flash_overrides = post_flash_overrides
        self.calls = []
        self.flashed = []
        self.rebooted = False

    def __call__(self, cmd, **kwargs):
        self.calls.append(list(cmd))
        # cmd: [fastboot, "devices"] or [fastboot, "-s", serial, op, ...]
        if len(cmd) >= 2 and cmd[1] == "devices":
            out = "\n".join(f"{s}\tfastboot" for s in self.devices) + ("\n" if self.devices else "")
            return subprocess.CompletedProcess(cmd, 0, stdout=out, stderr="")
        assert cmd[1] == "-s", f"Unexpected fastboot command: {cmd}"
        op = cmd[3]
        if op == "getvar":
            key = cmd[4]
            val = self.state.get(key, "")
            out = f"{key}: {val}\nFinished. Total time: 0.001s\n"
            return subprocess.CompletedProcess(cmd, 0, stdout=out, stderr="")
        if op == "flash":
            part, img_path = cmd[4], cmd[5]
            assert part in ("boot_a", "boot_b"), f"Forbidden flash target: {part}"
            self.flashed.append((part, img_path))
            slot = part.split("_", 1)[1]
            # Realistic ABL CmdFlash (0x6258c..0x62640) resets active slot metadata:
            self.state[f"slot-successful:{slot}"] = "no"
            self.state[f"slot-unbootable:{slot}"] = "no"
            self.state[f"slot-retry-count:{slot}"] = "7"
            if self.post_flash_overrides:
                self.state.update(self.post_flash_overrides)
            return subprocess.CompletedProcess(
                cmd, 0, stdout=f"Sending '{part}' (98304 KB) OKAY\nWriting '{part}' OKAY\n", stderr=""
            )
        if op == "reboot":
            self.rebooted = True
            return subprocess.CompletedProcess(cmd, 0, stdout="Rebooting OKAY\n", stderr="")
        raise AssertionError(f"Forbidden fastboot operation attempted: {cmd}")


def run_recovery_tests(pkg_dir):
    pkg = Path(pkg_dir).resolve()
    mod = runpy.run_path(str(pkg / "scripts" / "recover_single_boot.py"))
    main_fn = mod["main"]
    RecoveryError = mod["RecoveryError"]

    class BootOnlyPatchTests(unittest.TestCase):
        def test_01_package_layout_and_sha256sums(self):
            sums_path = pkg / "SHA256SUMS.txt"
            self.assertTrue(sums_path.is_file(), "Missing SHA256SUMS.txt")
            entries = [line.strip().split("  ", 1) for line in sums_path.read_text(encoding="utf-8").splitlines() if line.strip()]
            listed = {rel for _, rel in entries}
            actual = {p.relative_to(pkg).as_posix() for p in pkg.rglob("*") if p.is_file() and p.name != "SHA256SUMS.txt"}
            self.assertEqual(listed, actual, "SHA256SUMS.txt file list mismatch")
            for expected_sha, rel in entries:
                self.assertEqual(sha256_file(pkg / rel), expected_sha, f"SHA mismatch: {rel}")

            # Strictly no ADB or TWRP in boot-only recovery patch.
            self.assertFalse((pkg / "tools" / "platform-tools" / "adb.exe").exists())
            self.assertFalse((pkg / "tools" / "twrp").exists())

            # Batch wrappers must be UTF-8 without BOM and CRLF.
            for bat_name in ("仅更新单系统boot恢复.bat", "只读状态采集.bat"):
                raw = (pkg / bat_name).read_bytes()
                self.assertFalse(raw.startswith(b"\xef\xbb\xbf"), f"BOM found in {bat_name}")
                self.assertIn(b"\r\n", raw, f"Expected CRLF in {bat_name}")
                self.assertIn(b"chcp 65001", raw)
                self.assertIn(b"PYTHONUTF8=1", raw)

            # Recovery script must never construct erase / set_active / userdata flash commands.
            src = (pkg / "scripts" / "recover_single_boot.py").read_text(encoding="utf-8")
            for forbidden in ('"erase"', "'erase'", '"set_active"', "'set_active'", '"--set-active"', "adb.exe", "macos.simg\""):
                self.assertNotIn(forbidden, src, f"Forbidden token in recover_single_boot.py: {forbidden}")

        def _invoke(self, argv, fake_fb, pkg_override=None, user_input="YES"):
            buf = io.StringIO()
            with mock.patch("subprocess.run", side_effect=fake_fb), \
                 mock.patch("builtins.input", return_value=user_input), \
                 contextlib.redirect_stdout(buf):
                rc = main_fn(argv, root=pkg_override or pkg)
            return rc, buf.getvalue()

        def test_02_check_only_b189_failure_state(self):
            fb = FakeFastboot(make_state())
            rc, out = self._invoke(["--check-only"], fb)
            self.assertEqual(rc, 0)
            self.assertEqual(fb.flashed, [])
            self.assertFalse(fb.rebooted)
            self.assertNotIn("TESTSERIAL01", out)
            self.assertIn("slot-unbootable:a yes", out)
            self.assertIn("slot-retry-count:a 6", out)

        def test_03_recover_b189_slot_a_success(self):
            fb = FakeFastboot(make_state())
            rc, out = self._invoke([], fb, user_input="YES")
            self.assertEqual(rc, 0)
            self.assertEqual(len(fb.flashed), 1)
            self.assertEqual(fb.flashed[0][0], "boot_a")
            self.assertEqual(Path(fb.flashed[0][1]).resolve(), (pkg / "boot" / "macos-single-boot.img").resolve())
            self.assertTrue(fb.rebooted)
            self.assertNotIn("TESTSERIAL01", out)
            self.assertIn("[2] First Boot / Reset Data", out)

        def test_04_recover_slot_b_and_healthy_slot_a(self):
            fb_b = FakeFastboot(make_state(**{
                "current-slot": "b",
                "slot-successful:b": "no",
                "slot-unbootable:b": "no",
                "slot-retry-count:b": "7",
            }))
            rc, _ = self._invoke(["--yes", "--no-reboot"], fb_b)
            self.assertEqual(rc, 0)
            self.assertEqual([p for p, _ in fb_b.flashed], ["boot_b"])
            self.assertFalse(fb_b.rebooted)

            fb_ok = FakeFastboot(make_state(**{
                "slot-successful:a": "yes",
                "slot-unbootable:a": "no",
                "slot-retry-count:a": "5",
            }))
            rc, _ = self._invoke(["--yes"], fb_ok)
            self.assertEqual(rc, 0)
            self.assertEqual([p for p, _ in fb_ok.flashed], ["boot_a"])
            self.assertTrue(fb_ok.rebooted)

        def test_05_user_declines_confirmation(self):
            fb = FakeFastboot(make_state())
            rc, _ = self._invoke([], fb, user_input="no")
            self.assertEqual(rc, 1)
            self.assertEqual(fb.flashed, [])
            self.assertFalse(fb.rebooted)

        def test_06_pre_flash_rejections(self):
            bad_cases = [
                ("dualboot_19part", {"partition-size:userdata": hex(DUALBOOT_USERDATA)}, []),
                ("locked_bl", {"unlocked": "no"}, []),
                ("userspace_fastbootd", {"is-userspace": "yes"}, []),
                ("wrong_product", {"product": "sheng"}, []),
                ("snapshot_merging", {"snapshot-update-status": "merging"}, []),
                ("wrong_boot_size", {"partition-size:boot_a": hex(64 << 20)}, []),
                ("slot_mismatch", {}, ["--slot", "b"]),
            ]
            for label, overrides, extra_args in bad_cases:
                with self.subTest(case=label):
                    fb = FakeFastboot(make_state(**overrides))
                    with self.assertRaises(RecoveryError):
                        self._invoke(["--yes"] + extra_args, fb)
                    self.assertEqual(fb.flashed, [], f"Flashed on rejected case: {label}")
                    self.assertFalse(fb.rebooted)

            for count, devs in ((0, ()), (2, ("DEV1", "DEV2"))):
                with self.subTest(device_count=count):
                    fb = FakeFastboot(make_state(), devices=devs)
                    with self.assertRaises(RecoveryError):
                        self._invoke(["--yes"], fb)
                    self.assertEqual(fb.flashed, [])

        def test_07_post_flash_vetoes_stop_before_reboot(self):
            for label, post_bad in (
                ("still_unbootable", {"slot-unbootable:a": "yes", "slot-retry-count:a": "7"}),
                ("retry_zero", {"slot-unbootable:a": "no", "slot-retry-count:a": "0"}),
            ):
                with self.subTest(case=label):
                    fb = FakeFastboot(make_state(), post_flash_overrides=post_bad)
                    with self.assertRaises(RecoveryError):
                        self._invoke(["--yes"], fb)
                    self.assertEqual(len(fb.flashed), 1)
                    self.assertFalse(fb.rebooted, f"Rebooted despite post_flash veto: {label}")

        def test_08_tampered_boot_or_fastboot_blocks_before_usb(self):
            with tempfile.TemporaryDirectory() as tmp:
                copy_root = Path(tmp) / "pkg"
                (copy_root / "boot").mkdir(parents=True)
                (copy_root / "scripts").mkdir(parents=True)
                (copy_root / "tools" / "platform-tools").mkdir(parents=True)
                shutil.copy2(pkg / "scripts" / "lapis_boot_check.py", copy_root / "scripts" / "lapis_boot_check.py")
                shutil.copy2(pkg / "scripts" / "recover_single_boot.py", copy_root / "scripts" / "recover_single_boot.py")
                shutil.copy2(pkg / "scripts" / "patch_manifest.json", copy_root / "scripts" / "patch_manifest.json")
                shutil.copy2(pkg / "tools" / "platform-tools" / "fastboot.exe", copy_root / "tools" / "platform-tools" / "fastboot.exe")
                # Tamper boot image (keep 96 MiB size so hash check triggers)
                bad_boot = copy_root / "boot" / "macos-single-boot.img"
                raw = bytearray((pkg / "boot" / "macos-single-boot.img").read_bytes())
                raw[4096] ^= 0xFF
                bad_boot.write_bytes(raw)
                fb = FakeFastboot(make_state())
                with self.assertRaises(RecoveryError):
                    self._invoke(["--yes"], fb, pkg_override=copy_root)
                self.assertEqual(fb.calls, [], "Fastboot invoked despite tampered boot image")

                # Restore boot, tamper fastboot.exe
                shutil.copy2(pkg / "boot" / "macos-single-boot.img", bad_boot)
                fb_exe = copy_root / "tools" / "platform-tools" / "fastboot.exe"
                fb_exe.write_bytes(b"corrupted fastboot")
                with self.assertRaises(RecoveryError):
                    self._invoke(["--yes"], fb, pkg_override=copy_root)
                self.assertEqual(fb.calls, [], "Fastboot invoked despite tampered fastboot.exe")

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(BootOnlyPatchTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: check_lapis_bootonly_patch.py <extracted_pkg_dir>")
    raise SystemExit(run_recovery_tests(sys.argv[1]))
