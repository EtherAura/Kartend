#!/usr/bin/env python3
"""Tests for packaging/windows/check-bundled-qt.py and the step that runs it.

The check reads the file version out of the staged Qt6Core.dll and fails below
the Qt versions reported to fix CVE-2026-16762. These tests run the script's
command line via subprocess against small temporary files that only look like a
DLL (the MZ magic, some filler, and a VS_FIXEDFILEINFO structure); no real DLL
is committed, loaded or run. They show that a version below its series' floor is
printed and rejected, the floor and later versions are printed and accepted, and
a missing file or missing, conflicting, cut-off or non-DLL evidence fails.

The last class reads the shared Windows build action as text and fails when its
staging step no longer runs the check on Qt6Core.dll after windeployqt, or no
longer stops on its exit code.

stdlib unittest — pytest is not available in CI. Run directly
(`python3 .scripts/tests/test_check_bundled_qt.py`) or via
`python3 -m unittest`.
"""
from __future__ import annotations

import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parent.parent.parent
CHECK_PATH = "packaging/windows/check-bundled-qt.py"
CHECK = REPO / CHECK_PATH
ACTION = REPO / ".github" / "actions" / "windows-build" / "action.yml"

DLL_HEADER = b"MZ\x90\x00" + b"\x00" * 60
FILLER = b"\x00KERNEL32.dll\x00QXmlStreamReader\x00" + "VS_VERSION_INFO\0".encode("utf-16-le")

# A product version no test expects: the check must read the file version.
OTHER_FIELD_VERSION = (1, 2, 3)


def version_info(version: tuple[int, int, int], struc_version: int = 0x00010000) -> bytes:
    """A 52-byte VS_FIXEDFILEINFO carrying version as its file version."""
    major, minor, patch = version
    other_major, other_minor, other_patch = OTHER_FIELD_VERSION
    return struct.pack(
        "<13I",
        0xFEEF04BD,  # dwSignature
        struc_version,  # dwStrucVersion
        major << 16 | minor,  # dwFileVersionMS
        patch << 16,  # dwFileVersionLS
        other_major << 16 | other_minor,  # dwProductVersionMS
        other_patch << 16,  # dwProductVersionLS
        0x3F,  # dwFileFlagsMask
        0,  # dwFileFlags
        0x40004,  # dwFileOS: VOS_NT_WINDOWS32
        2,  # dwFileType: VFT_DLL
        0,  # dwFileSubtype
        0,  # dwFileDateMS
        0,  # dwFileDateLS
    )


def fake_dll(*parts: bytes, header: bytes = DLL_HEADER) -> bytes:
    body = header + FILLER
    for part in parts:
        body += part + FILLER
    return body


class TestCheckBundledQt(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.dir = pathlib.Path(self._tmp.name)

    def stage(self, data: bytes, name: str = "Qt6Core.dll") -> pathlib.Path:
        path = self.dir / name
        path.write_bytes(data)
        return path

    def run_check(self, *argv: object, **env: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            [sys.executable, str(CHECK), *map(str, argv)],
            capture_output=True,
            text=True,
            check=False,
            env={**os.environ, **env},
        )

    def assert_accepted(self, version: tuple[int, int, int]) -> None:
        text = ".".join(map(str, version))
        with self.subTest(version=text):
            result = self.run_check(self.stage(fake_dll(version_info(version))))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Qt %s (ok" % text, result.stdout)

    def assert_too_old(self, version: tuple[int, int, int]) -> None:
        text = ".".join(map(str, version))
        with self.subTest(version=text):
            result = self.run_check(self.stage(fake_dll(version_info(version))))
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("Qt %s (too old" % text, result.stdout)

    def assert_no_verdict(self, result: subprocess.CompletedProcess, message: str) -> None:
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn(message, result.stderr)
        self.assertEqual(result.stdout, "")

    def test_floor_of_each_series_is_accepted(self) -> None:
        for version in ((6, 8, 9), (6, 11, 2), (6, 12, 0)):
            self.assert_accepted(version)

    def test_one_below_a_series_floor_is_rejected(self) -> None:
        for version in ((6, 8, 8), (6, 11, 1)):
            self.assert_too_old(version)

    def test_series_without_a_reported_fix_is_rejected(self) -> None:
        # A high patch number does not help a series that has no floor of its own.
        for version in ((6, 7, 3), (6, 9, 9), (6, 10, 0), (6, 10, 12), (5, 15, 19), (0, 0, 0)):
            self.assert_too_old(version)

    def test_versions_are_compared_as_numbers(self) -> None:
        # 10 is later than 9 even though "10" < "9" as text.
        for version in ((6, 8, 10), (6, 11, 10)):
            self.assert_accepted(version)

    def test_versions_after_the_last_floor_are_accepted(self) -> None:
        for version in ((6, 12, 1), (6, 13, 0), (6, 100, 0), (7, 0, 0)):
            self.assert_accepted(version)

    def test_file_name_does_not_supply_the_version(self) -> None:
        # The name claims a new release; the bytes carry an old one.
        path = self.stage(fake_dll(version_info((6, 8, 3))), name="Qt6Core-6.12.1.dll")
        result = self.run_check(path)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("Qt 6.8.3 (too old", result.stdout)

    def test_rejection_says_the_fix_is_only_reported(self) -> None:
        result = self.run_check(self.stage(fake_dll(version_info((6, 11, 1)))))
        self.assertIn("reported to fix CVE-2026-16762", result.stdout)
        for floor in ("6.8.9", "6.11.2", "6.12.0"):
            self.assertIn(floor, result.stdout)

    def test_missing_file_fails(self) -> None:
        self.assert_no_verdict(self.run_check(self.dir / "Qt6Core.dll"), "cannot read")

    def test_empty_path_fails(self) -> None:
        self.assert_no_verdict(self.run_check(""), "cannot read")

    def test_missing_argument_fails(self) -> None:
        self.assert_no_verdict(self.run_check(), "usage")

    def test_directory_fails(self) -> None:
        self.assert_no_verdict(self.run_check(self.dir), "cannot read")

    def test_non_dll_fails(self) -> None:
        data = fake_dll(version_info((6, 12, 1)), header=b"\x7fELF" + b"\x00" * 60)
        self.assert_no_verdict(self.run_check(self.stage(data)), "not a Windows DLL")

    def test_empty_file_fails(self) -> None:
        self.assert_no_verdict(self.run_check(self.stage(b"")), "not a Windows DLL")

    def test_no_version_fails(self) -> None:
        self.assert_no_verdict(self.run_check(self.stage(fake_dll())), "no file version found")

    def test_version_text_alone_is_not_evidence(self) -> None:
        data = fake_dll(b"Qt 6.12.1\x00", "FileVersion\0006.12.1.0\0".encode("utf-16-le"))
        self.assert_no_verdict(self.run_check(self.stage(data)), "no file version found")

    def test_signature_without_the_structure_version_is_not_evidence(self) -> None:
        data = fake_dll(version_info((6, 12, 1), struc_version=0))
        self.assert_no_verdict(self.run_check(self.stage(data)), "no file version found")

    def test_truncated_structure_is_not_evidence(self) -> None:
        # Cut after the signature, inside the version, after it, and one byte short.
        whole = version_info((6, 12, 1))
        for length in (4, 8, 12, 16, len(whole) - 1):
            with self.subTest(length=length):
                data = DLL_HEADER + FILLER + whole[:length]
                self.assert_no_verdict(self.run_check(self.stage(data)), "no file version found")

    def test_structure_at_the_end_of_the_file_is_read(self) -> None:
        # The whole structure with nothing after it: the other side of the cut above.
        result = self.run_check(self.stage(DLL_HEADER + FILLER + version_info((6, 12, 1))))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_conflicting_versions_fail(self) -> None:
        # In either order, and also when both versions would pass on their own.
        for pair in (((6, 8, 8), (6, 12, 1)), ((6, 12, 1), (6, 8, 8)), ((6, 12, 0), (6, 12, 1))):
            with self.subTest(pair=pair):
                result = self.run_check(self.stage(fake_dll(*map(version_info, pair))))
                self.assert_no_verdict(result, "more than one file version")
                for version in pair:
                    self.assertIn(".".join(map(str, version)), result.stderr)

    def test_repeated_identical_version_is_not_a_conflict(self) -> None:
        data = fake_dll(version_info((6, 12, 1)), version_info((6, 12, 1)))
        result = self.run_check(self.stage(data))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_path_the_console_cannot_print_does_not_change_the_verdict(self) -> None:
        path = self.stage(fake_dll(version_info((6, 12, 1))), name="Qt6Cor\u00e9.dll")
        result = self.run_check(path, PYTHONIOENCODING="ascii")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_newline_in_the_path_stays_on_one_line(self) -> None:
        result = self.run_check(self.dir / "absent\nQt 6.12.1 (ok)")
        self.assert_no_verdict(result, "cannot read")
        self.assertEqual(len(result.stderr.splitlines()), 1, result.stderr)


CALL = "python %s dist/kartend/Qt6Core.dll" % CHECK_PATH
STOP_ON_FAILURE = "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }"


def staging_fault(action: str) -> str:
    """Return what is wrong with the staging step's checks, or "" when nothing is."""
    step = re.search(
        r"^    - name: Stage with windeployqt[^\n]*\n(.*?)(?=^    - |\Z)", action, re.M | re.S
    )
    if not step:
        return "no staging step"
    if re.search(r"^\s*continue-on-error:", step.group(1), re.M):
        return "the step may continue on error"
    _, found, script = step.group(1).partition("      run: |\n")
    if not found:
        return "the staging step has no script"
    lines = [line.strip() for line in script.splitlines()]
    lines = [line for line in lines if line and not line.startswith("#")]
    deployed = [i for i, line in enumerate(lines) if line.startswith("windeployqt ")]
    if not deployed:
        return "windeployqt is not run"
    if CALL not in lines:
        return "the check is not run on Qt6Core.dll"
    if lines.index(CALL) < deployed[-1]:
        return "the check runs before windeployqt"
    for i, line in enumerate(lines):
        if line.startswith("python ") and lines[i + 1 : i + 2] != [STOP_ON_FAILURE]:
            return "no exit code check after: " + line
    return ""


class TestStagingStepRunsTheCheck(unittest.TestCase):
    def setUp(self) -> None:
        self.action = ACTION.read_text(encoding="utf-8")

    def changed(self, old: str, new: str) -> str:
        self.assertEqual(self.action.count(old), 1, old)
        return self.action.replace(old, new)

    def test_real_action_runs_the_check_after_windeployqt(self) -> None:
        self.assertEqual(staging_fault(self.action), "")

    def test_a_step_that_lost_the_check_is_noticed(self) -> None:
        deploy = "windeployqt --release --no-translations dist\\kartend\\kartend.exe"
        checked_call = "%s\n        %s" % (CALL, STOP_ON_FAILURE)
        early = self.changed("        %s\n" % checked_call, "").replace(
            deploy, "%s\n        %s" % (checked_call, deploy)
        )
        cases = {
            "call removed": (self.changed(CALL, ""), "not run on Qt6Core.dll"),
            "call commented out": (self.changed(CALL, "# " + CALL), "not run on Qt6Core.dll"),
            "other file": (
                self.changed(CALL, CALL.replace("Qt6Core", "Qt6Gui")),
                "not run on Qt6Core.dll",
            ),
            "failure ignored": (self.changed(CALL, CALL + "; exit 0"), "not run on Qt6Core.dll"),
            "call before windeployqt": (early, "before windeployqt"),
            "exit code not checked": (self.changed(checked_call, CALL), "no exit code check"),
            "step continues on error": (
                self.changed(
                    "      if: inputs.stage == 'true'\n",
                    "      if: inputs.stage == 'true'\n      continue-on-error: true\n",
                ),
                "continue on error",
            ),
        }
        for name, (action, fault) in cases.items():
            with self.subTest(name):
                self.assertIn(fault, staging_fault(action))


if __name__ == "__main__":
    unittest.main()
