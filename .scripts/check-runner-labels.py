#!/usr/bin/env python3
"""Floating runner-label lint for Kartend's GitHub Actions files.

Every Linux job is pinned to ubuntu-24.04, and the composite actions under
.github/actions/ (free-disk-space, install-deps) as well as .actrc assume the
disk footprint and the preinstalled packages of that image. GitHub moves the
floating `ubuntu-latest` label to a newer image from time to time; a job that
used it would quietly land on an image where those assumptions do not hold.

This lint walks every *.yml / *.yaml file under .github/workflows/ and
.github/actions/ and fails on any use of the label `ubuntu-latest` outside a
YAML comment: a `runs-on:` value, an entry of a `runs-on:` list (inline or
block form), a matrix `os:` value, or any other place in the file. Labels
are matched case-insensitively, as GitHub matches them; a longer label that
merely contains the text (`my-ubuntu-latest-pool`) is not the floating label.

The repository root defaults to the parent of .scripts/; it can be given as
the single argument or through the KARTEND_REPO environment variable (the
argument wins), so the self-test can point the lint at a fixture tree.

Run by `python3 .scripts/tests/test_lint_scripts.py` (its real-repo test),
which the script-lint composite action runs on every pull request and push.

Exit status: 0 = clean, 1 = floating label found, 2 = usage error or a tree
without any workflow / action file to check.
"""

from __future__ import annotations

import os
import pathlib
import re
import sys

DEFAULT_REPO = pathlib.Path(__file__).resolve().parent.parent
SCANNED_DIRS = (".github/workflows", ".github/actions")
YAML_SUFFIXES = (".yml", ".yaml")

# `ubuntu-latest` as a whole label: not preceded or followed by a character
# that could continue a label name.
FLOATING_RE = re.compile(r"(?<![\w.-])ubuntu-latest(?![\w.-])", re.IGNORECASE)
# A YAML comment starts at a `#` that begins the line or follows whitespace.
COMMENT_RE = re.compile(r"(^|\s)#.*$")


def resolve_root(argv: list[str]) -> pathlib.Path | None:
    if len(argv) > 1:
        return None
    if argv:
        return pathlib.Path(argv[0]).resolve()
    if os.environ.get("KARTEND_REPO"):
        return pathlib.Path(os.environ["KARTEND_REPO"]).resolve()
    return DEFAULT_REPO


def yaml_files(root: pathlib.Path) -> list[pathlib.Path]:
    files: list[pathlib.Path] = []
    for rel in SCANNED_DIRS:
        base = root / rel
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.suffix.lower() in YAML_SUFFIXES and path.is_file():
                files.append(path)
    return files


def main(argv: list[str]) -> int:
    root = resolve_root(argv)
    if root is None:
        print("usage: check-runner-labels.py [repository-root]", file=sys.stderr)
        return 2

    files = yaml_files(root)
    if not files:
        print(
            f"check-runner-labels: no *.yml / *.yaml file under "
            f"{' or '.join(SCANNED_DIRS)} of {root}",
            file=sys.stderr,
        )
        return 2

    violations: list[tuple[str, int, str]] = []
    for path in files:
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError as exc:
            print(f"check-runner-labels: cannot read {path}: {exc}", file=sys.stderr)
            return 2
        for lineno, line in enumerate(text.splitlines(), start=1):
            if FLOATING_RE.search(COMMENT_RE.sub("", line)):
                violations.append((path.relative_to(root).as_posix(), lineno, line.strip()))

    if violations:
        print(f"check-runner-labels: {len(violations)} use(s) of the floating label ubuntu-latest:")
        for rel, lineno, content in violations:
            print(f"  {rel}:{lineno}  {content}")
        print(
            "\nFix: pin the runner to ubuntu-24.04. The composite actions assume "
            "that image; moving to a newer one is a separate, deliberate change."
        )
        return 1

    print(f"check-runner-labels: OK — {len(files)} file(s), no floating ubuntu-latest label")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
