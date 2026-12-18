#!/usr/bin/env python3
"""Exercise the ASan/UBSan workflow step with CTest and a 3.20 stand-in."""
from __future__ import annotations

import os
from pathlib import Path
import re
import subprocess
import tempfile
import textwrap
import unittest
import xml.etree.ElementTree as ET

REPO = Path(__file__).resolve().parents[2]
WORKFLOW = (REPO / ".github/workflows/build.yml").read_text(encoding="utf-8")
JOB = re.search(r"(?ms)^  sanitizers:\n(.*?)(?=^  [\w-]+:)", WORKFLOW)[1]
TEST_STEP, UPLOAD_STEP = re.search(
    r"(?ms)^      - name: Run Tests \(ASan/UBSan\)\n(.*?)"
    r"^      - name: Upload ASan/UBSan JUnit report\n(.*?)(?=^      - name:)",
    JOB,
).groups()
COMMAND = textwrap.dedent(re.search(r"(?ms)^        run: \|\n(.*)", TEST_STEP)[1])
REPORT = "build/Sanitize/ctest-junit.xml"


class TestSanitizerReport(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix=".sanitizer-report-", dir=REPO)
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.build = self.root / "build/Sanitize"
        self.build.mkdir(parents=True)
        self.report = self.root / REPORT
        elsewhere = self.root / "elsewhere"
        (elsewhere / "build/Sanitize").mkdir(parents=True)
        self.env = dict(os.environ, HOME=str(self.root), CDPATH=str(elsewhere))

    def run_step(self):
        self.assertRegex(TEST_STEP, r"(?m)^        shell: bash$")
        return subprocess.run(
            ["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", COMMAND],
            cwd=self.root, env=self.env, capture_output=True, text=True, timeout=15,
        )

    def fake_ctest(self, banner, probe_status=0, test_status=0):
        bin_dir = self.root / "bin"
        bin_dir.mkdir(exist_ok=True)
        ctest = bin_dir / "ctest"
        ctest.write_text(
            "#!/usr/bin/env python3\n"
            "import sys\n"
            "if sys.argv[1:] == ['--version']:\n"
            f"    sys.stdout.write({banner!r})\n"
            f"    sys.exit({probe_status})\n"
            "print(repr(sys.argv[1:]))\n"
            f"sys.exit({test_status})\n",
            encoding="utf-8",
        )
        ctest.chmod(0o755)
        self.env["PATH"] = str(bin_dir) + os.pathsep + os.environ["PATH"]

    def test_ctest_320_omits_junit_and_preserves_status(self):
        for status in (0, 19):
            with self.subTest(status=status):
                self.fake_ctest("ctest version 3.20.6\n\nCMake suite\n", test_status=status)
                result = self.run_step()
                self.assertEqual(result.returncode, status, result.stderr)
                self.assertEqual(result.stdout.strip(), "['--output-on-failure', '-LE', 'benchmark']")
                self.assertFalse(self.report.exists())

    def test_version_boundary(self):
        for version in ("3.21.0", "3.210.0", "4.0.0-rc1"):
            with self.subTest(version=version):
                self.fake_ctest(f"ctest version {version}\n")
                result = self.run_step()
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(
                    result.stdout.strip(),
                    "['--output-on-failure', '-LE', 'benchmark', '--output-junit', 'ctest-junit.xml']",
                )

    def test_invalid_or_failed_version_probe_does_not_run_tests(self):
        for banner, status in (
            ("", 0),
            ("ctest version 3.21", 0),
            ("ctest version \n3.21.0", 0),
            ("other-ctest version 3.21.0\n", 0),
            ("ctest version 3.21.0\n", 23),
        ):
            with self.subTest(banner=banner, status=status):
                self.fake_ctest(banner, probe_status=status)
                result = self.run_step()
                self.assertEqual(result.returncode, status or 1, result.stderr)
                expected = "" if status else "::error::Could not parse the CTest version"
                self.assertEqual(result.stdout.strip(), expected)
                self.assertFalse(self.report.exists())

    def test_unavailable_build_directory_does_not_run_tests(self):
        self.fake_ctest("ctest version 3.21.0\n")
        self.build.rmdir()
        for kind in ("missing", "file", "symlink to a file"):
            with self.subTest(kind=kind):
                if kind == "file":
                    self.build.touch()
                if kind == "symlink to a file":
                    target = self.build.rename(self.root / "file")
                    self.build.symlink_to(target)
                result = self.run_step()
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                self.assertFalse(self.report.exists())

    def test_real_ctest_writes_junit_and_preserves_status(self):
        fixture = self.build / "CTestTestfile.cmake"
        for name, command, fails in (
            ("SanitizerFixturePass", "/bin/true", False),
            ("SanitizerFixtureFail", "/bin/false", True),
            ("SanitizerFixtureTimeout", "/bin/sleep 10", True),
        ):
            with self.subTest(name=name):
                fixture.write_text(
                    f"add_test({name} {command})\n"
                    f"set_tests_properties({name} PROPERTIES TIMEOUT 1)\n",
                    encoding="utf-8",
                )
                direct = subprocess.run(
                    ["ctest", "--output-on-failure", "-LE", "benchmark"],
                    cwd=self.build, env=self.env, capture_output=True, text=True, timeout=15,
                )
                if fails:
                    self.assertNotEqual(direct.returncode, 0, direct.stdout + direct.stderr)
                else:
                    self.assertEqual(direct.returncode, 0, direct.stdout + direct.stderr)
                result = self.run_step()
                self.assertEqual(result.returncode, direct.returncode, result.stdout + result.stderr)
                case = ET.parse(self.report).find(f".//testcase[@name='{name}']")
                self.assertIsNotNone(case)
                self.assertEqual(case.find("failure") is not None, fails)
                self.report.unlink()

    def test_upload_condition_covers_success_and_failure_on_both_triggers(self):
        self.assertRegex(WORKFLOW, r"(?m)^on:\n(?:  #.*\n)*  push:\n    branches: \[ main,")
        self.assertRegex(WORKFLOW, r"(?m)^  pull_request:\n    branches: \[ main \]")
        self.assertNotRegex(JOB, r"(?m)^    if:")
        self.assertNotRegex(TEST_STEP, r"(?m)^        (if|continue-on-error):")
        self.assertRegex(UPLOAD_STEP, r"(?m)^        uses: actions/upload-artifact@")
        self.assertIn(f"\n          path: {REPORT}\n", UPLOAD_STEP)
        # GitHub's !cancelled() status function overrides implicit success().
        # The remaining predicates require a matching trigger and a report.
        condition = re.search(r"(?ms)^        if: >-\n(.*?)^        uses:", UPLOAD_STEP)[1]
        self.assertEqual(
            " ".join(condition.split()),
            "${{ !cancelled() && (github.event_name == 'pull_request' || "
            "(github.event_name == 'push' && github.ref == 'refs/heads/main')) && "
            f"hashFiles('{REPORT}') != '' " + "}}",
        )


if __name__ == "__main__":
    unittest.main()
