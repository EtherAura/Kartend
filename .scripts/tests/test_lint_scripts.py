#!/usr/bin/env python3
"""Tests for the repo-gatekeeper lint scripts (Kartend audit b7phb).

check-layering.py / check-test-mapping.py gate the codebase but were themselves
unguarded — a regression that makes one silently pass, or crash, would go
unnoticed. These tests run each script via subprocess with KARTEND_REPO pointed
at (a) the real repo (smoke: must still pass) and (b) synthetic fixture trees
(must fail on a seeded violation, or error on a malformed tree), exercising the
pass/fail contract.

stdlib unittest — pytest is not available in CI. Run directly
(`python3 .scripts/tests/test_lint_scripts.py`) or via `python3 -m unittest`.
"""
from __future__ import annotations

import os
import pathlib
import re
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

SCRIPTS = pathlib.Path(__file__).resolve().parent.parent
REPO = SCRIPTS.parent
TEST_MAPPING = SCRIPTS / "check-test-mapping.py"
LAYERING = SCRIPTS / "check-layering.py"
RUNNER_LABELS = SCRIPTS / "check-runner-labels.py"
INSTALL_DOCS = SCRIPTS / "check-install-docs.py"


def run_script(script: pathlib.Path, root: pathlib.Path) -> subprocess.CompletedProcess:
    """Run a check script with REPO overridden to `root` via KARTEND_REPO."""
    env = dict(os.environ, KARTEND_REPO=str(root))
    return subprocess.run(
        [sys.executable, str(script)], env=env, capture_output=True, text=True, check=False
    )


def make_tree(base: pathlib.Path, dirs: list[str], files: dict[str, str]) -> None:
    for d in dirs:
        (base / d).mkdir(parents=True, exist_ok=True)
    for rel, content in files.items():
        p = base / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")


class TestPrChecks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.policy = runpy.run_path(str(SCRIPTS / "check-required-checks-consistency.py"))

    def select(self, diff, repo="org/example", ref="feature"):
        with mock.patch("subprocess.check_output", return_value=diff) as git:
            checks = self.policy["pr_matrix"]("1" * 40, "2" * 40, repo, ref, "org/example")
        git.assert_called_once_with(
            ["git", "diff", "--no-renames", "--name-only", "-z", "1" * 40 + "..." + "2" * 40, "--"],
            cwd=REPO,
        )
        return checks

    def test_docs_only_fills_every_build_and_coverage_name_once(self):
        checks = self.select(b"LICENSE\0.gitignore\0docs/guide.txt\0sub/README.md\0")
        expected = {"pr-checks"}
        for file in ("build.yml", "coverage.yml"):
            workflow = (REPO / ".github" / "workflows" / file).read_text()
            jobs = re.findall(r"^  ([\w-]+):$", workflow.split("\njobs:\n", 1)[1], re.M)
            for job in jobs:
                if job == "build":
                    expected.update(f"build ({cell})" for cell in ("Release, gcc", "Release, clang", "Debug, gcc"))
                elif job in {"macos-build-test", "windows-build-test"}:
                    expected.update(f"{job} ({mode})" for mode in ("Release", "Debug"))
                else:
                    expected.add(job)
        self.assertCountEqual(checks, expected)

    def test_code_and_mixed_changes_never_fill_real_checks(self):
        for diff in (b"src/app.cpp\0", b"CHANGELOG.md\0src/x.cpp\0", b"src/old\0docs/new\0",
                     b"Docs/x\0", b"nested/LICENSE\0", b"docs/file\n.cpp\0other\0",
                     b"docs/guide.md\0" * 301 + b"build.sh\0"):
            with self.subTest(diff=diff[:32]):
                self.assertEqual(self.select(diff), ["pr-checks"])

    def test_push_and_pull_request_lint_have_distinct_names(self):
        workflow = (REPO / ".github/workflows/branch-lint.yml").read_text()
        self.assertIn("branches-ignore: [ main, develop ]", workflow)
        self.assertIn("jobs:\n  branch-lint:", workflow)
        self.assertNotIn("branch-lint", self.select(b"README.md\0"))
        self.assertEqual(self.select(b"file.cpp\0", repo="Org/Example"), ["pr-checks"])

    def test_forks_and_develop_run_real_branch_lint_in_the_pr(self):
        for repo, ref in (("other/fork", "feature"), ("org/example", "develop")):
            with self.subTest(repo=repo, ref=ref):
                self.assertEqual(self.select(b"file.cpp\0", repo, ref), ["pr-checks", "branch-lint"])
                self.assertCountEqual(self.select(b"README.md\0", repo, ref),
                                      ["pr-checks", "branch-lint", *self.policy["DOC_CHECKS"]])
        with self.assertRaises(ValueError):
            self.select(b"README.md\0", repo="")

    def test_unknown_diff_never_grants_exemptions(self):
        for diff in (b"", b"README.md"):
            with self.assertRaises(ValueError):
                self.select(diff)
        with self.assertRaises(ValueError):
            self.policy["pr_matrix"]("main", "HEAD", "org/example", "fix", "org/example")
        with mock.patch("subprocess.check_output", side_effect=subprocess.CalledProcessError(1, "git")):
            with self.assertRaises(subprocess.CalledProcessError):
                self.policy["pr_matrix"]("a" * 40, "b" * 40, "org/example", "fix", "org/example")


class TestCheckTestMapping(unittest.TestCase):
    REQUIRED_DIRS = ["src/modules", "tests/modules", "src/utils", "tests/utils"]

    def _clean_fixture(self, base: pathlib.Path) -> None:
        # A src/modules feature with a matching tests/modules folder + a
        # registered test, plus the four required dirs.
        make_tree(
            base,
            self.REQUIRED_DIRS,
            {
                "src/modules/grp/feat/feat.cpp": "// impl\n",
                "tests/modules/feat/test_feat.cpp": "// test\n",
                "tests/CMakeLists.txt": (
                    "kartend_add_test(NAME Feat SOURCES modules/feat/test_feat.cpp)\n"
                ),
            },
        )

    def test_clean_tree_passes(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            self._clean_fixture(base)
            r = run_script(TEST_MAPPING, base)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_missing_test_folder_fails(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            # A src feature with no tests/modules/<feature>/ → check_modules fails.
            make_tree(base, self.REQUIRED_DIRS, {"src/modules/grp/feat/feat.cpp": "// impl\n"})
            r = run_script(TEST_MAPPING, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("without a tests/modules folder", r.stdout)

    def test_unregistered_test_fails(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            self._clean_fixture(base)
            # A second test file not referenced by any CMake → registration fails.
            (base / "tests/modules/feat/test_orphan.cpp").write_text("// test\n", encoding="utf-8")
            r = run_script(TEST_MAPPING, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("not registered", r.stdout)

    def test_missing_required_dir_errors(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            # Omit tests/utils → main() returns 2 (malformed tree).
            make_tree(base, ["src/modules", "tests/modules", "src/utils"], {})
            r = run_script(TEST_MAPPING, base)
            self.assertEqual(r.returncode, 2, r.stdout + r.stderr)

    def test_real_repo_passes(self) -> None:
        r = run_script(TEST_MAPPING, REPO)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class TestCheckLayering(unittest.TestCase):
    def test_real_repo_passes(self) -> None:
        # Smoke guard: the script still runs and passes on the canonical tree.
        # The rules themselves are pinned by the minimal fixtures below — the
        # guardrails that need applicationcontext.h / applicationmanager.cpp or
        # a fan-out baseline are inert on a tree that lacks them.
        r = run_script(LAYERING, REPO)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_utils_upward_include_fails(self) -> None:
        # Include-layering rule: utils/ is the floor, so including a core/
        # header from it reaches upward.
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(
                base,
                [],
                {
                    "src/utils/low.h": '#pragma once\n#include "top.h"\n',
                    "src/core/top.h": "#pragma once\n",
                },
            )
            r = run_script(LAYERING, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("src/utils/ reaches upward", r.stdout)

    def test_ui_include_of_modules_behavior_fails(self) -> None:
        # Scoped-area match (Kartend-1ha73): ui/ sits below modules/behavior,
        # so a ui/ include of a behavior header reaches upward even though
        # other modules/ sub-areas are allowed.
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(
                base,
                [],
                {
                    "src/ui/view.h": '#pragma once\n#include "beh.h"\n',
                    "src/modules/behavior/app/beh.h": "#pragma once\n",
                },
            )
            r = run_script(LAYERING, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("src/ui/ reaches upward", r.stdout)

    def test_ui_include_of_modules_data_passes(self) -> None:
        # Counterpart to the behavior case: modules/data sits below ui/, so the
        # sub-area granularity must let this include through.
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(
                base,
                [],
                {
                    "src/ui/view.h": '#pragma once\n#include "store.h"\n',
                    "src/modules/data/store/store.h": "#pragma once\n",
                },
            )
            r = run_script(LAYERING, base)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("check-layering: OK", r.stdout)

    def test_nonconst_current_index_holder_fails(self) -> None:
        # Sixth guardrail (Kartend-dl0uz.1): a non-const `int *` holder of the
        # currentCollectionIndex back-channel outside the writer allowlist
        # must fail. This guardrail is self-contained (single regex over src/),
        # so a minimal fixture is stable.
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(
                base,
                ["src/utils"],
                {
                    "src/utils/holder.h": (
                        "struct HolderSetup {\n"
                        "  int *m_currentCollectionIndex = nullptr;\n"
                        "};\n"
                    )
                },
            )
            r = run_script(LAYERING, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("back-channel", r.stdout)

    # Seventh guardrail (Kartend-rdzu9 invariant, Kartend-6edd7): every
    # ManagerRefs slot must be nulled in destroyManagersAndClearContextSlots().
    # The check is inert unless both files exist, so a parser regression that
    # returned [] would otherwise pass silently.
    TEARDOWN_HEADER = (
        "struct ApplicationContext {\n"
        "  struct ManagerRefs {\n"
        "    FooManager *fooManager = nullptr;\n"
        "    BarManager *barManager = nullptr;\n"
        "  };\n"
        "};\n"
    )

    def _teardown_fixture(self, base: pathlib.Path, body: str) -> None:
        make_tree(
            base,
            [],
            {
                "src/utils/app/applicationcontext.h": self.TEARDOWN_HEADER,
                "src/modules/behavior/application/applicationmanager.cpp": (
                    "void ApplicationManager::destroyManagersAndClearContextSlots() {\n"
                    f"{body}"
                    "}\n"
                ),
            },
        )

    def test_teardown_slot_never_nulled_fails(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            self._teardown_fixture(base, "  ctx->managers.fooManager = nullptr;\n")
            r = run_script(LAYERING, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("never nulled", r.stdout)
            self.assertIn("barManager", r.stdout)

    def test_teardown_all_slots_nulled_passes(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            self._teardown_fixture(
                base,
                "  ctx->managers.fooManager = nullptr;\n  ctx->managers.barManager = nullptr;\n",
            )
            r = run_script(LAYERING, base)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("every ManagerRefs slot is nulled", r.stdout)


class TestCheckRunnerLabels(unittest.TestCase):
    """check-runner-labels.py rejects the floating ubuntu-latest runner label."""

    PINNED_WORKFLOW = "jobs:\n  build:\n    runs-on: ubuntu-24.04\n    steps:\n      - run: true\n"

    def _run(self, files: dict[str, str]) -> subprocess.CompletedProcess:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(base, [], files)
            return run_script(RUNNER_LABELS, base)

    def _assert_rejected(self, files: dict[str, str], where: str) -> None:
        r = self._run(files)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn(where, r.stdout)
        self.assertNotIn("OK", r.stdout)

    def test_real_repo_passes(self) -> None:
        # This is what runs the lint in CI: script-lint runs this file, so a
        # floating label added to a workflow or action later turns it red.
        r = run_script(RUNNER_LABELS, REPO)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("OK", r.stdout)

    def test_root_argument_overrides_environment(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(base, [], {".github/workflows/x.yml": "runs-on: ubuntu-latest\n"})
            # KARTEND_REPO names the clean real repo; the argument must win.
            env = dict(os.environ, KARTEND_REPO=str(REPO))
            r = subprocess.run(
                [sys.executable, str(RUNNER_LABELS), str(base)],
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)

    def test_injected_runs_on_in_workflow_fails(self) -> None:
        bad = self.PINNED_WORKFLOW.replace("ubuntu-24.04", "ubuntu-latest")
        self._assert_rejected({".github/workflows/x.yml": bad}, ".github/workflows/x.yml:3")

    def test_injected_runs_on_in_action_fails(self) -> None:
        self._assert_rejected(
            {
                ".github/workflows/ok.yml": self.PINNED_WORKFLOW,
                ".github/actions/y/action.yml": "runs:\n  using: composite\nruns-on: ubuntu-latest\n",
            },
            ".github/actions/y/action.yml:3",
        )

    def test_yaml_suffix_and_quoted_label_fail(self) -> None:
        self._assert_rejected(
            {".github/workflows/x.yaml": "jobs:\n  a:\n    runs-on: \"ubuntu-latest\"  # pinned?\n"},
            ".github/workflows/x.yaml:3",
        )

    def test_inline_list_fails(self) -> None:
        self._assert_rejected(
            {".github/workflows/x.yml": "jobs:\n  a:\n    runs-on: [self-hosted, ubuntu-latest]\n"},
            ".github/workflows/x.yml:3",
        )

    def test_block_list_fails(self) -> None:
        self._assert_rejected(
            {
                ".github/workflows/x.yml": (
                    "jobs:\n  a:\n    runs-on:\n      - self-hosted\n      - ubuntu-latest\n"
                )
            },
            ".github/workflows/x.yml:5",
        )

    def test_matrix_os_fails(self) -> None:
        self._assert_rejected(
            {
                ".github/workflows/x.yml": (
                    "jobs:\n  a:\n    strategy:\n      matrix:\n"
                    "        os: [ubuntu-24.04, ubuntu-latest]\n"
                    "    runs-on: ${{ matrix.os }}\n"
                )
            },
            ".github/workflows/x.yml:5",
        )

    def test_other_case_fails(self) -> None:
        # GitHub matches runner labels case-insensitively.
        self._assert_rejected(
            {".github/workflows/x.yml": "runs-on: Ubuntu-Latest\n"}, ".github/workflows/x.yml:1"
        )

    def test_pinned_label_and_comments_pass(self) -> None:
        r = self._run(
            {
                ".github/workflows/x.yml": (
                    "# Never use ubuntu-latest here.\n"
                    "jobs:\n  a:\n"
                    "    # runs-on: ubuntu-latest\n"
                    "    runs-on: ubuntu-24.04  # not ubuntu-latest\n"
                ),
                ".github/actions/y/action.yml": "runs:\n  using: composite\n",
            }
        )
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("OK", r.stdout)

    def test_longer_label_containing_the_name_passes(self) -> None:
        r = self._run({".github/workflows/x.yml": "runs-on: [self-hosted, my-ubuntu-latest-pool]\n"})
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_tree_without_workflow_files_is_an_error(self) -> None:
        # Nothing checked must not read as OK: an empty tree, a wrong root, or
        # a directory merely named like a workflow file.
        for files in ({}, {".github/workflows/notes.txt": "ubuntu-latest\n"}):
            with self.subTest(files=files):
                r = self._run(files)
                self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
                self.assertNotIn("OK", r.stdout)
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            (base / ".github/workflows/dir.yml").mkdir(parents=True)
            r = run_script(RUNNER_LABELS, base)
            self.assertEqual(r.returncode, 2, r.stdout + r.stderr)

    def test_root_that_is_a_file_is_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            f = pathlib.Path(d) / "repo"
            f.write_text("runs-on: ubuntu-latest\n", encoding="utf-8")
            r = run_script(RUNNER_LABELS, f)
            self.assertEqual(r.returncode, 2, r.stdout + r.stderr)

    def test_symlinked_workflows_dir_is_scanned(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(base, [], {"real/x.yml": "runs-on: ubuntu-latest\n"})
            (base / ".github").mkdir()
            (base / ".github/workflows").symlink_to(base / "real", target_is_directory=True)
            r = run_script(RUNNER_LABELS, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)


class TestCheckInstallDocs(unittest.TestCase):
    """check-install-docs.py keeps the winget one-liner in both install docs."""

    README = "## Install\n\nOn Windows, run `winget install EtherAura.Kartend`.\n"
    GUIDE = "| Windows (winget) | — | `winget install EtherAura.Kartend` |\n"

    def _files(self, readme: str | None = None, guide: str | None = None) -> dict[str, str]:
        return {
            "readme.md": self.README if readme is None else readme,
            "docs/user/Installation.md": self.GUIDE if guide is None else guide,
        }

    def _run(self, files: dict[str, str]) -> subprocess.CompletedProcess:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(base, [], files)
            return run_script(INSTALL_DOCS, base)

    def _assert_rejected(self, files: dict[str, str], missing: list[str]) -> None:
        r = self._run(files)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertNotIn("OK", r.stdout)
        for rel in missing:
            self.assertIn(rel, r.stdout)

    def test_real_repo_passes(self) -> None:
        # script-lint runs this file in CI, so dropping the command from
        # readme.md or docs/user/Installation.md turns it red.
        r = run_script(INSTALL_DOCS, REPO)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("OK", r.stdout)

    def test_fixture_with_both_passes(self) -> None:
        r = self._run(self._files())
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("OK", r.stdout)

    def test_removed_from_readme_fails(self) -> None:
        r = self._run(self._files(readme="## Install\n\nPick a download.\n"))
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("readme.md", r.stdout)
        self.assertNotIn("Installation.md", r.stdout.split("missing from:")[1].split("Fix:")[0])

    def test_removed_from_guide_fails(self) -> None:
        r = self._run(self._files(guide="| Windows (installer) | setup.exe | Run it |\n"))
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("docs/user/Installation.md", r.stdout)
        self.assertNotIn("  readme.md", r.stdout)

    def test_removed_from_both_lists_both(self) -> None:
        self._assert_rejected(
            self._files(readme="none\n", guide="none\n"), ["readme.md", "docs/user/Installation.md"]
        )

    def test_missing_file_fails(self) -> None:
        for rel in ("readme.md", "docs/user/Installation.md"):
            with self.subTest(rel=rel):
                files = self._files()
                del files[rel]
                self._assert_rejected(files, [rel])
        # A directory where the file is expected is not the file.
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(base, ["readme.md"], {"docs/user/Installation.md": self.GUIDE})
            r = run_script(INSTALL_DOCS, base)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertNotIn("OK", r.stdout)

    def test_empty_file_fails(self) -> None:
        self._assert_rejected(self._files(readme=""), ["readme.md"])

    def test_longer_package_id_does_not_count(self) -> None:
        for longer in (
            "winget install EtherAura.KartendBeta",
            "winget install EtherAura.Kartend.Preview",
            "winget install EtherAura.Kartend-nightly",
        ):
            with self.subTest(longer=longer):
                self._assert_rejected(self._files(readme=f"`{longer}`\n"), ["readme.md"])

    def test_command_split_or_altered_does_not_count(self) -> None:
        for text in (
            "winget install\nEtherAura.Kartend\n",
            "winget  install EtherAura.Kartend\n",
            "winget upgrade EtherAura.Kartend\n",
        ):
            with self.subTest(text=text):
                self._assert_rejected(self._files(guide=text), ["docs/user/Installation.md"])

    def test_command_only_in_html_comment_does_not_count(self) -> None:
        self._assert_rejected(
            self._files(readme="<!--\nwinget install EtherAura.Kartend\n-->\n"), ["readme.md"]
        )

    def test_symlinked_file_is_read(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(base, [], {"real.md": self.README, "docs/user/Installation.md": self.GUIDE})
            (base / "readme.md").symlink_to(base / "real.md")
            r = run_script(INSTALL_DOCS, base)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_root_argument_overrides_environment(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            base = pathlib.Path(d)
            make_tree(base, [], self._files(readme="none\n"))
            # KARTEND_REPO names the passing real repo; the argument must win.
            env = dict(os.environ, KARTEND_REPO=str(REPO))
            r = subprocess.run(
                [sys.executable, str(INSTALL_DOCS), str(base)],
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)

    def test_root_that_is_a_file_or_missing_is_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            f = pathlib.Path(d) / "repo"
            f.write_text("winget install EtherAura.Kartend\n", encoding="utf-8")
            for root in (f, pathlib.Path(d) / "absent"):
                with self.subTest(root=root):
                    r = run_script(INSTALL_DOCS, root)
                    self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
                    self.assertNotIn("OK", r.stdout)

    def test_extra_arguments_are_a_usage_error(self) -> None:
        r = subprocess.run(
            [sys.executable, str(INSTALL_DOCS), str(REPO), str(REPO)],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertNotIn("OK", r.stdout)


if __name__ == "__main__":
    unittest.main()
