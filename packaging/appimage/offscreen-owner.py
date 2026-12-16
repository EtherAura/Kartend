#!/usr/bin/env python3
"""Own and verify the unpacked AppImage's offscreen smoke-test process."""

import argparse
import os
from pathlib import Path
import selectors
import signal
import subprocess
import sys
import time


READY_SUFFIX = b'/platforms/libqoffscreen.so" loaded library'
POLL_INTERVAL = 0.05
TERM_GRACE = 0.25


class LaunchError(Exception):
    def __init__(self, message, status=1):
        super().__init__(message)
        self.status = status


def check_identity(pid, executable):
    proc = Path("/proc") / str(pid)
    comm = (proc / "comm").read_bytes()
    if comm != b"kartend\n":
        raise LaunchError(f"expected main process comm b'kartend\\n', got {comm!r}")
    actual = (proc / "exe").readlink()
    if actual != executable:
        raise LaunchError(f"expected main process executable {str(executable)!r}, got {str(actual)!r}")


def observe(child, executable, timeout, interrupted):
    deadline = time.monotonic() + timeout
    ready = False
    pending = b""
    with selectors.DefaultSelector() as selector:
        selector.register(child.stdout, selectors.EVENT_READ)
        while True:
            interrupted()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                phase = "exit" if ready else "offscreen plugin readiness"
                raise LaunchError(f"timed out waiting for {phase} after {timeout:g} s", 124)

            events = selector.select(min(remaining, POLL_INTERVAL))
            if events:
                chunk = os.read(child.stdout.fileno(), 65536)
                if not chunk:
                    selector.unregister(child.stdout)
                else:
                    sys.stdout.buffer.write(chunk)
                    sys.stdout.buffer.flush()
                    if not ready:
                        *lines, pending = (pending + chunk).split(b"\n")
                        if any(line.startswith(b'"') and line.endswith(READY_SUFFIX) for line in lines):
                            check_identity(child.pid, executable)
                            ready = True

            # Leave the leader waitable throughout observation and group cleanup.
            exited = os.waitid(os.P_PID, child.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)
            if exited is not None:
                if not ready:
                    # Drain any queued output before deciding about readiness.
                    if events and chunk:
                        continue
                    raise LaunchError(f"main process exited before offscreen plugin readiness (status {exited.si_status})")
                if exited.si_code != os.CLD_EXITED or exited.si_status != 0:
                    raise LaunchError(f"main process failed (status {exited.si_status})")
                if not selector.get_map():
                    return


def stop_group(child):
    # Even an exited leader reserves its PID until wait(). Keep it reserved
    # until the last signal so surviving descendants are covered too.
    try:
        os.killpg(child.pid, signal.SIGTERM)
        time.sleep(TERM_GRACE)
        os.killpg(child.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    finally:
        child.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("appdir", type=Path)
    parser.add_argument("--timeout", type=float, default=180)
    args = parser.parse_args()
    if not 0 < args.timeout < float("inf"):
        parser.error("--timeout must be a finite positive number")

    received = None

    def remember_signal(signum, _frame):
        nonlocal received
        received = received or signum

    def interrupted():
        if received is not None:
            raise LaunchError(f"interrupted by {signal.Signals(received).name}", 128 + received)

    for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, remember_signal)
    # A caller can leave SIGCHLD ignored across exec, which auto-reaps children.
    signal.signal(signal.SIGCHLD, signal.SIG_DFL)

    try:
        appdir = args.appdir.resolve(strict=True)
        executable = (appdir / "usr/bin/kartend").resolve(strict=True)
        env = dict(os.environ, QT_MESSAGE_PATTERN="%{message}",
                   QT_LOGGING_RULES="qt.core.library.debug=true")
        interrupted()
        child = subprocess.Popen([appdir / "AppRun"], env=env, stdin=subprocess.DEVNULL,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 start_new_session=True)
        try:
            observe(child, executable, args.timeout, interrupted)
        finally:
            stop_group(child)
            child.stdout.close()
    except (LaunchError, OSError) as error:
        if received is None:
            print(f"offscreen-owner: {error}", file=sys.stderr)
            return getattr(error, "status", 1)

    if received is not None:
        print(f"offscreen-owner: interrupted by {signal.Signals(received).name}", file=sys.stderr)
        return 128 + received
    return 0


if __name__ == "__main__":
    sys.exit(main())
