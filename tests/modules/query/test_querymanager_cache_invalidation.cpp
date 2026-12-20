// Regression test for Kartend-6r4g2: the sorted-items range cache must not
// survive a rescan that changed an existing collection's item set. The cache's
// validity hash keys on (collection uuids, filter, sortMode) — NOT item
// contents — so after a rescan adds files to the same collection the hash still
// matches and a stale cache would keep serving the pre-rescan page set.
// QueryManager::invalidateQueryCaches() (wired to scan completion in
// DatabaseManager) must drop it so the next fetchItemsRange rebuilds from fresh
// data. Random sort is used because it forces a synchronous sorted-cache build
// regardless of collection size, so the cache is guaranteed to be in play.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include "../../support/inspectordb.h"
#include "../../support/scopeexit.h"
#include "../../support/testsandbox.h"
#include "../../support/workersignalspy.h"
#include "collection/collectioncontext.h"
#include "querymanager.h"
#include "sessionmanager.h"

class TestQueryManagerCacheInvalidation : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void rescanInvalidatesSortedRangeCache();
  void playlistScopeAfterSwitch_data();
  void playlistScopeAfterSwitch();
};

void TestQueryManagerCacheInvalidation::initTestCase() {
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-cache-invalidation"));
}

void TestQueryManagerCacheInvalidation::rescanInvalidatesSortedRangeCache() {
  QTemporaryDir mediaDir;
  QVERIFY2(mediaDir.isValid(), "Failed to create temporary media directory");

  const auto writeFiles = [&](int start, int count) {
    for (int i = start; i < start + count; ++i) {
      QFile f(
          QDir(mediaDir.path()).filePath(QStringLiteral("game_%1.bin").arg(i, 4, 10, QChar('0'))));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("x");
      f.close();
    }
  };
  writeFiles(0, 5);

  CollectionConfig coll;
  coll.name = QStringLiteral("CacheColl");
  coll.mediaDirectory = mediaDir.path();
  coll.folderBrowsing.includeContentSubfolders = false;
  coll.extensions = {QStringLiteral("bin")};

  QList<CollectionConfig> allCollections{coll};

  CollectionContext ctx;
  ctx.currentIndex = 0;
  ctx.config = coll;
  // Random sort forces a synchronous sorted-items cache build on fetchItemsRange
  // regardless of collection size, so the cache is guaranteed populated.
  ctx.sortMode = SortMode::Random;

  SessionManager sessionManager;
  auto *qm = new QueryManager(&sessionManager);
  QThread worker;
  qm->moveToThread(&worker);
  worker.start();

  const auto workerCleanup = KartendTest::makeScopeExit([&]() {
    if (qm) {
      qm->requestCancelScan();
      qm->deleteLater();
    }
    if (worker.isRunning()) {
      worker.quit();
      if (!worker.wait(10'000)) {
        worker.terminate();
        worker.wait(10'000);
      }
    }
  });

  QMetaObject::invokeMethod(qm, &QueryManager::initDatabase, Qt::BlockingQueuedConnection);

  const QString dbDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  const QString dbFilePath = QDir(dbDir).absoluteFilePath(QStringLiteral("media.db"));
  KartendTest::InspectorDb inspector(
      dbFilePath, QStringLiteral("test_querymanager_cache_invalidation_inspect"));
  QVERIFY2(inspector.isOpen(), "Failed to open inspector database");
  QSqlDatabase inspectDb = inspector.db();
  {
    QSqlQuery q(inspectDb);
    QVERIFY(q.exec(QStringLiteral("DELETE FROM items")));
    QVERIFY(q.exec(QStringLiteral("DELETE FROM collections")));
  }

  WorkerSignalSpy scanCompletedSpy(qm, &QueryManager::collectionScanCompleted);
  QVERIFY(scanCompletedSpy.isValid());

  const auto scan = [&]() {
    QMetaObject::invokeMethod(
        qm, [qm, ctx, allCollections]() { qm->ensureScannedForContext(ctx, allCollections); },
        Qt::QueuedConnection);
  };

  // First scan: 5 files -> 5 rows.
  scan();
  QTRY_COMPARE_WITH_TIMEOUT(scanCompletedSpy.count(), 1, 10'000);
  {
    QSqlQuery q(inspectDb);
    QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM items")));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toInt(), 5);
  }

  // Populate the sorted range cache (Random -> synchronous build).
  const auto fetchRangeCount = [&]() -> int {
    WorkerSignalSpy rangeSpy(qm, &QueryManager::itemsRangeLoaded);
    if (!rangeSpy.isValid()) {
      return -1;
    }
    QMetaObject::invokeMethod(
        qm,
        [qm, ctx, allCollections]() {
          qm->fetchItemsRange(ctx, allCollections, /*offset=*/0, /*limit=*/100, QString());
        },
        Qt::QueuedConnection);
    if (!rangeSpy.wait(10'000)) {
      return -1;
    }
    // itemsRangeLoaded(offset, filePaths, ...): filePaths is arg index 1.
    return rangeSpy.takeFirst().at(1).toStringList().size();
  };

  QCOMPARE(fetchRangeCount(), 5);

  // Add 2 files and rescan -> 7 rows on disk + in the DB.
  writeFiles(5, 2);
  scan();
  QTRY_COMPARE_WITH_TIMEOUT(scanCompletedSpy.count(), 2, 10'000);
  {
    QSqlQuery q(inspectDb);
    QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM items")));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toInt(), 7);
  }

  // Drop the query caches (this is what DatabaseManager wires to scan
  // completion). Without it the sorted cache — whose hash still matches since
  // the collection uuid is unchanged — would serve the stale 5-item page set.
  QMetaObject::invokeMethod(qm, &QueryManager::invalidateQueryCaches, Qt::BlockingQueuedConnection);

  // The rebuilt cache reflects the new item set.
  QCOMPARE(fetchRangeCount(), 7);
}

void TestQueryManagerCacheInvalidation::playlistScopeAfterSwitch_data() {
  QTest::addColumn<QString>("smartFilter");
  QTest::addColumn<bool>("expectAbort");
  // A null filter denotes a static playlist. An empty smart filter is invalid.
  QTest::newRow("static-abort") << QString() << true;
  QTest::newRow("smart-partial-abort")
      << QStringLiteral(R"({"kind":"by_extension","extensions":["rom"]})") << true;
  QTest::newRow("smart-malformed") << QStringLiteral("{") << false;
  QTest::newRow("smart-empty-filter") << QStringLiteral("") << false;
}

void TestQueryManagerCacheInvalidation::playlistScopeAfterSwitch() {
  QFETCH(QString, smartFilter);
  QFETCH(bool, expectAbort);

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QStringList pathsA{media.filePath("Alpha.bin"), media.filePath("Beta.bin")};
  const QStringList pathsB{media.filePath("Alpha Extra.rom"), media.filePath("Delta.rom")};
  for (const QString &path : pathsA + pathsB) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("game"), 4);
  }

  CollectionContext source;
  source.currentIndex = 0;
  source.config.name = QStringLiteral("Games");
  source.config.mediaDirectory = media.path();
  source.config.extensions = {QStringLiteral("bin"), QStringLiteral("rom")};
  const auto playlist = [](int index, const QString &id) {
    CollectionContext ctx;
    ctx.currentIndex = index;
    ctx.config.isPlaylist = true;
    ctx.config.name = id;
    ctx.config.playlistId = id;
    ctx.sortMode = SortMode::NameAscending;
    return ctx;
  };
  const auto a = playlist(1, "A");
  const auto b = playlist(2, "B");
  const QList<CollectionConfig> collections{source.config, a.config, b.config};

  SessionManager sessionManager;
  const QString connection = QStringLiteral("test_playlist_scope_worker");
  auto *qm = new QueryManager(&sessionManager, connection);
  QThread worker;
  qm->moveToThread(&worker);
  connect(&worker, &QThread::finished, qm, &QObject::deleteLater);
  worker.start();
  const auto workerCleanup = KartendTest::makeScopeExit([&]() {
    worker.quit();
    if (!worker.wait(10'000)) {
      worker.terminate();
      worker.wait(10'000);
    }
  });
  QVERIFY(QMetaObject::invokeMethod(qm, &QueryManager::initDatabase, Qt::BlockingQueuedConnection));

  const QDir dbDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
  KartendTest::InspectorDb inspector(dbDir.filePath("media.db"), "test_playlist_scope_inspect");
  QVERIFY(inspector.isOpen());
  QSqlQuery q(inspector.db());
  QVERIFY(q.exec("DELETE FROM playlist_items"));
  QVERIFY(q.exec("DELETE FROM playlists"));
  QVERIFY(q.exec("DELETE FROM items"));
  QVERIFY(q.exec("DELETE FROM collections"));

  WorkerSignalSpy scanSpy(qm, &QueryManager::collectionScanSummary);
  QVERIFY(QMetaObject::invokeMethod(
      qm, [qm, source, collections]() { qm->ensureScannedForContext(source, collections); },
      Qt::QueuedConnection));
  QVERIFY(scanSpy.wait(10'000));
  QVERIFY(scanSpy.takeFirst().at(3).toBool());

  QVERIFY(q.exec("INSERT INTO playlists (id, name) VALUES ('A', 'A'), ('B', 'B')"));
  if (!smartFilter.isNull()) {
    QVERIFY(q.prepare("UPDATE playlists SET is_smart = 1, smart_filter = ? WHERE id = 'B'"));
    q.addBindValue(smartFilter);
    QVERIFY(q.exec());
    QCOMPARE(q.numRowsAffected(), 1);
  }
  // Both playlists use the same source UUID. Even smart queries look up their
  // source UUIDs in playlist_items before evaluating the filter.
  QVERIFY(q.prepare("INSERT INTO playlist_items (playlist_id, position, source_collection_uuid, "
                    "source_path) SELECT ?, ?, collection_uuid, path FROM items WHERE path = ?"));
  const auto addItems = [&](const CollectionContext &ctx, const QStringList &paths) {
    for (int i = 0; i < paths.size(); ++i) {
      q.bindValue(0, ctx.config.playlistId);
      q.bindValue(1, i);
      q.bindValue(2, paths.at(i));
      QVERIFY2(q.exec(), qPrintable(q.lastError().text()));
      QCOMPARE(q.numRowsAffected(), 1);
    }
  };
  addItems(a, pathsA);
  addItems(b, pathsB);

  WorkerSignalSpy countSpy(qm, &QueryManager::itemCountLoaded);
  WorkerSignalSpy rangeSpy(qm, &QueryManager::itemsRangeLoaded);
  WorkerSignalSpy errorSpy(qm, &QueryManager::errorOccurred);
  QVERIFY(countSpy.isValid() && rangeSpy.isValid() && errorSpy.isValid());
  const auto fetchCount = [&](const CollectionContext &ctx) {
    const bool queued = QMetaObject::invokeMethod(
        qm, [qm, ctx, collections]() { qm->fetchItemCount(ctx, collections, {}); },
        Qt::QueuedConnection);
    return queued && countSpy.wait();
  };
  const auto checkPlaylist = [&](const CollectionContext &ctx, const QStringList &expected) {
    QVERIFY(fetchCount(ctx));
    QCOMPARE(countSpy.takeFirst().at(0).toInt(), expected.size());
    QVERIFY(QMetaObject::invokeMethod(
        qm, [qm, ctx, collections]() { qm->fetchItemsRange(ctx, collections, 0, 10, {}); },
        Qt::QueuedConnection));
    QVERIFY(rangeSpy.wait());
    QCOMPARE(rangeSpy.takeFirst().at(1).toStringList(), expected);
    QCOMPARE(errorSpy.count(), 0);
  };

  // TEMP objects are connection-local. Execute the DDL on the query worker.
  const auto execOnWorker = [&](const QString &sql) {
    bool ok = false;
    const bool invoked = QMetaObject::invokeMethod(
        qm,
        [&]() {
          QSqlQuery query(QSqlDatabase::database(connection, /*open=*/false));
          ok = query.exec(sql);
        },
        Qt::BlockingQueuedConnection);
    return invoked && ok;
  };

  checkPlaylist(a, pathsA);
  if (QTest::currentTestFailed()) return;
  // ABORT rolls back the static INSERT ... SELECT. The smart path inserts
  // matches individually, so its first match survives the second one's failure.
  QVERIFY(execOnWorker("CREATE TEMP TRIGGER fail_scope BEFORE INSERT ON query_playlist_scope "
                       "WHEN NEW.path LIKE '%/Delta.rom' BEGIN SELECT RAISE(ABORT, 'scope'); END"));
  QVERIFY(fetchCount(b));
  QCOMPARE(countSpy.takeFirst().at(0).toInt(), 0);
  QCOMPARE(errorSpy.count(), expectAbort ? 1 : 0);
  if (expectAbort) {
    QCOMPARE(errorSpy.takeFirst().at(0).value<ErrorUtils::ErrorContext>().code,
             ErrorUtils::ErrorCode::DatabaseQueryFailed);
  }
  QVERIFY(execOnWorker("DROP TRIGGER fail_scope"));

  // No explicit invalidation between the failed switch and reopening A.
  checkPlaylist(a, pathsA);
  checkPlaylist(b, expectAbort ? pathsB : QStringList{});
}

QTEST_MAIN(TestQueryManagerCacheInvalidation)

#include "test_querymanager_cache_invalidation.moc"
