#!/usr/bin/env python3
"""Tests for CI dependency installation with apt and AppImage smoke tests with DNF.

Every Linux job installs its dependencies through that script, and the thing it
guards against (a mirror that hangs on some files) cannot be had on demand. So
these tests run the real refresh step and install script with a stand-in apt-get that hangs
while a named mirror is first in the list, and assert what the script ran, in
which order, the list it left and its exit status.

The Fedora tests substitute DNF and shorten the download and install deadlines.
They need no container, root privileges or network.

stdlib unittest — pytest is not available in CI. Run directly
(`python3 .scripts/tests/test_install_deps.py`) or via `python3 -m unittest`.
"""
from __future__ import annotations

import os
import pathlib
import shutil
import subprocess
import tempfile
import textwrap
import unittest

REPO = pathlib.Path(__file__).resolve().parent.parent.parent
SCRIPT = REPO / ".github" / "actions" / "install-deps" / "install-packages.sh"
ACTION = SCRIPT.with_name("action.yml")
UPDATE_FLAGS = "-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30"
A, B, C = "http://a.example/ubuntu/", "https://b.example/ubuntu/", "http://c.example/ubuntu/"

# The stand-in apt-get: appends "<first mirror> <its arguments>" to calls.log. A download hangs while the first
# mirror is one named in $HANGS (or always, with no list, when $HANGS says "nolist"); $FAIL_DOWNLOAD and
# $FAIL_INSTALL make that phase exit 100.
APT_GET = r"""#!/bin/sh
here="$(dirname "$0")"
first="$(awk '$1 ~ /^https?:/ { print $1; exit }' "$APT_MIRRORS_FILE" 2>/dev/null)"
log="$here/calls.log"
first_call=
[ -e "$log" ] || first_call=1
echo "${first:-nolist} frontend=${DEBIAN_FRONTEND:-unset} $*" >> "$log"
case " $* " in
*" update "*)
    [ -z "${FAIL_UPDATE:-}" ] || exit 100
    if [ -n "${HANG_UPDATE_ONCE:-}" ] && [ -n "$first_call" ]; then
        exec sleep 60
    fi
    for mirror in ${HANG_UPDATE:-}; do
        [ "$mirror" = "${first:-nolist}" ] && exec sleep 60
    done ;;
*" --download-only "*)
    [ -z "${FAIL_DOWNLOAD:-}" ] || exit 100
    for mirror in ${HANGS:-}; do
        [ "$mirror" = "${first:-nolist}" ] && exec sleep 60
    done ;;
*)
    [ -z "${FAIL_INSTALL:-}" ] || exit 100 ;;
esac
exit 0
"""

# Intercept privileged operations and shorten the action's production bounds
# while still letting GNU timeout produce the timeout status.
UPDATE_TOOLS = {
    "sudo": r"""case "$1" in
rm) [ "$2" = -f ] ;;
install) [ -z "${FAIL_MIRROR_WRITE:-}" ] && exec "$@" ;;
apt-get) exec "$@" ;;
*) exit 2 ;;
esac
""",
    "timeout": r"""[ "$1" = 120 ] || exit 2
shift
exec "$REAL_TIMEOUT" 1 "$@"
""",
    "sleep": '[ "$1" = 5 ]\n',
}


class InstallPackages(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)
        self.list = self.dir / "apt-mirrors.txt"
        (self.dir / "apt-get").write_text(APT_GET)
        (self.dir / "apt-get").chmod(0o755)

    def tearDown(self):
        self.tmp.cleanup()

    def write_list(self, *urls: str) -> str:
        text = "".join(f"{url}\tpriority:{n}\n" for n, url in enumerate(urls, 1))
        self.list.write_text(text)
        return text

    def run_script(self, *packages: str, **env: str) -> subprocess.CompletedProcess:
        settings = {"APT_MIRRORS_FILE": str(self.list), "APT_GET": str(self.dir / "apt-get"), "APT_SUDO": "",
                    "APT_MIRROR_FALLBACKS": "", "INSTALL_TIMEOUT": "30", "DOWNLOAD_ATTEMPT_SECONDS": "1"}
        settings.update(env)
        return subprocess.run(["bash", str(SCRIPT), *packages], env=dict(os.environ, **settings), capture_output=True,
                              text=True, check=False, timeout=120)

    def calls(self) -> list[str]:
        log = self.dir / "calls.log"
        return log.read_text().splitlines() if log.exists() else []

    def urls(self) -> list[str]:
        return [line.split("\t")[0] for line in self.list.read_text().splitlines()]

    def run_update(self, **env: str) -> subprocess.CompletedProcess:
        tools = self.dir / "tools"
        tools.mkdir(exist_ok=True)
        for name, body in UPDATE_TOOLS.items():
            tool = tools / name
            tool.write_text("#!/bin/sh\n" + body)
            tool.chmod(0o755)
        # Keep the apt stand-in's long sleep distinct from the action's retry pause.
        apt_get = tools / "apt-get"
        apt_get.write_text(APT_GET.replace("exec sleep", 'exec "$REAL_SLEEP"'))
        apt_get.chmod(0o755)
        step = ACTION.read_text().split("    - name: Update apt package index\n", 1)[1]
        body, step_env = step.split("      run: |\n", 1)[1].split("      env:\n", 1)
        opts = step_env.split("        APT_OPTS: >-\n", 1)[1].split("\n\n", 1)[0]
        settings = dict(os.environ, PATH=f"{tools}:{os.environ['PATH']}", REAL_TIMEOUT=shutil.which("timeout"),
                        REAL_SLEEP=shutil.which("sleep"), APT_MIRRORS_FILE=str(self.list),
                        APT_GET="apt-get", APT_SUDO="sudo", APT_MIRROR_FALLBACKS=C,
                        APT_OPTS=" ".join(opts.split()), GITHUB_WORKSPACE=str(REPO),
                        GITHUB_ACTION_PATH=str(SCRIPT.parent))
        for name in ("DEBIAN_FRONTEND", "FAIL_UPDATE", "FAIL_MIRROR_WRITE", "HANG_UPDATE", "HANG_UPDATE_ONCE"):
            settings.pop(name, None)
        settings.update(env)
        return subprocess.run(["bash", "-e", "-o", "pipefail", "-c", textwrap.dedent(body)],
                              env=settings, capture_output=True, text=True, check=False, timeout=10)

    def assert_updates(self, *mirrors):
        self.assertEqual((self.dir / "tools" / "calls.log").read_text().splitlines(),
                         [f"{mirror} frontend=unset {UPDATE_FLAGS} update -qq" for mirror in mirrors])

    def test_update_timeout_rotates_to_the_next_listed_mirror(self):
        # A mirror-list path can contain whitespace, and its final line need
        # not end in a newline. Exercise the nested composite path fallback.
        self.list = self.dir / "apt mirrors.txt"
        self.list.write_text(f"# configured mirrors\n{A}\tpriority:1\n{B}\tpriority:2")
        done = self.run_update(HANG_UPDATE=A, GITHUB_ACTION_PATH=str(SCRIPT.parent.parent / "script-lint"))
        self.assert_updates(A, B)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual(self.urls(), [B, A])

    def test_healthy_update_runs_once_and_keeps_the_mirror_list(self):
        before = self.write_list(A, B)
        done = self.run_update()
        self.assert_updates(A)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual(self.list.read_text(), before)
        self.assertEqual(done.stdout + done.stderr, "")

    def test_two_timed_out_updates_fail_visibly_without_installing(self):
        self.write_list(A, B)
        done = self.run_update(HANG_UPDATE=f"{A} {B}")
        self.assert_updates(A, B)
        self.assertEqual(done.returncode, 124, done.stdout + done.stderr)
        self.assertIn("::error title=apt index refresh failed::", done.stderr)

    def test_apt_update_failure_keeps_mirror_order_and_fails_without_installing(self):
        before = self.write_list(A, B)
        done = self.run_update(FAIL_UPDATE="1")
        self.assert_updates(A, A)
        self.assertEqual(done.returncode, 100, done.stdout + done.stderr)
        self.assertIn("exit 100", done.stderr)
        self.assertEqual(self.list.read_text(), before)

    def test_update_retries_without_a_mirror_list(self):
        done = self.run_update(HANG_UPDATE_ONCE="1")
        self.assert_updates("nolist", "nolist")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertFalse(self.list.exists())

    def test_update_retries_when_the_mirror_listing_cannot_be_used(self):
        for kind in ("empty", "directory", "single", "unwritable", "symlink"):
            with self.subTest(kind=kind):
                self.list = self.dir / kind
                target = self.list
                settings = {}
                if kind == "directory":
                    self.list.mkdir()
                    before, first = None, "nolist"
                elif kind == "empty":
                    before, first = self.write_list(), "nolist"
                elif kind == "single":
                    before, first = self.write_list(A), A
                elif kind == "unwritable":
                    before, first = self.write_list(A, B), A
                    settings["FAIL_MIRROR_WRITE"] = "1"
                else:
                    target = self.dir / "target"
                    before, first = f"{A}\n{B}\n", A
                    target.write_text(before)
                    self.list.symlink_to(target)
                done = self.run_update(HANG_UPDATE_ONCE="1", **settings)
                self.assert_updates(first, first)
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
                self.assertNotIn("::warning", done.stdout)
                if before is not None:
                    self.assertEqual(target.read_text(), before)
                if kind == "symlink":
                    self.assertTrue(self.list.is_symlink())
                (self.dir / "tools" / "calls.log").unlink()

    def test_healthy_mirror_one_download_one_install_and_the_list_is_left(self):
        before = self.write_list(A, B)
        done = self.run_script("cmake", "ninja-build", APT_OPTS="-o Acquire::Retries=3", RECOMMENDS_OPT="--no-install-recommends")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        flags = "frontend=noninteractive -o Acquire::Retries=3 --no-install-recommends install -y"
        self.assertEqual(self.calls(), [f"{A} {flags} --download-only cmake ninja-build", f"{A} {flags} cmake ninja-build"])
        self.assertEqual(self.list.read_text(), before)
        self.assertNotIn("::warning", done.stdout)

    def test_a_mirror_that_hangs_is_left_behind_and_the_download_carries_on(self):
        self.write_list(A, B)
        done = self.run_script("cmake", HANGS=A)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual([call.split()[0] for call in self.calls()], [A, B, B])          # download, download, install
        self.assertEqual([("--download-only" in call) for call in self.calls()], [True, True, False])
        self.assertEqual(self.list.read_text(), f"{B}\tpriority:1\n{A}\tpriority:2\n")
        self.assertIn(f"::warning title=apt mirror did not deliver::The package download did not finish in 1s on {A}; carrying on with {B}", done.stdout)

    def test_the_public_fallbacks_join_the_list_in_front_of_the_mirror_that_hung(self):
        self.write_list(A)
        done = self.run_script("cmake", HANGS=A, APT_MIRROR_FALLBACKS=f"{C} {A.replace('http://', 'https://').rstrip('/')}")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual(self.urls(), [C, A])            # the second fallback is A itself, by another spelling

    def test_two_mirrors_that_hang_are_both_left_behind(self):
        self.write_list(A, B, C)
        done = self.run_script("cmake", HANGS=f"{A} {B}")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual([call.split()[0] for call in self.calls()], [A, B, C, C])
        self.assertEqual(self.urls(), [C, A, B])

    def test_when_every_mirror_hangs_the_step_fails_as_a_labelled_timeout_and_installs_nothing(self):
        self.write_list(A, B)
        done = self.run_script("cmake", HANGS=f"{A} {B}", INSTALL_TIMEOUT="15")     # 10 s for downloads, 5 kept back
        self.assertEqual(done.returncode, 124, done.stdout + done.stderr)
        self.assertTrue(all("--download-only" in call for call in self.calls()), self.calls())
        self.assertGreaterEqual(len(self.calls()), 3)                               # A, B and A again
        self.assertIn("::error title=apt install timed out::Dependency install exceeded 15s — the apt mirror is crawling (Kartend-wym32)", done.stdout)

    def test_a_single_mirror_that_hangs_ends_after_its_one_attempt(self):
        before = self.write_list(A)
        done = self.run_script("cmake", HANGS=A)
        self.assertEqual(done.returncode, 124, done.stdout + done.stderr)
        self.assertEqual(len(self.calls()), 1)
        self.assertEqual(self.list.read_text(), before)
        self.assertIn("there is no other mirror to move on to", done.stdout)

    def test_without_a_mirror_list_it_still_installs_and_a_hang_is_a_timeout(self):
        done = self.run_script("cmake")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual(len(self.calls()), 2)
        done = self.run_script("cmake", HANGS="nolist")
        self.assertEqual(done.returncode, 124, done.stdout + done.stderr)
        self.assertFalse(self.list.exists())

    def test_a_list_that_cannot_be_written_is_a_timeout_not_a_crash(self):
        before = self.write_list(A, B)
        done = self.run_script("cmake", HANGS=A, APT_SUDO="false")       # "false install ..." fails; so does "false env apt-get"
        self.assertNotEqual(done.returncode, 0)
        self.assertEqual(self.list.read_text(), before)

    def test_apts_own_download_failure_is_not_retried_and_nothing_is_installed(self):
        before = self.write_list(A, B)
        done = self.run_script("cmake", FAIL_DOWNLOAD="1")
        self.assertEqual(done.returncode, 100, done.stdout + done.stderr)
        self.assertEqual(len(self.calls()), 1)
        self.assertEqual(self.list.read_text(), before)
        self.assertNotIn("::error title=apt install timed out", done.stdout)

    def test_a_failed_install_is_reported_as_it_is_and_never_run_twice(self):
        self.write_list(A, B)
        done = self.run_script("cmake", FAIL_INSTALL="1")
        self.assertEqual(done.returncode, 100, done.stdout + done.stderr)
        self.assertEqual([("--download-only" in call) for call in self.calls()], [True, False])

    def test_no_package_is_a_usage_error(self):
        done = self.run_script()
        self.assertEqual(done.returncode, 2)
        self.assertEqual(self.calls(), [])


class FedoraSmokeDependencies(unittest.TestCase):
    """Run the AppImage helper with a fake DNF and real GNU timeout."""

    def run_dnf(self, scenario):
        with tempfile.TemporaryDirectory() as tmp:
            tools = pathlib.Path(tmp)
            scripts = {
                # Substitute a short deadline, retaining the kill grace and real exit code.
                "timeout": r"""
                    [ "$1" = --kill-after=10 ] || exit 2
                    echo "$2" >> limits
                    shift 2
                    exec "$REAL_TIMEOUT" --kill-after=1 1 "$@"
                """,
                "sleep": '[ "$1" = 5 ]',
                "dnf": r"""
                    echo "$*" >> calls
                    case " $* " in
                        *" --cacheonly "*) phase=install ;;
                        *" --refresh "*) phase=retry ;;
                        *) phase=first ;;
                    esac
                    case "$SCENARIO:$phase" in
                        stall:first|outage:first|outage:retry|install-stall:install)
                            echo "stalled on a mirror or package" >&2
                            exec /bin/sleep 60 ;;
                        network:first)
                            echo "Curl error (28): transfer timed out" >&2
                            exit 1 ;;
                        missing:first)
                            echo "No match for argument: weston" >&2
                            exit 42 ;;
                        bad-install:install)
                            echo "RPM transaction failed" >&2
                            exit 43 ;;
                    esac
                    exit 0
                """,
            }
            for name, script in scripts.items():
                path = tools / name
                path.write_text("#!/bin/sh\nset -eu\n" + textwrap.dedent(script))
                path.chmod(0o755)
            env = dict(os.environ, SCENARIO=scenario, REAL_TIMEOUT=shutil.which("timeout"),
                       PATH=tmp + os.pathsep + os.environ["PATH"])
            done = subprocess.run(
                ["bash", str(REPO / "packaging/appimage/install-smoke-deps-dnf.sh"),
                 "libGL.so.1()(64bit)", "xorg-x11-server-Xvfb", "weston"],
                cwd=tmp, env=env, capture_output=True, text=True, timeout=10, check=False,
            )
            self.calls = (tools / "calls").read_text().splitlines()
            limits = (tools / "limits").read_text().splitlines()
            self.assertEqual(len(self.calls), len(limits))
            for i, call in enumerate(self.calls):
                args = call.split()
                self.assertIn("libGL.so.1()(64bit)", args)
                self.assertIn("xorg-x11-server-Xvfb", args)
                self.assertIn("weston", args)
                self.assertIn("--setopt=install_weak_deps=False", args)
                self.assertNotIn("--nogpgcheck", args)
                if "--cacheonly" in args:
                    self.assertNotIn("--downloadonly", args)
                    self.assertEqual(limits[i], "150")
                else:
                    self.assertIn("--downloadonly", args)
                    self.assertEqual(limits[i], "200")
            return done

    def test_download_then_install_from_cache_once(self):
        done = self.run_dnf("healthy")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(["--cacheonly" in c for c in self.calls], [False, True])

    def test_transient_download_failure_refreshes_mirrors_once(self):
        for scenario in ("stall", "network"):
            with self.subTest(scenario=scenario):
                done = self.run_dnf(scenario)
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertEqual(["--cacheonly" in c for c in self.calls], [False, False, True])
                self.assertIn("--refresh", self.calls[1])
                self.assertIn("--setopt=fastestmirror=True", self.calls[1])
                self.assertIn("retrying DNF download", done.stderr)

    def test_download_timeout_exhaustion_never_installs(self):
        done = self.run_dnf("outage")
        self.assertEqual(done.returncode, 124, done.stderr)
        self.assertEqual(["--downloadonly" in c for c in self.calls], [True, True])
        self.assertIn("stalled on a mirror or package", done.stderr)
        self.assertRegex(done.stderr, r"download 2/2 finished after \d+s \(exit 124\)")

    def test_missing_package_is_not_retried(self):
        done = self.run_dnf("missing")
        self.assertEqual(done.returncode, 42, done.stderr)
        self.assertIn("No match for argument: weston", done.stderr)
        self.assertEqual(len(self.calls), 1)

    def test_install_failure_or_timeout_is_never_retried(self):
        for scenario, status in (("bad-install", 43), ("install-stall", 124)):
            with self.subTest(scenario=scenario):
                done = self.run_dnf(scenario)
                self.assertEqual(done.returncode, status, done.stderr)
                self.assertEqual(["--cacheonly" in c for c in self.calls], [False, True])
                self.assertIn("cache-only install finished", done.stderr)


if __name__ == "__main__":
    unittest.main()
