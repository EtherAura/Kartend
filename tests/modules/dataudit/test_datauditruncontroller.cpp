// Real-engine test for DatAuditRunController (Kartend-ahf3d stage 3). The
// off-thread audit-run orchestration was extracted off DatAuditDialog into a
// QObject that owns the QFutureWatcher + cancel flag and the worker that opens
// the hash-cache DB. This drives a real audit (real DAT, real scan dir, real
// hash-cache media.db under a per-test sandbox) and asserts the finished()
// signal delivers the engine's output back on the caller's thread — the
// threading + signal contract that was previously untestable because it was
// welded to the dialog. The audit engine's row taxonomy is covered separately by
// test_datauditrunner. No DB mocking.

#include <QDir>
#include <QFile>
#include <QSqlDatabase>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "../../support/testsandbox.h"
#include "databaseschema.h"
#include "datauditprofile.h" // DatAuditProfile::insert / load / loadProfileResultRows
#include "datauditruncontroller.h"
#include "datauditrunner.h" // DatAudit::AuditOutput

namespace {

constexpr const char *kLogiqxDat = R"xml(<?xml version="1.0"?>
<datafile>
  <header><name>Test</name></header>
  <game name="Alpha">
    <rom name="Alpha.bin" size="5" crc="deadbeef"
         md5="11111111111111111111111111111111"
         sha1="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"/>
  </game>
</datafile>)xml";

// Two games that each list a prom.bin with different content. Alpha's other ROM
// carries the real hashes of "hello", so a scan folder can satisfy it.
constexpr const char *kSharedRomNameDat = R"xml(<?xml version="1.0"?>
<datafile>
  <header><name>Shared</name></header>
  <game name="Alpha">
    <rom name="alpha.bin" size="5" crc="3610a686"
         md5="5d41402abc4b2a76b9719d911017c592"
         sha1="aaf4c61ddcc5e8a2dabede0f3b482cd9aea9434d"/>
    <rom name="prom.bin" size="32" crc="aaaaaaa1"
         md5="a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1"
         sha1="a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1"/>
  </game>
  <game name="Beta">
    <rom name="prom.bin" size="32" crc="bbbbbbb1"
         md5="b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1"
         sha1="b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1"/>
  </game>
</datafile>)xml";

// The same game and ROM name as kLogiqxDat, with other content: a second DAT of
// the same profile.
constexpr const char *kOtherSourceDat = R"xml(<?xml version="1.0"?>
<datafile>
  <header><name>Other</name></header>
  <game name="Alpha">
    <rom name="Alpha.bin" size="32" crc="ccccccc1"
         md5="c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1"
         sha1="c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1"/>
  </game>
</datafile>)xml";

// "Set 1" + "11.bin" and "Set 11" + "1.bin" read the same once joined without a
// separator, and one game name holds a line break.
constexpr const char *kLookalikeNamesDat = R"xml(<?xml version="1.0"?>
<datafile>
  <header><name>Lookalike</name></header>
  <game name="Set 1">
    <rom name="11.bin" size="32" crc="ddddddd1"
         md5="d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1"
         sha1="d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1"/>
  </game>
  <game name="Set 11">
    <rom name="1.bin" size="32" crc="ddddddd2"
         md5="d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2"
         sha1="d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2"/>
  </game>
  <game name="Set&#10;11">
    <rom name="1.bin" size="32" crc="ddddddd3"
         md5="d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3"
         sha1="d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3"/>
  </game>
</datafile>)xml";

// A clone set whose own ROM carries the real hashes of "hello". A non-merged
// audit expects the parent's ROM in the clone's folder too.
constexpr const char *kCloneDat = R"xml(<?xml version="1.0"?>
<datafile>
  <header><name>Clones</name></header>
  <game name="Parent">
    <rom name="prom.bin" size="32" crc="eeeeeee1"
         md5="e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1"
         sha1="e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1"/>
  </game>
  <game name="Clone" cloneof="Parent">
    <rom name="clone.bin" size="5" crc="3610a686"
         md5="5d41402abc4b2a76b9719d911017c592"
         sha1="aaf4c61ddcc5e8a2dabede0f3b482cd9aea9434d"/>
  </game>
</datafile>)xml";

constexpr int kMissing = static_cast<int>(DatAudit::Status::Missing);
constexpr int kHave = static_cast<int>(DatAudit::Status::Have);

QString appDataDir() {
  return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

bool writeFile(const QString &path, const QByteArray &content) {
  QFile f(path);
  return f.open(QIODevice::WriteOnly) && f.write(content) == content.size();
}

/// Runs `fn` on its own connection to the sandboxed app database.
template <typename Fn> bool withAppDb(const QString &conn, Fn fn) {
  bool ok = false;
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    ok = DatabaseSchema::openConnection(db, appDataDir()) && fn(db);
    db.close();
  }
  QSqlDatabase::removeDatabase(conn);
  return ok;
}

/// One finished audit of a saved profile: the output the live view got and the
/// rows the worker saved.
struct SavedAudit {
  qint64 profileId = -1;
  DatAudit::AuditOutput live;
  QList<DatAuditProfile::ResultRow> rows;

  [[nodiscard]] QList<DatAuditProfile::ResultRow> missingRows() const {
    QList<DatAuditProfile::ResultRow> out;
    for (const DatAuditProfile::ResultRow &r : rows) {
      if (r.status == kMissing) {
        out.append(r);
      }
    }
    return out;
  }
};

/// Creates a profile, audits `datPaths` against `scanDir` through the
/// controller and reads the saved snapshot back.
bool runSavedAudit(const QStringList &datPaths, const QString &scanDir, SavedAudit &out,
                   DatAudit::MergeMode mergeMode = DatAudit::MergeMode::Split) {
  const bool created =
      withAppDb(QStringLiteral("setup_datauditrun_saved"), [&out](QSqlDatabase &db) {
        DatabaseSchema::applyConnectionPragmas(db);
        DatabaseSchema::createTables(db);
        DatAuditProfile::Profile p;
        p.name = QStringLiteral("saved-audit");
        const auto inserted = DatAuditProfile::insert(db, p);
        if (inserted.isOk()) {
          out.profileId = inserted.value();
        }
        return inserted.isOk();
      });
  if (!created) {
    return false;
  }

  DatAuditRunController ctrl;
  bool done = false;
  bool persisted = false;
  QObject::connect(&ctrl, &DatAuditRunController::snapshotPersisted, &ctrl,
                   [&persisted](qint64, qint64) { persisted = true; });
  QObject::connect(&ctrl, &DatAuditRunController::finished, &ctrl,
                   [&out, &done](const DatAudit::AuditOutput &o) {
                     out.live = o;
                     done = true;
                   });
  DatAuditRunController::Request req;
  req.datPaths = datPaths;
  req.scanRoots = {scanDir};
  req.mergeMode = mergeMode;
  req.persistProfileId = out.profileId;
  ctrl.start(req);
  if (!QTest::qWaitFor([&done]() { return done; }, 15000) || !persisted) {
    return false;
  }

  return withAppDb(QStringLiteral("read_datauditrun_saved"), [&out](QSqlDatabase &db) {
    const auto loaded = DatAuditProfile::loadProfileResultRows(db, out.profileId);
    if (loaded.isOk()) {
      out.rows = loaded.value();
    }
    return loaded.isOk();
  });
}

/// Rows of `game` with `status` in one source's per-game rollup, which the audit
/// browser's game list is built from; -1 when the rollup cannot be read.
int rollupCount(const SavedAudit &audit, const QString &source, const QString &game, int status) {
  int count = 0;
  const bool ok = withAppDb(QStringLiteral("rollup_datauditrun_saved"), [&](QSqlDatabase &db) {
    const auto rollups = DatAuditProfile::loadGameRollups(db, audit.profileId, source);
    if (!rollups.isOk()) {
      return false;
    }
    for (const DatAuditProfile::GameRollupRow &r : rollups.value()) {
      if (r.gameName == game && r.status == status) {
        count += r.count;
      }
    }
    return true;
  });
  return ok ? count : -1;
}

} // namespace

class TestDatAuditRunController : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void cleanup();

  void startRunsOffThreadAndDeliversFinished();
  void persistsSnapshotOnWorkerBeforeFinished();
  void savesMissingRomSharedByTwoGames();
  void savesMissingRomSharedByTwoSources();
  void savesMissingRomsWithLookalikeNames();
  void savesMissingParentRomForParentAndClone();

private:
  static QString writeDat(const QTemporaryDir &dir);
};

void TestDatAuditRunController::initTestCase() {
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-datauditruncontroller"));
}

void TestDatAuditRunController::cleanup() {
  QFile::remove(appDataDir() + QStringLiteral("/media.db"));
  QFile::remove(appDataDir() + QStringLiteral("/media.db-wal"));
  QFile::remove(appDataDir() + QStringLiteral("/media.db-shm"));
}

QString TestDatAuditRunController::writeDat(const QTemporaryDir &dir) {
  const QString path = dir.filePath(QStringLiteral("test.dat"));
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) {
    return {};
  }
  f.write(kLogiqxDat);
  return path;
}

void TestDatAuditRunController::startRunsOffThreadAndDeliversFinished() {
  // Build the hash-cache media.db schema so the worker's optional cache
  // connection opens against a real DB (the run still works without it, but this
  // exercises the production path).
  const QString conn = QStringLiteral("setup_datauditruncontroller");
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    QVERIFY(DatabaseSchema::openConnection(db, appDataDir()));
    DatabaseSchema::applyConnectionPragmas(db);
    DatabaseSchema::createTables(db);
    db.close();
  }
  QSqlDatabase::removeDatabase(conn);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString datPath = writeDat(dir);
  QVERIFY(!datPath.isEmpty());
  const QString scanDir = dir.filePath(QStringLiteral("roms"));
  QVERIFY(QDir().mkpath(scanDir));

  DatAuditRunController ctrl;
  DatAudit::AuditOutput captured;
  bool done = false;
  connect(&ctrl, &DatAuditRunController::finished, &ctrl,
          [&captured, &done](const DatAudit::AuditOutput &o) {
            captured = o;
            done = true;
          });

  DatAuditRunController::Request req;
  req.datPaths = {datPath};
  req.scanRoots = {scanDir};
  ctrl.start(req);

  // finished() is delivered via the QFutureWatcher on this (event-loop) thread;
  // QTRY spins the loop until the worker returns.
  QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
  QVERIFY(!ctrl.isRunning());
  QVERIFY(!captured.cancelled);
  // The DAT is valid XML, so the catalogue built without a load failure — i.e.
  // the worker really processed the injected inputs and handed the result back.
  QVERIFY(captured.failedDats.isEmpty());
}

void TestDatAuditRunController::persistsSnapshotOnWorkerBeforeFinished() {
  // Kartend-h7xnr.5: the result snapshot for a saved profile is written by the
  // WORKER (on its own app-DB connection), and snapshotPersisted is delivered
  // strictly before finished() with the rows already queryable — the ordering
  // contract the audit page's view-only finish handler now relies on.
  const QString conn = QStringLiteral("setup_datauditrun_persist");
  qint64 profileId = -1;
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    QVERIFY(DatabaseSchema::openConnection(db, appDataDir()));
    DatabaseSchema::applyConnectionPragmas(db);
    DatabaseSchema::createTables(db);
    DatAuditProfile::Profile p;
    p.name = QStringLiteral("persist-test");
    const auto inserted = DatAuditProfile::insert(db, p);
    QVERIFY(inserted.isOk());
    profileId = inserted.value();
    db.close();
  }
  QSqlDatabase::removeDatabase(conn);
  QVERIFY(profileId >= 0);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString datPath = writeDat(dir);
  QVERIFY(!datPath.isEmpty());
  const QString scanDir = dir.filePath(QStringLiteral("roms"));
  QVERIFY(QDir().mkpath(scanDir));

  DatAuditRunController ctrl;
  bool done = false;
  bool persistedSeen = false;
  bool persistedBeforeFinished = false;
  qint64 signalledProfileId = -1;
  qint64 stampedMs = 0;
  QList<DatAuditProfile::ResultRow> rowsAtSignal;
  connect(&ctrl, &DatAuditRunController::snapshotPersisted, &ctrl, [&](qint64 id, qint64 whenMs) {
    persistedSeen = true;
    persistedBeforeFinished = !done;
    signalledProfileId = id;
    stampedMs = whenMs;
    // The signal's contract: the snapshot is committed, so the rows
    // must be queryable the moment it is delivered.
    const QString readConn = QStringLiteral("read_datauditrun_persist");
    {
      QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), readConn);
      if (DatabaseSchema::openConnection(db, appDataDir())) {
        if (auto r = DatAuditProfile::loadProfileResultRows(db, id); r.isOk()) {
          rowsAtSignal = r.value();
        }
      }
      db.close();
    }
    QSqlDatabase::removeDatabase(readConn);
  });
  connect(&ctrl, &DatAuditRunController::finished, &ctrl,
          [&done](const DatAudit::AuditOutput &) { done = true; });

  DatAuditRunController::Request req;
  req.datPaths = {datPath};
  req.scanRoots = {scanDir};
  req.persistProfileId = profileId;
  ctrl.start(req);

  QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
  QVERIFY(persistedSeen);
  QVERIFY(persistedBeforeFinished);
  QCOMPARE(signalledProfileId, profileId);
  QVERIFY(stampedMs > 0);
  // Empty scan dir + one-ROM DAT: exactly one entry-only (Missing) row.
  QCOMPARE(rowsAtSignal.size(), 1);
  QVERIFY(rowsAtSignal.first().entryKey.startsWith(QStringLiteral("entry:")));
  QVERIFY(rowsAtSignal.first().filePath.isEmpty());

  // The last-scan stamp landed in the same worker-side persist.
  const QString verifyConn = QStringLiteral("verify_datauditrun_persist");
  qint64 lastScanAtMs = 0;
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), verifyConn);
    QVERIFY(DatabaseSchema::openConnection(db, appDataDir()));
    const auto loaded = DatAuditProfile::load(db, profileId);
    QVERIFY(loaded.isOk() && loaded.value().has_value());
    lastScanAtMs = loaded.value()->lastScanAtMs;
    db.close();
  }
  QSqlDatabase::removeDatabase(verifyConn);
  QCOMPARE(lastScanAtMs, stampedMs);
}

void TestDatAuditRunController::savesMissingRomSharedByTwoGames() {
  // Kartend-l285d: Alpha has one ROM present and misses prom.bin, Beta misses
  // its own prom.bin. Both gaps must reach the snapshot, or the game that lost
  // its row reads as complete.
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString datPath = dir.filePath(QStringLiteral("shared.dat"));
  QVERIFY(writeFile(datPath, kSharedRomNameDat));
  const QString scanDir = dir.filePath(QStringLiteral("roms"));
  QVERIFY(QDir().mkpath(scanDir));
  const QString presentPath = scanDir + QStringLiteral("/alpha.bin");
  QVERIFY(writeFile(presentPath, "hello"));

  SavedAudit audit;
  QVERIFY(runSavedAudit({datPath}, scanDir, audit));
  QCOMPARE(audit.live.summary.have, 1);
  QCOMPARE(audit.live.summary.missing, 2);

  QCOMPARE(audit.missingRows().size(), audit.live.summary.missing);
  const QString source = QStringLiteral("shared.dat");
  QCOMPARE(rollupCount(audit, source, QStringLiteral("Alpha"), kHave), 1);
  QCOMPARE(rollupCount(audit, source, QStringLiteral("Alpha"), kMissing), 1);
  QCOMPARE(rollupCount(audit, source, QStringLiteral("Beta"), kMissing), 1);

  // Keys keep their prefixes; a file-backed row is still keyed by its path alone.
  for (const DatAuditProfile::ResultRow &r : audit.rows) {
    if (r.status == kMissing) {
      QVERIFY(r.entryKey.startsWith(QStringLiteral("entry:")));
      QCOMPARE(r.detail, QStringLiteral("prom.bin"));
    } else {
      QCOMPARE(r.entryKey, QStringLiteral("file:") + presentPath);
    }
  }
}

void TestDatAuditRunController::savesMissingRomSharedByTwoSources() {
  // Kartend-l285d: the same game and ROM name in two DATs of one profile. Only
  // the source tells the two gaps apart.
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString firstDat = writeDat(dir); // test.dat
  QVERIFY(!firstDat.isEmpty());
  const QString secondDat = dir.filePath(QStringLiteral("other.dat"));
  QVERIFY(writeFile(secondDat, kOtherSourceDat));
  const QString scanDir = dir.filePath(QStringLiteral("roms"));
  QVERIFY(QDir().mkpath(scanDir));

  SavedAudit audit;
  QVERIFY(runSavedAudit({firstDat, secondDat}, scanDir, audit));
  QCOMPARE(audit.live.summary.missing, 2);

  QCOMPARE(audit.missingRows().size(), audit.live.summary.missing);
  const QString alpha = QStringLiteral("Alpha");
  QCOMPARE(rollupCount(audit, QStringLiteral("test.dat"), alpha, kMissing), 1);
  QCOMPARE(rollupCount(audit, QStringLiteral("other.dat"), alpha, kMissing), 1);
}

void TestDatAuditRunController::savesMissingRomsWithLookalikeNames() {
  // Kartend-l285d: names that only a separator keeps apart, and a line break
  // inside a name, still get a row each.
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString datPath = dir.filePath(QStringLiteral("lookalike.dat"));
  QVERIFY(writeFile(datPath, kLookalikeNamesDat));
  const QString scanDir = dir.filePath(QStringLiteral("roms"));
  QVERIFY(QDir().mkpath(scanDir));

  SavedAudit audit;
  QVERIFY(runSavedAudit({datPath}, scanDir, audit));
  QCOMPARE(audit.live.summary.missing, 3);
  QCOMPARE(audit.missingRows().size(), audit.live.summary.missing);
}

void TestDatAuditRunController::savesMissingParentRomForParentAndClone() {
  // Kartend-l285d: a non-merged audit reports the parent's missing ROM once for
  // the parent and once for the clone that should hold its own copy. The two
  // rows differ in the game only.
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString datPath = dir.filePath(QStringLiteral("clones.dat"));
  QVERIFY(writeFile(datPath, kCloneDat));
  const QString scanDir = dir.filePath(QStringLiteral("roms"));
  QVERIFY(QDir().mkpath(scanDir + QStringLiteral("/Clone")));
  QVERIFY(writeFile(scanDir + QStringLiteral("/Clone/clone.bin"), "hello"));

  SavedAudit audit;
  QVERIFY(runSavedAudit({datPath}, scanDir, audit, DatAudit::MergeMode::NonMerged));
  QCOMPARE(audit.live.summary.missing, 2);
  QCOMPARE(audit.missingRows().size(), audit.live.summary.missing);
  const QString source = QStringLiteral("clones.dat");
  QCOMPARE(rollupCount(audit, source, QStringLiteral("Parent"), kMissing), 1);
  QCOMPARE(rollupCount(audit, source, QStringLiteral("Clone"), kMissing), 1);
}

QTEST_MAIN(TestDatAuditRunController)
#include "test_datauditruncontroller.moc"
