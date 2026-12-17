// Pre-extraction archive safety scan: symlink/hardlink entries and
// path-escape attempts must be rejected BEFORE any extractor writes a byte —
// the write-through-symlink zip-slip class lands its payload outside the
// extraction root, where the post-extraction NoSymLinks walks never look.

#include <atomic>
#include <filesystem>
#include <thread>
#include <utility>
#include <vector>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QTest>

#include "archivesafety.h"

// Under TSan, fork() inside QProcess aborts libtsan (tsan_rtl.cpp
// FindSlotAndLock CHECK) before the listing tool can run, so any slot that
// spawns bsdtar/7z can't execute. The scan logic is exercised in the non-TSan
// build configs; skip only the spawning slots here.
#if defined(__SANITIZE_THREAD__) || (defined(__has_feature) && __has_feature(thread_sanitizer))
#define KARTEND_SKIP_QPROCESS_UNDER_TSAN()                                                         \
  QSKIP("QProcess fork() aborts libtsan — archive listing tools can't spawn under TSan; "          \
        "covered in non-TSan builds")
#else
#define KARTEND_SKIP_QPROCESS_UNDER_TSAN() ((void)0)
#endif

class TestArchiveSafety : public QObject {
  Q_OBJECT
private slots:
  void entryPathEscapesFlagsAbsoluteAndDotDot();
  void cleanArchivePassesScan();
  void symlinkEntryIsRejected();
  void sevenZipFallbackAcceptsPlainTarAndRejectsLinks();
  void isSecurityRejectionSeparatesUnsafeFromToolFailure();
  void missingArchiveFailsClosed();
  void zeroParsedEntriesFailsClosedWithoutSecurityVerdict();
  void sevenZipLinkVocabularyGuardAcceptsEverySupportedFormat();
  void sevenZipMissingLinkVocabularyFailsClosedWithoutSecurityVerdict();
  void sevenZipAttributesSymlinkModeEndingInDashIsRejected();
  void scannersRejectEscapingEntryPathAsSecurityVerdict();
  void scanWithToolGuardsPathAndRejectsUnsupportedTool();
  void parseSevenZipVersionBanner_data();
  void parseSevenZipVersionBanner();
  void sevenZipPredatesSymlinkHardening_data();
  void sevenZipPredatesSymlinkHardening();
  void sevenZipVersionToStringPadsMinor();
  void claimSevenZipWarningIsTrueOnlyOncePerKey();
  void claimSevenZipWarningConcurrentFirstClaimsYieldOneWinner();
  void outdatedSevenZipWarningOnceWarnsOncePerExecutable();
  void outdatedSevenZipWarningOnceSilentForCurrentSevenZip();

private:
  // Writes an executable "7z" stub into `dir` that prints `banner`.
  static bool writeSevenZipStub(const QString &dir, const QString &banner);
  // Builds a tar at `tarPath` from the contents of `srcDir` using bsdtar.
  // Returns false when bsdtar is unavailable (caller skips).
  static bool makeTar(const QString &tarPath, const QString &srcDir);
};

bool TestArchiveSafety::makeTar(const QString &tarPath, const QString &srcDir) {
  if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
    return false;
  }
  QProcess tar;
  tar.setWorkingDirectory(srcDir);
  tar.start(QStringLiteral("bsdtar"), {QStringLiteral("-cf"), tarPath, QStringLiteral(".")});
  if (!tar.waitForStarted(10000) || !tar.waitForFinished(30000)) {
    return false;
  }
  return tar.exitStatus() == QProcess::NormalExit && tar.exitCode() == 0;
}

void TestArchiveSafety::entryPathEscapesFlagsAbsoluteAndDotDot() {
  // Escapes by construction:
  QVERIFY(ArchiveSafety::entryPathEscapes(QStringLiteral("/etc/passwd")));
  QVERIFY(ArchiveSafety::entryPathEscapes(QStringLiteral("C:\\Users\\evil")));
  QVERIFY(ArchiveSafety::entryPathEscapes(QStringLiteral("c:/evil")));
  QVERIFY(ArchiveSafety::entryPathEscapes(QStringLiteral("\\\\host\\share\\x")));
  QVERIFY(ArchiveSafety::entryPathEscapes(QStringLiteral("../outside")));
  QVERIFY(ArchiveSafety::entryPathEscapes(QStringLiteral("nested/../../outside")));
  QVERIFY(ArchiveSafety::entryPathEscapes(QStringLiteral("..\\windows\\style")));
  // Contained paths — including the "./name" form tar listings use and a
  // name that merely CONTAINS dots:
  QVERIFY(!ArchiveSafety::entryPathEscapes(QStringLiteral("file.png")));
  QVERIFY(!ArchiveSafety::entryPathEscapes(QStringLiteral("./sub/file.png")));
  QVERIFY(!ArchiveSafety::entryPathEscapes(QStringLiteral("weird..name/file")));
}

void TestArchiveSafety::cleanArchivePassesScan() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
  QTemporaryDir src;
  QTemporaryDir out;
  QVERIFY(src.isValid() && out.isValid());
  {
    QFile f(src.path() + QStringLiteral("/plain.dat"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("clean");
  }
  const QString tarPath = out.path() + QStringLiteral("/clean.tar");
  if (!makeTar(tarPath, src.path())) {
    QSKIP("bsdtar not available to build the fixture");
  }
  const auto scan = ArchiveSafety::scanArchiveEntries(tarPath);
  QVERIFY2(scan.isOk(), qPrintable(scan.error().userFacingSummary()));
}

void TestArchiveSafety::symlinkEntryIsRejected() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("symlink fixture creation is POSIX-only");
#else
  QTemporaryDir src;
  QTemporaryDir out;
  QVERIFY(src.isValid() && out.isValid());
  {
    QFile f(src.path() + QStringLiteral("/decoy.dat"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("decoy");
  }
  // The zip-slip primitive's first stage: a symlink pointing outside the
  // extraction root. Its mere presence must fail the scan.
  QVERIFY(QFile::link(QStringLiteral("/tmp"), src.path() + QStringLiteral("/escape")));
  const QString tarPath = out.path() + QStringLiteral("/evil.tar");
  if (!makeTar(tarPath, src.path())) {
    QSKIP("bsdtar not available to build the fixture");
  }
  const auto scan = ArchiveSafety::scanArchiveEntries(tarPath);
  QVERIFY2(scan.isError(), "a symlink entry must fail the safety scan");
#endif
}

void TestArchiveSafety::sevenZipFallbackAcceptsPlainTarAndRejectsLinks() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("PATH sandbox + symlink fixture creation are POSIX-only here");
#else
  // scanArchiveEntries prefers bsdtar whenever it is on PATH, so the 7z
  // fallback is only reachable with a PATH that offers 7z alone. That branch
  // has its own parser — and 7z's tar codec emits EMPTY "Symbolic Link =" /
  // "Hard Link =" fields on every entry (regular files included), so a
  // presence-only check rejects all tars. These three fixtures pin the
  // value-based parsing: plain passes, real symlink/hardlink targets reject.
  const QString sevenZip = QStandardPaths::findExecutable(QStringLiteral("7z"));
  if (sevenZip.isEmpty()) {
    QSKIP("7z not available");
  }
  QTemporaryDir src;
  QTemporaryDir out;
  QTemporaryDir bin;
  QVERIFY(src.isValid() && out.isValid() && bin.isValid());
  {
    QFile f(src.path() + QStringLiteral("/plain.dat"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("clean");
  }
  const QString plainTar = out.path() + QStringLiteral("/plain.tar");
  if (!makeTar(plainTar, src.path())) {
    QSKIP("bsdtar not available to build the fixtures");
  }
  QVERIFY(QFile::link(QStringLiteral("/tmp"), src.path() + QStringLiteral("/escape")));
  const QString symTar = out.path() + QStringLiteral("/sym.tar");
  QVERIFY(makeTar(symTar, src.path()));
  QVERIFY(QFile::remove(src.path() + QStringLiteral("/escape")));
  std::error_code hardErr;
  std::filesystem::create_hard_link((src.path() + QStringLiteral("/plain.dat")).toStdString(),
                                    (src.path() + QStringLiteral("/alias.dat")).toStdString(),
                                    hardErr);
  QVERIFY2(!hardErr, "hardlink fixture creation failed");
  const QString hardTar = out.path() + QStringLiteral("/hard.tar");
  QVERIFY(makeTar(hardTar, src.path()));

  // A PATH holding only a 7z symlink hides bsdtar from findExecutable and
  // still lets QProcess resolve "7z". Restore before asserting — a failing
  // QVERIFY returns out of the slot and must not leak the stripped PATH
  // into later slots.
  QVERIFY(QFile::link(sevenZip, bin.path() + QStringLiteral("/7z")));
  const QByteArray oldPath = qgetenv("PATH");
  qputenv("PATH", bin.path().toUtf8());
  const auto plainScan = ArchiveSafety::scanArchiveEntries(plainTar);
  const auto symScan = ArchiveSafety::scanArchiveEntries(symTar);
  const auto hardScan = ArchiveSafety::scanArchiveEntries(hardTar);
  qputenv("PATH", oldPath);

  QVERIFY2(plainScan.isOk(), qPrintable(plainScan.error().userFacingSummary()));
  QVERIFY2(symScan.isError(), "7z fallback must reject a symlink entry");
  QVERIFY(symScan.error().userFacingSummary().contains(QStringLiteral("symlink")));
  QVERIFY2(hardScan.isError(), "7z fallback must reject a hardlink entry");
  QVERIFY(hardScan.error().userFacingSummary().contains(QStringLiteral("hardlink")));
#endif
}

void TestArchiveSafety::isSecurityRejectionSeparatesUnsafeFromToolFailure() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
  // The per-tool scan + isSecurityRejection predicate are what let the launch
  // extractor fall through to the next tool ONLY on a format failure while
  // still aborting hard on an unsafe entry. A symlink verdict must read as a
  // security rejection; a tool that isn't installed (a stand-in for "can't
  // list this format") must NOT.
  if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
    QSKIP("bsdtar not available to build the fixture");
  }
#ifndef Q_OS_WIN
  QTemporaryDir src;
  QTemporaryDir out;
  QVERIFY(src.isValid() && out.isValid());
  {
    QFile f(src.path() + QStringLiteral("/decoy.dat"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("decoy");
  }
  QVERIFY(QFile::link(QStringLiteral("/tmp"), src.path() + QStringLiteral("/escape")));
  const QString symTar = out.path() + QStringLiteral("/evil.tar");
  QVERIFY(makeTar(symTar, src.path()));

  const auto unsafe = ArchiveSafety::scanArchiveEntriesWithTool(symTar, QStringLiteral("bsdtar"));
  QVERIFY2(unsafe.isError(), "a symlink entry must fail the per-tool scan");
  QVERIFY2(ArchiveSafety::isSecurityRejection(unsafe.error()),
           "a symlink verdict must read as a security rejection (abort, don't retry)");
#endif

  // A tool that can't process the archive (here: not installed) is NOT a
  // security rejection — the launch extractor is free to try the next tool.
  QTemporaryDir cleanSrc;
  QTemporaryDir cleanOut;
  QVERIFY(cleanSrc.isValid() && cleanOut.isValid());
  {
    QFile f(cleanSrc.path() + QStringLiteral("/plain.dat"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("clean");
  }
  const QString cleanTar = cleanOut.path() + QStringLiteral("/clean.tar");
  QVERIFY(makeTar(cleanTar, cleanSrc.path()));
  const auto toolMissing =
      ArchiveSafety::scanArchiveEntriesWithTool(cleanTar, QStringLiteral("no-such-tool-xyz"));
  QVERIFY2(toolMissing.isError(), "an unavailable listing tool must error");
  QVERIFY2(!ArchiveSafety::isSecurityRejection(toolMissing.error()),
           "a tool-unavailable failure must NOT read as a security rejection");
}

void TestArchiveSafety::zeroParsedEntriesFailsClosedWithoutSecurityVerdict() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
  // A listing run that yields zero parseable entries used to inspect NOTHING
  // and return success — fail-open on any output shape the parser didn't
  // recognise. The scanners now refuse that case. The fixture is a VALID but
  // genuinely empty tar (created from an empty file list): bsdtar's flat
  // listing cannot distinguish "empty archive" from "unparseable output"
  // (both print nothing on a zero-exit run), so its scanner must refuse —
  // with a NON-security error, so scanArchiveEntries' fallback chain still
  // consults the next tool. 7z CAN tell the two apart (its "----------"
  // entry-table separator is printed even with no rows after it), so the 7z
  // scanner passes the same empty archive.
  //
  // There is no parse seam to inject a fabricated listing (runListing is
  // fused to QProcess), so this pins the behaviour through the real tools.
  if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
    QSKIP("bsdtar not available to build the fixture");
  }
  QTemporaryDir out;
  QVERIFY(out.isValid());
  // An empty -T/--files-from source produces a valid tar with zero entries
  // (unlike taring an empty directory, which still emits a "./" entry).
  const QString emptyListPath = out.path() + QStringLiteral("/empty-list.txt");
  {
    QFile f(emptyListPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
  }
  const QString tarPath = out.path() + QStringLiteral("/empty.tar");
  QProcess tar;
  tar.start(QStringLiteral("bsdtar"),
            {QStringLiteral("-cf"), tarPath, QStringLiteral("-T"), emptyListPath});
  QVERIFY(tar.waitForStarted(10000) && tar.waitForFinished(30000));
  QVERIFY(tar.exitStatus() == QProcess::NormalExit && tar.exitCode() == 0);
  QVERIFY(QFileInfo(tarPath).size() > 0); // empty tar ≠ empty file (zero blocks)

  const auto bsdtarScan =
      ArchiveSafety::scanArchiveEntriesWithTool(tarPath, QStringLiteral("bsdtar"));
  QVERIFY2(bsdtarScan.isError(), "zero parsed entries must not scan as safe");
  QVERIFY2(!ArchiveSafety::isSecurityRejection(bsdtarScan.error()),
           "an uninterpretable listing is not a security verdict — the "
           "fallback-tool chain must stay available");

  if (!QStandardPaths::findExecutable(QStringLiteral("7z")).isEmpty()) {
    const auto sevenZipScan =
        ArchiveSafety::scanArchiveEntriesWithTool(tarPath, QStringLiteral("7z"));
    QVERIFY2(sevenZipScan.isOk(),
             qPrintable(QStringLiteral("7z must pass a genuinely empty archive (separator with "
                                       "no rows): %1")
                            .arg(sevenZipScan.isError() ? sevenZipScan.error().userFacingSummary()
                                                        : QString())));
  }
}

void TestArchiveSafety::missingArchiveFailsClosed() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
  if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty() &&
      QStandardPaths::findExecutable(QStringLiteral("7z")).isEmpty()) {
    QSKIP("no listing tool available");
  }
  const auto scan = ArchiveSafety::scanArchiveEntries(QStringLiteral("/nonexistent/archive.tar"));
  QVERIFY2(scan.isError(), "an unlistable archive must fail closed");
}

// Kartend-mm5sp: scanWith7z now requires that the field carrying THIS codec's
// link verdict actually appeared before it reports safe. The vocabulary differs
// per codec (measured: tar emits "Symbolic Link ="/"Hard Link =" and no
// Attributes; zip and 7z emit "Attributes =" and no link keys; gzip/bzip2/xz
// wrap one stream and emit neither), so the guard is the obvious way to
// introduce a FALSE POSITIVE that refuses real archives on a 7z-only host.
// This pins every container format ExtensionUtils::archiveBaseExtensions
// admits and that can be built here.
void TestArchiveSafety::sevenZipLinkVocabularyGuardAcceptsEverySupportedFormat() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("PATH sandbox is POSIX-only here");
#else
  const QString sevenZip = QStandardPaths::findExecutable(QStringLiteral("7z"));
  if (sevenZip.isEmpty()) {
    QSKIP("7z not available");
  }
  QTemporaryDir src;
  QTemporaryDir out;
  QTemporaryDir bin;
  QVERIFY(src.isValid() && out.isValid() && bin.isValid());
  {
    QFile f(src.path() + QStringLiteral("/plain.dat"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("clean");
  }

  const auto run = [](const QString &program, const QStringList &args, const QString &cwd) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(program, args);
    return p.waitForStarted(10000) && p.waitForFinished(30000) &&
           p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
  };

  // Build one archive per codec family. Each is skipped individually rather
  // than failing the slot, so a host missing a packer still runs the rest.
  QStringList fixtures;
  if (run(sevenZip,
          {QStringLiteral("a"), QStringLiteral("-bso0"), QStringLiteral("-bsp0"),
           out.path() + QStringLiteral("/a.zip"), src.path() + QStringLiteral("/*")},
          src.path())) {
    fixtures << out.path() + QStringLiteral("/a.zip");
  }
  if (run(sevenZip,
          {QStringLiteral("a"), QStringLiteral("-bso0"), QStringLiteral("-bsp0"),
           out.path() + QStringLiteral("/a.7z"), src.path() + QStringLiteral("/*")},
          src.path())) {
    fixtures << out.path() + QStringLiteral("/a.7z");
  }
  const QString plainTar = out.path() + QStringLiteral("/a.tar");
  if (makeTar(plainTar, src.path())) {
    fixtures << plainTar;
    // gzip/bzip2/xz: 7z sees the CONTAINER — one entry for the wrapped tar,
    // with no link vocabulary at all. Those codecs cannot express a link, so
    // the guard must exempt them rather than refuse.
    if (!QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
      for (const auto &pair : {std::pair{QStringLiteral("-czf"), QStringLiteral("/a.tar.gz")},
                               std::pair{QStringLiteral("-cjf"), QStringLiteral("/a.tar.bz2")},
                               std::pair{QStringLiteral("-cJf"), QStringLiteral("/a.tar.xz")}}) {
        const QString path = out.path() + pair.second;
        if (run(QStringLiteral("bsdtar"), {pair.first, path, QStringLiteral(".")}, src.path())) {
          fixtures << path;
        }
      }
    }
  }
  if (fixtures.isEmpty()) {
    QSKIP("no archive fixture could be built");
  }

  // 7z-only PATH so the fallback branch under test is the one that runs.
  QVERIFY(QFile::link(sevenZip, bin.path() + QStringLiteral("/7z")));
  const QByteArray oldPath = qgetenv("PATH");
  qputenv("PATH", bin.path().toUtf8());
  QList<std::pair<QString, QString>> failures;
  for (const QString &fixture : fixtures) {
    const auto scan = ArchiveSafety::scanArchiveEntries(fixture);
    if (!scan.isOk()) {
      failures.append({fixture, scan.error().userFacingSummary()});
    }
  }
  qputenv("PATH", oldPath);

  for (const auto &failure : failures) {
    qWarning("false positive: %s -> %s", qPrintable(failure.first), qPrintable(failure.second));
  }
  QVERIFY2(failures.isEmpty(), "the link-vocabulary guard rejected a legitimate archive");
#endif
}

// The gap itself: a listing that parses into entries while the link field is
// named something we do not recognise. The real 7z here never does that (its
// -slt keys are locale-invariant — verified across C/fr_FR/de_DE), so the
// scenario is staged with a stub `7z` on a sandboxed PATH that emits a Type =
// tar listing with the link fields renamed. Before this guard the scan reached
// no link verdict and still reported SAFE.
void TestArchiveSafety::sevenZipMissingLinkVocabularyFailsClosedWithoutSecurityVerdict() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("shell-stub PATH sandbox is POSIX-only");
#else
  QTemporaryDir out;
  QTemporaryDir bin;
  QVERIFY(out.isValid() && bin.isValid());

  // A non-empty file to stand in for the archive; the stub never reads it.
  const QString fakeArchive = out.path() + QStringLiteral("/mystery.tar");
  {
    QFile f(fakeArchive);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("not really a tar, the stub does the talking");
  }

  const QString stub = bin.path() + QStringLiteral("/7z");
  {
    QFile f(stub);
    QVERIFY(f.open(QIODevice::WriteOnly));
    // printf is a SHELL BUILTIN — deliberate. PATH is stripped to the sandbox
    // below, so a stub calling `cat` dies with "command not found" and the scan
    // then fails for the wrong reason ("Archive listing tool failed"), which
    // silently turns this into a test that passes without exercising anything.
    f.write("#!/bin/sh\n"
            "printf '%s\\n' \\\n"
            "  'Listing archive: mystery.tar' \\\n"
            "  '' \\\n"
            "  'Type = tar' \\\n"
            "  '' \\\n"
            "  '----------' \\\n"
            "  'Path = payload.bin' \\\n"
            "  'Size = 5' \\\n"
            "  'Verknuepfung = ' \\\n"
            "  '' \\\n"
            "  'Path = sub/other.bin' \\\n"
            "  'Size = 7' \\\n"
            "  'Verknuepfung = '\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                             QFile::ReadUser | QFile::ExeUser));
  }

  const QByteArray oldPath = qgetenv("PATH");
  qputenv("PATH", bin.path().toUtf8());
  const auto scan = ArchiveSafety::scanArchiveEntriesWithTool(fakeArchive, QStringLiteral("7z"));
  qputenv("PATH", oldPath);

  // The stub must have RUN — a "tool failed" error would mean the listing was
  // never parsed and this slot proved nothing.
  QVERIFY2(
      !scan.isError() || !scan.error().userFacingSummary().contains(QStringLiteral("tool failed")),
      qPrintable(QStringLiteral("stub 7z did not run: %1").arg(scan.error().userFacingSummary())));
  QVERIFY2(scan.isError(), "entries parsed but no link verdict possible must not scan as safe");
  // Fails closed as a TOOL failure, not a security verdict, so
  // scanArchiveEntries still falls through to bsdtar on a host that has it —
  // only the 7z-only host of the reported scenario refuses outright.
  QVERIFY2(!ArchiveSafety::isSecurityRejection(scan.error()),
           "a missing link vocabulary is an uninterpretable listing, not an unsafe entry");
#endif
}

// Kartend-dth95: for zip/7z the Attributes mode string is the scanner's only
// symlink signal. A mode whose last character is '-' (0120644 ->
// "lrw-r--r--") ends the trimmed line on a non-word character, so a trailing
// \b never matched and such a symlink scanned as safe. Staged with stub `7z`
// listings on a sandboxed PATH; the lrwxrwxrwx and -rw-r--r-- controls pin
// that the fix neither loses the old match nor rejects regular files.
void TestArchiveSafety::sevenZipAttributesSymlinkModeEndingInDashIsRejected() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("shell-stub PATH sandbox is POSIX-only");
#else
  QTemporaryDir out;
  QVERIFY(out.isValid());

  // A non-empty file to stand in for the archive; the stubs never read it.
  const QString fakeArchive = out.path() + QStringLiteral("/entries.zip");
  {
    QFile f(fakeArchive);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("not really a zip, the stub does the talking");
  }

  // One sandbox per mode string. printf is a shell builtin, so the stub runs
  // with PATH stripped to the sandbox (see the slot above).
  const auto writeStub = [](const QString &binDir, const QByteArray &attributes) {
    QFile f(binDir + QStringLiteral("/7z"));
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write("#!/bin/sh\n"
            "printf '%s\\n' \\\n"
            "  'Listing archive: entries.zip' \\\n"
            "  '' \\\n"
            "  'Type = zip' \\\n"
            "  '' \\\n"
            "  '----------' \\\n"
            "  'Path = link' \\\n"
            "  'Attributes = " +
            attributes + "'\n");
    f.close();
    return f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                            QFile::ReadUser | QFile::ExeUser);
  };
  const auto scanWithStubIn = [&fakeArchive](const QString &binDir) {
    // Restored on every exit path so no later slot inherits the stripped PATH.
    const QByteArray oldPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([&oldPath] { qputenv("PATH", oldPath); });
    qputenv("PATH", binDir.toUtf8());
    return ArchiveSafety::scanArchiveEntriesWithTool(fakeArchive, QStringLiteral("7z"));
  };

  QTemporaryDir dashBin;
  QTemporaryDir fullBin;
  QTemporaryDir regularBin;
  QVERIFY(dashBin.isValid() && fullBin.isValid() && regularBin.isValid());
  QVERIFY(writeStub(dashBin.path(), "A_ lrw-r--r--"));
  QVERIFY(writeStub(fullBin.path(), "A_ lrwxrwxrwx"));
  QVERIFY(writeStub(regularBin.path(), "A_ -rw-r--r--"));

  const auto dashTail = scanWithStubIn(dashBin.path());
  QVERIFY2(dashTail.isError(), "a symlink mode ending in '-' must not scan as safe");
  QVERIFY2(ArchiveSafety::isSecurityRejection(dashTail.error()),
           qPrintable(dashTail.error().userFacingSummary()));

  const auto fullMode = scanWithStubIn(fullBin.path());
  QVERIFY2(fullMode.isError(), "a symlink mode ending in 'x' must still be rejected");
  QVERIFY2(ArchiveSafety::isSecurityRejection(fullMode.error()),
           qPrintable(fullMode.error().userFacingSummary()));

  const auto regularFile = scanWithStubIn(regularBin.path());
  QVERIFY2(regularFile.isOk(), qPrintable(regularFile.error().userFacingSummary()));
#endif
}

// Kartend-6e9p3: entryPathEscapes is unit-tested on its own, but a scanner that
// stopped calling it would still pass every other slot. Stub `bsdtar` and `7z`
// on a sandboxed PATH list one regular entry named "../evil.bin" (with the full
// tar link vocabulary for 7z, so no earlier fail-closed branch fires), and each
// scanner must reject it as a SECURITY verdict. The dispatcher must then return
// bsdtar's rejection without consulting 7z: each stub logs its first argument
// to a marker in the test's temporary directory.
void TestArchiveSafety::scannersRejectEscapingEntryPathAsSecurityVerdict() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("shell-stub PATH sandbox is POSIX-only");
#else
  QTemporaryDir out;
  QTemporaryDir bin;
  QVERIFY(out.isValid() && bin.isValid());

  // A non-empty file to stand in for the archive; the stubs never read it.
  const QString fakeArchive = out.path() + QStringLiteral("/escape.tar");
  {
    QFile f(fakeArchive);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("not really a tar, the stubs do the talking");
  }
  const QString bsdtarMarker = out.path() + QStringLiteral("/bsdtar.calls");
  const QString sevenZipMarker = out.path() + QStringLiteral("/7z.calls");

  // printf and >> are shell builtins, so the stubs run with PATH stripped to
  // the sandbox and can never reach a real archive tool. Any unexpected
  // invocation exits non-zero, which the scanner reports as "tool failed".
  const auto writeStub = [&bin](const QString &name, const QByteArray &body) {
    QFile f(bin.path() + QLatin1Char('/') + name);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write("#!/bin/sh\n" + body);
    f.close();
    return f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                            QFile::ReadUser | QFile::ExeUser);
  };
  QVERIFY(writeStub(QStringLiteral("bsdtar"),
                    "printf '%s\\n' \"$1\" >> '" + bsdtarMarker.toUtf8() +
                        "'\n"
                        "case \"$1\" in\n"
                        "  -tvf) printf '%s\\n' '-rw-r--r--  0 0 0 5 Jan  1  2026 ../evil.bin' ;;\n"
                        "  -tf) printf '%s\\n' '../evil.bin' ;;\n"
                        "  *) exit 2 ;;\n"
                        "esac\n"));
  QVERIFY(writeStub(QStringLiteral("7z"), "printf '%s\\n' \"$1\" >> '" + sevenZipMarker.toUtf8() +
                                              "'\n"
                                              "printf '%s\\n' \\\n"
                                              "  'Listing archive: escape.tar' \\\n"
                                              "  '' \\\n"
                                              "  'Type = tar' \\\n"
                                              "  '' \\\n"
                                              "  '----------' \\\n"
                                              "  'Path = ../evil.bin' \\\n"
                                              "  'Size = 5' \\\n"
                                              "  'Symbolic Link = ' \\\n"
                                              "  'Hard Link = '\n"));

  const auto readCalls = [](const QString &marker) {
    QFile f(marker);
    if (!f.open(QIODevice::ReadOnly)) return QStringList();
    return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  };
  const auto verifyPathEscapeRejection = [](const ErrorUtils::Result<void> &scan,
                                            const char *tool) {
    QVERIFY2(
        scan.isError(),
        qPrintable(
            QStringLiteral("%1 scanned an escaping entry path as safe").arg(QLatin1String(tool))));
    const QString summary = scan.error().userFacingSummary();
    QVERIFY2(ArchiveSafety::isSecurityRejection(scan.error()), qPrintable(summary));
    QVERIFY2(summary.contains(QStringLiteral("path escapes the extraction directory")),
             qPrintable(summary));
    QCOMPARE(scan.error().details, QStringLiteral("../evil.bin"));
  };

  // Restored on every exit path so no later slot inherits the stripped PATH.
  const QByteArray oldPath = qgetenv("PATH");
  const auto restorePath = qScopeGuard([&oldPath] { qputenv("PATH", oldPath); });
  qputenv("PATH", bin.path().toUtf8());

  // bsdtar: the verbose listing passes the link checks, so the rejection must
  // come from the -tf name loop — both listings must have run.
  const auto bsdtarScan =
      ArchiveSafety::scanArchiveEntriesWithTool(fakeArchive, QStringLiteral("bsdtar"));
  verifyPathEscapeRejection(bsdtarScan, "bsdtar");
  if (QTest::currentTestFailed()) return;
  QCOMPARE(readCalls(bsdtarMarker), (QStringList{QStringLiteral("-tvf"), QStringLiteral("-tf")}));

  // 7z: the 'Path =' branch rejects before the link-vocabulary guard is reached.
  const auto sevenZipScan =
      ArchiveSafety::scanArchiveEntriesWithTool(fakeArchive, QStringLiteral("7z"));
  verifyPathEscapeRejection(sevenZipScan, "7z");
  if (QTest::currentTestFailed()) return;
  QCOMPARE(readCalls(sevenZipMarker), QStringList{QStringLiteral("l")});

  // Dispatcher with both stubs on PATH: bsdtar's security rejection is final,
  // so 7z must never be invoked.
  QVERIFY(QFile::remove(bsdtarMarker));
  QVERIFY(QFile::remove(sevenZipMarker));
  const auto dispatched = ArchiveSafety::scanArchiveEntries(fakeArchive);
  verifyPathEscapeRejection(dispatched, "scanArchiveEntries");
  if (QTest::currentTestFailed()) return;
  QCOMPARE(readCalls(bsdtarMarker), (QStringList{QStringLiteral("-tvf"), QStringLiteral("-tf")}));
  QVERIFY2(!QFile::exists(sevenZipMarker),
           "scanArchiveEntries retried 7z after a bsdtar security rejection");
#endif
}

void TestArchiveSafety::scanWithToolGuardsPathAndRejectsUnsupportedTool() {
  // Kartend-m8bnq: an empty or dash-leading archive path is refused before any
  // tool lookup or spawn, and with InvalidFilePath — the class
  // isSecurityRejection treats as "abort, don't try another tool". PATH is
  // emptied for these calls: if the guard ran after the findExecutable lookup
  // the result would be FileNotFound instead, so this also pins the order and
  // keeps the checks independent of bsdtar/7z being installed.
  QTemporaryDir emptyBin;
  QVERIFY(emptyBin.isValid());
  {
    const QByteArray oldPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([&oldPath] { qputenv("PATH", oldPath); });
    qputenv("PATH", emptyBin.path().toUtf8());

    const auto dashPath = ArchiveSafety::scanArchiveEntriesWithTool(QStringLiteral("-evil.tar"),
                                                                    QStringLiteral("bsdtar"));
    QVERIFY2(dashPath.isError(), "a dash-leading archive path must be refused");
    QCOMPARE(dashPath.error().code, ErrorUtils::ErrorCode::InvalidFilePath);
    QVERIFY2(ArchiveSafety::isSecurityRejection(dashPath.error()),
             "a dash-leading archive path must read as a security rejection");

    const auto emptyPath =
        ArchiveSafety::scanArchiveEntriesWithTool(QString(), QStringLiteral("7z"));
    QVERIFY2(emptyPath.isError(), "an empty archive path must be refused");
    QCOMPARE(emptyPath.error().code, ErrorUtils::ErrorCode::InvalidFilePath);
    QVERIFY2(ArchiveSafety::isSecurityRejection(emptyPath.error()),
             "an empty archive path must read as a security rejection");
  }

  // A tool that IS on PATH but is neither bsdtar nor 7z reaches the
  // unsupported-tool branch (not the missing-executable one), which must stay
  // a non-security failure so the fallback chain remains available. Nothing
  // is spawned on this branch.
  if (QStandardPaths::findExecutable(QStringLiteral("sh")).isEmpty()) {
    QSKIP("sh not found on PATH; cannot reach the unsupported-tool branch");
  }
  QTemporaryDir out;
  QVERIFY(out.isValid());
  const QString archivePath = out.path() + QStringLiteral("/plain.tar");
  {
    QFile f(archivePath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("not really a tar") > 0);
  }
  QVERIFY(QFileInfo(archivePath).size() > 0);
  const auto unsupported =
      ArchiveSafety::scanArchiveEntriesWithTool(archivePath, QStringLiteral("sh"));
  QVERIFY2(unsupported.isError(), "an unsupported listing tool must error");
  QCOMPARE(unsupported.error().code, ErrorUtils::ErrorCode::FileNotFound);
  QCOMPARE(unsupported.error().message, QStringLiteral("Unsupported archive listing tool"));
  QCOMPARE(unsupported.error().details, QStringLiteral("sh"));
  QVERIFY2(!ArchiveSafety::isSecurityRejection(unsupported.error()),
           "an unsupported listing tool must NOT read as a security rejection");
}

// The banner forms real 7-Zip builds print first when run with no arguments.
// An unparseable banner must come back invalid, never as some guessed number.
void TestArchiveSafety::parseSevenZipVersionBanner_data() {
  QTest::addColumn<QString>("output");
  QTest::addColumn<int>("major");
  QTest::addColumn<int>("minor");

  QTest::newRow("7-Zip plain")
      << QStringLiteral("7-Zip 24.09 (x64) : Copyright (c) 1999-2024 Igor Pavlov : 2024-11-29\n")
      << 24 << 9;
  QTest::newRow("7-Zip (a) tag")
      << QStringLiteral(
             "7-Zip (a) 23.01 (x64) : Copyright (c) 1999-2023 Igor Pavlov : 2023-06-20\n")
      << 23 << 1;
  QTest::newRow("p7zip [64] tag")
      << QStringLiteral("7-Zip [64] 16.02 : Copyright (c) 1999-2016 Igor Pavlov : 2016-05-21\n"
                        "p7zip Version 16.02 (locale=en_US.UTF-8,Utf16=on,HugeFiles=on,64 bits)\n")
      << 16 << 2;
  QTest::newRow("7-Zip (z) tag")
      << QStringLiteral(
             "7-Zip (z) 25.01 (x64) : Copyright (c) 1999-2025 Igor Pavlov : 2025-08-03\n")
      << 25 << 1;
  QTest::newRow("leading blank line")
      << QStringLiteral("\n7-Zip 24.09 (x64) : Copyright (c) 1999-2024 Igor Pavlov : 2024-11-29\n"
                        "\nUsage: 7z <command> [<switches>...] <archive_name>\n")
      << 24 << 9;
  QTest::newRow("CRLF line endings")
      << QStringLiteral(
             "\r\n7-Zip 24.09 (x64) : Copyright (c) 1999-2024 Igor Pavlov : 2024-11-29\r\n")
      << 24 << 9;
  QTest::newRow("three-digit major")
      << QStringLiteral("7-Zip 125.01 (x64) : Copyright\n") << 125 << 1;

  QTest::newRow("empty") << QString() << -1 << -1;
  QTest::newRow("blank lines only") << QStringLiteral("\n\n  \n") << -1 << -1;
  QTest::newRow("garbage") << QStringLiteral("sh: 7z: command not found\n") << -1 << -1;
  QTest::newRow("binary noise") << QStringLiteral("\x01\x02\x7f garbage 24.09") << -1 << -1;
  QTest::newRow("7-Zip without number") << QStringLiteral("7-Zip (x64) : Copyright\n") << -1 << -1;
  QTest::newRow("dotted run-on number") << QStringLiteral("7-Zip 24.09.1 (x64)\n") << -1 << -1;
  QTest::newRow("not at line start")
      << QStringLiteral("Wrapper for 7-Zip 24.09 (x64)\n") << -1 << -1;
  QTest::newRow("banner too deep")
      << QStringLiteral("one\ntwo\nthree\n7-Zip 24.09 (x64) : Copyright\n") << -1 << -1;
}

void TestArchiveSafety::parseSevenZipVersionBanner() {
  QFETCH(QString, output);
  QFETCH(int, major);
  QFETCH(int, minor);
  const ArchiveSafety::SevenZipVersion parsed = ArchiveSafety::parseSevenZipVersionBanner(output);
  QCOMPARE(parsed.isValid(), major >= 0);
  QCOMPARE(parsed.major, major);
  QCOMPARE(parsed.minor, minor);
}

void TestArchiveSafety::sevenZipPredatesSymlinkHardening_data() {
  QTest::addColumn<int>("major");
  QTest::addColumn<int>("minor");
  QTest::addColumn<bool>("old");

  QTest::newRow("16.02") << 16 << 2 << true;
  QTest::newRow("24.09") << 24 << 9 << true;
  QTest::newRow("25.00") << 25 << 0 << true;
  QTest::newRow("25.01") << 25 << 1 << false;
  QTest::newRow("26.04") << 26 << 4 << false;
  QTest::newRow("9.20") << 9 << 20 << true;
  QTest::newRow("invalid") << -1 << -1 << false;
}

void TestArchiveSafety::sevenZipPredatesSymlinkHardening() {
  QFETCH(int, major);
  QFETCH(int, minor);
  QFETCH(bool, old);
  QCOMPARE(
      ArchiveSafety::sevenZipPredatesSymlinkHardening(ArchiveSafety::SevenZipVersion{major, minor}),
      old);
}

void TestArchiveSafety::sevenZipVersionToStringPadsMinor() {
  QCOMPARE((ArchiveSafety::SevenZipVersion{25, 1}.toString()), QStringLiteral("25.01"));
  QCOMPARE((ArchiveSafety::SevenZipVersion{24, 9}.toString()), QStringLiteral("24.09"));
  QCOMPARE(ArchiveSafety::kSevenZipSymlinkHardeningVersion.toString(), QStringLiteral("25.01"));
  QVERIFY(ArchiveSafety::SevenZipVersion{}.toString().isEmpty());
}

void TestArchiveSafety::claimSevenZipWarningIsTrueOnlyOncePerKey() {
  // Keys are unique to this slot: the latch is process-wide.
  const QString key = QStringLiteral("/test/claim-once/bin/7z");
  QVERIFY(ArchiveSafety::claimSevenZipWarning(key));
  QVERIFY(!ArchiveSafety::claimSevenZipWarning(key));
  QVERIFY(!ArchiveSafety::claimSevenZipWarning(key));

  // A different key, including one that merely contains the first, or one
  // with a trailing newline, is its own claim.
  QVERIFY(ArchiveSafety::claimSevenZipWarning(QStringLiteral("/test/claim-once/bin/7zz")));
  QVERIFY(ArchiveSafety::claimSevenZipWarning(QStringLiteral("/test/claim-once/usr/bin/7z")));
  QVERIFY(ArchiveSafety::claimSevenZipWarning(key + QLatin1Char('\n')));
  QVERIFY(!ArchiveSafety::claimSevenZipWarning(key));

  // The empty key behaves like any other key.
  QVERIFY(ArchiveSafety::claimSevenZipWarning(QString()));
  QVERIFY(!ArchiveSafety::claimSevenZipWarning(QString()));
}

void TestArchiveSafety::claimSevenZipWarningConcurrentFirstClaimsYieldOneWinner() {
  constexpr int kThreads = 16;
  const QString key = QStringLiteral("/test/claim-concurrent/bin/7z");
  std::atomic<int> winners{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back([&] {
      while (!go.load()) std::this_thread::yield();
      if (ArchiveSafety::claimSevenZipWarning(key)) ++winners;
    });
  }
  go.store(true);
  for (std::thread &t : threads) t.join();
  QCOMPARE(winners.load(), 1);
}

bool TestArchiveSafety::writeSevenZipStub(const QString &dir, const QString &banner) {
  QFile stub(QDir(dir).filePath(QStringLiteral("7z")));
  if (!stub.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  const QByteArray script = "#!/bin/sh\nprintf '%s\\n' '" + banner.toUtf8() +
                            "'\nprintf 'Usage: 7z <command> ...\\n'\nexit 0\n";
  if (stub.write(script) != script.size()) return false;
  stub.close();
  return stub.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                             QFileDevice::ExeOwner);
}

void TestArchiveSafety::outdatedSevenZipWarningOnceWarnsOncePerExecutable() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("The 7z stub is a POSIX shell script");
#else
  QTemporaryDir first;
  QTemporaryDir second;
  QVERIFY(first.isValid() && second.isValid());
  const QString oldBanner =
      QStringLiteral("7-Zip 24.09 (x64) : Copyright (c) 1999-2024 Igor Pavlov");
  QVERIFY(writeSevenZipStub(first.path(), oldBanner));
  QVERIFY(writeSevenZipStub(second.path(), oldBanner));

  const QByteArray savedPath = qgetenv("PATH");
  const auto restorePath = qScopeGuard([&] { qputenv("PATH", savedPath); });

  qputenv("PATH", QFile::encodeName(first.path()));
  const QString expected = ArchiveSafety::outdatedSevenZipWarning();
  QVERIFY(expected.contains(QStringLiteral("24.09")));
  // The plain variant keeps warning on every call (unchanged behaviour)...
  QCOMPARE(ArchiveSafety::outdatedSevenZipWarning(), expected);
  // ...the once-variant returns the identical text on its first call only.
  QCOMPARE(ArchiveSafety::outdatedSevenZipWarningOnce(), expected);
  QVERIFY(ArchiveSafety::outdatedSevenZipWarningOnce().isEmpty());
  QVERIFY(ArchiveSafety::outdatedSevenZipWarningOnce().isEmpty());
  QCOMPARE(ArchiveSafety::outdatedSevenZipWarning(), expected);

  // A different 7z executable is warned about once in its own right.
  qputenv("PATH", QFile::encodeName(second.path()));
  QCOMPARE(ArchiveSafety::outdatedSevenZipWarningOnce(), expected);
  QVERIFY(ArchiveSafety::outdatedSevenZipWarningOnce().isEmpty());

  // Back to the first: still claimed.
  qputenv("PATH", QFile::encodeName(first.path()));
  QVERIFY(ArchiveSafety::outdatedSevenZipWarningOnce().isEmpty());

  // No 7z on PATH at all: nothing to warn about.
  QTemporaryDir empty;
  QVERIFY(empty.isValid());
  qputenv("PATH", QFile::encodeName(empty.path()));
  QVERIFY(ArchiveSafety::outdatedSevenZipWarningOnce().isEmpty());
#endif
}

void TestArchiveSafety::outdatedSevenZipWarningOnceSilentForCurrentSevenZip() {
  KARTEND_SKIP_QPROCESS_UNDER_TSAN();
#ifdef Q_OS_WIN
  QSKIP("The 7z stub is a POSIX shell script");
#else
  // A current 7z, or one whose banner is unrecognised, never warns and never
  // uses up the claim: the latch is only taken when there is text to log.
  QTemporaryDir current;
  QTemporaryDir garbage;
  QVERIFY(current.isValid() && garbage.isValid());
  QVERIFY(writeSevenZipStub(current.path(), QStringLiteral("7-Zip (z) 25.01 (x64) : Copyright")));
  QVERIFY(writeSevenZipStub(garbage.path(), QStringLiteral("not a seven-zip banner")));

  const QByteArray savedPath = qgetenv("PATH");
  const auto restorePath = qScopeGuard([&] { qputenv("PATH", savedPath); });
  for (const QString &dir : {current.path(), garbage.path()}) {
    qputenv("PATH", QFile::encodeName(dir));
    QVERIFY(ArchiveSafety::outdatedSevenZipWarning().isEmpty());
    QVERIFY(ArchiveSafety::outdatedSevenZipWarningOnce().isEmpty());
    const QString exe = QStandardPaths::findExecutable(QStringLiteral("7z"));
    QVERIFY(exe.startsWith(dir));
    QVERIFY2(ArchiveSafety::claimSevenZipWarning(exe), qPrintable(exe));
  }
#endif
}

QTEST_MAIN(TestArchiveSafety)
#include "test_archivesafety.moc"
