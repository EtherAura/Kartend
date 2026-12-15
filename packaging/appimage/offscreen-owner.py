#!/usr/bin/env python3
"""Start the unpacked AppImage's AppRun offscreen and check the name it runs under.

    offscreen-owner.py --log FILE --timeout SECONDS --expect-comm NAME
                       [--expect-exe PATH] [--grace SECONDS] -- APPRUN [ARG...]

smoke-test.sh runs its offscreen start through this. Standard library only;
Kartend itself does not need Python.

The launch:

  * APPRUN is started with posix_spawn() in a new session (setsid), so it leads
    a process group of its own whose id is its PID. stdin is /dev/null; stdout
    and stderr go through one pipe that is copied into FILE (created new, never
    through a symlink).
  * The environment is the caller's, with QT_DEBUG_PLUGINS=1, a fixed
    QT_MESSAGE_PATTERN (Qt's default), QT_FORCE_STDERR_LOGGING=1 and without
    QT_LOGGING_RULES and QT_LOGGING_CONF, so the readiness line below does not
    depend on how the caller filters or formats Qt's messages. The readiness
    match looks only at the message body anyway.
  * Ready means a whole output line says Qt loaded libqoffscreen.so: the
    process AppRun left running is in Kartend's own code by then. Only after
    that, /proc/<pid>/exe, the whole /proc/<pid>/comm record and exe again are
    read; comm must be exactly NAME plus its newline, exe must not change
    between the reads and must be PATH when --expect-exe is given.
  * The leader is watched with waitid(WNOWAIT) and reaped only once, at the
    very end. While it is unreaped neither its PID nor its process group id
    can be taken by another process, so every /proc read and every killpg()
    here reaches only this launch and what it started in its session.

Exit status:

  0    ready, the name matched, and the leader exited with status 0
  N    the leader's own non-zero exit status (128 + signal when it was killed),
       when it ended before the check could fail
  2    usage or start error, or the group could not be ended
  3    the name check failed (wrong name or executable, or not observable)
  4    the leader exited with status 0 but never became ready
  124  timeout: the group got SIGTERM, then SIGKILL after the grace period
  143  interrupted by SIGINT, SIGTERM or SIGHUP; the group is ended the same way
"""
from __future__ import annotations

import argparse
import os
import re
import select
import signal
import sys
import time

PROG = "offscreen-owner"
# The body of Qt's "loaded library" message for the offscreen platform plugin
# (the path is quoted; either order of path and words is accepted).
READY = re.compile(rb'"/[^"\n]*/libqoffscreen\.so" loaded library|loaded library "/[^"\n]*/libqoffscreen\.so"')
MESSAGE_PATTERN = "%{if-category}%{category}: %{endif}%{message}"
COMM_MAX = 15  # TASK_COMM_LEN - 1

EXIT_OK = 0
EXIT_ERROR = 2
EXIT_NAME = 3
EXIT_NOT_READY = 4
EXIT_TIMEOUT = 124
EXIT_INTERRUPT = 143

POLL = 0.05
DRAIN = 5.0
LINE_MAX = 1 << 16

_interrupted: list[int] = []


def _on_signal(signum: int, _frame: object) -> None:
    _interrupted.append(signum)


def note(text: str) -> None:
    print(f"{PROG}: {text}", file=sys.stderr, flush=True)


def leader_exited(pid: int):
    """The leader's exit information, without reaping it; None while it runs."""
    return os.waitid(os.P_PID, pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)


def exit_status(info) -> int:
    if info.si_code == os.CLD_EXITED:
        return info.si_status
    return 128 + info.si_status


def group_members(pgid: int) -> list[int]:
    """Live (not zombie) processes in process group pgid, other than its leader."""
    found = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit() or int(entry) == pgid:
            continue
        try:
            with open(f"/proc/{entry}/stat", "rb") as handle:
                stat = handle.read()
        except OSError:
            continue
        fields = stat[stat.rfind(b")") + 2 :].split()
        if len(fields) >= 3 and fields[0] != b"Z" and fields[2] == str(pgid).encode():
            found.append(int(entry))
    return found


def observe(pid: int, expect_comm: bytes, expect_exe: str | None) -> tuple[bool, str]:
    """Read exe, the whole comm record and exe again of pid; check them."""
    proc = f"/proc/{pid}"
    try:
        exe_before = os.readlink(f"{proc}/exe")
        with open(f"{proc}/comm", "rb") as handle:
            comm = handle.read()
        exe_after = os.readlink(f"{proc}/exe")
    except OSError as error:
        return False, f"the process could not be observed ({error.strerror}), so its name is unknown"
    if exe_before != exe_after:
        return False, f"its executable changed while it was read: {exe_before!r}, then {exe_after!r}"
    if expect_exe is not None and exe_before != expect_exe:
        return False, f"it runs {exe_before!r}, not {expect_exe!r}"
    wanted = expect_comm + b"\n"
    if comm != wanted:
        return False, f"it runs under the name {comm!r}, not {wanted!r}"
    return True, f"it runs {exe_before!r} under the name {comm!r}"


def write_all(fd: int, data: bytes) -> None:
    view = memoryview(data)
    while view:
        view = view[os.write(fd, view) :]


class Launch:
    def __init__(self, pid: int, read_fd: int, log_fd: int, grace: float) -> None:
        self.pid = pid
        self.read_fd = read_fd
        self.log_fd = log_fd
        self.grace = grace
        self.pending = b""
        self.ready = False
        self.eof = False

    def pump(self, wait: float) -> None:
        """Copy what the pipe holds into the log, waiting up to `wait` s; look for readiness in whole lines."""
        wait = max(wait, 0.0)
        if self.eof:
            time.sleep(wait)
            return
        readable, _, _ = select.select([self.read_fd], [], [], wait)
        if not readable:
            return
        chunk = os.read(self.read_fd, 65536)
        if not chunk:
            self.eof = True
            return
        write_all(self.log_fd, chunk)
        *lines, self.pending = (self.pending + chunk).split(b"\n")
        if not self.ready and any(READY.search(line) for line in lines):
            self.ready = True
        self.pending = self.pending[-LINE_MAX:]

    def signal_group(self, signum: int) -> None:
        # The leader is not reaped yet, so this group id still names only this launch.
        try:
            os.killpg(self.pid, signum)
        except ProcessLookupError:
            pass

    def stop_group(self) -> None:
        """SIGTERM to the group, then SIGKILL when it has not ended within the grace period."""
        self.signal_group(signal.SIGTERM)
        deadline = time.monotonic() + self.grace
        while time.monotonic() < deadline:
            if leader_exited(self.pid) is not None and not group_members(self.pid):
                return
            self.pump(POLL)
        note(f"the launch did not end within {self.grace:g} s of SIGTERM; sending SIGKILL")
        self.signal_group(signal.SIGKILL)

    def settle(self) -> bool:
        """SIGKILL whatever is left in the group and wait until none of it runs; True when that happened."""
        leftover = group_members(self.pid)
        if leftover and leader_exited(self.pid) is not None:
            note(f"the leader exited; ending {len(leftover)} process(es) it left in its group")
        deadline = time.monotonic() + DRAIN
        while True:
            if leader_exited(self.pid) is not None and not group_members(self.pid):
                return True
            self.signal_group(signal.SIGKILL)
            if time.monotonic() >= deadline:
                return False
            self.pump(POLL)

    def drain(self) -> None:
        deadline = time.monotonic() + DRAIN
        while not self.eof and time.monotonic() < deadline:
            self.pump(min(POLL, deadline - time.monotonic()))
        if not self.eof:
            note(f"the output pipe was still open {DRAIN:g} s after the launch ended (a process outside its group holds it)")

    def supervise(self, timeout: float, expect_comm: bytes, expect_exe: str | None) -> int:
        deadline = time.monotonic() + timeout
        checked = False
        result = None
        while result is None:
            self.pump(min(POLL, deadline - time.monotonic()))
            if self.ready and not checked:
                checked = True
                ok, message = observe(self.pid, expect_comm, expect_exe)
                note(("ready; " if ok else "ready, but ") + message)
                if not ok:
                    self.stop_group()
                    result = EXIT_NAME
                    break
            if _interrupted:
                note(f"interrupted by {signal.Signals(_interrupted[0]).name}; ending the launch")
                self.stop_group()
                result = EXIT_INTERRUPT
                break
            info = leader_exited(self.pid)
            if info is not None:
                status = exit_status(info)
                note(f"the launched process exited with status {status}")
                if checked:
                    result = status
                elif status != 0:
                    result = status
                else:
                    result = EXIT_NOT_READY
                break
            if time.monotonic() >= deadline:
                note(f"timeout: the launch did not end within {timeout:g} s; ending it")
                self.stop_group()
                result = EXIT_TIMEOUT
        settled = self.settle()
        self.drain()
        if result == EXIT_NOT_READY and self.ready:
            note("it became ready only after it had exited, so its name could not be checked")
            result = EXIT_NAME
        elif result == EXIT_NOT_READY:
            note("it exited without the line that says Qt loaded the offscreen platform plugin")
        if not settled:
            note("processes of the launch were still running after SIGKILL")
            if result == EXIT_OK:
                result = EXIT_ERROR
        return result


def parse(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(prog=PROG, description="Start AppRun offscreen and check its process name.")
    parser.add_argument("--log", required=True, help="new file for the launch's stdout and stderr")
    parser.add_argument("--timeout", required=True, type=float, help="seconds the whole launch may take")
    parser.add_argument("--expect-comm", required=True, help="the name /proc/<pid>/comm must hold")
    parser.add_argument("--expect-exe", help="the executable /proc/<pid>/exe must point to")
    parser.add_argument("--grace", type=float, default=5.0, help="seconds between SIGTERM and SIGKILL")
    parser.add_argument("command", nargs=argparse.REMAINDER, help="-- APPRUN [ARG...]")
    args = parser.parse_args(argv)
    if args.command[:1] == ["--"]:
        args.command = args.command[1:]
    if not args.command:
        parser.error("no command to start (put it after --)")
    if not args.timeout > 0 or not args.grace >= 0:
        parser.error("--timeout must be above 0 and --grace at least 0")
    name = args.expect_comm.encode()
    if not name or len(name) > COMM_MAX or b"\n" in name or b"\0" in name:
        parser.error(f"--expect-comm must be 1 to {COMM_MAX} bytes without a newline")
    return args


def main(argv: list[str]) -> int:
    args = parse(argv)
    expect_exe = os.path.realpath(args.expect_exe) if args.expect_exe is not None else None
    try:
        log_fd = os.open(args.log, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    except OSError as error:
        note(f"cannot create the log {args.log!r}: {error.strerror}")
        return EXIT_ERROR
    for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, _on_signal)
    env = {key: value for key, value in os.environ.items() if key not in ("QT_LOGGING_RULES", "QT_LOGGING_CONF")}
    env["QT_DEBUG_PLUGINS"] = "1"
    env["QT_MESSAGE_PATTERN"] = MESSAGE_PATTERN
    env["QT_FORCE_STDERR_LOGGING"] = "1"
    read_fd, write_fd = os.pipe()
    pid = None
    try:
        try:
            pid = os.posix_spawn(
                args.command[0], args.command, env,
                file_actions=[
                    (os.POSIX_SPAWN_OPEN, 0, os.devnull, os.O_RDONLY, 0),
                    (os.POSIX_SPAWN_DUP2, write_fd, 1),
                    (os.POSIX_SPAWN_DUP2, write_fd, 2),
                ],
                setsid=True,
                setsigmask=(),
                setsigdef=(signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGPIPE, signal.SIGXFSZ),
            )
        except OSError as error:
            note(f"cannot start {args.command[0]!r}: {error.strerror}")
            return EXIT_ERROR
        finally:
            os.close(write_fd)
        note(f"started {args.command[0]!r} as PID {pid} in a session of its own")
        result = Launch(pid, read_fd, log_fd, args.grace).supervise(
            args.timeout, args.expect_comm.encode(), expect_exe
        )
        note(f"result: exit status {result}")
        return result
    finally:
        if pid is not None:
            # Last of all: nothing of the group may outlive us, then the one reap of the leader.
            try:
                os.killpg(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            os.waitpid(pid, 0)
        os.close(read_fd)
        os.close(log_fd)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
