#ifndef ARCHIVESAFETY_H
#define ARCHIVESAFETY_H

#include <QString>

#include "errorutils.h"

/// Pre-extraction archive safety scan.
///
/// The extraction call sites (launch-time archive unpack, DAT-pack unpack,
/// ROM-hasher inner-file unpack in RomHasher's extractArchiveForHashing)
/// spawn external extractors into a temp directory and then walk the result
/// with QDir::NoSymLinks. Those post-extraction walks only govern which file
/// is *read* — they cannot catch the write-through-symlink zip-slip class: a
/// crafted archive first delivers a symlink entry (`out -> /home/user`) and
/// then a regular file written *through* it (`out/x`), landing the write
/// outside the extraction root where no later walk ever looks.
///
/// scanArchiveEntries() lists the archive with the best available listing
/// tool (bsdtar, else 7z) and refuses archives that contain symlink or
/// hardlink entries, absolute entry paths, Windows drive-absolute paths, or
/// ".." traversal components. The launch and DAT sites also prefer bsdtar,
/// then 7z, as extractor (launch scans per tool via
/// scanArchiveEntriesWithTool); the ROM hasher scans bsdtar-first but
/// extracts with 7z first (RomHasher::extractorCandidates). Every extractor
/// is one of the two listing binaries, so callers run the scan before
/// spawning the extractor and fail closed on error — including the
/// no-listing-tool case, which then means no extractor exists either.
namespace ArchiveSafety {

/// Scan @p archivePath's entry listing for symlink/hardlink entries and
/// path-escape attempts. Returns success only when a listing was obtained
/// and every entry is clean; every other outcome (unsafe entry, listing tool
/// missing or failing, unreadable archive) is an error the caller must treat
/// as "do not extract". Tries bsdtar, then 7z: a security rejection from the
/// first tool is returned immediately, but a tool that simply cannot LIST the
/// format (e.g. bsdtar/libarchive on some RAR5 variants) falls through to the
/// next available tool.
[[nodiscard]] ErrorUtils::Result<void> scanArchiveEntries(const QString &archivePath);

/// Scan @p archivePath using one specific listing tool (@p tool is a binary
/// name, "bsdtar" or "7z"). For callers that extract with a chosen tool and
/// want the security scan to reflect exactly that tool's view of the archive
/// (so a per-tool extraction fallback stays coherent — the tool that will
/// write the bytes is the tool that vetted them). Returns InvalidFilePath on a
/// security rejection (symlink/hardlink/path-escape — caller must abort, never
/// try another tool) and a different code when the tool could not list the
/// archive (caller may try the next tool).
[[nodiscard]] ErrorUtils::Result<void> scanArchiveEntriesWithTool(const QString &archivePath,
                                                                  const QString &tool);

/// True when @p err from a scan is a SECURITY rejection (an unsafe entry),
/// versus a tool-could-not-list failure. A security rejection must never be
/// retried with another tool.
[[nodiscard]] bool isSecurityRejection(const ErrorUtils::ErrorContext &err);

/// True when @p entryName escapes the extraction root by construction:
/// absolute (POSIX or Windows drive/UNC form) or containing a ".." path
/// component (checked on both separator styles). Exposed for tests.
[[nodiscard]] bool entryPathEscapes(const QString &entryName);

/// A 7-Zip release number as printed in its banner ("24.09" -> 24, 9).
/// Default-constructed (and every unparseable banner) is invalid.
struct SevenZipVersion {
  int major = -1;
  int minor = -1;
  [[nodiscard]] bool isValid() const { return major >= 0 && minor >= 0; }
  /// "24.09" style, minor zero-padded to two digits; empty when invalid.
  [[nodiscard]] QString toString() const;
};

/// 7-Zip 25.01 is the release whose changelog says its symbolic-link
/// extraction code was changed for greater security. Older releases extract
/// symlinks with the previous code, so Kartend warns (but still extracts)
/// when the system's 7z predates it.
inline constexpr SevenZipVersion kSevenZipSymlinkHardeningVersion{25, 1};

/// Parse the version out of the banner 7-Zip prints first when run (with no
/// arguments, or before any command's output). Handles the 7-Zip forms
/// "7-Zip 24.09 (x64) : ...", "7-Zip (a) 23.01 (x64) : ...",
/// "7-Zip (z) 25.01 (x64) : ..." and p7zip's "7-Zip [64] 16.02 : ...",
/// including leading blank lines. Only the first few non-blank lines are
/// considered and the banner must START the line. Anything else (empty
/// input, garbage, a "7-Zip" line with no release number) is invalid.
[[nodiscard]] SevenZipVersion parseSevenZipVersionBanner(const QString &output);

/// True when @p version is valid and older than
/// kSevenZipSymlinkHardeningVersion. An invalid version is NOT old: an
/// unrecognised banner must not produce a warning.
[[nodiscard]] bool sevenZipPredatesSymlinkHardening(const SevenZipVersion &version);

/// Run the "7z" found on PATH with no arguments (no shell, stdin closed,
/// short timeout, only the first few KiB of stdout read) and parse its
/// banner. The result is cached per resolved executable path for the process
/// lifetime. Callable from any thread: the cache is guarded by a mutex that
/// is held across the probe, so concurrent callers for the same path spawn
/// 7z once. Returns an invalid version when 7z is not on PATH, cannot be
/// started, or prints no recognisable banner (logged at debug level).
[[nodiscard]] SevenZipVersion probeSevenZipVersion();

/// The log line extraction sites emit before running 7z: a message naming
/// the detected version and recommending 7-Zip 25.01 or newer when the
/// probed 7z predates kSevenZipSymlinkHardeningVersion; empty otherwise
/// (newer, or version unknown). Advisory only — callers still extract.
[[nodiscard]] QString outdatedSevenZipWarning();

/// Process-wide "log this once" latch: true only for the first call with a
/// given @p key (compared exactly; an empty key is a key like any other),
/// false for every later call with that key. Thread-safe: the check and the
/// insert happen under one mutex, so of any number of concurrent first
/// claims exactly one returns true.
[[nodiscard]] bool claimSevenZipWarning(const QString &key);

/// outdatedSevenZipWarning() at most once per process per resolved 7z
/// executable: returns the identical warning text on the first call that
/// finds that executable outdated, and empty afterwards (and whenever
/// outdatedSevenZipWarning() would be empty). The version probe runs before
/// the claim and outside its mutex. Extraction sites log this one so a user
/// with an old 7-Zip sees the advice once, not on every extraction.
[[nodiscard]] QString outdatedSevenZipWarningOnce();

} // namespace ArchiveSafety

#endif // ARCHIVESAFETY_H
