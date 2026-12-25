/**
 * @file test_databasemanager.cpp
 * @brief Lifecycle and threading-safety tests for DatabaseManager.
 *
 * The destructor is the most crash-relevant surface (worker-thread shutdown,
 * intentionally-leaked threads when wait() times out, SQLite connection
 * cleanup). These tests exercise construct -> destruct paths under the same
 * QStandardPaths-test-mode setup the rest of the suite uses, and validate the
 * thread-safe path-resolution helpers that may be called from any thread.
 */

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "../../support/testsandbox.h"
#include "applicationcontext.h"
#include "batchsizes.h"
#include "collection/collectioncontext.h"
#include "collection/typehelpers.h"
#include "databasemanager.h"
#include "itemartwork.h"
#include "pathutils.h"
#include "sessionmanager.h"
#include "smartfilter.h"
#include "smartplaylistevaluator.h"

namespace {
/// Builds a minimal ApplicationContext for tests — only sessionManager is
/// populated since DatabaseManager is the only consumer of ctx in the
/// tested surface. Returned by value; tests pass its address to the ctor.
ApplicationContext makeCtxWithSession(SessionManager *session) {
  ApplicationContext ctx;
  ctx.managers.sessionManager = session;
  return ctx;
}
} // namespace

class TestDatabaseManager : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void cleanup();

  // Lifecycle ---------------------------------------------------------------
  void testConstructDestruct_doesNotCrash();
  void testRepeatedConstructDestruct_doesNotLeakConnection();
  void testDestructAfterInitDatabase_closesConnectionCleanly();
  void testDestructDuringActiveScan_returnsWithinBoundedTime();

  // Path resolution (thread-safe, no DB needed) -----------------------------
  void testResolveFilePath_absolutePathPassthrough();
  void testResolveRelativeFilePath_emptyMapReturnsEmpty();
  void testResolveRelativeFilePath_resolvesViaMap();

  // Collection-uuid reconcile -----------------------------------------------
  void testMainConnectionUsesWalAndNormalSync();
  void testMigrateCollectionUuid_movesItemAndCollectionRows();
  void testMigrateCollectionUuid_mergesConflictsAndChildTables();
  void testMigrateCollectionUuid_smartFilters_data();
  void testMigrateCollectionUuid_smartFilters();
  void testMigrateCollectionUuid_smartFilterFailure_data();
  void testMigrateCollectionUuid_smartFilterFailure();
  void testPurgeOrphanCollectionData_dropsRowsNotInLiveSet();
  void testPurgeOrphanCollectionData_largeLiveSetUsesTempTable();

  // Worker-write contention (Kartend-cbtml) ----------------------------------
  void testRecordItemLaunch_survivesHeldWriteLock();
  void testRecordItemLaunch_survivesWriteLockOutlastingInlineLadder();
  void testRecordItemLaunch_deferredWriteKeepsItsLaunchTimeOrder();
  void testTrackedLaunchWrites_surviveCursorPinnedByItemCount();

  // Sidebar size aggregate (Kartend-6i10t) ----------------------------------
  void testSumCollectionFileSizesRecursive_addsDescendants();

  // Manual artwork links write through to items.artwork_path (Kartend-jkty9) --
  void testSaveItemArtwork_writesCoverPathThroughImmediately();
  void testSaveItemArtwork_staleLinkLeavesArtworkPathUntouched();
  void testSaveItemArtwork_galleryOnlyTypeLeavesArtworkPathUntouched();
  void testRemoveItemArtwork_retractsTheLinkItHadWrittenThrough();
  void testRemoveItemArtwork_keepsAnAutoDiscoveredCover();
  void testLoadItemArtwork_reflectsSaveAndRemoveAfterCaching();

private:
  std::unique_ptr<SessionManager> m_session;
};

void TestDatabaseManager::initTestCase() {
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-databasemanager"));
}

void TestDatabaseManager::cleanup() {
  // Clear any test artifacts left by a previous case.
  m_session.reset();
}

// ─────────────────────────────────────────────────────────────────────────────
// Lifecycle
// ─────────────────────────────────────────────────────────────────────────────

void TestDatabaseManager::testConstructDestruct_doesNotCrash() {
  // Bare construction spins up two QThread workers and opens a SQLite
  // connection. Destruction must cancel any in-flight scans, quit the
  // workers, and tear the connection down without leaving the connection
  // pool dirty.
  m_session = std::make_unique<SessionManager>();
  {
    auto appCtx = makeCtxWithSession(m_session.get());
    DatabaseManager db(&appCtx);
    Q_UNUSED(db);
  }
  // If we get here, the destructor returned within its bounded wait without
  // crashing or qFataling on a still-running QThread.
  QVERIFY(true);
}

void TestDatabaseManager::testRepeatedConstructDestruct_doesNotLeakConnection() {
  // The destructor calls QSqlDatabase::removeDatabase(connectionName).
  // Repeated construct/destruct cycles must not accumulate stale entries
  // in the connection pool. Connection names are suffixed per-instance, so
  // the leak check captures each manager's name before destruct and
  // verifies it's been removed from the registry afterwards.
  m_session = std::make_unique<SessionManager>();

  QStringList connNames;
  for (int i = 0; i < 3; ++i) {
    auto appCtx = makeCtxWithSession(m_session.get());
    DatabaseManager db(&appCtx);
    connNames.append(db.connectionName());
  }

  for (const QString &connName : connNames) {
    QVERIFY2(!QSqlDatabase::contains(connName),
             qPrintable(QStringLiteral("DatabaseManager destructor leaked the "
                                       "SQL connection registration: %1")
                            .arg(connName)));
  }
}

void TestDatabaseManager::testDestructAfterInitDatabase_closesConnectionCleanly() {
  m_session = std::make_unique<SessionManager>();
  QString connName;
  {
    auto appCtx = makeCtxWithSession(m_session.get());
    DatabaseManager db(&appCtx);
    connName = db.connectionName();
    // Constructor already calls initDatabase(); calling it again exercises
    // the close+reopen path.
    db.initDatabase();
    QVERIFY2(QSqlDatabase::contains(connName),
             "initDatabase() did not register the SQL connection");
  }
  QVERIFY2(!QSqlDatabase::contains(connName),
           "Destructor did not remove the SQL connection after a re-init");
}

void TestDatabaseManager::testDestructDuringActiveScan_returnsWithinBoundedTime() {
  // Kicks off a scan against a populated media directory, then destructs
  // mid-flight. The destructor calls requestCancelScan() on both worker and
  // scan QueryManagers, then quits and joins each QThread in turn against one
  // SHARED TOTAL_THREAD_JOIN_BUDGET_MS=4000ms pool, falling through to an
  // intentional thread-leak rather than qFatal-on-running-QThread if the pool
  // runs out. Either branch must return within a reasonable wall-clock bound.
  //
  // The pool is shared rather than per-thread precisely so this bound holds:
  // a per-thread second chance would let two slow joins stack (Kartend-c5byx).
  m_session = std::make_unique<SessionManager>();

  // Build a media directory large enough that a scan does meaningful work.
  QTemporaryDir mediaDir;
  QVERIFY2(mediaDir.isValid(), "Failed to create temporary media directory");
  const QDir dir(mediaDir.path());
  constexpr int fileCount = 1500;
  for (int i = 0; i < fileCount; ++i) {
    const QString fileName = QStringLiteral("file_%1.bin").arg(i, 6, 10, QChar('0'));
    QFile f(dir.filePath(fileName));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
    f.close();
  }

  CollectionConfig collection;
  collection.name = QStringLiteral("DestructDuringScan");
  collection.mediaDirectory = mediaDir.path();
  collection.folderBrowsing.includeContentSubfolders = false;
  collection.extensions = {QStringLiteral("bin")};

  QList<CollectionConfig> allCollections;
  allCollections.append(collection);

  CollectionContext ctx;
  ctx.currentIndex = 0;
  ctx.config = collection;

  auto dbCtx = makeCtxWithSession(m_session.get());
  auto *db = new DatabaseManager(&dbCtx);
  const QString connName = db->connectionName();
  // Trigger a scan via the public API; this dispatches to the worker thread
  // through queued connections.
  db->fetchItemCount(ctx, allCollections, QString());

  // Yield once so the queued request has a chance to land on the worker
  // thread before we tear DatabaseManager down. We deliberately do *not*
  // wait for completion — the goal is to destruct mid-scan.
  QCoreApplication::processEvents();

  // Destruction must return within the shared 4000ms join pool, plus the
  // pre-join flush wait and connection teardown slack. 6000ms is generous on
  // slow CI. The pool being shared is what keeps this ceiling flat no matter
  // how the time splits between the two threads.
  QElapsedTimer timer;
  timer.start();
  delete db;
  const qint64 elapsedMs = timer.elapsed();

  QVERIFY2(elapsedMs < 6000,
           qPrintable(QStringLiteral("DatabaseManager destructor took %1 ms during active "
                                     "scan — bounded-wait fallback may be regressing")
                          .arg(elapsedMs)));

  // The connection must be cleaned up regardless of whether the worker
  // threads were waited or leaked.
  QVERIFY2(!QSqlDatabase::contains(connName),
           "DatabaseManager destructor did not remove the SQL connection "
           "after a mid-scan teardown");
}

// ─────────────────────────────────────────────────────────────────────────────
// Path resolution (thread-safe helpers)
// ─────────────────────────────────────────────────────────────────────────────

void TestDatabaseManager::testResolveFilePath_absolutePathPassthrough() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);

  CollectionContext ctx;
  ctx.currentIndex = 0;

  // Absolute paths must be returned unchanged regardless of context state.
  const QString absPath = QStringLiteral("/tmp/some/absolute/file.bin");
  QCOMPARE(db.resolveFilePath(absPath, ctx), absPath);
}

void TestDatabaseManager::testResolveRelativeFilePath_emptyMapReturnsEmpty() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);

  // No mapping available -> empty string (caller treats as "not resolvable").
  QHash<QString, QString> emptyMap;
  QCOMPARE(db.resolveRelativeFilePath(QStringLiteral("foo.bin"), emptyMap), QString());
}

void TestDatabaseManager::testResolveRelativeFilePath_resolvesViaMap() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);

  QHash<QString, QString> fileNames;
  fileNames.insert(QStringLiteral("/abs/path/to/foo.bin"), QStringLiteral("foo.bin"));
  fileNames.insert(QStringLiteral("/abs/path/to/bar.bin"), QStringLiteral("bar.bin"));

  // An exact key in the caller's map passes through unchanged.
  QCOMPARE(db.resolveRelativeFilePath(QStringLiteral("/abs/path/to/foo.bin"), fileNames),
           QStringLiteral("/abs/path/to/foo.bin"));

  // Kartend-ardm7: leaf-name / relative-path resolution now answers from the
  // FileMapCache reverse index built on items load — the per-call linear
  // suffix scan over the caller's map is gone (it made widget creation
  // O(items^2)). With no load delivered to this manager the index is empty,
  // so a leaf-name lookup misses instead of scanning. The index-backed
  // resolution contract is covered by FileMapCacheResolve
  // (test_filemapcache.cpp), which drives replaceFromItemsLoaded directly.
  QCOMPARE(db.resolveRelativeFilePath(QStringLiteral("foo.bin"), fileNames), QString());
}

// ─────────────────────────────────────────────────────────────────────────────
// Collection-uuid reconcile
// ─────────────────────────────────────────────────────────────────────────────

namespace {
/// Opens a second connection to DatabaseManager's media.db so a test
/// can seed rows and read counts back independently of the manager.
QSqlDatabase openInspector() {
  const QString dbDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  const QString dbPath = QDir(dbDir).absoluteFilePath(QStringLiteral("media.db"));
  const QString conn = QStringLiteral("test_dbmgr_reconcile_inspect");
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase::removeDatabase(conn);
  }
  QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
  db.setDatabaseName(dbPath);
  db.open();
  if (db.isOpen()) {
    // The purge/write paths now run on the DB worker thread (Kartend-dbqt5),
    // so inspector statements can overlap worker commits/checkpoints. Without
    // a busy timeout those overlaps surface as spurious instant
    // "database is locked" failures.
    QSqlQuery pragma(db);
    pragma.exec(QStringLiteral("PRAGMA busy_timeout = 5000"));
  }
  return db;
}

bool runSql(QSqlDatabase &db, const QString &sql) {
  QSqlQuery q(db);
  if (!q.exec(sql)) {
    qWarning() << "runSql failed:" << q.lastError().text() << "sql:" << sql.left(120);
    return false;
  }
  return true;
}

int scalar(QSqlDatabase &db, const QString &sql) {
  QSqlQuery q(db);
  return (q.exec(sql) && q.next()) ? q.value(0).toInt() : -1;
}

/// Text-column counterpart of scalar(), for the ISO-8601 timestamp columns.
/// Empty string on no-row/failure so callers can assert non-emptiness first.
QString scalarText(QSqlDatabase &db, const QString &sql) {
  QSqlQuery q(db);
  return (q.exec(sql) && q.next()) ? q.value(0).toString() : QString();
}
} // namespace

void TestDatabaseManager::testMainConnectionUsesWalAndNormalSync() {
  // Kartend-fkvs: the GUI-thread connection must run WAL (so it doesn't block
  // worker readers/writers more than necessary) and synchronous=NORMAL (so the
  // same media.db isn't written at two durability levels). The connection is
  // created on this (main) thread, so querying it here is thread-safe.
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);

  QSqlDatabase main = QSqlDatabase::database(db.connectionName());
  QVERIFY2(main.isValid() && main.isOpen(), "main media.db connection is not open");

  QSqlQuery jm(main);
  QVERIFY(jm.exec(QStringLiteral("PRAGMA journal_mode")) && jm.next());
  QCOMPARE(jm.value(0).toString().toLower(), QStringLiteral("wal"));

  QSqlQuery sync(main);
  QVERIFY(sync.exec(QStringLiteral("PRAGMA synchronous")) && sync.next());
  QCOMPARE(sync.value(0).toInt(), 1); // 1 == NORMAL
}

void TestDatabaseManager::testSumCollectionFileSizesRecursive_addsDescendants() {
  // Parent + subcollection each own items; the recursive sum mirrors
  // countCollectionRecursive's traversal, so a shell's Size row describes
  // the same file set as its Items row.
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QList<CollectionConfig> collections;
  CollectionConfig parent;
  parent.name = QStringLiteral("Shelf");
  parent.mediaDirectory = tmp.path() + QStringLiteral("/shelf");
  QVERIFY(QDir().mkpath(parent.mediaDirectory));
  CollectionConfig child;
  child.name = QStringLiteral("Corner");
  child.mediaDirectory = tmp.path() + QStringLiteral("/corner");
  QVERIFY(QDir().mkpath(child.mediaDirectory));
  child.parentCollectionIndex = 0;
  child.isSubcollection = true;
  collections = {parent, child};

  const QString parentUuid =
      CollectionUtils::computeCollectionUuid(parent.name, parent.mediaDirectory);
  const QString childUuid =
      CollectionUtils::computeCollectionUuid(child.name, child.mediaDirectory);

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, "
                                      "last_modified, file_size, collection_uuid) VALUES "
                                      "(1, '/m/a.bin', 'a', 'x', 1000, '%1'), "
                                      "(1, '/m/b.bin', 'b', 'x', 250, '%1'), "
                                      "(2, '/m/c.bin', 'c', 'x', 4096, '%2')")
                           .arg(parentUuid, childUuid)));

  QCOMPARE(db.sumCollectionFileSizesRecursive(0, collections), qint64(1000 + 250 + 4096));
  QCOMPARE(db.sumCollectionFileSizesRecursive(1, collections), qint64(4096));
  QCOMPARE(db.sumCollectionFileSizesRecursive(7, collections), qint64(0)); // out of range
}

void TestDatabaseManager::testMigrateCollectionUuid_movesItemAndCollectionRows() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, "DELETE FROM collections"));
  QVERIFY(runSql(insp, "INSERT INTO collections (id, name, last_scanned, uuid) "
                       "VALUES (1, 'C', 'x', 'old-uuid')"));
  QVERIFY(runSql(insp, "INSERT INTO items (collection_id, path, name, last_modified, "
                       "play_count, collection_uuid) VALUES "
                       "(1, '/m/a.bin', 'a', 'x', 7, 'old-uuid'), "
                       "(1, '/m/b.bin', 'b', 'x', 0, 'old-uuid')"));

  db.migrateCollectionUuid(QStringLiteral("old-uuid"), QStringLiteral("new-uuid"));

  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='old-uuid'"), 0);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='new-uuid'"), 2);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM collections WHERE uuid='new-uuid'"), 1);
  // Play history rides along with the migrated row.
  QCOMPARE(scalar(insp, "SELECT play_count FROM items WHERE path='/m/a.bin'"), 7);
}

void TestDatabaseManager::testMigrateCollectionUuid_mergesConflictsAndChildTables() {
  // Kartend-ndyf: a rename must re-key every collection-uuid-keyed table, merge
  // a conflicting fresh stub's usage instead of dropping it, and leave no rows
  // (or orphans) under the old uuid.
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  for (const char *t : {"items", "collections", "item_metadata", "item_artwork", "launch_history",
                        "playlist_items", "playlists", "dat_audit_profile"}) {
    QVERIFY(runSql(insp, QStringLiteral("DELETE FROM %1").arg(t)));
  }

  // id=1 is the real (renamed) collection; id=2 is the fresh row a post-rename
  // rescan created under the new uuid before the migration ran.
  QVERIFY(runSql(insp, "INSERT INTO collections (id, name, last_scanned, uuid) VALUES "
                       "(1, 'C', 'x', 'old-uuid'), (2, 'C', 'x', 'new-uuid')"));
  // Real (old-uuid) rows carrying the history/curation.
  QVERIFY(runSql(insp, "INSERT INTO items (collection_id, path, name, last_modified, play_count, "
                       "last_played, rating, collection_uuid) VALUES "
                       "(1, '/m/a.bin', 'a', 'x', 7, '2026-05-20T00:00:00Z', 5, 'old-uuid'), "
                       "(1, '/m/b.bin', 'b', 'x', 3, NULL, 0, 'old-uuid')"));
  // Fresh stub under new-uuid (distinct collection_id), same path as /m/a.bin,
  // with a small post-rename play_count that must survive the merge.
  QVERIFY(runSql(insp, "INSERT INTO items (collection_id, path, name, last_modified, play_count, "
                       "collection_uuid) VALUES (2, '/m/a.bin', 'a', 'x', 2, 'new-uuid')"));
  QVERIFY(runSql(insp, "INSERT INTO item_metadata (collection_uuid, path, updated_at) "
                       "VALUES ('old-uuid', '/m/a.bin', 'x')"));
  QVERIFY(runSql(insp, "INSERT INTO item_artwork (collection_uuid, path, artwork_type, updated_at) "
                       "VALUES ('old-uuid', '/m/a.bin', 'box', 'x')"));
  QVERIFY(runSql(insp, "INSERT INTO launch_history (collection_uuid, path, name, launched_at) "
                       "VALUES ('old-uuid', '/m/a.bin', 'a', 'x')"));
  QVERIFY(runSql(insp, "INSERT INTO playlists (id, name, parent_collection_uuid) "
                       "VALUES ('p1', 'PL', 'old-uuid')"));
  QVERIFY(runSql(insp, "INSERT INTO playlist_items (playlist_id, position, source_collection_uuid, "
                       "source_path, added_at) VALUES ('p1', 0, 'old-uuid', '/m/a.bin', 'x')"));
  // A linked DAT-audit profile must ride along too — omitting it from the
  // re-key list silently severed the link on every rename (Kartend-m6qsb.1).
  QVERIFY(runSql(insp, "INSERT INTO dat_audit_profile (name, collection_uuid) "
                       "VALUES ('Audit', 'old-uuid')"));

  db.migrateCollectionUuid(QStringLiteral("old-uuid"), QStringLiteral("new-uuid"));

  // Nothing left under the old uuid anywhere.
  for (const char *t :
       {"items", "item_metadata", "item_artwork", "launch_history", "dat_audit_profile"}) {
    QCOMPARE(
        scalar(insp,
               QStringLiteral("SELECT COUNT(*) FROM %1 WHERE collection_uuid='old-uuid'").arg(t)),
        0);
  }
  QCOMPARE(
      scalar(insp, "SELECT COUNT(*) FROM playlist_items WHERE source_collection_uuid='old-uuid'"),
      0);

  // items: exactly one /m/a.bin row under new-uuid, with the MERGED (max) usage.
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='new-uuid' "
                        "AND path='/m/a.bin'"),
           1);
  QCOMPARE(scalar(insp, "SELECT play_count FROM items WHERE collection_uuid='new-uuid' "
                        "AND path='/m/a.bin'"),
           7); // max(7, 2)
  QCOMPARE(scalar(insp, "SELECT rating FROM items WHERE collection_uuid='new-uuid' "
                        "AND path='/m/a.bin'"),
           5);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='new-uuid'"), 2);

  // Child tables rode along to the new uuid (no orphaning).
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM item_metadata WHERE collection_uuid='new-uuid'"), 1);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM item_artwork WHERE collection_uuid='new-uuid'"), 1);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM launch_history WHERE collection_uuid='new-uuid'"), 1);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM dat_audit_profile WHERE collection_uuid='new-uuid'"),
           1);
  QCOMPARE(
      scalar(insp, "SELECT COUNT(*) FROM playlist_items WHERE source_collection_uuid='new-uuid'"),
      1);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM playlists WHERE parent_collection_uuid='new-uuid'"),
           1);
  // The stub collections row was dropped and the real one re-keyed: one row.
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM collections WHERE uuid='new-uuid'"), 1);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM collections WHERE uuid='old-uuid'"), 0);
}

void TestDatabaseManager::testMigrateCollectionUuid_smartFilters_data() {
  QTest::addColumn<QString>("filter");
  QTest::addColumn<QString>("expectedFilter");
  QTest::addColumn<QStringList>("expectedItems");

  using SmartFilter::MatchMode;
  SmartFilter::Filter original;
  original.kind = SmartFilter::Kind::ByCollection;
  original.collectionUuid = "old-uuid";
  original.limit = 17;
  SmartFilter::Filter renamed = original;
  renamed.collectionUuid = "new-uuid";
  SmartFilter::Filter other = original;
  other.collectionUuid = "old-uuid-extra";
  SmartFilter::Filter title;
  title.kind = SmartFilter::Kind::ByTitleSearch;
  title.titleSearch = "Game\nold-uuid";
  title.collectionUuid = "old-uuid"; // Not a reference for this kind.
  SmartFilter::Filter recent;
  recent.kind = SmartFilter::Kind::RecentlyLaunched;
  recent.limit = 3;

  const QStringList renamedItems = {"new-uuid:/a", "new-uuid:/b", "new-uuid:/c", "new-uuid:/d"};
  const QStringList otherItems = {"old-uuid-extra:/c"};
  QTest::newRow("legacy") << SmartFilter::toJsonString(original)
                          << SmartFilter::toJsonString(renamed) << renamedItems;
  QTest::newRow("first and mirror")
      << SmartFilter::setToJsonString({MatchMode::Any, {original, title, other}})
      << SmartFilter::setToJsonString({MatchMode::Any, {renamed, title, other}})
      << (renamedItems + otherItems);
  QTest::newRow("recently launched and by collection")
      << SmartFilter::setToJsonString({MatchMode::All, {recent, original}})
      << SmartFilter::setToJsonString({MatchMode::All, {recent, renamed}})
      << QStringList{"new-uuid:/c", "new-uuid:/d"};
  for (const auto &rule : {other, title}) {
    const QString json = SmartFilter::toJsonString(rule);
    QTest::newRow(qPrintable(SmartFilter::kindToTag(rule.kind))) << json << json << otherItems;
  }
}

void TestDatabaseManager::testMigrateCollectionUuid_smartFilters() {
  QFETCH(QString, filter);
  QFETCH(QString, expectedFilter);
  QFETCH(QStringList, expectedItems);

  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isOpen());
  for (const char *t : {"items", "collections", "playlist_items", "playlists"}) {
    QVERIFY(runSql(insp, QStringLiteral("DELETE FROM %1").arg(t)));
  }
  QVERIFY(runSql(insp, "INSERT INTO collections (id, name, last_scanned, uuid) VALUES "
                       "(1, 'C', 'x', 'old-uuid'), (2, 'Other', 'x', 'old-uuid-extra')"));
  // The three most recent launches include /c in BOTH collections; /a misses the cap.
  QVERIFY(runSql(insp, "INSERT INTO items (collection_id, path, name, last_modified, "
                       "last_played, collection_uuid) VALUES "
                       "(1, '/a', 'A', 'x', '2026-01-01', 'old-uuid'), "
                       "(1, '/b', 'B', 'x', NULL, 'old-uuid'), "
                       "(1, '/c', 'C', 'x', '2026-01-04', 'old-uuid'), "
                       "(1, '/d', 'D', 'x', '2026-01-02', 'old-uuid'), "
                       "(2, '/c', 'Game\nold-uuid Extra', 'x', '2026-01-03', 'old-uuid-extra')"));

  const QString staticFilter =
      QStringLiteral(R"({"kind":"by_collection","collection_uuid":"old-uuid"})");
  const QString malformed = staticFilter.chopped(1);
  QSqlQuery insert(insp);
  QVERIFY(insert.prepare("INSERT INTO playlists (id, name, is_smart, smart_filter) VALUES "
                         "('test', 'Test', 1, ?), ('broken', 'Broken', 1, ?), "
                         "('empty', 'Empty', 1, ''), ('static', 'Static', 0, ?)"));
  insert.addBindValue(filter);
  insert.addBindValue(malformed);
  insert.addBindValue(staticFilter);
  QVERIFY2(insert.exec(), qPrintable(insert.lastError().text()));

  // Even a byte-identical UPDATE to a non-matching filter would fire this trigger.
  QSqlDatabase main = QSqlDatabase::database(db.connectionName());
  QVERIFY(runSql(main,
                 "CREATE TEMP TRIGGER guard_filters BEFORE UPDATE OF smart_filter ON playlists "
                 "WHEN OLD.id != 'test' OR OLD.smart_filter = NEW.smart_filter "
                 "BEGIN SELECT RAISE(ABORT, 'unexpected filter write'); END"));
  db.migrateCollectionUuid("old-uuid", "new-uuid");

  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='new-uuid'"), 4);
  QCOMPARE(scalarText(insp, "SELECT smart_filter FROM playlists WHERE id='broken'"), malformed);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM playlists WHERE id='empty' AND smart_filter=''"), 1);
  QCOMPARE(scalarText(insp, "SELECT smart_filter FROM playlists WHERE id='static'"), staticFilter);

  const QString stored = scalarText(insp, "SELECT smart_filter FROM playlists WHERE id='test'");
  const auto parsed = SmartFilter::setFromJsonString(stored);
  QVERIFY(parsed.isOk());
  QStringList actualItems;
  for (const auto &item : SmartPlaylistEvaluator::evaluate(insp, parsed.value())) {
    actualItems.append(item.collectionUuid + ":" + item.path);
  }
  QCOMPARE(actualItems, expectedItems);
  // Check the legacy mirror independently of the set parser, which only reads the array.
  const auto root = QJsonDocument::fromJson(stored.toUtf8()).object();
  QCOMPARE(root.value("collection_uuid").toString(), parsed.value().rules.first().collectionUuid);
  QCOMPARE(stored, expectedFilter); // Including rule order, match mode and per-rule limits.
}

void TestDatabaseManager::testMigrateCollectionUuid_smartFilterFailure_data() {
  QTest::addColumn<QStringList>("setup");
  QTest::newRow("read") << QStringList{
      "CREATE TEMP TABLE playlists (parent_collection_uuid, id, is_smart)"}; // No smart_filter.
  // The first row needs no write. SQLite raises integer overflow fetching the second.
  QTest::newRow("partial read") << QStringList{
      "CREATE TEMP VIEW playlists AS SELECT id, parent_collection_uuid, is_smart, "
      "CASE WHEN id='b' THEN abs(-9223372036854775808) ELSE '' END AS smart_filter "
      "FROM main.playlists ORDER BY id",
      "CREATE TEMP TRIGGER allow_parent_update INSTEAD OF UPDATE OF parent_collection_uuid "
      "ON playlists BEGIN SELECT 1; END"};
  // Both filters start identical. Fail the second write regardless of SELECT order.
  QTest::newRow("second write") << QStringList{
      "CREATE TEMP TRIGGER fail_filter BEFORE UPDATE OF smart_filter ON playlists "
      "WHEN (SELECT COUNT(DISTINCT smart_filter) FROM playlists) = 2 "
      "BEGIN SELECT RAISE(ABORT, 'filter write failed'); END"};
  QTest::newRow("ignored write") << QStringList{
      "CREATE TEMP TRIGGER ignore_filter BEFORE UPDATE OF smart_filter ON playlists "
      "BEGIN SELECT RAISE(IGNORE); END"};
}

void TestDatabaseManager::testMigrateCollectionUuid_smartFilterFailure() {
  QFETCH(QStringList, setup);
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isOpen());
  for (const char *t : {"items", "collections", "playlist_items", "playlists"}) {
    QVERIFY(runSql(insp, QStringLiteral("DELETE FROM %1").arg(t)));
  }
  QVERIFY(runSql(insp, "INSERT INTO collections (id, name, last_scanned, uuid) "
                       "VALUES (1, 'C', 'x', 'old-uuid')"));
  QVERIFY(runSql(insp, "INSERT INTO items (collection_id, path, name, last_modified, "
                       "collection_uuid) VALUES (1, '/a', 'A', 'x', 'old-uuid')"));
  const QString filter = QStringLiteral(R"({"kind":"by_collection","collection_uuid":"old-uuid"})");
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO playlists (id, name, is_smart, smart_filter) "
                                      "VALUES ('a', 'A', 1, '%1'), ('b', 'B', 1, '%1')")
                           .arg(filter)));

  QSqlDatabase main = QSqlDatabase::database(db.connectionName());
  for (const auto &sql : setup) {
    QVERIFY(runSql(main, sql));
  }
  db.migrateCollectionUuid("old-uuid", "new-uuid");

  QCOMPARE(scalarText(insp, "SELECT collection_uuid FROM items"), QStringLiteral("old-uuid"));
  QCOMPARE(scalarText(insp, "SELECT uuid FROM collections"), QStringLiteral("old-uuid"));
  QCOMPARE(
      scalar(insp,
             QStringLiteral("SELECT COUNT(*) FROM playlists WHERE smart_filter='%1'").arg(filter)),
      2);
}

void TestDatabaseManager::testPurgeOrphanCollectionData_dropsRowsNotInLiveSet() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  CollectionConfig live;
  live.name = QStringLiteral("Live");
  live.mediaDirectory = QStringLiteral("/media/live");
  const QString liveUuid = CollectionUtils::computeCollectionUuid(live.name, live.mediaDirectory);

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, "DELETE FROM collections"));
  // The purge is gated on a hash of the live-uuid set stamped into meta
  // (Kartend-dbqt5); this suite's sandbox db survives across runs, so clear
  // the stamp or a re-run with the same deterministic live set would skip.
  QVERIFY(runSql(insp, "DELETE FROM meta WHERE key='orphan_purge_uuid_set_hash'"));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                      "VALUES (1, 'Live', 'x', '%1'), "
                                      "(2, 'Stale', 'x', 'orphan-uuid')")
                           .arg(liveUuid)));
  // Two live items, one orphan, one with an empty uuid — all orphans
  // except the live pair.
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, "
                                      "last_modified, collection_uuid) VALUES "
                                      "(1, '/m/a.bin', 'a', 'x', '%1'), "
                                      "(1, '/m/b.bin', 'b', 'x', '%1'), "
                                      "(2, '/m/c.bin', 'c', 'x', 'orphan-uuid'), "
                                      "(1, '/m/d.bin', 'd', 'x', '')")
                           .arg(liveUuid)));
  // Child-table rows under the orphan uuid must be purged too
  // (Kartend-yyudl); previously they leaked forever. Clear first so a
  // suite re-run against the surviving sandbox db can't collide on keys.
  QVERIFY(runSql(insp, "DELETE FROM item_metadata WHERE collection_uuid='orphan-uuid'"));
  QVERIFY(runSql(insp, "DELETE FROM item_artwork WHERE collection_uuid='orphan-uuid'"));
  QVERIFY(runSql(insp, "DELETE FROM launch_history WHERE collection_uuid='orphan-uuid'"));
  QVERIFY(runSql(insp, "DELETE FROM playlist_items WHERE playlist_id='pp1'"));
  QVERIFY(runSql(insp, "DELETE FROM playlists WHERE id='pp1'"));
  QVERIFY(runSql(insp, "INSERT INTO item_metadata (collection_uuid, path, title) "
                       "VALUES ('orphan-uuid', '/m/c.bin', 't')"));
  QVERIFY(runSql(insp, "INSERT INTO item_artwork (collection_uuid, path, artwork_type, "
                       "manual_path, updated_at) "
                       "VALUES ('orphan-uuid', '/m/c.bin', 'cover', '/x.png', 'x')"));
  QVERIFY(runSql(insp, "INSERT INTO launch_history (collection_uuid, path, name, launched_at) "
                       "VALUES ('orphan-uuid', '/m/c.bin', 'c', 'x')"));
  QVERIFY(runSql(insp, "INSERT INTO playlists (id, name, parent_collection_uuid) "
                       "VALUES ('pp1', 'PL', 'orphan-uuid')"));
  QVERIFY(runSql(insp, "INSERT INTO playlist_items (playlist_id, position, "
                       "source_collection_uuid, source_path, added_at) "
                       "VALUES ('pp1', 0, 'orphan-uuid', '/m/c.bin', 'x')"));

  db.purgeOrphanCollectionData({live});

  // Kartend-dbqt5: the purge now runs as a queued write on the DB worker
  // thread — wait for it to land instead of asserting synchronously.
  QTRY_COMPARE_WITH_TIMEOUT(scalar(insp, "SELECT COUNT(*) FROM items"), 2, 10000);
  QCOMPARE(
      scalar(insp,
             QStringLiteral("SELECT COUNT(*) FROM items WHERE collection_uuid='%1'").arg(liveUuid)),
      2);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM collections"), 1);
  // Child tables purged of the orphan uuid (Kartend-yyudl).
  for (const char *t : {"item_metadata", "item_artwork", "launch_history"}) {
    QCOMPARE(
        scalar(
            insp,
            QStringLiteral("SELECT COUNT(*) FROM %1 WHERE collection_uuid='orphan-uuid'").arg(t)),
        0);
  }
  QCOMPARE(scalar(insp,
                  "SELECT COUNT(*) FROM playlist_items WHERE source_collection_uuid='orphan-uuid'"),
           0);

  // Gate behavior (Kartend-dbqt5): with the live set unchanged, a second
  // purge call is skipped — a freshly re-inserted orphan row survives it.
  QVERIFY(runSql(insp, "INSERT INTO items (collection_id, path, name, last_modified, "
                       "collection_uuid) VALUES (2, '/m/e.bin', 'e', 'x', 'orphan-uuid')"));
  db.purgeOrphanCollectionData({live});
  // Queue an observable write BEHIND the (skipped) purge op — worker FIFO
  // ordering guarantees the purge decision happened once this lands.
  db.recordItemLaunch(liveUuid, QStringLiteral("/m/a.bin"));
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, QStringLiteral("SELECT play_count FROM items WHERE collection_uuid='%1' "
                                  "AND path='/m/a.bin'")
                       .arg(liveUuid)),
      1, 10000);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='orphan-uuid'"), 1);

  // A CHANGED live set (different hash) re-arms the gate and purges again.
  CollectionConfig second;
  second.name = QStringLiteral("Second");
  second.mediaDirectory = QStringLiteral("/media/second");
  const QString secondUuid =
      CollectionUtils::computeCollectionUuid(second.name, second.mediaDirectory);
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                      "VALUES (3, 'Second', 'x', '%1')")
                           .arg(secondUuid)));
  db.purgeOrphanCollectionData({live, second});
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='orphan-uuid'"), 0, 10000);
}

void TestDatabaseManager::testPurgeOrphanCollectionData_largeLiveSetUsesTempTable() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, "DELETE FROM collections"));
  // See testPurgeOrphanCollectionData_dropsRowsNotInLiveSet — clear the
  // Kartend-dbqt5 gate stamp so a suite re-run against the surviving
  // sandbox db doesn't skip the purge.
  QVERIFY(runSql(insp, "DELETE FROM meta WHERE key='orphan_purge_uuid_set_hash'"));

  // More live collections than the inline-NOT-IN threshold, so the purge takes
  // the temp-table path. With one bind per uuid the old inline form would
  // approach SQLite's 999-variable cap here and the DELETE would fail, leaving
  // orphans behind.
  constexpr int kLiveCount = KartendDb::BatchSizes::UuidListBatch + 100; // 600 > 500
  QList<CollectionConfig> liveCollections;
  liveCollections.reserve(kLiveCount);
  QStringList collRows;
  QStringList itemRows;
  for (int i = 0; i < kLiveCount; ++i) {
    CollectionConfig c;
    c.name = QStringLiteral("Coll%1").arg(i);
    c.mediaDirectory = QStringLiteral("/media/coll%1").arg(i);
    const QString uuid = CollectionUtils::computeCollectionUuid(c.name, c.mediaDirectory);
    liveCollections.append(c);
    collRows << QStringLiteral("(%1, 'Coll%2', 'x', '%3')").arg(i + 1).arg(i).arg(uuid);
    itemRows << QStringLiteral("(%1, '/m/%2.bin', 'n%2', 'x', '%3')").arg(i + 1).arg(i).arg(uuid);
  }
  // One orphan collection + item that must be purged.
  collRows << QStringLiteral("(999999, 'Orphan', 'x', 'orphan-uuid')");
  itemRows << QStringLiteral("(999999, '/m/orphan.bin', 'orphan', 'x', 'orphan-uuid')");

  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                      "VALUES ") +
                           collRows.join(QStringLiteral(", "))));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, "
                                      "last_modified, collection_uuid) VALUES ") +
                           itemRows.join(QStringLiteral(", "))));
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM collections"), kLiveCount + 1);

  db.purgeOrphanCollectionData(liveCollections);

  // Every live collection + item survives; the single orphan pair is purged —
  // i.e. the temp-table NOT IN (SELECT …) form handled all the uuids without
  // tripping the bind-variable cap. (QTRY: the purge is a queued worker
  // write now, Kartend-dbqt5.)
  QTRY_COMPARE_WITH_TIMEOUT(scalar(insp, "SELECT COUNT(*) FROM collections"), kLiveCount, 10000);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items"), kLiveCount);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM collections WHERE uuid='orphan-uuid'"), 0);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='orphan-uuid'"), 0);
}

void TestDatabaseManager::testRecordItemLaunch_survivesHeldWriteLock() {
  // Kartend-cbtml: recordItemLaunch / recordHistoryEntry run on the query
  // worker connection (busy_timeout 500ms) while a scan transaction on the
  // SEPARATE scan-worker connection can hold the SQLite write lock for
  // longer. Pre-fix, the worker write failed once with "database is locked"
  // and was dropped silently — the launch never landed in play_count or the
  // history log. The fix retries with bounded backoff in
  // QueryManager::runWrite. Simulate the scan's lock with an inspector
  // connection holding BEGIN IMMEDIATE past the 500ms busy window.
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, "DELETE FROM collections"));
  QVERIFY(runSql(insp, "DELETE FROM launch_history"));
  const QString uuid = QStringLiteral("locked-write-uuid");
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                      "VALUES (1, 'Locked', 'x', '%1')")
                           .arg(uuid)));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, "
                                      "last_modified, collection_uuid) "
                                      "VALUES (1, '/m/locked.bin', 'locked', 'x', '%1')")
                           .arg(uuid)));

  // Take the write lock and keep it held well past the worker connection's
  // 500ms busy_timeout, so the first write attempt deterministically fails
  // with SQLITE_BUSY (the pre-fix code dropped the write right there).
  QVERIFY(runSql(insp, "BEGIN IMMEDIATE"));
  db.recordItemLaunch(uuid, QStringLiteral("/m/locked.bin"));
  db.recordHistoryEntry(uuid, QStringLiteral("/m/locked.bin"), QStringLiteral("locked"),
                        /*maxEntries=*/50);
  QTest::qWait(1200); // worker is inside the retry ladder during this window
  QVERIFY(runSql(insp, "COMMIT"));

  // With the retry ladder both writes land once the lock clears.
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, QStringLiteral("SELECT play_count FROM items WHERE collection_uuid='%1' "
                                  "AND path='/m/locked.bin'")
                       .arg(uuid)),
      1, 10000);
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, QStringLiteral("SELECT COUNT(*) FROM launch_history WHERE collection_uuid='%1'")
                       .arg(uuid)),
      1, 10000);
}

void TestDatabaseManager::testRecordItemLaunch_survivesWriteLockOutlastingInlineLadder() {
  // Kartend-rctcv: the sibling test above holds the lock for 1.2s, comfortably
  // inside runWrite's INLINE ladder (5 attempts x 500ms busy_timeout + 1.5s of
  // backoff ~= 4s). A real scan transaction can outlast that, and when it did,
  // the inline ladder exhausted and the write was DROPPED — permanently, with
  // only a log line. That is what failed CI on macOS Release: playCount stayed
  // 0 and no later retry ever recovered it.
  //
  // Hold the lock PAST the inline budget so the write can only survive via the
  // deferred requeue ladder (1/2/4/8/16s on the worker's event loop). Pre-fix
  // this test fails; the write is gone by ~4s and no timeout can wait it back.
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, "DELETE FROM collections"));
  QVERIFY(runSql(insp, "DELETE FROM launch_history"));
  const QString uuid = QStringLiteral("long-locked-write-uuid");
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                      "VALUES (1, 'LongLocked', 'x', '%1')")
                           .arg(uuid)));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, "
                                      "last_modified, collection_uuid) "
                                      "VALUES (1, '/m/longlocked.bin', 'longlocked', 'x', '%1')")
                           .arg(uuid)));

  QVERIFY(runSql(insp, "BEGIN IMMEDIATE"));
  db.recordItemLaunch(uuid, QStringLiteral("/m/longlocked.bin"));
  db.recordHistoryEntry(uuid, QStringLiteral("/m/longlocked.bin"), QStringLiteral("longlocked"),
                        /*maxEntries=*/50);
  // 6s > the ~4s inline budget, so the inline ladder is guaranteed to exhaust
  // and hand off to the deferred rungs (which retry at ~5s, ~7.5s, ~12s, ~20s,
  // ~36s — any release before ~36s is picked up, so a slow runner that stretches
  // the schedule still lands the write rather than flaking).
  QTest::qWait(6000);
  QVERIFY(runSql(insp, "COMMIT"));

  // Both writes land on a deferred rung once the lock clears.
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, QStringLiteral("SELECT play_count FROM items WHERE collection_uuid='%1' "
                                  "AND path='/m/longlocked.bin'")
                       .arg(uuid)),
      1, 45000);
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, QStringLiteral("SELECT COUNT(*) FROM launch_history WHERE collection_uuid='%1'")
                       .arg(uuid)),
      1, 45000);
}

void TestDatabaseManager::testRecordItemLaunch_deferredWriteKeepsItsLaunchTimeOrder() {
  // Kartend-neb85: end-to-end proof that a deferred write records WHEN THE
  // LAUNCH HAPPENED, not when its SQL finally ran. Launch A goes into a held
  // write lock and is requeued past the inline ladder; launch B is issued only
  // after the lock clears. A therefore lands in the table AFTER B, but happened
  // BEFORE it — so A's last_played must still sort earlier. Pre-fix the stores
  // stamped at execution time and A would read as the newer launch.
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, "DELETE FROM collections"));
  QVERIFY(runSql(insp, "DELETE FROM launch_history"));
  const QString uuid = QStringLiteral("stamp-order-uuid");
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                      "VALUES (1, 'StampOrder', 'x', '%1')")
                           .arg(uuid)));
  for (const char *p : {"/m/first.bin", "/m/second.bin"}) {
    QVERIFY(runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, "
                                        "last_modified, collection_uuid) "
                                        "VALUES (1, '%1', 'n', 'x', '%2')")
                             .arg(QString::fromLatin1(p), uuid)));
  }

  // A: issued into a held lock, so its write is deferred past the ~4s inline
  // ladder. launched_at is stamped NOW, at queue time.
  QVERIFY(runSql(insp, "BEGIN IMMEDIATE"));
  db.recordItemLaunch(uuid, QStringLiteral("/m/first.bin"));
  db.recordHistoryEntry(uuid, QStringLiteral("/m/first.bin"), QStringLiteral("first"),
                        /*maxEntries=*/50);
  // Well past the inline budget AND past launched_at's one-second resolution,
  // so A and B cannot collide on the same timestamp string.
  QTest::qWait(6000);
  QVERIFY(runSql(insp, "COMMIT"));

  // B: issued after the lock cleared, so it writes promptly — and is genuinely
  // the later launch.
  db.recordItemLaunch(uuid, QStringLiteral("/m/second.bin"));
  db.recordHistoryEntry(uuid, QStringLiteral("/m/second.bin"), QStringLiteral("second"),
                        /*maxEntries=*/50);

  const QString playCountSql =
      QStringLiteral("SELECT play_count FROM items WHERE collection_uuid='%1' AND path='%2'");
  QTRY_COMPARE_WITH_TIMEOUT(scalar(insp, playCountSql.arg(uuid, "/m/first.bin")), 1, 45000);
  QTRY_COMPARE_WITH_TIMEOUT(scalar(insp, playCountSql.arg(uuid, "/m/second.bin")), 1, 45000);
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, QStringLiteral("SELECT COUNT(*) FROM launch_history WHERE collection_uuid='%1'")
                       .arg(uuid)),
      2, 45000);

  const QString lastPlayedSql =
      QStringLiteral("SELECT last_played FROM items WHERE collection_uuid='%1' AND path='%2'");
  const QString aPlayed = scalarText(insp, lastPlayedSql.arg(uuid, "/m/first.bin"));
  const QString bPlayed = scalarText(insp, lastPlayedSql.arg(uuid, "/m/second.bin"));
  QVERIFY(!aPlayed.isEmpty() && !bPlayed.isEmpty());
  // ISO-8601 UTC is fixed-width, so lexicographic order IS chronological order.
  QVERIFY2(aPlayed < bPlayed,
           qPrintable(QStringLiteral("deferred launch stamped at/after the later launch: "
                                     "A=%1 B=%2")
                          .arg(aPlayed, bPlayed)));

  // Same guarantee on the history log, which additionally has to ORDER BY
  // launched_at rather than id for this to surface correctly (Kartend-neb85).
  const QString aHist = scalarText(
      insp,
      QStringLiteral("SELECT launched_at FROM launch_history WHERE path='%1'").arg("/m/first.bin"));
  const QString bHist =
      scalarText(insp, QStringLiteral("SELECT launched_at FROM launch_history WHERE path='%1'")
                           .arg("/m/second.bin"));
  QVERIFY(!aHist.isEmpty() && !bHist.isEmpty());
  QVERIFY2(aHist < bHist, qPrintable(QStringLiteral("deferred history row stamped at/after the "
                                                    "later launch: A=%1 B=%2")
                                         .arg(aHist, bHist)));
}

void TestDatabaseManager::testTrackedLaunchWrites_surviveCursorPinnedByItemCount() {
  // Kartend-5esj1: the lock holder here is the query worker's OWN connection.
  // fetchItemCountImpl reads its cached `SELECT COUNT(*)` with a single next(),
  // which never steps the statement to SQLITE_DONE, so the statement stays
  // active and pins the connection's implicit WAL read transaction after the
  // slot returns. Once any other connection commits (a scan batch; here the
  // inspector), every write runWrite issues on that pinned connection fails
  // with SQLITE_BUSY_SNAPSHOT ("database is locked"). busy_timeout cannot clear
  // it and neither can the inline ladder or the eight deferrals: the snapshot is
  // only released by a later fetch slot's refreshWalView(), and an idle UI
  // issues none. Pre-fix, the tracked launch's play count, history row and
  // play session are all LOST after the eighth deferral (~35s), which is why
  // the 45s waits below fail. Post-fix, runWrite releases the cached cursors
  // before each attempt and the writes land on the first one.
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  CollectionConfig collection;
  collection.name = QStringLiteral("PinnedCursor");
  collection.mediaDirectory = mediaDir.path();
  collection.extensions = {QStringLiteral("bin")};
  const QString uuid = CollectionUtils::computeCollectionUuid(
      collection.name,
      PathUtils::validateAndExpandPath(collection.mediaDirectory, collection.name));
  const QString itemPath = QDir(mediaDir.path()).filePath(QStringLiteral("pinned.bin"));

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QVERIFY(runSql(insp, "DELETE FROM items"));
  QVERIFY(runSql(insp, "DELETE FROM collections"));
  QVERIFY(runSql(insp, "DELETE FROM launch_history"));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                      "VALUES (1, 'PinnedCursor', 'x', '%1')")
                           .arg(uuid)));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, "
                                      "last_modified, collection_uuid) "
                                      "VALUES (1, '%1', 'pinned', 'x', '%2')")
                           .arg(itemPath, uuid)));

  // An item count on the query worker, as the grid issues after every scan.
  // The non-empty filter keeps DatabaseManager from also scheduling a scan of
  // the (empty) media directory, which would delete the seeded row.
  CollectionContext ctx;
  ctx.currentIndex = 0;
  ctx.config = collection;
  QSignalSpy counted(&db, &IDatabaseManager::itemCountLoadedWithToken);
  db.fetchItemCount(ctx, {collection}, QStringLiteral("pinned"), /*requestToken=*/1);
  QTRY_COMPARE_WITH_TIMEOUT(counted.count(), 1, 10000);
  QCOMPARE(counted.first().at(0).toInt(), 1);

  // Another connection commits, the way a scan batch commits while the grid
  // sits idle on its count. This moves the WAL past the worker's pinned
  // snapshot.
  QVERIFY(runSql(
      insp, QStringLiteral("UPDATE collections SET last_scanned = 'y' WHERE uuid='%1'").arg(uuid)));

  // The tracked launch's three writes (LaunchManager -> InteractionManager
  // callbacks): play count on start, history row, play session on exit.
  db.recordItemLaunch(uuid, itemPath);
  db.recordHistoryEntry(uuid, itemPath, QStringLiteral("pinned"), /*maxEntries=*/50);
  db.recordItemPlaySession(uuid, itemPath, /*seconds=*/3);

  const QString itemSql =
      QStringLiteral("SELECT %1 FROM items WHERE collection_uuid='%2' AND path='%3'");
  QTRY_COMPARE_WITH_TIMEOUT(scalar(insp, itemSql.arg("play_count", uuid, itemPath)), 1, 45000);
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, QStringLiteral("SELECT COUNT(*) FROM launch_history WHERE collection_uuid='%1'")
                       .arg(uuid)),
      1, 45000);
  QTRY_COMPARE_WITH_TIMEOUT(scalar(insp, itemSql.arg("total_play_seconds", uuid, itemPath)), 3,
                            45000);
}

// ─────────────────────────────────────────────────────────────────────────────
// Manual artwork links write through to items.artwork_path (Kartend-jkty9)
//
// `items.artwork_path` is what every DB-side artwork predicate reads — the
// HasArtwork / MissingArtwork smart-playlist rules, the has:/missing:artwork
// search tokens, Collection Health's missing-artwork count, and the Artwork
// Wizard's own queue. The scan folds manual links into it, but a link is a
// DATABASE fact: waiting for the next scan to notice one is what left the
// wizard's own assignments in its queue the next time it ran.
// ─────────────────────────────────────────────────────────────────────────────

namespace {
/// One collection + one item, and a real image file to link. Returns the item's
/// path; @p cover is filled with a writable image path inside @p dir.
QString seedLinkableItem(QSqlDatabase &insp, const QString &uuid, const QTemporaryDir &dir,
                         QString &cover) {
  const QString itemPath = QDir(dir.path()).filePath(QStringLiteral("item.bin"));
  cover = QDir(dir.path()).filePath(QStringLiteral("hand-picked.png"));
  QFile art(cover);
  if (art.open(QIODevice::WriteOnly)) {
    art.write("px");
    art.close();
  }
  runSql(insp, "DELETE FROM items");
  runSql(insp, "DELETE FROM collections");
  runSql(insp, "DELETE FROM item_artwork");
  runSql(insp, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                              "VALUES (1, 'Linked', 'x', '%1')")
                   .arg(uuid));
  runSql(insp, QStringLiteral("INSERT INTO items (collection_id, path, name, last_modified, "
                              "collection_uuid) VALUES (1, '%1', 'item', 'x', '%2')")
                   .arg(itemPath, uuid));
  return itemPath;
}

ItemArtworkStore::ItemArtwork makeLink(const QString &uuid, const QString &path,
                                       const QString &type, const QString &manual) {
  ItemArtworkStore::ItemArtwork row;
  row.collectionUuid = uuid;
  row.path = path;
  row.artworkType = type;
  row.manualPath = manual;
  return row;
}
} // namespace

// The headline fix: assigning a cover by hand has to clear the item out of the
// missing-artwork predicates NOW, not at the next scan of the collection.
void TestDatabaseManager::testSaveItemArtwork_writesCoverPathThroughImmediately() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString uuid = QStringLiteral("writethrough-uuid");
  QString cover;
  const QString itemPath = seedLinkableItem(insp, uuid, dir, cover);

  const QString sql =
      QStringLiteral("SELECT COALESCE(artwork_path,'') FROM items WHERE path='%1'").arg(itemPath);
  QVERIFY(scalarText(insp, sql).isEmpty());

  QVERIFY(db.saveItemArtwork(makeLink(uuid, itemPath, QStringLiteral("front"), cover)));

  QCOMPARE(scalarText(insp, sql), cover);
}

// The same existence rule the scan applies: a link whose file is already gone
// must not be written through, or the predicate would claim a cover the render
// path cannot resolve.
void TestDatabaseManager::testSaveItemArtwork_staleLinkLeavesArtworkPathUntouched() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString uuid = QStringLiteral("stale-link-uuid");
  QString cover;
  const QString itemPath = seedLinkableItem(insp, uuid, dir, cover);
  QVERIFY(QFile::remove(cover));

  QVERIFY(db.saveItemArtwork(makeLink(uuid, itemPath, QStringLiteral("front"), cover)));

  QVERIFY(scalarText(insp, QStringLiteral("SELECT COALESCE(artwork_path,'') FROM items "
                                          "WHERE path='%1'")
                               .arg(itemPath))
              .isEmpty());
}

// `logo` is not a cover type — the auto-discovery cascade never treats it as
// one — so linking one must not make an artless item look covered.
void TestDatabaseManager::testSaveItemArtwork_galleryOnlyTypeLeavesArtworkPathUntouched() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString uuid = QStringLiteral("logo-only-uuid");
  QString cover;
  const QString itemPath = seedLinkableItem(insp, uuid, dir, cover);

  QVERIFY(db.saveItemArtwork(makeLink(uuid, itemPath, QStringLiteral("logo"), cover)));

  QVERIFY(scalarText(insp, QStringLiteral("SELECT COALESCE(artwork_path,'') FROM items "
                                          "WHERE path='%1'")
                               .arg(itemPath))
              .isEmpty());
}

// Clearing the link that put the value there has to take it back out, or the
// item would keep reporting a cover it no longer has anywhere.
void TestDatabaseManager::testRemoveItemArtwork_retractsTheLinkItHadWrittenThrough() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString uuid = QStringLiteral("retract-uuid");
  QString cover;
  const QString itemPath = seedLinkableItem(insp, uuid, dir, cover);
  const QString sql =
      QStringLiteral("SELECT COALESCE(artwork_path,'') FROM items WHERE path='%1'").arg(itemPath);

  QVERIFY(db.saveItemArtwork(makeLink(uuid, itemPath, QStringLiteral("front"), cover)));
  QCOMPARE(scalarText(insp, sql), cover);

  QVERIFY(db.removeItemArtwork(uuid, itemPath, QStringLiteral("front")));

  QVERIFY(scalarText(insp, sql).isEmpty());
}

// The other direction of the same rule: a cover the last scan auto-discovered
// is still on disk and still renders, so clearing an unrelated link must leave
// the column alone rather than blanking the item.
void TestDatabaseManager::testRemoveItemArtwork_keepsAnAutoDiscoveredCover() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString uuid = QStringLiteral("keep-auto-uuid");
  QString cover;
  const QString itemPath = seedLinkableItem(insp, uuid, dir, cover);
  // What the scan would have recorded from the artwork directory.
  const QString autoCover = QDir(dir.path()).filePath(QStringLiteral("item.png"));
  QVERIFY(runSql(insp, QStringLiteral("UPDATE items SET artwork_path='%1' WHERE path='%2'")
                           .arg(autoCover, itemPath)));

  // A link on a type that was never written through (no row existed), then
  // cleared: the auto-discovered value must survive both operations.
  QVERIFY(db.removeItemArtwork(uuid, itemPath, QStringLiteral("front")));

  QCOMPARE(scalarText(insp, QStringLiteral("SELECT COALESCE(artwork_path,'') FROM items "
                                           "WHERE path='%1'")
                                .arg(itemPath)),
           autoCover);
}

// loadItemArtwork answers from the metadata cache once an item has been read,
// and an empty answer is cached as well. Only the invalidations in
// saveItemArtwork and removeItemArtwork keep it fresh: without them the
// sidebar would keep showing the links as they were before the edit
// (Kartend-5xwk0).
void TestDatabaseManager::testLoadItemArtwork_reflectsSaveAndRemoveAfterCaching() {
  m_session = std::make_unique<SessionManager>();
  auto appCtx = makeCtxWithSession(m_session.get());
  DatabaseManager db(&appCtx);
  db.initDatabase();

  QSqlDatabase insp = openInspector();
  QVERIFY(insp.isValid() && insp.isOpen());
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString uuid = QStringLiteral("load-cache-uuid");
  QString cover;
  const QString itemPath = seedLinkableItem(insp, uuid, dir, cover);

  // Prime the cache with the item's empty link list.
  QVERIFY(db.loadItemArtwork(uuid, itemPath).isEmpty());

  QVERIFY(db.saveItemArtwork(makeLink(uuid, itemPath, QStringLiteral("front"), cover)));

  // This read also re-primes the cache, now holding the front link.
  const auto afterSave = db.loadItemArtwork(uuid, itemPath);
  QCOMPARE(afterSave.size(), 1);
  QCOMPARE(afterSave.first().collectionUuid, uuid);
  QCOMPARE(afterSave.first().path, itemPath);
  QCOMPARE(afterSave.first().artworkType, QStringLiteral("front"));
  QCOMPARE(afterSave.first().manualPath, cover);

  QVERIFY(db.removeItemArtwork(uuid, itemPath, QStringLiteral("front")));

  QVERIFY(db.loadItemArtwork(uuid, itemPath).isEmpty());
}

QTEST_MAIN(TestDatabaseManager)
#include "test_databasemanager.moc"
