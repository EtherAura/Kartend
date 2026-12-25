#!/usr/bin/env python3
"""Offline test of `smoke-test.sh --check-extract-cache present|absent`.

Runs the real smoke-test.sh against tiny executables written to a temporary
directory, each standing in for an AppImage started with
`--appimage-extract-and-run --version`: one that leaves its
appimage_extracted_* directory in TMPDIR, one that removes it, ones that leave
a file or a symlink of that name instead, ones that fail, hang or print
something other than the version line, and ones that remove their TMPDIR or
replace it with a symlink so it cannot be listed afterwards. A stand-in for
find, put first on PATH, fails the scan after part of a list or none. This
proves the checker, not a real
AppImage: nothing here builds, downloads or starts one.

Also tests that build-appimage.sh runs that check, with `present`, on the
AppImage it built and before the file gets its final name: its smoke-test step
is read, and run on the same stand-ins.
"""

import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SMOKE = Path(__file__).resolve().parent.parent / "smoke-test.sh"
BUILDER = SMOKE.with_name("build-appimage.sh")
BASH = shutil.which("bash")
LEFTOVER = "appimage_extracted_0123abcd"

# Every fixture records what it was started with, then does its part.
_RECORD = r"""#!/bin/sh
{
  printf 'args=%s\n' "$*"
  printf 'tmpdir=%s\n' "${TMPDIR-}"
  printf 'home=%s\n' "${HOME-}"
  printf 'platform=%s\n' "${QT_QPA_PLATFORM-}"
  printf 'no_cleanup=%s\n' "${NO_CLEANUP-<unset>}"
  printf 'tmp_entries=%s\n' "$(ls -A "$TMPDIR" | wc -l)"
} >"$FIXTURE_RECORD"
"""

_VERSION = "echo 'kartend 0.0.22'\n"

FIXTURES = {
    # A release whose runtime leaves the unpacked copy behind, read-only
    # parts included.
    "retained": _RECORD
    + f'mkdir -p "$TMPDIR/{LEFTOVER}/usr/bin"\n'
    + f'chmod 0500 "$TMPDIR/{LEFTOVER}/usr/bin" "$TMPDIR/{LEFTOVER}/usr"\n'
    + _VERSION,
    # A release that removes it when the app exits.
    "removed": _RECORD
    + f'mkdir -p "$TMPDIR/{LEFTOVER}/usr/bin"\n'
    + f'rm -rf "$TMPDIR/{LEFTOVER}"\n'
    + _VERSION,
    # Entries of that name that are not an unpacked directory.
    "leftover-file": _RECORD + f'echo stale >"$TMPDIR/{LEFTOVER}"\n' + _VERSION,
    "leftover-link-out": _RECORD + f'ln -s "$FIXTURE_OUTSIDE" "$TMPDIR/{LEFTOVER}"\n' + _VERSION,
    "leftover-dangling": _RECORD + f'ln -s "$TMPDIR/gone" "$TMPDIR/{LEFTOVER}"\n' + _VERSION,
    # Starts fail; neither leaves anything that could look like a pass.
    "fails": _RECORD + "echo 'cannot start' >&2\nexit 3\n",
    "fails-retained": _RECORD + f'mkdir -p "$TMPDIR/{LEFTOVER}"\n' + "exit 1\n",
    "hangs": _RECORD + "exec sleep 60\n",
    # Exit 0 without the version line.
    "not-kartend": _RECORD + "echo 'something else 1.0'\n",
    "kartend-not-version": _RECORD + "echo 'Kartend could not read its settings'\n",
    "version-suffix": _RECORD + "echo 'kartend 0.0.22-dirty'\n",
    "version-twice": _RECORD + _VERSION + _VERSION,
    # A clean start whose TMPDIR cannot be listed afterwards: it leaves the
    # unpacked copy, then removes the whole private TMPDIR it was given.
    "tmpdir-gone": _RECORD
    + f'mkdir -p "$TMPDIR/{LEFTOVER}/usr/bin"\n'
    + 'rm -rf "$TMPDIR"\n'
    + _VERSION,
    # A clean start that swaps its TMPDIR for a symlink to a directory that
    # does hold the unpacked copy; find -P would not enter the link.
    "tmpdir-swapped": _RECORD
    + f'mkdir -p "$TMPDIR/{LEFTOVER}/usr/bin"\n'
    + 'mv "$TMPDIR" "$TMPDIR.real"\n'
    + 'ln -s "$TMPDIR.real" "$TMPDIR"\n'
    + _VERSION,
}

# Put first on PATH, this stands in for find only for the checker's scan (the
# one call with -printf): it prints a partial list, or nothing, then fails the
# way find does when it cannot read a directory. Every other call goes to the
# real find.
_FAILING_FIND = r"""#!/bin/sh
for arg in "$@"; do
  if [ "$arg" = -printf ]; then
    if [ "$FAKE_FIND_PARTIAL" = 1 ]; then
      printf 'd/appimage_extracted_partial\000'
    fi
    echo 'find: simulated read error' >&2
    exit 1
  fi
done
exec "$REAL_FIND" "$@"
"""


@unittest.skipUnless(BASH and sys.platform.startswith("linux"), "needs bash on Linux")
class ExtractCacheCheck(unittest.TestCase):
    def setUp(self):
        # Spaces on purpose: every path the checker handles must be quoted.
        self.workspace = Path(tempfile.mkdtemp(prefix="kartend extract cache "))
        self.addCleanup(shutil.rmtree, self.workspace, ignore_errors=True)
        self.outer_tmp = self.workspace / "outer tmp"
        self.outer_tmp.mkdir()
        # Not the checker's: must survive its cleanup.
        self.sentinel = self.outer_tmp / "not-the-checkers.txt"
        self.sentinel.write_text("keep\n")
        # Outside the checker's workspace, read-only; a symlink left in TMPDIR
        # points here, and neither inspection nor cleanup may touch it.
        self.outside = self.workspace / "outside target"
        self.outside.mkdir()
        (self.outside / "keep.txt").write_text("outside\n")
        self.outside.chmod(0o500)
        self.addCleanup(self.outside.chmod, 0o700)
        self.record = self.workspace / "record.txt"
        fixture_dir = self.workspace / "fixture dir"
        fixture_dir.mkdir()
        self.fixtures = {}
        for name, body in FIXTURES.items():
            path = fixture_dir / f"Kartend {name}.AppImage"
            path.write_text(body)
            path.chmod(stat.S_IRWXU)
            self.fixtures[name] = path
        self.failing_find_dir = self.workspace / "failing find"
        self.failing_find_dir.mkdir()
        failing_find = self.failing_find_dir / "find"
        failing_find.write_text(_FAILING_FIND)
        failing_find.chmod(stat.S_IRWXU)

    def run_smoke(self, *args, failing_find=None):
        env = dict(os.environ)
        env["TMPDIR"] = str(self.outer_tmp)
        env["NO_CLEANUP"] = "1"
        env["FIXTURE_RECORD"] = str(self.record)
        env["FIXTURE_OUTSIDE"] = str(self.outside)
        if failing_find is not None:
            real_find = shutil.which("find")
            self.assertIsNotNone(real_find)
            env["REAL_FIND"] = real_find
            env["FAKE_FIND_PARTIAL"] = "1" if failing_find == "partial" else "0"
            env["PATH"] = f"{self.failing_find_dir}{os.pathsep}{env.get('PATH', '')}"
        proc = subprocess.run(
            [BASH, str(SMOKE), *args],
            env=env,
            capture_output=True,
            text=True,
            timeout=90,
        )
        # Whatever the verdict, the checker removed its own workspace and
        # nothing else.
        self.assertEqual(sorted(p.name for p in self.outer_tmp.iterdir()), [self.sentinel.name], proc.stderr)
        self.assertEqual(self.sentinel.read_text(), "keep\n")
        self.assertEqual(stat.S_IMODE(self.outside.stat().st_mode), 0o500)
        self.assertEqual([p.name for p in self.outside.iterdir()], ["keep.txt"])
        self.assertEqual((self.outside / "keep.txt").read_text(), "outside\n")
        return proc

    def run_check(self, fixture, expectation, *extra, failing_find=None):
        return self.run_smoke(
            "--check-extract-cache", expectation, *extra, str(self.fixtures[fixture]), failing_find=failing_find
        )

    def assert_no_cache_verdict(self, proc):
        self.assertNotIn("ok: extract cache", proc.stderr)
        self.assertNotIn("entry stayed after the app exited", proc.stderr)
        self.assertNotIn("holds no unpacked", proc.stderr)

    def recorded(self):
        lines = self.record.read_text().splitlines()
        return dict(line.split("=", 1) for line in lines)

    def assert_passes(self, proc):
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("passed:", proc.stderr)
        self.assertNotIn("FAIL", proc.stderr)

    def assert_fails(self, proc, message):
        self.assertEqual(proc.returncode, 1, proc.stderr)
        self.assertIn("FAIL:", proc.stderr)
        self.assertIn(message, proc.stderr)
        self.assertNotIn("passed:", proc.stderr)

    def assert_refused(self, proc, message):
        # Refused before anything started: not even the fixture ran.
        self.assertEqual(proc.returncode, 1, proc.stderr)
        self.assertIn(message, proc.stderr)
        self.assertNotIn("passed:", proc.stderr)
        self.assertFalse(self.record.exists(), proc.stderr)

    def test_retained_copy_matches_present(self):
        proc = self.run_check("retained", "present")
        self.assert_passes(proc)
        self.assertIn(f"{LEFTOVER} (directory)", proc.stderr)

    def test_retained_copy_fails_absent(self):
        proc = self.run_check("retained", "absent")
        self.assert_fails(proc, "an appimage_extracted_* entry stayed after the app exited")
        self.assertIn(f"{LEFTOVER} (directory)", proc.stderr)

    def test_removed_copy_matches_absent(self):
        proc = self.run_check("removed", "absent")
        self.assert_passes(proc)
        self.assertIn("no appimage_extracted_* entry", proc.stderr)

    def test_removed_copy_fails_present(self):
        proc = self.run_check("removed", "present")
        self.assert_fails(proc, "no unpacked appimage_extracted_* directory")
        self.assertIn("entries found: none", proc.stderr)

    def test_non_directory_leftover_fails_absent(self):
        for fixture, kind in (
            ("leftover-file", "regular file"),
            ("leftover-link-out", "symlink"),
            ("leftover-dangling", "symlink"),
        ):
            with self.subTest(fixture=fixture):
                proc = self.run_check(fixture, "absent")
                self.assert_fails(proc, "an appimage_extracted_* entry stayed after the app exited")
                self.assertIn(f"{LEFTOVER} ({kind})", proc.stderr)

    def test_non_directory_leftover_is_not_present(self):
        # A symlink to a directory is still not the unpacked copy.
        for fixture, kind in (
            ("leftover-file", "regular file"),
            ("leftover-link-out", "symlink"),
            ("leftover-dangling", "symlink"),
        ):
            with self.subTest(fixture=fixture):
                proc = self.run_check(fixture, "present")
                self.assert_fails(proc, "no unpacked appimage_extracted_* directory")
                self.assertIn(f"entries found: {LEFTOVER} ({kind})", proc.stderr)

    def test_start_runs_isolated_and_without_no_cleanup(self):
        self.assert_passes(self.run_check("removed", "absent"))
        seen = self.recorded()
        self.assertEqual(seen["args"], "--appimage-extract-and-run --version")
        self.assertEqual(seen["no_cleanup"], "<unset>")
        self.assertEqual(seen["platform"], "offscreen")
        self.assertEqual(seen["tmp_entries"].strip(), "0")
        tmpdir = Path(seen["tmpdir"])
        self.assertEqual(tmpdir.parent.parent, self.outer_tmp)
        self.assertEqual(Path(seen["home"]).parent, tmpdir.parent)
        self.assertNotEqual(seen["home"], os.environ.get("HOME"))

    def test_failed_start_is_not_a_pass(self):
        for expectation in ("absent", "present"):
            with self.subTest(expectation=expectation):
                proc = self.run_check("fails", expectation)
                self.assert_fails(proc, "exited with status 3")
                self.assertIn("cannot start", proc.stderr)
                self.assertIn("not judged, because the start failed", proc.stderr)
                self.assert_no_cache_verdict(proc)

    def test_failed_start_with_leftover_is_not_a_pass(self):
        for expectation in ("absent", "present"):
            with self.subTest(expectation=expectation):
                proc = self.run_check("fails-retained", expectation)
                self.assert_fails(proc, "exited with status 1")
                self.assertIn("not judged, because the start failed", proc.stderr)
                self.assert_no_cache_verdict(proc)
                # A failed start's TMPDIR is not inventoried.
                self.assertNotIn(LEFTOVER, proc.stderr)

    def test_failed_start_does_not_scan(self):
        # With a scan that would fail, a failed start still reports only the
        # start: the scan never ran.
        for fixture, message in (("fails", "exited with status 3"), ("not-kartend", "not the single version line")):
            with self.subTest(fixture=fixture):
                proc = self.run_check(fixture, "absent", failing_find="partial")
                self.assert_fails(proc, message)
                self.assertNotIn("simulated read error", proc.stderr)
                self.assertNotIn("could not list", proc.stderr)
                self.assertNotIn("appimage_extracted_partial", proc.stderr)
                self.assert_no_cache_verdict(proc)

    def test_timeout_is_not_a_pass(self):
        for expectation in ("absent", "present"):
            with self.subTest(expectation=expectation):
                proc = self.run_check("hangs", expectation, "--extract-timeout", "1")
                self.assert_fails(proc, "did not finish within 1 s")
                self.assert_no_cache_verdict(proc)

    def test_failed_scan_is_not_a_pass(self):
        # The start succeeds, but its TMPDIR is gone afterwards: no cache verdict.
        for expectation in ("absent", "present"):
            with self.subTest(expectation=expectation):
                proc = self.run_check("tmpdir-gone", expectation)
                self.assert_fails(proc, "the TMPDIR of the start is gone or no longer a real directory")
                self.assertIn("ok: --appimage-extract-and-run --version: kartend 0.0.22", proc.stderr)
                self.assertIn("not judged, because the scan failed", proc.stderr)
                self.assert_no_cache_verdict(proc)
                self.assertFalse(Path(self.recorded()["tmpdir"]).exists())

    def test_symlinked_scan_root_is_not_a_pass(self):
        # The start replaced its TMPDIR with a symlink: not listed, no verdict.
        for expectation in ("absent", "present"):
            with self.subTest(expectation=expectation):
                proc = self.run_check("tmpdir-swapped", expectation)
                self.assert_fails(proc, "the TMPDIR of the start is gone or no longer a real directory")
                self.assertIn("not judged, because the scan failed", proc.stderr)
                self.assert_no_cache_verdict(proc)
                # The link and its target were both inside the checker's own
                # workspace, and both went with it.
                tmpdir = self.recorded()["tmpdir"]
                self.assertFalse(os.path.lexists(tmpdir))
                self.assertFalse(os.path.lexists(tmpdir + ".real"))

    def test_failing_find_is_not_a_pass(self):
        # find fails after printing part of a list, or nothing at all, after a
        # valid start: neither the partial list nor an empty one is judged.
        for output in ("partial", "empty"):
            for fixture, expectation in (("removed", "absent"), ("retained", "present")):
                with self.subTest(output=output, expectation=expectation):
                    proc = self.run_check(fixture, expectation, failing_find=output)
                    self.assert_fails(proc, "could not list the TMPDIR of the start")
                    self.assertIn("ok: --appimage-extract-and-run --version: kartend 0.0.22", proc.stderr)
                    self.assertIn("find: simulated read error", proc.stderr)
                    self.assertIn("not judged, because the scan failed", proc.stderr)
                    self.assertNotIn("appimage_extracted_partial", proc.stderr)
                    self.assert_no_cache_verdict(proc)

    def test_output_that_is_not_the_version_line_is_not_a_pass(self):
        for fixture in ("not-kartend", "kartend-not-version", "version-suffix", "version-twice"):
            for expectation in ("absent", "present"):
                with self.subTest(fixture=fixture, expectation=expectation):
                    proc = self.run_check(fixture, expectation)
                    self.assert_fails(proc, "not the single version line 'kartend X.Y.Z'")
                    self.assert_no_cache_verdict(proc)

    def test_expect_version_must_match_exactly(self):
        proc = self.run_check("removed", "absent", "--expect-version", "9.9.9")
        self.assert_fails(proc, "reported version 0.0.22, expected exactly 9.9.9")
        self.assert_no_cache_verdict(proc)
        for prefix in ("0.0.2", "0.0", "0", "0.0.22.1"):
            with self.subTest(prefix=prefix):
                proc = self.run_check("removed", "absent", "--expect-version", prefix)
                self.assert_fails(proc, f"reported version 0.0.22, expected exactly {prefix}")
                self.assert_no_cache_verdict(proc)
        self.assert_passes(self.run_check("removed", "absent", "--expect-version", "0.0.22"))

    def test_bad_expectation_is_refused(self):
        self.assert_refused(self.run_check("removed", "maybe"), "needs 'present' or 'absent', not 'maybe'")

    def test_empty_expectation_is_refused(self):
        self.assert_refused(self.run_check("removed", ""), "needs 'present' or 'absent', not ''")

    def test_timeout_without_cache_mode_is_refused(self):
        proc = self.run_smoke("--extract-timeout", "5", str(self.fixtures["removed"]))
        self.assert_refused(proc, "--extract-timeout applies only to --check-extract-cache")

    def test_bad_timeout_is_refused(self):
        # A leading 0 is refused by the documented policy, and never reaches
        # Bash arithmetic, where 08 would be a bad octal number.
        for value in ("0", "08", "010", "1.5", "-1", "abc", "", "1234567"):
            with self.subTest(value=value):
                proc = self.run_check("removed", "absent", "--extract-timeout", value)
                self.assert_refused(proc, "--extract-timeout needs whole seconds from 1 to 999999")
                self.assertIn(f"not '{value}'", proc.stderr)
                self.assertNotIn("value too great for base", proc.stderr)
                self.assertNotIn("syntax error", proc.stderr)

    def test_help_documents_the_mode(self):
        proc = subprocess.run([BASH, str(SMOKE), "--help"], capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0)
        self.assertIn("--check-extract-cache present|absent", proc.stdout)
        self.assertIn("--extract-timeout", proc.stdout)
        self.assertIn("unpacked appimage_extracted_*", proc.stdout)
        self.assertIn("entry of any type", proc.stdout)


# What the earlier steps of build-appimage.sh leave for its step 8.
_STEP_PRELUDE = r"""set -euo pipefail
step() { :; }
note() { printf '%s\n' "$*" >&2; }
die() { printf '%s\n' "$*" >&2; exit 1; }
HERE=$1 BUILD_DIR=$2 OUTPUT_DIR=$3 VERSION_STRING=$4
QT_DIR=/nonexistent SMOKE_TEST=1
OUTPUT="$OUTPUT_DIR/Kartend.AppImage"
PARTIAL="$OUTPUT_DIR/.Kartend.AppImage.partial"
"""

# Stands in for cmake: "builds" the probe that step 8 installs.
_STEP_CMAKE = r"""#!/bin/sh
if [ "$1" = --build ]; then
  mkdir -p "$2" && echo probe >"$2/kartend-appimage-probe"
fi
"""

# Stands in for smoke-test.sh next to the builder: records the call, passes
# the full smoke test (which needs a real AppImage) and hands the
# extract-cache check to the real script.
_STEP_SMOKE = r"""#!/bin/sh
printf '%s\n' "$*" >>"$STEP_CALLS"
case " $* " in
  *" --check-extract-cache "*) exec "$REAL_BASH" "$REAL_SMOKE" "$@" ;;
esac
"""


@unittest.skipUnless(BASH and sys.platform.startswith("linux"), "needs bash on Linux")
class BuilderRunsTheExtractCacheCheck(unittest.TestCase):
    """Step 8 of build-appimage.sh checks the documented leftover on the file it built."""

    def test_builder_checks_the_leftover_before_the_final_name(self):
        lines = BUILDER.read_text(encoding="utf-8").splitlines()
        # A call that is commented out is no call.
        code = "\n".join(line for line in lines if not line.lstrip().startswith("#"))
        call = (
            '\n  "$HERE/smoke-test.sh" --check-extract-cache present'
            ' --expect-version "$VERSION_STRING" "$PARTIAL" >&2\n'
        )
        self.assertEqual(code.count(call), 1, "build-appimage.sh does not run the extract-cache check")
        self.assertEqual(code.count("--check-extract-cache"), 1)
        packed = code.index('"$APPIMAGETOOL" --no-appstream')
        branch = code.index("\nif ((SMOKE_TEST)); then\n")
        smoke = code.index('"$HERE/smoke-test.sh" --expect-version "$VERSION_STRING" --probe', branch)
        check = code.index(call)
        skipped = code.index("\nelse\n", branch)
        final_name = code.index('\nmv -f "$PARTIAL" "$OUTPUT"')
        self.assertEqual(
            sorted((packed, branch, smoke, check, skipped, final_name)),
            [packed, branch, smoke, check, skipped, final_name],
        )

    def run_step(self, fixture, version="0.0.22"):
        """Run step 8, up to and including the rename, on a fixture as the packed AppImage."""
        text = BUILDER.read_text(encoding="utf-8")
        rename = '\nmv -f "$PARTIAL" "$OUTPUT"\n'
        start = text.index('step "8/9 smoke test"')
        body = text[start : text.index(rename, start) + len(rename)]

        workspace = Path(tempfile.mkdtemp(prefix="kartend builder step "))
        self.addCleanup(shutil.rmtree, workspace, ignore_errors=True)
        dirs = {name: workspace / name for name in ("here", "bin", "build", "output", "tmp")}
        for path in dirs.values():
            path.mkdir()
        self.output = dirs["output"] / "Kartend.AppImage"
        self.partial = dirs["output"] / ".Kartend.AppImage.partial"
        for path, script in (
            (dirs["here"] / "smoke-test.sh", _STEP_SMOKE),
            (dirs["bin"] / "cmake", _STEP_CMAKE),
            (self.partial, FIXTURES[fixture]),
        ):
            path.write_text(script)
            path.chmod(stat.S_IRWXU)
        calls = workspace / "calls.txt"
        env = dict(os.environ)
        env.update(
            PATH=f"{dirs['bin']}{os.pathsep}{env.get('PATH', '')}",
            TMPDIR=str(dirs["tmp"]),
            APPIMAGE_EXTRACT_AND_RUN="1",  # exported by the builder for its own tools
            FIXTURE_RECORD=str(workspace / "record.txt"),
            REAL_BASH=BASH,
            REAL_SMOKE=str(SMOKE),
            STEP_CALLS=str(calls),
        )
        proc = subprocess.run(
            [BASH, "-c", _STEP_PRELUDE + body, "bash"]
            + [str(dirs["here"]), str(dirs["build"]), str(dirs["output"]), version],
            env=env,
            capture_output=True,
            text=True,
            timeout=90,
        )
        self.calls = calls.read_text().splitlines()
        # stdout is only for the path of the finished AppImage.
        self.assertEqual(proc.stdout, "")
        # The copy made for the check does not stay on the build machine.
        self.assertEqual(list(dirs["tmp"].iterdir()), [])
        return proc

    def test_step_passes_when_the_copy_stays(self):
        proc = self.run_step("retained")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(len(self.calls), 2, self.calls)
        self.assertIn("--probe", self.calls[0])
        self.assertEqual(self.calls[1], f"--check-extract-cache present --expect-version 0.0.22 {self.partial}")
        self.assertIn("ok: extract cache present after exit", proc.stderr)
        self.assertTrue(self.output.exists())
        self.assertFalse(self.partial.exists())

    def test_step_fails_the_build_when_the_check_fails(self):
        for fixture, version, message in (
            ("removed", "0.0.22", "present expects the unpacked copy to stay"),
            ("leftover-file", "0.0.22", "present expects the unpacked copy to stay"),
            ("fails", "0.0.22", "exited with status 3"),
            ("retained", "0.0.2", "reported version 0.0.22, expected exactly 0.0.2"),
        ):
            with self.subTest(fixture=fixture, version=version):
                proc = self.run_step(fixture, version)
                self.assertNotEqual(proc.returncode, 0, proc.stderr)
                self.assertIn(message, proc.stderr)
                self.assertFalse(self.output.exists(), "the AppImage got its final name")


if __name__ == "__main__":
    unittest.main()
