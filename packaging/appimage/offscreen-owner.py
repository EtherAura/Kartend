#!/usr/bin/env python3
"""Start an unpacked AppImage and verify the process that AppRun becomes.

Forward the combined log for smoke-test.sh's plugin checks. Only inspect
the launched PID once Qt has loaded the offscreen platform, when AppRun
should already have handed control to usr/bin/kartend with exec.
"""

import argparse
import contextlib
import math
import os
import pathlib
import re
import select
import shutil
import signal
import subprocess
import sys
import time


OFFSCREEN = re.compile(rb'qt\.core\.library: "/[^"]*/libqoffscreen\.so" loaded library')
interrupted = 0


def on_signal(signum, frame):
    # Never raise in the middle of starting the child or cleaning up its group.
    global interrupted
    interrupted = signum


def check_process(pid, executable):
    proc = pathlib.Path("/proc") / str(pid)
    comm = (proc / "comm").read_bytes()
    # Linux appends one newline. A newline can also be part of a process name.
    if comm != b"kartend\n":
        raise RuntimeError(f"main process comm is {comm!r}, expected b'kartend\\n'")
    actual = os.readlink(proc / "exe")
    if actual != str(executable):
        raise RuntimeError(f"main process exe is {actual!r}, expected {str(executable)!r}")


def monitor(child, executable, deadline):
    pending = b""
    verified = False
    inputs = [child.stdout]
    # A wrapper can exit while a child still holds the pipe open, or close the
    # pipe and keep running. Observe exit independently of EOF, without reaping.
    while not interrupted:
        if os.waitid(os.P_PID, child.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT):
            return verified
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("timed out waiting for the unpacked app")
        readable, _, _ = select.select(inputs, [], [], min(remaining, 0.05))
        if not readable:
            continue
        chunk = os.read(child.stdout.fileno(), 65536)
        if not chunk:
            inputs.clear()
            continue
        sys.stdout.buffer.write(chunk)
        sys.stdout.buffer.flush()
        if not verified:
            *lines, pending = (pending + chunk).split(b"\n")
            if any(OFFSCREEN.fullmatch(line) for line in lines):
                check_process(child.pid, executable)
                verified = True
    return False


def stop_group(child):
    # Keep even an exited leader waitable so its PID cannot be reused as we
    # signal the group. If it was already reaped, waitid raises ECHILD before
    # we can signal anything. Descendants may outlive AppRun and ignore TERM.
    os.waitid(os.P_PID, child.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)
    for sig in (signal.SIGTERM, signal.SIGKILL):
        with contextlib.suppress(ProcessLookupError):
            os.killpg(child.pid, sig)
        if sig == signal.SIGTERM:
            time.sleep(0.2)
    child.wait()


def run(appdir, timeout):
    executable = appdir / "usr/bin/kartend"
    for path in (appdir / "AppRun", executable):
        if path.is_symlink() or not path.is_file() or not os.access(path, os.X_OK):
            raise RuntimeError(f"expected an executable regular file at {path}")

    # A caller can suppress the category or even the whole debug message.
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_DEBUG_PLUGINS="1",
               QT_MESSAGE_PATTERN="%{category}: %{message}", QT_LOGGING_RULES="qt.core.library.debug=true")
    env.pop("QT_LOGGING_CONF", None)
    deadline = time.monotonic() + timeout
    child = subprocess.Popen(
        [str(appdir / "AppRun")], env=env, start_new_session=True,
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    )
    try:
        verified = monitor(child, executable, deadline)
    finally:
        stop_group(child)
        # Include output buffered just before exit, even on a failed start.
        with child.stdout:
            os.set_blocking(child.stdout.fileno(), False)
            shutil.copyfileobj(child.stdout, sys.stdout.buffer)
    if interrupted:
        return
    if child.returncode:
        raise RuntimeError(f"main process failed (status {child.returncode})")
    if not verified:
        raise RuntimeError("main process exited before offscreen readiness")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("appdir")
    parser.add_argument("--timeout", type=float, default=180, help="maximum run time in seconds")
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be finite and positive")
    appdir = pathlib.Path(args.appdir)
    if not args.appdir or appdir.is_symlink() or not appdir.is_dir():
        parser.error("expected an unpacked AppDir directory")

    # Ignoring SIGCHLD would auto-reap the session leader on exit.
    signal.signal(signal.SIGCHLD, signal.SIG_DFL)
    for sig in (signal.SIGHUP, signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, on_signal)
    status = 0
    try:
        run(appdir.resolve(), args.timeout)
    except (OSError, RuntimeError) as error:
        print(f"offscreen-owner: {error}", file=sys.stderr)
        status = 124 if isinstance(error, TimeoutError) else 1
    return 128 + interrupted if interrupted else status


if __name__ == "__main__":
    sys.exit(main())
