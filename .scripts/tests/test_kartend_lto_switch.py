#!/usr/bin/env python3
"""Tests for the KARTEND_LTO switch (Kartend-un6vh).

The CMake side: the project is configured twice (configure only, no build)
into temporary build directories, Release with compile_commands.json, tests
off: once with -DKARTEND_LTO=OFF and once with the default. The OFF configure
must have no -flto in any compile command (and, with Ninja, none on any link
line in build.ninja) while keeping the other Release flags; the default
configure must still carry -flto.

The build.sh side: KARTEND_LTO in the environment is validated before any
work starts. A bad value must exit 2 with a clear message; a good one must get
past that check (shown by reaching the next validation, which then stops the
script before anything is configured or built).

stdlib unittest; no network. Skips (with a message) only when cmake itself is
missing. Run directly (`python3 .scripts/tests/test_kartend_lto_switch.py`)
or via ctest -R KartendLtoSwitch.
"""
from __future__ import annotations

import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parent.parent.parent
BUILD_SH = REPO / ".scripts" / "build.sh"
CMAKE = shutil.which("cmake")
NINJA = shutil.which("ninja")


def configure(build_dir: pathlib.Path, extra: list[str]) -> subprocess.CompletedProcess:
    args = [
        CMAKE,
        "-S",
        str(REPO),
        "-B",
        str(build_dir),
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        "-DKARTEND_BUILD_TESTS=OFF",
        "-DKARTEND_ENABLE_CCACHE=OFF",
    ]
    if NINJA:
        args += ["-G", "Ninja"]
    # The environment (CMAKE_PREFIX_PATH included, when set) passes through,
    # so the configure finds the same Qt as the main build.
    return subprocess.run(args + extra, capture_output=True, text=True, check=False)


def compile_commands(build_dir: pathlib.Path) -> list[str]:
    db = build_dir / "compile_commands.json"
    entries = json.loads(db.read_text(encoding="utf-8"))
    commands = []
    for e in entries:
        if "arguments" in e:
            commands.append(" ".join(e["arguments"]))
        else:
            commands.append(e["command"])
    return commands


@unittest.skipIf(CMAKE is None, "cmake not found in PATH; cannot configure the project")
class TestLtoConfigure(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._tmp = tempfile.TemporaryDirectory(prefix="kartend-lto-switch-")
        base = pathlib.Path(cls._tmp.name)
        cls.off_dir = base / "off"
        cls.default_dir = base / "default"
        cls.off = configure(cls.off_dir, ["-DKARTEND_LTO=OFF"])
        cls.default = configure(cls.default_dir, [])

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def _commands(self, run: subprocess.CompletedProcess, build_dir: pathlib.Path) -> list[str]:
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        commands = compile_commands(build_dir)
        # An empty database would make "no -flto" hold vacuously.
        src_commands = [c for c in commands if "/src/" in c]
        self.assertTrue(src_commands, "compile_commands.json has no src/ entries")
        return src_commands

    def test_off_has_no_flto_in_compile_commands(self) -> None:
        commands = self._commands(self.off, self.off_dir)
        offenders = [c for c in commands if "-flto" in c]
        self.assertEqual(offenders, [], "KARTEND_LTO=OFF still compiles with -flto")

    def test_off_keeps_the_other_release_flags(self) -> None:
        commands = self._commands(self.off, self.off_dir)
        for flag in ("-O3", "-DQT_NO_DEBUG", "-fstack-protector-strong"):
            with self.subTest(flag=flag):
                self.assertTrue(any(flag in c for c in commands), f"{flag} missing with LTO OFF")

    def test_default_has_flto_in_compile_commands(self) -> None:
        commands = self._commands(self.default, self.default_dir)
        self.assertTrue(any("-flto" in c for c in commands), "default configure lost -flto")

    def test_off_cache_value(self) -> None:
        self.assertEqual(self.off.returncode, 0, self.off.stdout + self.off.stderr)
        cache = (self.off_dir / "CMakeCache.txt").read_text(encoding="utf-8")
        self.assertIn("KARTEND_LTO:BOOL=OFF", cache)

    @unittest.skipIf(NINJA is None, "ninja not found; link lines are checked only in build.ninja")
    def test_link_lines(self) -> None:
        self.assertEqual(self.off.returncode, 0, self.off.stdout + self.off.stderr)
        self.assertEqual(self.default.returncode, 0, self.default.stdout + self.default.stderr)
        off_ninja = (self.off_dir / "build.ninja").read_text(encoding="utf-8")
        default_ninja = (self.default_dir / "build.ninja").read_text(encoding="utf-8")
        self.assertNotIn("-flto", off_ninja)
        self.assertIn("--gc-sections", off_ninja)
        self.assertIn("-flto", default_ninja)

    def test_reconfigure_switches_value_both_ways(self) -> None:
        # The same dir re-configured with a new value must follow it, as an
        # incremental build.sh run does.
        with tempfile.TemporaryDirectory(prefix="kartend-lto-reconf-") as d:
            build_dir = pathlib.Path(d) / "b"
            for value, want_lto in (("OFF", False), ("ON", True), ("OFF", False)):
                with self.subTest(value=value):
                    run = configure(build_dir, [f"-DKARTEND_LTO={value}"])
                    commands = self._commands(run, build_dir)
                    self.assertEqual(any("-flto" in c for c in commands), want_lto)


class TestBuildShLtoEnv(unittest.TestCase):
    """build.sh validates KARTEND_LTO before doing any work."""

    def _run(self, env_value: str | None, args: list[str]) -> subprocess.CompletedProcess:
        env = dict(os.environ)
        env.pop("KARTEND_LTO", None)
        if env_value is not None:
            env["KARTEND_LTO"] = env_value
        # A KARTEND_TIDY_ONLY_FILES without --maintenance stops build.sh right
        # after the KARTEND_LTO check (exit 1, before any configure), so a
        # value that passes the check is told apart from one that fails it.
        env["KARTEND_TIDY_ONLY_FILES"] = "/nonexistent-kartend-lto-test"
        return subprocess.run(
            ["bash", str(BUILD_SH), *args], env=env, capture_output=True, text=True, check=False
        )

    def _assert_accepted(self, r: subprocess.CompletedProcess) -> None:
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("KARTEND_TIDY_ONLY_FILES is only honored", r.stderr)
        self.assertNotIn("KARTEND_LTO must be", r.stderr)

    def _assert_rejected(self, r: subprocess.CompletedProcess) -> None:
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn("KARTEND_LTO must be ON or OFF", r.stderr)

    def test_valid_values_are_accepted(self) -> None:
        for value in (None, "", "ON", "off", "Off", "1", "0", "TRUE", "false", "yes", "No"):
            with self.subTest(value=value):
                self._assert_accepted(self._run(value, []))

    def test_no_lto_flag_is_accepted(self) -> None:
        self._assert_accepted(self._run(None, ["--no-lto"]))
        self._assert_accepted(self._run("ON", ["--no-lto"]))

    def test_invalid_values_are_rejected(self) -> None:
        for value in ("OFFF", "offline", "ON ", " off", "O\nFF", "off\n", "2", "-1", "enabled"):
            with self.subTest(value=value):
                self._assert_rejected(self._run(value, []))

    def test_invalid_value_rejected_even_with_flag(self) -> None:
        self._assert_rejected(self._run("bogus", ["--no-lto"]))

    def test_usage_documents_flag_and_env(self) -> None:
        r = subprocess.run(
            ["bash", str(BUILD_SH), "--help"], capture_output=True, text=True, check=False
        )
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("--no-lto", r.stdout)
        self.assertIn("KARTEND_LTO=ON|OFF", r.stdout)


if __name__ == "__main__":
    sys.exit(unittest.main())
