// Tests for the DAT-audit fix engine: pure plan computation, and apply/undo
// over real temp files (rename in place, relocate-copy to a managed root,
// quarantine move), plus the dry-run and collision-guard safety rails.

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QTemporaryDir>
#include <QTest>

#include "archiverepack.h"
#include "datauditfix.h"
#include "dataudittypes.h"

#ifdef KARTEND_HAS_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

using DatAudit::AuditRow;
using DatAudit::FixAction;
using DatAudit::FixActionKind;
using DatAudit::FixPlan;
using DatAudit::FixSettings;
using DatAudit::Status;

namespace {

AuditRow row(Status status, const QString &filePath, const QString &expectedName) {
  AuditRow r;
  r.status = status;
  r.filePath = filePath;
  r.actualName = QFileInfo(filePath).fileName();
  r.expectedName = expectedName;
  return r;
}

QString makeFile(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes) {
  const QString path = dir.filePath(name);
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) {
    return {};
  }
  f.write(bytes);
  f.close();
  return path;
}

// The whole content of a file; null when it cannot be opened.
QByteArray readFile(const QString &path) {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Every file and link below `dir`, relative to it and sorted.
QStringList filesBelow(const QTemporaryDir &dir) {
  QStringList out;
  QDirIterator it(dir.path(), QDir::Files | QDir::Hidden | QDir::System,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    out.append(QDir(dir.path()).relativeFilePath(it.next()));
  }
  out.sort();
  return out;
}

// Rename and "copy into the sorted folder" both on, as the Fix dialog starts
// for a profile in managed-output mode.
FixSettings renameAndSort(const QString &sortedRoot, bool perItemSubfolder) {
  FixSettings s;
  s.rename = true;
  s.relocateToManagedOutput = true;
  s.managedOutputRoot = sortedRoot;
  s.managedOutputPerItemSubfolder = perItemSubfolder;
  return s;
}

#ifdef KARTEND_HAS_LIBARCHIVE
// Write a zip with the given {entryName, content} regular-file entries.
bool makeZip(const QString &path, const QVector<QPair<QString, QByteArray>> &entries) {
  struct archive *a = archive_write_new();
  archive_write_set_format_zip(a);
  if (archive_write_open_filename(a, QFile::encodeName(path).constData()) != ARCHIVE_OK) {
    archive_write_free(a);
    return false;
  }
  for (const auto &[name, content] : entries) {
    struct archive_entry *e = archive_entry_new();
    archive_entry_set_pathname(e, name.toUtf8().constData());
    archive_entry_set_size(e, content.size());
    archive_entry_set_filetype(e, AE_IFREG);
    archive_entry_set_perm(e, 0644);
    archive_write_header(a, e);
    if (!content.isEmpty()) {
      archive_write_data(a, content.constData(), static_cast<size_t>(content.size()));
    }
    archive_entry_free(e);
  }
  const bool ok = archive_write_close(a) == ARCHIVE_OK;
  archive_write_free(a);
  return ok;
}

// Read a zip into {entryName -> content}.
QMap<QString, QByteArray> readZip(const QString &path) {
  QMap<QString, QByteArray> out;
  struct archive *a = archive_read_new();
  archive_read_support_format_all(a);
  archive_read_support_filter_all(a);
  if (archive_read_open_filename(a, QFile::encodeName(path).constData(), 65536) != ARCHIVE_OK) {
    archive_read_free(a);
    return out;
  }
  struct archive_entry *e = nullptr;
  while (archive_read_next_header(a, &e) == ARCHIVE_OK) {
    const QString name = QString::fromUtf8(archive_entry_pathname(e));
    QByteArray data;
    const void *buff = nullptr;
    size_t len = 0;
    la_int64_t off = 0;
    while (archive_read_data_block(a, &buff, &len, &off) == ARCHIVE_OK) {
      data.append(static_cast<const char *>(buff), static_cast<qsizetype>(len));
    }
    out.insert(name, data);
  }
  archive_read_free(a);
  return out;
}
#endif // KARTEND_HAS_LIBARCHIVE

} // namespace

class TestDatAuditFix : public QObject {
  Q_OBJECT

private slots:
  void planRenameOnlyByDefault();
  void planSkipsNoopRename();
  void planRelocateAndQuarantineWhenEnabled();
  void planQuarantinesUnknownAndWrongContent();
  void planRepacksMisnamedArchiveSet();
  void planRepacksMultiRomSingleGameInPlace();
  void planQuarantinesWholeBadContainer();
  void planSkipsMixedArchiveContainer();
  void planSkipsArchiveWithDuplicateAndBadMember_data();
  void planSkipsArchiveWithDuplicateAndBadMember();
  void planSkipsBothCopiesOfMixedArchive();
  void planQuarantinesArchiveWithOnlyUnknownMembers();
  void planSkipsArchiveWithOnlyDuplicates();
  void planRenamesContainerBesideDuplicateOfOtherGame();
  void planSkipsMultiGameArchiveContainer();
  void planRepacks7zContainerPreservingExtension();
  void planSkipsNonRepackableArchiveContainer();
  void planSkipsCollidingInnerRenames();
  void planSkipsRenameOntoExistingMember();
  void planRepackPreservesNestedMemberSubdir();
  void planRenamesMisnamedContainerWithCanonicalInner();
  void applyInPlaceRepackBackupSwapAndUndo();
  void planRelocatePerItemSubfolderUsesGameName();
  void applyRenameInPlaceAndUndo();
  void applyRelocateCopiesLeavesOriginalAndUndoDeletes();
  void applyQuarantineMovesAndUndoRestores();
  void applyDryRunMakesNoChange();
  void applyCollisionGuardSkips();
  void applyRepackRenamesInnerAndContainerAndUndo();
  void applySortedCopyWithRenameAndUndo_data();
  void applySortedCopyWithRenameAndUndo();
  void applySortedCopyIntoOwnFolderOnlyRenames_data();
  void applySortedCopyIntoOwnFolderOnlyRenames();
  void applySortedCopyThroughLinkToOwnFolderOnlyRenames_data();
  void applySortedCopyThroughLinkToOwnFolderOnlyRenames();
  void applySortedCopyIntoFolderNamedLikeTheFileOnlyRenames_data();
  void applySortedCopyIntoFolderNamedLikeTheFileOnlyRenames();
  void applySortedCopyWhenRenameTargetExists();
  void applyRenameWhenSortedCopyCannotBeMade_data();
  void applyRenameWhenSortedCopyCannotBeMade();
  void planSortedCopyWithoutARenameIsUnchanged();
};

void TestDatAuditFix::planRenameOnlyByDefault() {
  const QList<AuditRow> rows{
      row(Status::WrongName, QStringLiteral("/roms/misnamed.bin"), QStringLiteral("Canonical.bin")),
      row(Status::Unknown, QStringLiteral("/roms/junk.bin"), QString()),
      row(Status::Have, QStringLiteral("/roms/ok.bin"), QStringLiteral("ok.bin"))};
  FixSettings s; // defaults: rename on, relocate/quarantine off
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.at(0).kind, FixActionKind::Rename);
  QCOMPARE(plan.actions.at(0).fromPath, QStringLiteral("/roms/misnamed.bin"));
  QCOMPARE(plan.actions.at(0).toPath, QStringLiteral("/roms/Canonical.bin"));
}

void TestDatAuditFix::planSkipsNoopRename() {
  // A WrongName row whose on-disk path already ends in the canonical name
  // produces no action (to == from).
  const QList<AuditRow> rows{row(Status::WrongName, QStringLiteral("/roms/Canonical.bin"),
                                 QStringLiteral("Canonical.bin"))};
  const FixPlan plan = DatAudit::computeFixPlan(rows, FixSettings{});
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planRelocateAndQuarantineWhenEnabled() {
  const QList<AuditRow> rows{
      row(Status::Have, QStringLiteral("/roms/a.bin"), QStringLiteral("a.bin")),
      row(Status::WrongName, QStringLiteral("/roms/bad.bin"), QStringLiteral("b.bin")),
      row(Status::Unknown, QStringLiteral("/roms/x.bin"), QString())};
  FixSettings s;
  s.rename = false;
  s.relocateToManagedOutput = true;
  s.managedOutputRoot = QStringLiteral("/out");
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);

  int relocate = 0;
  int quarantine = 0;
  for (const auto &a : plan.actions) {
    if (a.kind == FixActionKind::Relocate) {
      ++relocate;
      QVERIFY(a.toPath.startsWith(QStringLiteral("/out/")));
    }
    if (a.kind == FixActionKind::Quarantine) {
      ++quarantine;
      QCOMPARE(a.toPath, QStringLiteral("/quar/x.bin"));
    }
  }
  QCOMPARE(relocate, 2);   // Have + WrongName are both "present"
  QCOMPARE(quarantine, 1); // the Unknown
}

void TestDatAuditFix::planQuarantinesUnknownAndWrongContent() {
  // The quarantine option moves BOTH unknown files (no DAT match) and
  // wrong-content / WrongHash files (right name, bytes no entry matches). A
  // WrongName row is still a rename, never a quarantine.
  const QList<AuditRow> rows{
      row(Status::Unknown, QStringLiteral("/roms/junk.bin"), QString()),
      row(Status::WrongHash, QStringLiteral("/roms/baddump.bin"), QStringLiteral("baddump.bin")),
      row(Status::WrongName, QStringLiteral("/roms/misnamed.bin"),
          QStringLiteral("Canonical.bin"))};
  FixSettings s;
  s.rename = false; // isolate the quarantine behaviour
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);

  QStringList quarantined;
  Status wrongHashOrigin = Status::Have;
  for (const auto &a : plan.actions) {
    QCOMPARE(a.kind, FixActionKind::Quarantine); // rename is off, nothing else fires
    quarantined << a.toPath;
    if (a.toPath == QStringLiteral("/quar/baddump.bin")) {
      wrongHashOrigin = a.sourceStatus;
    }
  }
  quarantined.sort();
  const QStringList expected{QStringLiteral("/quar/baddump.bin"), QStringLiteral("/quar/junk.bin")};
  QCOMPARE(quarantined, expected);
  QCOMPARE(wrongHashOrigin, Status::WrongHash); // the action records its origin status
}

void TestDatAuditFix::planRepacksMisnamedArchiveSet() {
  if (!ArchiveRepack::nativeAvailable()) {
    QSKIP("repack planning needs libarchive (computeFixPlan emits no Repack without it)");
  }
  // A single-ROM zip whose inner ROM (and container) carry a non-canonical name
  // yields ONE Repack action: rename the inner entry to the DAT name and the
  // container to <game>.zip.
  AuditRow r =
      row(Status::WrongName, QStringLiteral("/roms/Game (1995-07-07).zip/Game (1995-07-07).md"),
          QStringLiteral("Game (1995).md"));
  r.gameName = QStringLiteral("Game (1995)");
  const FixPlan plan = DatAudit::computeFixPlan({r}, FixSettings{}); // rename on by default
  QCOMPARE(plan.actions.size(), 1);
  const FixAction &a = plan.actions.first();
  QCOMPARE(a.kind, FixActionKind::Repack);
  QCOMPARE(a.fromPath, QStringLiteral("/roms/Game (1995-07-07).zip"));
  QCOMPARE(a.toPath, QStringLiteral("/roms/Game (1995).zip")); // container -> game.zip
  QCOMPARE(a.innerRenames.size(), 1);
  QCOMPARE(a.innerRenames.first().first, QStringLiteral("Game (1995-07-07).md")); // old inner
  QCOMPARE(a.innerRenames.first().second, QStringLiteral("Game (1995).md"));      // new inner
}

void TestDatAuditFix::planRepacksMultiRomSingleGameInPlace() {
  if (!ArchiveRepack::nativeAvailable()) {
    QSKIP("repack planning needs libarchive (computeFixPlan emits no Repack without it)");
  }
  // A zip holding several ROMs of ONE game repacks all inner entries to canonical;
  // the container is already correctly named, so toPath == fromPath (in-place).
  auto member = [](const QString &path, const QString &expected) {
    AuditRow r = row(Status::WrongName, path, expected);
    r.gameName = QStringLiteral("G");
    return r;
  };
  const QList<AuditRow> rows{
      member(QStringLiteral("/roms/G.zip/d1 (old).md"), QStringLiteral("disc1.md")),
      member(QStringLiteral("/roms/G.zip/d2 (old).md"), QStringLiteral("disc2.md"))};
  const FixPlan plan = DatAudit::computeFixPlan(rows, FixSettings{});
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Repack);
  QCOMPARE(plan.actions.first().fromPath, QStringLiteral("/roms/G.zip"));
  QCOMPARE(plan.actions.first().toPath, QStringLiteral("/roms/G.zip")); // already canonical
  QCOMPARE(plan.actions.first().innerRenames.size(), 2);
}

void TestDatAuditFix::planQuarantinesWholeBadContainer() {
  // A zip whose only member is unknown/wrong-content is quarantined as a whole
  // container (the real .zip file), not by the virtual inner path.
  AuditRow r = row(Status::Unknown, QStringLiteral("/roms/Mystery.zip/mystery.md"), QString());
  FixSettings s;
  s.rename = false;
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan({r}, s);
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Quarantine);
  QCOMPARE(plan.actions.first().fromPath, QStringLiteral("/roms/Mystery.zip")); // container
  QCOMPARE(plan.actions.first().toPath, QStringLiteral("/quar/Mystery.zip"));
}

void TestDatAuditFix::planSkipsMixedArchiveContainer() {
  // A zip holding a good ROM AND a bad/unknown member is ambiguous: repacking
  // can't drop the bad entry and quarantining loses the good — so it's skipped.
  const QList<AuditRow> rows{
      row(Status::WrongName, QStringLiteral("/roms/multi.zip/a (bad name).md"),
          QStringLiteral("a.md")),
      row(Status::Unknown, QStringLiteral("/roms/multi.zip/b.md"), QString())};
  FixSettings s;
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planSkipsArchiveWithDuplicateAndBadMember_data() {
  QTest::addColumn<Status>("badStatus");
  QTest::addColumn<bool>("badFirst");
  QTest::newRow("unknown after the duplicate") << Status::Unknown << false;
  QTest::newRow("unknown before the duplicate") << Status::Unknown << true;
  QTest::newRow("wrong content after the duplicate") << Status::WrongHash << false;
  QTest::newRow("wrong content before the duplicate") << Status::WrongHash << true;
}

void TestDatAuditFix::planSkipsArchiveWithDuplicateAndBadMember() {
  // A Duplicate member matches a DAT entry, so it is good content: an archive
  // that holds one beside a bad member is mixed, and is never moved whole.
  QFETCH(Status, badStatus);
  QFETCH(bool, badFirst);
  AuditRow duplicate =
      row(Status::Duplicate, QStringLiteral("/roms/Game.zip/Game.md"), QStringLiteral("Game.md"));
  duplicate.gameName = QStringLiteral("Game");
  const AuditRow bad = row(badStatus, QStringLiteral("/roms/Game.zip/other.md"), QString());
  const QList<AuditRow> rows =
      badFirst ? QList<AuditRow>{bad, duplicate} : QList<AuditRow>{duplicate, bad};
  FixSettings s;
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planSkipsBothCopiesOfMixedArchive() {
  // Two copies of one archive, each with the ROM and a readme: the ROM is Have
  // in the first copy and Duplicate in the second. Both copies stay in place.
  AuditRow have =
      row(Status::Have, QStringLiteral("/roms/a/Game.zip/Game.md"), QStringLiteral("Game.md"));
  have.gameName = QStringLiteral("Game");
  AuditRow duplicate =
      row(Status::Duplicate, QStringLiteral("/roms/b/Game.zip/Game.md"), QStringLiteral("Game.md"));
  duplicate.gameName = QStringLiteral("Game");
  const QList<AuditRow> rows{
      have, row(Status::Unknown, QStringLiteral("/roms/a/Game.zip/readme.txt"), QString()),
      duplicate, row(Status::Unknown, QStringLiteral("/roms/b/Game.zip/readme.txt"), QString())};
  FixSettings s;
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planQuarantinesArchiveWithOnlyUnknownMembers() {
  // Several members and not one of them catalogued: one move for the container.
  const QList<AuditRow> rows{
      row(Status::Unknown, QStringLiteral("/roms/Mystery.zip/a.md"), QString()),
      row(Status::Unknown, QStringLiteral("/roms/Mystery.zip/b.md"), QString()),
      row(Status::Unknown, QStringLiteral("/roms/Mystery.zip/readme.txt"), QString())};
  FixSettings s;
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Quarantine);
  QCOMPARE(plan.actions.first().fromPath, QStringLiteral("/roms/Mystery.zip"));
  QCOMPARE(plan.actions.first().toPath, QStringLiteral("/quar/Mystery.zip"));
}

void TestDatAuditFix::planSkipsArchiveWithOnlyDuplicates() {
  // Nothing bad to set aside, and a Duplicate names no game for the container:
  // a misnamed second copy is neither quarantined nor renamed.
  AuditRow duplicate = row(Status::Duplicate, QStringLiteral("/roms/Copy of Game.zip/Game.md"),
                           QStringLiteral("Game.md"));
  duplicate.gameName = QStringLiteral("Game");
  FixSettings s; // rename on by default
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan({duplicate}, s);
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planRenamesContainerBesideDuplicateOfOtherGame() {
  // A Duplicate of another game does not count as a second game: the misnamed
  // container still gets its plain rename to the name of the Have member's game.
  AuditRow have =
      row(Status::Have, QStringLiteral("/roms/WRONGNAME.zip/X.md"), QStringLiteral("X.md"));
  have.gameName = QStringLiteral("Game X");
  AuditRow duplicate =
      row(Status::Duplicate, QStringLiteral("/roms/WRONGNAME.zip/Y.md"), QStringLiteral("Y.md"));
  duplicate.gameName = QStringLiteral("Game Y");
  FixSettings s; // rename on by default
  s.quarantineUnknown = true;
  s.quarantineDir = QStringLiteral("/quar");
  const FixPlan plan = DatAudit::computeFixPlan({have, duplicate}, s);
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Rename); // plain rename, not repack
  QCOMPARE(plan.actions.first().fromPath, QStringLiteral("/roms/WRONGNAME.zip"));
  QCOMPARE(plan.actions.first().toPath, QStringLiteral("/roms/Game X.zip"));
  QVERIFY(plan.actions.first().innerRenames.isEmpty());
}

void TestDatAuditFix::planSkipsMultiGameArchiveContainer() {
  // A zip whose members map to different games has no single canonical container
  // name, so it is skipped rather than guessed.
  AuditRow a = row(Status::WrongName, QStringLiteral("/roms/two.zip/x.md"), QStringLiteral("X.md"));
  a.gameName = QStringLiteral("Game X");
  AuditRow b = row(Status::WrongName, QStringLiteral("/roms/two.zip/y.md"), QStringLiteral("Y.md"));
  b.gameName = QStringLiteral("Game Y");
  const FixPlan plan = DatAudit::computeFixPlan({a, b}, FixSettings{});
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planRepacks7zContainerPreservingExtension() {
  if (!ArchiveRepack::nativeAvailable()) {
    QSKIP("repack planning needs libarchive (computeFixPlan emits no Repack without it)");
  }
  // A misnamed .7z set repacks too, keeping the .7z container extension.
  AuditRow r = row(Status::WrongName, QStringLiteral("/roms/Game (old).7z/Game (old).md"),
                   QStringLiteral("Game.md"));
  r.gameName = QStringLiteral("Game");
  const FixPlan plan = DatAudit::computeFixPlan({r}, FixSettings{});
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Repack);
  QCOMPARE(plan.actions.first().fromPath, QStringLiteral("/roms/Game (old).7z"));
  QCOMPARE(plan.actions.first().toPath, QStringLiteral("/roms/Game.7z")); // .7z preserved
}

void TestDatAuditFix::planSkipsNonRepackableArchiveContainer() {
  // libarchive can only write zip + 7z — a misnamed .rar set is left untouched
  // (no repack action) rather than rewritten into the wrong format.
  AuditRow r = row(Status::WrongName, QStringLiteral("/roms/Game (old).rar/Game (old).md"),
                   QStringLiteral("Game.md"));
  r.gameName = QStringLiteral("Game");
  const FixPlan plan = DatAudit::computeFixPlan({r}, FixSettings{});
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planSkipsCollidingInnerRenames() {
  // Two misnamed members that would both rename to the SAME canonical name are
  // ambiguous — repacking would write a duplicate entry and silently drop a ROM,
  // so the container is skipped (DATA-LOSS guard).
  auto member = [](const QString &path, const QString &expected) {
    AuditRow r = row(Status::WrongName, path, expected);
    r.gameName = QStringLiteral("G");
    return r;
  };
  const QList<AuditRow> rows{
      member(QStringLiteral("/roms/G.zip/a (old).md"), QStringLiteral("Same.md")),
      member(QStringLiteral("/roms/G.zip/b (old).md"), QStringLiteral("Same.md"))};
  const FixPlan plan = DatAudit::computeFixPlan(rows, FixSettings{});
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planSkipsRenameOntoExistingMember() {
  // A misnamed member whose canonical name equals a sibling Have member's
  // current name would collide on extraction — skip rather than drop a ROM.
  AuditRow wrong =
      row(Status::WrongName, QStringLiteral("/roms/G.zip/old.md"), QStringLiteral("keep.md"));
  wrong.gameName = QStringLiteral("G");
  AuditRow have =
      row(Status::Have, QStringLiteral("/roms/G.zip/keep.md"), QStringLiteral("keep.md"));
  have.gameName = QStringLiteral("G");
  const FixPlan plan = DatAudit::computeFixPlan({wrong, have}, FixSettings{});
  QVERIFY(plan.isEmpty());
}

void TestDatAuditFix::planRepackPreservesNestedMemberSubdir() {
  if (!ArchiveRepack::nativeAvailable()) {
    QSKIP("repack planning needs libarchive (computeFixPlan emits no Repack without it)");
  }
  // A misnamed member inside an in-archive subdirectory keeps its subdir — only
  // the leaf is renamed, never flattened to the archive root.
  AuditRow r = row(Status::WrongName, QStringLiteral("/roms/G.zip/sub/old.md"),
                   QStringLiteral("Canonical.md"));
  r.gameName = QStringLiteral("G");
  const FixPlan plan = DatAudit::computeFixPlan({r}, FixSettings{});
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Repack);
  QCOMPARE(plan.actions.first().innerRenames.size(), 1);
  QCOMPARE(plan.actions.first().innerRenames.first().first, QStringLiteral("sub/old.md"));
  QCOMPARE(plan.actions.first().innerRenames.first().second, QStringLiteral("sub/Canonical.md"));
}

void TestDatAuditFix::planRenamesMisnamedContainerWithCanonicalInner() {
  // The inner ROM is already canonical (Have) but the .zip is misnamed -> a
  // PLAIN container rename to <game>.zip, no rewrite (works for any format).
  AuditRow r =
      row(Status::Have, QStringLiteral("/roms/WRONGNAME.zip/Game.md"), QStringLiteral("Game.md"));
  r.gameName = QStringLiteral("Game");
  const FixPlan plan = DatAudit::computeFixPlan({r}, FixSettings{});
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Rename); // plain rename, not repack
  QCOMPARE(plan.actions.first().fromPath, QStringLiteral("/roms/WRONGNAME.zip"));
  QCOMPARE(plan.actions.first().toPath, QStringLiteral("/roms/Game.zip"));
  QVERIFY(plan.actions.first().innerRenames.isEmpty());
}

void TestDatAuditFix::applyInPlaceRepackBackupSwapAndUndo() {
#ifndef KARTEND_HAS_LIBARCHIVE
  QSKIP("in-place repack apply needs libarchive to build + read the fixture zip");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  // Container name already canonical -> repack is IN-PLACE (toPath == fromPath).
  const QString container = dir.filePath(QStringLiteral("G.zip"));
  const QByteArray rom = QByteArrayLiteral("in-place rom \x07\x08");
  QVERIFY(makeZip(container, {{QStringLiteral("old.md"), rom}}));

  // The in-place swap stages the original to a dotted (hidden) sidecar.
  const QString backupPath = QFileInfo(container).path() + QStringLiteral("/.") +
                             QFileInfo(container).fileName() + QStringLiteral(".kartend-bak");

  FixPlan plan;
  FixAction a;
  a.kind = FixActionKind::Repack;
  a.fromPath = container;
  a.toPath = container; // in-place
  a.sourceStatus = Status::WrongName;
  a.innerRenames.append({QStringLiteral("old.md"), QStringLiteral("new.md")});
  plan.actions.append(a);

  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QVERIFY2(res.errors.isEmpty(), qPrintable(res.errors.join(QStringLiteral("; "))));
  QCOMPARE(res.applied, 1);
  QCOMPARE(res.failed, 0);
  QVERIFY(QFile::exists(container));   // container stays put
  QVERIFY(!QFile::exists(backupPath)); // backup cleaned up
  {
    const QMap<QString, QByteArray> out = readZip(container);
    QCOMPARE(out.value(QStringLiteral("new.md")), rom);
    QVERIFY(!out.contains(QStringLiteral("old.md")));
  }

  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  {
    const QMap<QString, QByteArray> out = readZip(container);
    QCOMPARE(out.value(QStringLiteral("old.md")), rom); // restored
    QVERIFY(!out.contains(QStringLiteral("new.md")));
  }
  QVERIFY(!QFile::exists(backupPath));
#endif
}

void TestDatAuditFix::planRelocatePerItemSubfolderUsesGameName() {
  // Structured managed output (Kartend-m6qsb.14): present files go under a
  // per-item subfolder named for their game; rows without a game name fall back
  // to a flat destination, and the game name is filesystem-sanitised.
  auto present = [](const QString &path, const QString &expected, const QString &game) {
    AuditRow r = row(Status::Have, path, expected);
    r.gameName = game;
    return r;
  };
  const QList<AuditRow> rows{
      present(QStringLiteral("/roms/disc1.bin"), QStringLiteral("disc1.bin"),
              QStringLiteral("Game: Alpha (USA)")), // ':' is illegal -> sanitised
      present(QStringLiteral("/roms/disc2.bin"), QStringLiteral("disc2.bin"),
              QStringLiteral("Game: Alpha (USA)")),
      present(QStringLiteral("/roms/loose.bin"), QStringLiteral("loose.bin"), QString())};

  FixSettings s;
  s.rename = false;
  s.relocateToManagedOutput = true;
  s.managedOutputRoot = QStringLiteral("/out");
  s.managedOutputPerItemSubfolder = true;
  const FixPlan plan = DatAudit::computeFixPlan(rows, s);
  QCOMPARE(plan.actions.size(), 3);
  // The two discs group under one sanitised game folder (':' -> '_').
  QCOMPARE(plan.actions[0].toPath, QStringLiteral("/out/Game_ Alpha (USA)/disc1.bin"));
  QCOMPARE(plan.actions[1].toPath, QStringLiteral("/out/Game_ Alpha (USA)/disc2.bin"));
  // No game name -> flat under the root.
  QCOMPARE(plan.actions[2].toPath, QStringLiteral("/out/loose.bin"));

  // Flag off -> everything flat (unchanged behaviour).
  s.managedOutputPerItemSubfolder = false;
  const FixPlan flat = DatAudit::computeFixPlan(rows, s);
  QCOMPARE(flat.actions[0].toPath, QStringLiteral("/out/disc1.bin"));
}

void TestDatAuditFix::applyRenameInPlaceAndUndo() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString from = makeFile(dir, QStringLiteral("misnamed.bin"), QByteArrayLiteral("data"));
  QVERIFY(!from.isEmpty());
  const QString to = dir.filePath(QStringLiteral("Canonical.bin"));

  FixPlan plan;
  plan.actions.append(DatAudit::FixAction{FixActionKind::Rename, from, to, Status::WrongName, {}});
  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QCOMPARE(res.applied, 1);
  QCOMPARE(res.failed, 0);
  QVERIFY(!QFileInfo::exists(from));
  QVERIFY(QFileInfo::exists(to));

  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  QVERIFY(QFileInfo::exists(from));
  QVERIFY(!QFileInfo::exists(to));
}

void TestDatAuditFix::applyRelocateCopiesLeavesOriginalAndUndoDeletes() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString from = makeFile(dir, QStringLiteral("a.bin"), QByteArrayLiteral("payload"));
  const QString out = dir.filePath(QStringLiteral("managed/a.bin"));

  FixPlan plan;
  plan.actions.append(DatAudit::FixAction{FixActionKind::Relocate, from, out, Status::Have, {}});
  auto res = DatAudit::applyFixPlan(plan, false);
  QCOMPARE(res.applied, 1);
  QVERIFY(QFileInfo::exists(from)); // original untouched (copy)
  QVERIFY(QFileInfo::exists(out));  // managed copy created (parent dir auto-made)

  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  QVERIFY(QFileInfo::exists(from)); // still there
  QVERIFY(!QFileInfo::exists(out)); // copy removed
}

void TestDatAuditFix::applyQuarantineMovesAndUndoRestores() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString from = makeFile(dir, QStringLiteral("junk.bin"), QByteArrayLiteral("?"));
  const QString quar = dir.filePath(QStringLiteral("quarantine/junk.bin"));

  FixPlan plan;
  plan.actions.append(
      DatAudit::FixAction{FixActionKind::Quarantine, from, quar, Status::Unknown, {}});
  auto res = DatAudit::applyFixPlan(plan, false);
  QCOMPARE(res.applied, 1);
  QVERIFY(!QFileInfo::exists(from)); // moved out
  QVERIFY(QFileInfo::exists(quar));

  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  QVERIFY(QFileInfo::exists(from));
  QVERIFY(!QFileInfo::exists(quar));
}

void TestDatAuditFix::applyDryRunMakesNoChange() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString from = makeFile(dir, QStringLiteral("misnamed.bin"), QByteArrayLiteral("d"));
  const QString to = dir.filePath(QStringLiteral("Canonical.bin"));

  FixPlan plan;
  plan.actions.append(DatAudit::FixAction{FixActionKind::Rename, from, to, Status::WrongName, {}});
  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/true);
  QCOMPARE(res.applied, 1); // counted as "would apply"
  QVERIFY(res.undo.isEmpty());
  QVERIFY(QFileInfo::exists(from)); // nothing moved
  QVERIFY(!QFileInfo::exists(to));
}

void TestDatAuditFix::applyCollisionGuardSkips() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString from = makeFile(dir, QStringLiteral("src.bin"), QByteArrayLiteral("one"));
  const QString to = makeFile(dir, QStringLiteral("dst.bin"), QByteArrayLiteral("two"));

  FixPlan plan;
  plan.actions.append(DatAudit::FixAction{FixActionKind::Rename, from, to, Status::WrongName, {}});
  auto res = DatAudit::applyFixPlan(plan, false);
  QCOMPARE(res.skipped, 1);
  QCOMPARE(res.applied, 0);
  // Neither file disturbed.
  QVERIFY(QFileInfo::exists(from));
  QCOMPARE(QFile(to).size(), qint64(3)); // "two" still there, not overwritten
}

void TestDatAuditFix::applyRepackRenamesInnerAndContainerAndUndo() {
#ifndef KARTEND_HAS_LIBARCHIVE
  QSKIP("repack apply needs libarchive to build + read the fixture zip");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString container = dir.filePath(QStringLiteral("Game (1995-07-07).zip"));
  const QString newContainer = dir.filePath(QStringLiteral("Game.zip"));
  const QByteArray rom = QByteArrayLiteral("\x10\x20 inner rom \x30\x40");
  QVERIFY(makeZip(container, {{QStringLiteral("Game (1995-07-07).md"), rom}}));

  FixPlan plan;
  FixAction a;
  a.kind = FixActionKind::Repack;
  a.fromPath = container;
  a.toPath = newContainer;
  a.sourceStatus = Status::WrongName;
  a.innerRenames.append({QStringLiteral("Game (1995-07-07).md"), QStringLiteral("Game.md")});
  plan.actions.append(a);

  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QVERIFY2(res.errors.isEmpty(), qPrintable(res.errors.join(QStringLiteral("; "))));
  QCOMPARE(res.applied, 1);
  QCOMPARE(res.failed, 0);
  QVERIFY(!QFile::exists(container));   // old container removed
  QVERIFY(QFile::exists(newContainer)); // renamed container
  {
    const QMap<QString, QByteArray> out = readZip(newContainer);
    QVERIFY(!out.contains(QStringLiteral("Game (1995-07-07).md")));
    QCOMPARE(out.value(QStringLiteral("Game.md")), rom); // inner renamed, bytes intact
  }

  // Undo restores the original container name AND the inner entry name.
  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  QVERIFY(QFile::exists(container));
  QVERIFY(!QFile::exists(newContainer));
  {
    const QMap<QString, QByteArray> out = readZip(container);
    QCOMPARE(out.value(QStringLiteral("Game (1995-07-07).md")), rom);
    QVERIFY(!out.contains(QStringLiteral("Game.md")));
  }
#endif
}

void TestDatAuditFix::applySortedCopyWithRenameAndUndo_data() {
  QTest::addColumn<QString>("sortedFolder"); // below the temp dir
  QTest::addColumn<bool>("perItemSubfolder");
  QTest::addColumn<QString>("gameName");
  QTest::addColumn<QString>("copy"); // below the temp dir

  const QString flat = QStringLiteral("sorted/Canonical.bin");
  QTest::newRow("flat") << QStringLiteral("sorted") << false << QString() << flat;
  QTest::newRow("flat, trailing slash") << QStringLiteral("sorted/") << false << QString() << flat;
  QTest::newRow("inside the file's folder") << QStringLiteral("roms/sorted") << false << QString()
                                            << QStringLiteral("roms/sorted/Canonical.bin");
  // The file's folder name is only the start of the sorted folder's name.
  QTest::newRow("longer folder name")
      << QStringLiteral("roms2") << false << QString() << QStringLiteral("roms2/Canonical.bin");
  QTest::newRow("subfolder per item")
      << QStringLiteral("sorted") << true << QStringLiteral("Game Alpha (USA)")
      << QStringLiteral("sorted/Game Alpha (USA)/Canonical.bin");
  QTest::newRow("subfolder per item in the file's folder")
      << QStringLiteral("roms") << true << QStringLiteral("Game Alpha (USA)")
      << QStringLiteral("roms/Game Alpha (USA)/Canonical.bin");
  QTest::newRow("subfolder per item, odd game name")
      << QStringLiteral("sorted") << true << QStringLiteral("Game:\nAlpha")
      << QStringLiteral("sorted/Game__Alpha/Canonical.bin");
  QTest::newRow("subfolder per item, no game name")
      << QStringLiteral("sorted") << true << QString() << flat;
}

void TestDatAuditFix::applySortedCopyWithRenameAndUndo() {
  // Both options on: the misnamed file is renamed in place AND copied to the
  // sorted folder; the copy must not look for the name the rename took away.
  QFETCH(QString, sortedFolder);
  QFETCH(bool, perItemSubfolder);
  QFETCH(QString, gameName);
  QFETCH(QString, copy);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("roms")));
  const QByteArray bytes = QByteArrayLiteral("rom \x01\x02 bytes");
  const QString from = makeFile(dir, QStringLiteral("roms/misnamed.bin"), bytes);
  QVERIFY(!from.isEmpty());

  AuditRow r = row(Status::WrongName, from, QStringLiteral("Canonical.bin"));
  r.gameName = gameName;
  const FixPlan plan = DatAudit::computeFixPlan(
      {r}, renameAndSort(dir.path() + QLatin1Char('/') + sortedFolder, perItemSubfolder));
  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QVERIFY2(res.errors.isEmpty(), qPrintable(res.errors.join(QStringLiteral("; "))));
  QCOMPARE(res.applied, 2);
  QCOMPARE(res.skipped, 0);
  QCOMPARE(res.failed, 0);

  QStringList expected{QStringLiteral("roms/Canonical.bin"), copy};
  expected.sort();
  QCOMPARE(filesBelow(dir), expected);
  QCOMPARE(readFile(dir.filePath(QStringLiteral("roms/Canonical.bin"))), bytes);
  QCOMPARE(readFile(dir.filePath(copy)), bytes);

  QCOMPARE(DatAudit::applyUndo(res.undo), 2);
  QCOMPARE(filesBelow(dir), QStringList{QStringLiteral("roms/misnamed.bin")});
  QCOMPARE(readFile(from), bytes);
}

void TestDatAuditFix::applySortedCopyIntoOwnFolderOnlyRenames_data() {
  QTest::addColumn<QString>("sortedFolder"); // appended to the temp dir
  QTest::addColumn<bool>("perItemSubfolder");

  QTest::newRow("same folder") << QStringLiteral("/roms/Game") << false;
  QTest::newRow("trailing slash") << QStringLiteral("/roms/Game/") << false;
  QTest::newRow("doubled slash") << QStringLiteral("//roms//Game") << false;
  QTest::newRow("dot components") << QStringLiteral("/roms/./x/../Game") << false;
  QTest::newRow("subfolder per item") << QStringLiteral("/roms") << true;
}

void TestDatAuditFix::applySortedCopyIntoOwnFolderOnlyRenames() {
  // The sorted folder is the file's own folder, so the rename already produces
  // the file the copy would: copying first would leave the misnamed file beside
  // it and block the rename.
  QFETCH(QString, sortedFolder);
  QFETCH(bool, perItemSubfolder);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("roms/Game")));
  const QString from =
      makeFile(dir, QStringLiteral("roms/Game/misnamed.bin"), QByteArrayLiteral("data"));
  QVERIFY(!from.isEmpty());

  AuditRow r = row(Status::WrongName, from, QStringLiteral("Canonical.bin"));
  r.gameName = QStringLiteral("Game");
  const FixPlan plan =
      DatAudit::computeFixPlan({r}, renameAndSort(dir.path() + sortedFolder, perItemSubfolder));
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Rename);

  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QVERIFY2(res.errors.isEmpty(), qPrintable(res.errors.join(QStringLiteral("; "))));
  QCOMPARE(res.applied, 1);
  QCOMPARE(filesBelow(dir), QStringList{QStringLiteral("roms/Game/Canonical.bin")});

  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  QCOMPARE(filesBelow(dir), QStringList{QStringLiteral("roms/Game/misnamed.bin")});
}

void TestDatAuditFix::applySortedCopyThroughLinkToOwnFolderOnlyRenames_data() {
  QTest::addColumn<QString>("expectedName");

  QTest::newRow("plain name") << QStringLiteral("Canonical.bin");
  // The DAT names a subfolder that does not exist yet.
  QTest::newRow("name with a new subfolder") << QStringLiteral("disc/Canonical.bin");
}

void TestDatAuditFix::applySortedCopyThroughLinkToOwnFolderOnlyRenames() {
#ifndef Q_OS_UNIX
  QSKIP("needs a symbolic link to a folder");
#else
  // Same case, but the sorted folder reaches the file's own folder through a
  // link: the plan cannot see that (it reads no disk), applying it must.
  QFETCH(QString, expectedName);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("roms")));
  const QString link = dir.filePath(QStringLiteral("link"));
  QVERIFY(QFile::link(dir.filePath(QStringLiteral("roms")), link));
  const QString from =
      makeFile(dir, QStringLiteral("roms/misnamed.bin"), QByteArrayLiteral("data"));
  QVERIFY(!from.isEmpty());

  const FixPlan plan = DatAudit::computeFixPlan({row(Status::WrongName, from, expectedName)},
                                                renameAndSort(link, false));
  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QCOMPARE(res.applied, 1);
  QCOMPARE(res.skipped, 1); // the copy
  QCOMPARE(res.failed, 0);
  QCOMPARE(filesBelow(dir), QStringList{QStringLiteral("roms/") + expectedName});

  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  QCOMPARE(filesBelow(dir), QStringList{QStringLiteral("roms/misnamed.bin")});
#endif
}

void TestDatAuditFix::applySortedCopyIntoFolderNamedLikeTheFileOnlyRenames_data() {
  QTest::addColumn<bool>("throughLink");

  QTest::newRow("own folder") << false;
#ifdef Q_OS_UNIX
  QTest::newRow("link to the own folder") << true;
#endif
}

void TestDatAuditFix::applySortedCopyIntoFolderNamedLikeTheFileOnlyRenames() {
  // A ROM without extension, named like its game: sorted into a subfolder per
  // item of its own folder, the copy needs a folder where the rename puts the
  // file. Only one of them can exist, and the rename wins.
  QFETCH(bool, throughLink);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString roms = dir.filePath(QStringLiteral("roms"));
  QVERIFY(QDir().mkpath(roms));
  const QString link = dir.filePath(QStringLiteral("link"));
  if (throughLink) {
    QVERIFY(QFile::link(roms, link));
  }
  const QString from = makeFile(dir, QStringLiteral("roms/misnamed"), QByteArrayLiteral("data"));
  QVERIFY(!from.isEmpty());

  AuditRow r = row(Status::WrongName, from, QStringLiteral("Game"));
  r.gameName = QStringLiteral("Game");
  const FixPlan plan =
      DatAudit::computeFixPlan({r}, renameAndSort(throughLink ? link : roms, true));
  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QCOMPARE(res.applied, 1);
  QCOMPARE(res.skipped, throughLink ? 1 : 0);
  QCOMPARE(res.failed, 0);
  QCOMPARE(filesBelow(dir), QStringList{QStringLiteral("roms/Game")});

  QCOMPARE(DatAudit::applyUndo(res.undo), 1);
  QCOMPARE(filesBelow(dir), QStringList{QStringLiteral("roms/misnamed")});
}

void TestDatAuditFix::applySortedCopyWhenRenameTargetExists() {
  // Another file already has the canonical name, so the rename is skipped. The
  // copy still works, and it holds the audited file, not the one in the way.
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString from = makeFile(dir, QStringLiteral("misnamed.bin"), QByteArrayLiteral("good"));
  const QString inTheWay =
      makeFile(dir, QStringLiteral("Canonical.bin"), QByteArrayLiteral("other"));

  const FixPlan plan =
      DatAudit::computeFixPlan({row(Status::WrongName, from, QStringLiteral("Canonical.bin"))},
                               renameAndSort(dir.filePath(QStringLiteral("sorted")), false));
  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QCOMPARE(res.applied, 1);
  QCOMPARE(res.skipped, 1);
  QCOMPARE(res.failed, 0);
  QCOMPARE(readFile(dir.filePath(QStringLiteral("sorted/Canonical.bin"))),
           QByteArrayLiteral("good"));
  QCOMPARE(readFile(from), QByteArrayLiteral("good"));
  QCOMPARE(readFile(inTheWay), QByteArrayLiteral("other"));
}

void TestDatAuditFix::applyRenameWhenSortedCopyCannotBeMade_data() {
  QTest::addColumn<QString>("existing"); // a file already there, below the temp dir
  QTest::addColumn<int>("skipped");
  QTest::addColumn<int>("failed");

  QTest::newRow("copy exists") << QStringLiteral("sorted/Canonical.bin") << 1 << 0;
  QTest::newRow("sorted folder is a file") << QStringLiteral("sorted") << 0 << 1;
}

void TestDatAuditFix::applyRenameWhenSortedCopyCannotBeMade() {
  // The copy runs first, but the rename does not depend on it.
  QFETCH(QString, existing);
  QFETCH(int, skipped);
  QFETCH(int, failed);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString from = makeFile(dir, QStringLiteral("misnamed.bin"), QByteArrayLiteral("good"));
  QVERIFY(QFileInfo(dir.filePath(existing)).dir().mkpath(QStringLiteral(".")));
  QVERIFY(!makeFile(dir, existing, QByteArrayLiteral("other")).isEmpty());

  const FixPlan plan =
      DatAudit::computeFixPlan({row(Status::WrongName, from, QStringLiteral("Canonical.bin"))},
                               renameAndSort(dir.filePath(QStringLiteral("sorted")), false));
  auto res = DatAudit::applyFixPlan(plan, /*dryRun=*/false);
  QCOMPARE(res.applied, 1);
  QCOMPARE(res.skipped, skipped);
  QCOMPARE(res.failed, failed);
  QVERIFY(!QFileInfo::exists(from));
  QCOMPARE(readFile(dir.filePath(QStringLiteral("Canonical.bin"))), QByteArrayLiteral("good"));
  QCOMPARE(readFile(dir.filePath(existing)), QByteArrayLiteral("other"));
}

void TestDatAuditFix::planSortedCopyWithoutARenameIsUnchanged() {
  // Rows that get no rename keep their copy, also when it lands in the file's
  // own folder: a Have row, a WrongName row already at the canonical path, and a
  // WrongName row with the rename option off.
  const QList<AuditRow> rows{
      row(Status::Have, QStringLiteral("/roms/a.bin"), QStringLiteral("a.bin")),
      row(Status::WrongName, QStringLiteral("/roms/b.bin"), QStringLiteral("b.bin"))};
  FixPlan plan = DatAudit::computeFixPlan(rows, renameAndSort(QStringLiteral("/roms"), false));
  QCOMPARE(plan.actions.size(), 2);
  QCOMPARE(plan.actions.at(0).kind, FixActionKind::Relocate);
  QCOMPARE(plan.actions.at(0).toPath, QStringLiteral("/roms/a.bin"));
  QCOMPARE(plan.actions.at(1).kind, FixActionKind::Relocate);
  QCOMPARE(plan.actions.at(1).toPath, QStringLiteral("/roms/b.bin"));

  FixSettings copyOnly = renameAndSort(QStringLiteral("/roms"), false);
  copyOnly.rename = false;
  plan = DatAudit::computeFixPlan(
      {row(Status::WrongName, QStringLiteral("/roms/old.bin"), QStringLiteral("c.bin"))}, copyOnly);
  QCOMPARE(plan.actions.size(), 1);
  QCOMPARE(plan.actions.first().kind, FixActionKind::Relocate);
  QCOMPARE(plan.actions.first().toPath, QStringLiteral("/roms/c.bin"));
}

QTEST_MAIN(TestDatAuditFix)
#include "test_datauditfix.moc"
