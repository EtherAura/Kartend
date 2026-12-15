#include "archivesafety.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>

Q_LOGGING_CATEGORY(lcArchiveSafety, "kartend.archivesafety", QtWarningMsg)

namespace ArchiveSafety {

namespace {

using ErrorUtils::ErrorCode;
using ErrorUtils::ErrorContext;

constexpr const char *kSource = "ArchiveSafety::scanArchiveEntries";
/// Listing a legitimate archive is metadata-only and fast; a scan that takes
/// this long is either wedged storage or an adversarial input — both reject.
constexpr int kListTimeoutMs = 30000;
/// Cap on accepted listing output. A million-entry listing blows past this
/// long before it exhausts memory; real media archives stay far below it.
constexpr qint64 kMaxListingBytes = 16LL * 1024 * 1024;

/// Run `tool args` and return its stdout, bounded by the timeout and output
/// cap. Any abnormality (start failure, timeout, non-zero exit, oversized
/// listing) returns an error — callers fail closed.
ErrorUtils::Result<QByteArray> runListing(const QString &tool, const QStringList &args) {
  QProcess proc;
  proc.setProcessChannelMode(QProcess::SeparateChannels);
  proc.start(tool, args);
  if (!proc.waitForStarted(kListTimeoutMs)) {
    return ErrorContext::error(ErrorCode::UnknownError, "Could not start archive listing tool",
                               kSource)
        .withDetails(QString("%1: %2").arg(tool, proc.errorString()));
  }
  QByteArray out;
  QElapsedTimer clock;
  clock.start();
  while (!proc.waitForFinished(200)) {
    out += proc.readAllStandardOutput();
    if (out.size() > kMaxListingBytes) {
      proc.kill();
      proc.waitForFinished(2000);
      return ErrorContext::error(ErrorCode::ResponseTooLarge,
                                 "Archive listing exceeded the size cap", kSource);
    }
    if (clock.elapsed() >= kListTimeoutMs) {
      proc.kill();
      proc.waitForFinished(2000);
      return ErrorContext::error(ErrorCode::OperationCancelled, "Archive listing timed out",
                                 kSource);
    }
  }
  out += proc.readAllStandardOutput();
  if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
    return ErrorContext::error(ErrorCode::UnknownError, "Archive listing tool failed", kSource)
        .withDetails(QString::fromUtf8(proc.readAllStandardError()).left(300));
  }
  if (out.size() > kMaxListingBytes) {
    return ErrorContext::error(ErrorCode::ResponseTooLarge, "Archive listing exceeded the size cap",
                               kSource);
  }
  return out;
}

ErrorContext rejectEntry(const QString &reason, const QString &detail) {
  return ErrorContext::error(ErrorCode::InvalidFilePath, reason, kSource).withDetails(detail);
}

/// The listing tool exited 0 on a non-empty archive file, yet the parser
/// recognised zero entries — the loop above inspected NOTHING, and returning
/// success would fail OPEN on an output format we didn't understand (a
/// localized/reshaped listing, a tool update). FileReadError is deliberately
/// distinct from both the security class (InvalidFilePath — must abort, never
/// retry) and the tool-missing/unusable codes, so scanArchiveEntries' fallback
/// chain still consults the next tool while a lone-tool caller fails closed.
ErrorContext uninterpretableListing(const QString &tool) {
  return ErrorContext::error(ErrorCode::FileReadError, "Archive listing could not be interpreted",
                             kSource)
      .withDetails(QString("%1 reported success but no entries could be parsed "
                           "from its listing output")
                       .arg(tool));
}

/// Same fail-closed class as uninterpretableListing, but for a listing whose
/// entries parsed while the field that carries this codec's LINK verdict never
/// appeared (Kartend-mm5sp).
ErrorContext missingLinkVocabulary(const QString &tool, const QString &type,
                                   const QString &expectedField) {
  return ErrorContext::error(ErrorCode::FileReadError, "Archive listing could not be interpreted",
                             kSource)
      .withDetails(QString("%1 listed a '%2' archive whose entries carry no '%3' field, so no "
                           "link verdict was possible")
                       .arg(tool, type, expectedField));
}

/// Which per-entry field carries the symlink/hardlink verdict for a given 7z
/// `Type =` codec, or empty when the codec has no link semantics to verify.
///
/// MEASURED against 7z/7zz on 2026-08-24 rather than assumed, because the
/// vocabulary genuinely differs per codec and a wrong entry here rejects real
/// archives:
///   tar   -> "Symbolic Link =" and "Hard Link =" on EVERY entry (empty for
///            non-links). No Attributes field at all.
///   zip   -> "Attributes =" on every entry. No link keys at all.
///   7z    -> "Attributes =" on every entry. No link keys at all.
///   gzip/bzip2/xz -> a single entry for the WRAPPED stream (e.g. "t.tar"),
///            with neither vocabulary. Correct: these containers hold one
///            byte-stream and cannot express a link, so extracting one yields
///            the inner file rather than any symlink. Exempt.
///
/// Anything else — notably rar, plus iso/cab/wim — returns empty and is NOT
/// enforced. That is deliberate: no rar was available to measure here, and
/// guessing wrong would refuse every RAR on a 7z-only host, which is a worse
/// outcome than the hypothetical this guards. Extend the table only with a
/// measurement in hand.
QString linkVerdictFieldForType(const QString &type) {
  if (type == QLatin1String("tar")) return QStringLiteral("Symbolic Link =");
  if (type == QLatin1String("zip") || type == QLatin1String("7z")) {
    return QStringLiteral("Attributes =");
  }
  return {};
}

/// bsdtar scan: `-tvf` exposes the mode string (symlinks lead with 'l',
/// hardlinks are marked "link to"), `-tf` yields one clean entry name per
/// line for the path-escape checks.
ErrorUtils::Result<void> scanWithBsdtar(const QString &archivePath) {
  const auto verbose = runListing(QStringLiteral("bsdtar"), {QStringLiteral("-tvf"), archivePath});
  if (verbose.isError()) return verbose.error();
  const QStringList verboseLines = QString::fromUtf8(verbose.value()).split(QLatin1Char('\n'));
  for (const QString &line : verboseLines) {
    if (line.isEmpty()) continue;
    if (line.startsWith(QLatin1Char('l'))) {
      return rejectEntry(QStringLiteral("Archive contains a symlink entry"), line.left(200));
    }
    if (line.startsWith(QLatin1Char('h')) || line.contains(QLatin1String(" link to "))) {
      return rejectEntry(QStringLiteral("Archive contains a hardlink entry"), line.left(200));
    }
  }
  const auto names = runListing(QStringLiteral("bsdtar"), {QStringLiteral("-tf"), archivePath});
  if (names.isError()) return names.error();
  const QStringList nameLines = QString::fromUtf8(names.value()).split(QLatin1Char('\n'));
  int inspectedEntries = 0;
  for (const QString &name : nameLines) {
    if (name.isEmpty()) continue;
    ++inspectedEntries;
    if (entryPathEscapes(name)) {
      return rejectEntry(QStringLiteral("Archive entry path escapes the extraction directory"),
                         name.left(200));
    }
  }
  // Zero parsed entries from a non-empty archive file must not scan as safe:
  // bsdtar's flat listing cannot distinguish "genuinely empty archive" from
  // "output we failed to parse", so refuse (fail closed) with a non-security
  // error and let the caller's fallback chain consult 7z, whose entry-table
  // separator CAN tell the two apart. (A zero-byte file never reaches here —
  // bsdtar exits non-zero on it, which runListing already rejects.)
  if (inspectedEntries == 0 && QFileInfo(archivePath).size() > 0) {
    return uninterpretableListing(QStringLiteral("bsdtar"));
  }
  return {};
}

/// 7z scan: `l -slt` emits key = value blocks per entry after a "----------"
/// separator (everything before it describes the archive itself). Symlinks
/// surface as a "Symbolic Link = target" field and/or an Attributes mode
/// string leading with 'l'; hardlinks as "Hard Link = target". The tar codec
/// emits BOTH keys with an empty value on every entry (regular files
/// included), so only a non-empty target is a link verdict — presence alone
/// would reject every tar archive.
ErrorUtils::Result<void> scanWith7z(const QString &archivePath) {
  const auto listing =
      runListing(QStringLiteral("7z"), {QStringLiteral("l"), QStringLiteral("-slt"), archivePath});
  if (listing.isError()) return listing.error();
  // Kartend-dth95: the mode must END at whitespace or end-of-line, not at a
  // word boundary — a trailing \b never matches after a final '-' (lrw-r--r--).
  static const QRegularExpression kSymlinkMode(QStringLiteral("\\bl[rwxsStT-]{9}(?!\\S)"));
  bool inEntries = false;
  // Kartend-mm5sp: the codec is read from the HEADER (before the separator) so
  // the scan can afterwards assert it actually saw the field that carries this
  // codec's link verdict, rather than inferring safety from its absence.
  QString archiveType;
  int entryCount = 0;
  bool sawLinkVerdictField = false;
  const QStringList lines = QString::fromUtf8(listing.value()).split(QLatin1Char('\n'));
  for (const QString &rawLine : lines) {
    const QString line = rawLine.trimmed();
    if (!inEntries) {
      if (line.startsWith(QLatin1String("Type = "))) {
        archiveType = line.mid(7).trimmed();
      }
      inEntries = line.startsWith(QLatin1String("----------"));
      continue;
    }
    if (!sawLinkVerdictField) {
      const QString expected = linkVerdictFieldForType(archiveType);
      if (!expected.isEmpty() && line.startsWith(expected)) {
        sawLinkVerdictField = true;
      }
    }
    // Two independent symlink signals (the link-target field and the mode
    // bits) reject with the same verdict on purpose.
    // NOLINTBEGIN(bugprone-branch-clone)
    if (line.startsWith(QLatin1String("Path = "))) {
      ++entryCount;
      const QString path = line.mid(7);
      if (entryPathEscapes(path)) {
        return rejectEntry(QStringLiteral("Archive entry path escapes the extraction directory"),
                           path.left(200));
      }
    } else if (line.startsWith(QLatin1String("Symbolic Link =")) &&
               !line.mid(15).trimmed().isEmpty()) {
      return rejectEntry(QStringLiteral("Archive contains a symlink entry"), line.left(200));
    } else if (line.startsWith(QLatin1String("Hard Link =")) && !line.mid(11).trimmed().isEmpty()) {
      // Mirrors the bsdtar scanner's hardlink rejection — the module
      // contract is tool-independent.
      return rejectEntry(QStringLiteral("Archive contains a hardlink entry"), line.left(200));
    } else if (line.startsWith(QLatin1String("Attributes = ")) &&
               kSymlinkMode.match(line).hasMatch()) {
      return rejectEntry(QStringLiteral("Archive contains a symlink entry"), line.left(200));
    }
    // NOLINTEND(bugprone-branch-clone)
  }
  // The "----------" separator is 7z's contract for where the per-entry
  // key = value table begins. If it never appeared, the loop above vetted
  // NOTHING — a zero-exit run whose output shape we didn't recognise must
  // fail closed rather than scan as safe (see uninterpretableListing). A
  // genuinely EMPTY archive passes: 7z still prints the separator for it,
  // just with no entry blocks after it.
  if (!inEntries && QFileInfo(archivePath).size() > 0) {
    return uninterpretableListing(QStringLiteral("7z"));
  }
  // Kartend-mm5sp: the separator check above only fires when the listing shape
  // is ENTIRELY unrecognised. The narrower gap it left: entries parse fine, but
  // the field carrying the link verdict is named something we do not know (a
  // codec change, a future 7z), so the loop above reached no verdict and
  // returning {} here would report "safe" on the strength of a field we never
  // read. For a codec whose vocabulary we have measured, require that field to
  // have actually appeared.
  //
  // Gated on entryCount because a legitimately EMPTY archive lists no entries
  // and therefore no fields — measured: an emptied .zip prints the separator,
  // Type = zip, and nothing after it. Rejecting that would be a false positive.
  //
  // Fails closed as FileReadError, NOT a security rejection, so
  // scanArchiveEntries still falls through to bsdtar; only a 7z-only host
  // refuses outright. That is the host in the reported failure scenario.
  if (entryCount > 0 && !sawLinkVerdictField) {
    const QString expected = linkVerdictFieldForType(archiveType);
    if (!expected.isEmpty()) {
      return missingLinkVocabulary(QStringLiteral("7z"), archiveType, expected);
    }
  }
  return {};
}

} // namespace

bool entryPathEscapes(const QString &entryName) {
  if (entryName.startsWith(QLatin1Char('/'))) return true;
  // Windows drive-absolute ("C:\...", "C:/...") or UNC ("\\host\share").
  if (entryName.size() >= 2 && entryName.at(1) == QLatin1Char(':')) return true;
  if (entryName.startsWith(QLatin1String("\\\\"))) return true;
  QString normalized = entryName;
  normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
  if (normalized.startsWith(QLatin1Char('/'))) return true;
  const QStringList parts = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
  return parts.contains(QLatin1String(".."));
}

bool isSecurityRejection(const ErrorUtils::ErrorContext &err) {
  // rejectEntry() and the invalid-input guards below all use InvalidFilePath;
  // tool-could-not-list failures use UnknownError / ResponseTooLarge /
  // OperationCancelled / FileNotFound, and an uninterpretable-listing refusal
  // uses FileReadError. So InvalidFilePath is exactly the "unsafe — abort, do
  // not try another tool" class; every other code lets the caller fall
  // through to the next listing tool.
  return err.code == ErrorCode::InvalidFilePath;
}

ErrorUtils::Result<void> scanArchiveEntriesWithTool(const QString &archivePath,
                                                    const QString &tool) {
  // Positional-operand hygiene, mirroring the extraction sites: a leading
  // dash would be misparsed as an option by the listing tools.
  if (archivePath.isEmpty() || archivePath.startsWith(QLatin1Char('-'))) {
    return ErrorContext::error(ErrorCode::InvalidFilePath, "Invalid archive path", kSource)
        .withDetails(archivePath);
  }
  if (QStandardPaths::findExecutable(tool).isEmpty()) {
    return ErrorContext::error(ErrorCode::FileNotFound, "Archive listing tool not available",
                               kSource)
        .withDetails(tool);
  }
  if (tool == QLatin1String("bsdtar")) return scanWithBsdtar(archivePath);
  if (tool == QLatin1String("7z")) return scanWith7z(archivePath);
  return ErrorContext::error(ErrorCode::FileNotFound, "Unsupported archive listing tool", kSource)
      .withDetails(tool);
}

ErrorUtils::Result<void> scanArchiveEntries(const QString &archivePath) {
  // Try bsdtar, then 7z. A security rejection from any tool is returned
  // immediately (an unsafe entry is unsafe regardless of which tool saw it);
  // a tool that merely cannot LIST the format (e.g. bsdtar/libarchive on some
  // RAR5 variants) falls through to the next available tool so the archive is
  // still vetted rather than failing closed on a tool limitation.
  ErrorUtils::ErrorContext lastError =
      ErrorContext::error(ErrorCode::FileNotFound,
                          "No archive listing tool available for the safety scan", kSource)
          .withDetails(QStringLiteral("Install bsdtar or 7z"));
  for (const QString &tool : {QStringLiteral("bsdtar"), QStringLiteral("7z")}) {
    if (QStandardPaths::findExecutable(tool).isEmpty()) continue;
    const auto scan = scanArchiveEntriesWithTool(archivePath, tool);
    if (scan.isOk() || isSecurityRejection(scan.error())) return scan;
    lastError = scan.error(); // tool couldn't list it — remember and try the next
  }
  return lastError;
}

QString SevenZipVersion::toString() const {
  if (!isValid()) return {};
  return QStringLiteral("%1.%2").arg(major).arg(minor, 2, 10, QLatin1Char('0'));
}

SevenZipVersion parseSevenZipVersionBanner(const QString &output) {
  // "7-Zip", an optional build tag ("(a)", "(z)", p7zip's "[64]"), then the
  // release number. Anchored at the start of the (trimmed) line so a usage
  // text that merely mentions 7-Zip further down is never read as a banner,
  // and the number must not run on into more digits or dots.
  static const QRegularExpression kBanner(
      QStringLiteral("^7-Zip(?:\\s+\\([A-Za-z]\\)|\\s+\\[\\d+\\])?\\s+(\\d{1,4})\\.(\\d{1,4})"
                     "(?![\\d.])"));
  // The banner is the first thing 7-Zip prints, after at most a blank line;
  // looking a few non-blank lines deep tolerates a stray preamble without
  // scanning the whole usage text.
  constexpr int kMaxBannerLines = 3;
  int nonBlank = 0;
  const QStringList lines = output.split(QLatin1Char('\n'));
  for (const QString &rawLine : lines) {
    const QString line = rawLine.trimmed();
    if (line.isEmpty()) continue;
    if (++nonBlank > kMaxBannerLines) break;
    const QRegularExpressionMatch m = kBanner.match(line);
    if (!m.hasMatch()) continue;
    bool majorOk = false;
    bool minorOk = false;
    const int major = m.captured(1).toInt(&majorOk);
    const int minor = m.captured(2).toInt(&minorOk);
    if (!majorOk || !minorOk) return {};
    return SevenZipVersion{major, minor};
  }
  return {};
}

bool sevenZipPredatesSymlinkHardening(const SevenZipVersion &version) {
  if (!version.isValid()) return false;
  const SevenZipVersion &hardened = kSevenZipSymlinkHardeningVersion;
  if (version.major != hardened.major) return version.major < hardened.major;
  return version.minor < hardened.minor;
}

namespace {

/// The banner is on the first line; usage text follows. Read no more than
/// this from stdout.
constexpr qint64 kBannerReadCapBytes = 4096;
/// 7z with no arguments prints its usage and exits at once; anything slower
/// is not worth holding up an extraction for.
constexpr int kVersionProbeTimeoutMs = 3000;

SevenZipVersion runSevenZipVersionProbe(const QString &executable) {
  QProcess proc;
  proc.setProcessChannelMode(QProcess::SeparateChannels);
  proc.setStandardInputFile(QProcess::nullDevice());
  proc.start(executable, QStringList());
  if (!proc.waitForStarted(kVersionProbeTimeoutMs)) {
    qCDebug(lcArchiveSafety) << "Could not start 7z for its version banner:" << executable
                             << proc.errorString();
    return {};
  }
  if (!proc.waitForFinished(kVersionProbeTimeoutMs)) {
    proc.kill();
    proc.waitForFinished(1000);
    qCDebug(lcArchiveSafety) << "7z version probe timed out:" << executable;
    return {};
  }
  const QByteArray head = proc.read(kBannerReadCapBytes);
  const SevenZipVersion version = parseSevenZipVersionBanner(QString::fromUtf8(head));
  if (!version.isValid()) {
    qCDebug(lcArchiveSafety) << "Unrecognised 7z version banner from" << executable << ":"
                             << QString::fromUtf8(head).left(200);
  }
  return version;
}

/// Cached probe of one resolved 7z path (see probeSevenZipVersion()).
SevenZipVersion probeSevenZipVersionFor(const QString &executable) {
  if (executable.isEmpty()) return {};
  static QMutex cacheMutex;
  static QHash<QString, SevenZipVersion> cache;
  // Held across the probe on purpose: concurrent extractions with the same
  // 7z then spawn it once, and the probe is bounded by its timeout.
  const QMutexLocker lock(&cacheMutex);
  const auto it = cache.constFind(executable);
  if (it != cache.constEnd()) return it.value();
  const SevenZipVersion version = runSevenZipVersionProbe(executable);
  cache[executable] = version;
  return version;
}

QString outdatedWarningFor(const SevenZipVersion &version) {
  if (!sevenZipPredatesSymlinkHardening(version)) return {};
  return QStringLiteral("The system's 7-Zip is version %1, older than %2. 7-Zip %2 or newer is "
                        "recommended for safe symbolic link handling during extraction.")
      .arg(version.toString(), kSevenZipSymlinkHardeningVersion.toString());
}

} // namespace

SevenZipVersion probeSevenZipVersion() {
  return probeSevenZipVersionFor(QStandardPaths::findExecutable(QStringLiteral("7z")));
}

QString outdatedSevenZipWarning() {
  return outdatedWarningFor(probeSevenZipVersion());
}

bool claimSevenZipWarning(const QString &key) {
  static QMutex claimedMutex;
  static QSet<QString> claimed;
  const QMutexLocker lock(&claimedMutex);
  if (claimed.contains(key)) return false;
  claimed.insert(key);
  return true;
}

QString outdatedSevenZipWarningOnce() {
  // Resolve once so the probed path and the claimed key are the same file.
  const QString executable = QStandardPaths::findExecutable(QStringLiteral("7z"));
  if (executable.isEmpty()) return {};
  // The probe runs under its own cache mutex only; the claim mutex is taken
  // afterwards and never held across a process spawn.
  const QString warning = outdatedWarningFor(probeSevenZipVersionFor(executable));
  if (warning.isEmpty()) return {};
  return claimSevenZipWarning(executable) ? warning : QString();
}

} // namespace ArchiveSafety
