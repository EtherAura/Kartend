#!/usr/bin/env python3
"""Install-docs lint: the winget one-liner stays in the install docs.

Windows users install Kartend with the Windows Package Manager
(`winget install EtherAura.Kartend`, package EtherAura.Kartend in
microsoft/winget-pkgs). The command must stay visible in both places a user
looks for install instructions: the Install section of readme.md and the
Installation and verification guide, docs/user/Installation.md (which the
wiki mirrors). This lint fails when the exact command is missing from either
file.

The command counts only as written, outside an HTML comment, and not as part
of a longer package id (`winget install EtherAura.KartendBeta` does not
count).

The repository root defaults to the parent of .scripts/; it can be given as
the single argument or through the KARTEND_REPO environment variable (the
argument wins), so the self-test can point the lint at a fixture tree.

Run by `python3 .scripts/tests/test_lint_scripts.py` (its real-repo test),
which the script-lint composite action runs on every pull request and push.

Exit status: 0 = every file carries the command, 1 = a file is missing or
lacks the command, 2 = usage error or a root that is not a directory.
"""

from __future__ import annotations

import os
import pathlib
import re
import sys

DEFAULT_REPO = pathlib.Path(__file__).resolve().parent.parent
CHECKED_FILES = ("readme.md", "docs/user/Installation.md")
COMMAND = "winget install EtherAura.Kartend"

# The exact command, not followed by a character that would make the package
# id a longer one.
COMMAND_RE = re.compile(re.escape(COMMAND) + r"(?![\w.-])")
HTML_COMMENT_RE = re.compile(r"<!--.*?-->", re.DOTALL)


def resolve_root(argv: list[str]) -> pathlib.Path | None:
    if len(argv) > 1:
        return None
    if argv:
        return pathlib.Path(argv[0]).resolve()
    if os.environ.get("KARTEND_REPO"):
        return pathlib.Path(os.environ["KARTEND_REPO"]).resolve()
    return DEFAULT_REPO


def main(argv: list[str]) -> int:
    root = resolve_root(argv)
    if root is None:
        print("usage: check-install-docs.py [repository-root]", file=sys.stderr)
        return 2
    if not root.is_dir():
        print(f"check-install-docs: {root} is not a directory", file=sys.stderr)
        return 2

    misses: list[str] = []
    for rel in CHECKED_FILES:
        path = root / rel
        if not path.is_file():
            misses.append(f"{rel} (file missing)")
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError as exc:
            misses.append(f"{rel} (cannot read: {exc})")
            continue
        if not COMMAND_RE.search(HTML_COMMENT_RE.sub("", text)):
            misses.append(rel)

    if misses:
        print(f"check-install-docs: `{COMMAND}` missing from:")
        for miss in misses:
            print(f"  {miss}")
        print(
            "\nFix: keep the winget one-liner in readme.md's Install section and in "
            "docs/user/Installation.md, before the manual Windows download."
        )
        return 1

    print(f"check-install-docs: OK — `{COMMAND}` in {len(CHECKED_FILES)} file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
