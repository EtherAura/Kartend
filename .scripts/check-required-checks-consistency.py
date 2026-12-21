#!/usr/bin/env python3
"""Keep PR check selection consistent with the build and coverage filters.

The CLI guard uses only the standard library. In Actions, --pr-matrix
selects the jobs that may report a documentation exemption. Normal, mixed
and ambiguous diffs must get all their results from the real workflows.
"""
import fnmatch
import json
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
WF = ROOT / ".github" / "workflows"

# (file, yaml-key) pairs whose bracketed list(s) must all match.
SOURCES = [
    ("build.yml", "paths-ignore"),
    ("coverage.yml", "paths-ignore"),
]


# GitHub matches these four filters from the repository root. Refuse new
# glob syntax until the classifier below understands it.
DOC_PATHS = ["**.md", "docs/**", "LICENSE", ".gitignore"]
DOC_CHECKS = [
    "script-lint", "build (Release, gcc)", "build (Release, clang)", "build (Debug, gcc)",
    "build-no-zstd", "build-no-libarchive-maintenance", "sanitizers", "thread-sanitizer",
    "maintenance-check", "windows-build-test (Release)", "windows-build-test (Debug)",
    "linux-qt-newer", "appimage", "macos-build-test (Release)", "macos-build-test (Debug)",
    "coverage",
]


def pr_matrix(base, head, source_repo, source_ref, target_repo):
    if not (source_repo and source_ref and target_repo):
        raise ValueError("Expected PR source and destination")
    if not all(re.fullmatch(r"[0-9a-f]{40}", oid) for oid in (base, head)):
        raise ValueError("Expected full event commit IDs")
    diff = subprocess.check_output(
        ["git", "diff", "--no-renames", "--name-only", "-z", f"{base}...{head}", "--"],
        cwd=ROOT,
    )
    if not diff or not diff.endswith(b"\0"):
        raise ValueError("Empty or incomplete file list")
    paths = diff[:-1].split(b"\0")
    docs_only = all(
        path and any(fnmatch.fnmatchcase(path, pat.encode()) for pat in DOC_PATHS)
        for path in paths
    )
    # A nonempty matrix reports the policy decision even on a code PR.
    # In particular, no same-named no-op competes with any real build job.
    checks = ["pr-checks"]
    # branch-lint.yml runs only for pushes to feature branches in this repo.
    # The matching PR job runs the actual lint action, even for documentation.
    if source_repo.lower() != target_repo.lower() or source_ref in ("main", "develop"):
        checks.append("branch-lint")
    if docs_only:
        checks.extend(DOC_CHECKS)
    return checks


def extract_lists(path, key):
    """Returns every inline `key: [ ... ]` list found in the file, each as a
    list of unquoted glob strings."""
    if not path.exists():
        return None
    text = path.read_text(encoding="utf-8")
    found = []
    for m in re.finditer(rf"^[ \t]*{re.escape(key)}:[ \t]*\[([^\]]*)\]", text, re.MULTILINE):
        items = [s.strip().strip("'\"") for s in m.group(1).split(",") if s.strip()]
        found.append((m.start(), items))
    return found


def main():
    collected = []  # (label, list)
    for fname, key in SOURCES:
        lists = extract_lists(WF / fname, key)
        if lists is None:
            print(f"check-required-checks-consistency: {fname} not found", file=sys.stderr)
            return 1
        if not lists:
            print(
                f"check-required-checks-consistency: no inline `{key}: [...]` list in {fname}",
                file=sys.stderr,
            )
            return 1
        for _pos, items in lists:
            collected.append((f"{fname} `{key}`", items))

    canonical = DOC_PATHS
    drift = [(label, items) for label, items in collected if items != canonical]
    if drift:
        print(
            "check-required-checks-consistency: doc-only path lists have drifted "
            "(branch protection will break on doc-only or mixed PRs):",
            file=sys.stderr,
        )
        print(f"  canonical (DOC_PATHS): {canonical}", file=sys.stderr)
        for label, items in drift:
            print(f"  MISMATCH {label}: {items}", file=sys.stderr)
        print(
            "  Keep build.yml/coverage.yml `paths-ignore` and DOC_PATHS identical.",
            file=sys.stderr,
        )
        return 1

    if sys.argv[1:2] == ["--pr-matrix"]:
        print("checks=" + json.dumps(pr_matrix(*sys.argv[2:]), separators=(",", ":")))
        return 0

    print(
        f"check-required-checks-consistency: OK ({len(collected)} path lists match {canonical})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
