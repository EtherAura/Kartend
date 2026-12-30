# Reproducing CI locally

Kartend's CI runs on `ubuntu-24.04` GitHub-hosted runners, whose
`qt6-base-dev` package is **Qt 6.4.2** — the project's
`KARTEND_MIN_QT_VERSION`. Developer machines almost always have a
newer Qt; that newer Qt silently accepts Qt 6.5+ APIs the CI build
then fails on. The same drift bites `clang-format` version, libc
version, and the various sanitizer suppressions.

The ThreadSanitizer jobs (`thread-sanitizer` and the nightly one) are
different: they run on **Qt 6.8**, as `linux-qt-newer` does, because
TSan reports races in Qt 6.4 that are not Kartend's and that Qt won't
fix there anymore (Kartend-6mygy).

The fix is to build inside a Docker image that mirrors the CI
runner. The image, the wrapper script, and the local-CI conveniences
all live under [.scripts/](../../.scripts/).

## The `kartend-ci` image

[.scripts/Dockerfile.ci](../../.scripts/Dockerfile.ci) builds an
`ubuntu-24.04`-based image with every package the CI workflow
installs:

| Package set | Why |
|-------------|-----|
| `clang`, `g++`, `cmake`, `ninja-build`, `lld`, `ccache` | Build toolchain |
| `git`, `python3` | `build.sh`'s git-hook probe + the `check-*.py` guardrail lints its `--maintenance` gate runs |
| `qt6-base-dev`, `qt6-multimedia-dev`, `qt6-tools-dev`, `libqt6sql6-sqlite` | Qt 6.4.2 (Ubuntu 24.04's pinned version) |
| `libzstd-dev`, `libarchive-dev`, `libsdl2-dev`, `qtkeychain-qt6-dev` | Optional dependencies that flip features on (zstd kart compression, in-process archive hashing, SDL2 gamepad backend, keychain credentials) |
| `clang-tidy`, `clang-format-19`, `cppcheck`, `iwyu`, `jq` | Maintenance / static-analysis tooling |
| `libtsan2`, `libasan8`, `libubsan1`, `libclang-rt-18-dev` | Sanitizer runtime libs (the last one covers clang's static runtimes) |
| `llvm-18` | `llvm-symbolizer` — clang's sanitizers need it to print `file:line` instead of bare addresses |
| `pulseaudio` | QtMultimedia tests SIGILL under TSan without a running PulseAudio session |
| `unzip`, `zip`, `p7zip-full` | Archive tests. `unzip`/`7z` extract; `zip` **creates** the fixture archives five test files build — without it some QFAIL under `KARTEND_REQUIRE_ARCHIVE_TOOLS=1` and others QSKIP silently |

The Dockerfile also symlinks `clang-format-19` → `clang-format` so
the pre-commit hook and `--format-check` runner pick up the pinned
v19 binary even on a host without it.

Likewise `llvm-symbolizer` → `/usr/lib/llvm-18/bin/llvm-symbolizer`.
Ubuntu's `llvm-18` package installs only version-suffixed names, and
the sanitizer runtimes look for the unsuffixed one on `PATH`, so
without that symlink a clang-built TSan or ASan failure reproduces
here as address-only frames — much harder to read than the same
failure on real CI. GCC-built sanitizer binaries are unaffected (they
fall back to `addr2line`), which is why this went unnoticed for a
while: only the clang paths — including the `thread-sanitizer` job —
were degraded.

### Build it

```bash
docker build -f .scripts/Dockerfile.ci -t kartend-ci .
```

Re-build whenever the Dockerfile changes (or once a quarter to pick
up Ubuntu security updates). The `docker:*` subcommands check that the
image exists and print this build command when it doesn't.

They also **refuse to run an image older than `Dockerfile.ci`**
(Kartend-n94ln), comparing the image's build time against the later of
the Dockerfile's commit date and its mtime — so a locally-edited
Dockerfile counts too. This is a hard failure rather than a warning
because a stale image doesn't fail loudly, it produces *wrong test
results that look like a regression in your branch*: an image built
before `ee6b63ec` added `qt6-image-formats-plugins` has no WebP codec,
so two `ScrapePersistence` cases fail on a fixture that
`QImage::save(…, "WEBP")` can no longer produce — nothing to do with
the code under test. Set `KARTEND_CI_ALLOW_STALE_IMAGE=1` to run
anyway when you know the delta is cosmetic.

## `.scripts/ci-local.sh`

[.scripts/ci-local.sh](../../.scripts/ci-local.sh) is the wrapper.
Three Docker-backed subcommands plus `docker:all`:

| Command | What it does | Approx duration |
|---------|--------------|-----------------|
| `docker:tidy` | Runs `build.sh --maintenance --format-check`: python guardrails, enforcing clang-format, and the full advisory analysis trio (clang-tidy + IWYU + cppcheck) over `src/` — **without test TUs**. Same image/Qt/clang as CI's `maintenance-check`, but not an exact match: CI configures `--tests` and runs a diff-scoped (PR) or curated enforcing (push) clang-tidy pass instead of the full advisory trio | ~10 min |
| `docker:build` | Release+clang build + `ctest` | ~12 min |
| `docker:tsan` | Debug+TSan build + `ctest` under TSan, on the image's Qt 6.4.2. CI's TSan jobs use Qt 6.8, so a report from here can be one that CI doesn't have, and the other way round. `ci-local.sh tsan` runs CI's own job, with its Qt | ~10 min |
| `docker:all` | `docker:tidy` → `docker:build` → `docker:tsan` in sequence | ~30 min |

Run them from the repo root:

```bash
.scripts/ci-local.sh docker:tidy
.scripts/ci-local.sh docker:build
.scripts/ci-local.sh docker:tsan
.scripts/ci-local.sh docker:all
```

The script:

- Mounts the repo at `/src` **read-write for every `docker:*`
  subcommand** — `docker:tidy` included, since the maintenance build
  writes `build/ninja-maintenance/` into the tree. The containers run
  as the invoking user (not root), so those build dirs stay deletable
  on the host.
- Sets `QT_QPA_PLATFORM=offscreen` so widget tests run headless.
- Wires up `TSAN_OPTIONS` with the
  [`tests/suppressions/tsan.txt`](../../tests/suppressions/tsan.txt) file
  inside the container.
- Inherits a host `ccache` directory (when present) so re-builds
  are fast.

The non-Docker subcommands of `ci-local.sh` (`build`, `tsan`,
`maintenance`) run **on the host**, not in the image. Use those when
you trust your host environment matches CI; use the `docker:*`
variants when you're about to push something that needs to clear CI.

## Gotchas — host vs CI drift

The whole reason the kartend-ci image exists is to surface drift
between developer machines and CI. The known gotchas:

### Qt 6.4 vs 6.5+

Several Qt6 APIs landed in 6.5 (e.g. `QHash::insert` returning an
iterator was clarified, several QML / QPainter helpers, and any
`Qt::AnyKey`-related changes). The local Arch / Fedora installs ship
6.6+; the CI image is pinned to 6.4.2. If your code compiles on the
host but fails on the image, that's the most common culprit.

The minimum is enforced by `KARTEND_MIN_QT_VERSION` in
[CMakeLists.txt](../../CMakeLists.txt). Bumping it is a deliberate
choice; don't ratchet it up to silence a CI failure.

### Silent `QHash::insert` copy

Qt 6.5+ changed `QHash::insert` to return an iterator; on 6.4 it
returns `void`. Code that relied on the iterator return value
**compiles cleanly on the host** (since 6.5 took the change) but
gets a use-of-void-result error on the image. Always wrap inserts
that need the iterator with a separate lookup pass for portability.

### clang-format version drift

The repo formats with **clang-format 19**. Newer system clang-
formats (21+) drift in subtle ways (alignment around lambdas,
some macros). The CI image pins v19; the pre-commit hook also
expects v19 to be the binary called `clang-format`.

On Arch:

```bash
sudo pacman -S clang-tools-extra-19   # if available, else aur/llvm19-bin
export PATH=/usr/lib/llvm/19/bin:$PATH
```

(See the [clang-format v19 pin](../../CONTRIBUTING.md) feedback note.)

### Stale `.profraw` files

LLVM PGO / coverage runs litter `*.profraw` files in the build
directory. If a host and a docker build share the same `build/`
tree, the next coverage run merges *both* sets and produces
nonsense. Always run `docker:*` against a fresh subdir
(`build/docker-release`, `build/docker-tsan`) or clean before
switching.

### ctest cwd

Critical: **always run `ctest` from the build directory the
`build.sh` script just emitted**, not from a parent / shared dir.
Stale binaries pass silently when the working tree drifts past
them. The build script prints the directory name at the end of its
run; copy-paste that.

### Sanitizer suppressions

[tests/suppressions/tsan.txt](../../tests/suppressions/tsan.txt) and
[tests/suppressions/lsan.txt](../../tests/suppressions/lsan.txt) carry workaround
entries that only kick in for the CI configuration (specific Qt /
Pulse stack versions). Local sanitizer runs on another Qt may not
need them, but **leave them in place** — they don't fire on clean
code, and stripping entries that are "no longer needed locally"
breaks CI: LeakSanitizer runs on Qt 6.4.2 there, ThreadSanitizer on
Qt 6.8.

When adding a new suppression, see
[sanitizer-suppressions.md](sanitizer-suppressions.md).

## Quick "is my change safe to push?" checklist

```bash
.scripts/build.sh                  # host build, ~3 min
.scripts/ci-local.sh docker:tidy   # ~10 min — clang-tidy + format
.scripts/ci-local.sh docker:build  # ~12 min — release + ctest
# push
```

`docker:tsan` is slow enough to skip routinely; run it before merging
anything threading-related or touching the database / scraper code.

## Related code

| Concern | File |
|---------|------|
| Dockerfile | [.scripts/Dockerfile.ci](../../.scripts/Dockerfile.ci) |
| Wrapper script | [.scripts/ci-local.sh](../../.scripts/ci-local.sh) |
| Build script (called inside the image) | [.scripts/build.sh](../../.scripts/build.sh) |
| Sanitizer suppressions | [tests/suppressions/tsan.txt](../../tests/suppressions/tsan.txt), [tests/suppressions/lsan.txt](../../tests/suppressions/lsan.txt) |
| Minimum Qt version | [CMakeLists.txt](../../CMakeLists.txt) (`KARTEND_MIN_QT_VERSION`) |
| Build docs | [building.md](building.md) |
