// Regression test: when a shell collection aggregates items from several
// subcollections (the showAllSubcollectionItems / queryIncludeAllCollections
// path used by the synthetic Home view), a Name sort must order items purely
// by their display name.
//
// items.path is absolute, so building the sorted-items cache with `ORDER BY
// path` grouped items by their owning subcollection's directory, surfacing as
// a collection-then-name order instead of a flat name order. The slow path
// (QueryHelpers::orderByForSortMode) already sorts by `name`; this test drives
// the precomputed-cache fast path so the two stay consistent.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <future>
#include <utility>

#include "../../support/inspectordb.h"
#include "../../support/testsandbox.h"
#include "../../support/workersignalspy.h"
#include "collection/collectioncontext.h"
#include "collection/typehelpers.h"
#include "querymanager.h"
#include "sessionmanager.h"
#include "uiconstants/database.h"

class TestQueryManagerShellCollectionSort : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void cachedNameSortIsFlatAcrossSubcollections();
  void deferredFtsSort_data();
  void deferredFtsSort();
  void cleanupTestCase();

private:
  const QString m_connectionName = QStringLiteral("test_shell_collection_sort_worker");
  SessionManager m_sessionManager;
  QThread m_worker;
  QueryManager *m_qm = nullptr;
};

void TestQueryManagerShellCollectionSort::initTestCase() {
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-shell-collection-sort"));
  // Keep one worker for the suite so the sanitizer does not encounter recycled
  // native thread IDs between data rows.
  m_qm = new QueryManager(&m_sessionManager, m_connectionName);
  m_qm->moveToThread(&m_worker);
  connect(&m_worker, &QThread::finished, m_qm, &QObject::deleteLater);
  m_worker.start();
  QVERIFY(
      QMetaObject::invokeMethod(m_qm, &QueryManager::initDatabase, Qt::BlockingQueuedConnection));
}

void TestQueryManagerShellCollectionSort::cleanupTestCase() {
  m_qm->requestCancelScan();
  m_worker.quit();
  QVERIFY(m_worker.wait());
}

void TestQueryManagerShellCollectionSort::cachedNameSortIsFlatAcrossSubcollections() {
  QTemporaryDir rootDir;
  QVERIFY2(rootDir.isValid(), "Failed to create temporary root directory");

  // Twelve subcollections, directories coll00..coll11 (which sort in that
  // order as path prefixes). Each holds one file whose name is the *reverse*
  // of the directory order: coll00 holds "11.bin", coll11 holds "00.bin". A
  // path sort therefore yields 11,10,...,00 while a name sort yields
  // 00,01,...,11 — the two orders are fully reversed, so the bug is
  // unambiguous. Twelve collections also clears the >=10-uuid bar that gates
  // the deferred cache build.
  constexpr int kCollectionCount = 12;
  QList<CollectionConfig> allCollections;
  QStringList expectedNames;
  for (int i = 0; i < kCollectionCount; ++i) {
    const QString dirName = QStringLiteral("coll%1").arg(i, 2, 10, QChar('0'));
    QVERIFY(QDir(rootDir.path()).mkpath(dirName));
    const QString dirPath = rootDir.filePath(dirName);

    const QString fileName =
        QStringLiteral("%1.bin").arg(kCollectionCount - 1 - i, 2, 10, QChar('0'));
    QFile f(QDir(dirPath).filePath(fileName));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
    f.close();

    CollectionConfig coll;
    coll.name = dirName;
    coll.mediaDirectory = dirPath;
    coll.folderBrowsing.includeContentSubfolders = false;
    coll.extensions = {QStringLiteral("bin")};
    allCollections.append(coll);

    expectedNames.append(fileName);
  }
  // Flat name order: 00.bin, 01.bin, ..., 11.bin.
  expectedNames.sort();

  // queryIncludeAllCollections expands the uuid-IN filter to span every
  // collection, mirroring the SQL the shell-collection view issues with
  // showAllSubcollectionItems.
  CollectionContext ctx;
  ctx.currentIndex = 0;
  ctx.config = allCollections.first();
  ctx.queryIncludeAllCollections = true;
  ctx.sortMode = SortMode::NameAscending;

  auto *qm = m_qm;

  const QString dbDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  const QString dbFilePath = QDir(dbDir).absoluteFilePath(QStringLiteral("media.db"));
  KartendTest::InspectorDb inspector(dbFilePath,
                                     QStringLiteral("test_querymanager_shell_sort_inspect"));
  QVERIFY2(inspector.isOpen(), "Failed to open inspector database");
  QSqlDatabase inspectDb = inspector.db();

  // Clean slate so prior test runs don't pollute the result set.
  {
    QSqlQuery q(inspectDb);
    QVERIFY(q.exec(QStringLiteral("DELETE FROM items")));
    QVERIFY(q.exec(QStringLiteral("DELETE FROM collections")));
  }

  // Scan every collection so each file gets its own row in items.
  // WorkerSignalSpy (not QSignalSpy): qm lives on the worker thread, and
  // Qt 6.4's QSignalSpy connects DirectConnection with no locking, so it
  // would mutate its list on the worker thread while this thread reads it.
  WorkerSignalSpy scanCompletedSpy(qm, &QueryManager::collectionScanCompleted);
  QVERIFY(scanCompletedSpy.isValid());

  for (int i = 0; i < allCollections.size(); ++i) {
    CollectionContext scanCtx;
    scanCtx.currentIndex = i;
    scanCtx.config = allCollections[i];
    QMetaObject::invokeMethod(
        qm,
        [qm, scanCtx, allCollections]() { qm->ensureScannedForContext(scanCtx, allCollections); },
        Qt::QueuedConnection);
  }
  QTRY_COMPARE_WITH_TIMEOUT(scanCompletedSpy.count(), kCollectionCount, 15'000);

  // Sanity: every file landed in the items table.
  {
    QSqlQuery q(inspectDb);
    QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM items")));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toInt(), kCollectionCount);
  }

  // WorkerSignalSpy (not QSignalSpy): see the threading note above.
  WorkerSignalSpy rangeSpy(qm, &QueryManager::itemsRangeLoaded);
  QVERIFY(rangeSpy.isValid());

  // First fetch with an offset past PRECOMPUTE_SORT_THRESHOLD: this schedules
  // the deferred sorted-items cache build (>=10 uuids) and returns nothing.
  QMetaObject::invokeMethod(
      qm,
      [qm, ctx, allCollections]() {
        qm->fetchItemsRange(ctx, allCollections,
                            /*offset=*/UIConstants::Database::PRECOMPUTE_SORT_THRESHOLD,
                            /*limit=*/100, QString());
      },
      Qt::QueuedConnection);
  QVERIFY2(rangeSpy.wait(10'000), "Timed out waiting for the priming itemsRangeLoaded");

  // Second fetch from offset 0: the deferred build has run by now, so this
  // request is served from the precomputed cache fast path.
  QMetaObject::invokeMethod(
      qm,
      [qm, ctx, allCollections]() {
        qm->fetchItemsRange(ctx, allCollections, /*offset=*/0, /*limit=*/100, QString());
      },
      Qt::QueuedConnection);
  QTRY_COMPARE_WITH_TIMEOUT(rangeSpy.count(), 2, 10'000);

  const QList<QVariant> args = rangeSpy.at(1);
  QCOMPARE(args.at(0).toInt(), 0);
  const QStringList filePaths = args.at(1).toStringList();
  QCOMPARE(filePaths.size(), kCollectionCount);

  // itemsRangeLoaded must echo the request's CollectionContext::currentIndex
  // as the trailing requestedCollectionIndex argument. itemsRangeLoaded is a
  // shared signal, so a consumer with several concurrent fetchItemsRange
  // calls in flight (e.g. the Scraper dialog cascade-checking a parent)
  // relies on this to route each result to the collection that asked for it
  // — without it the first result was consumed by every waiting handler.
  QCOMPARE(args.at(6).toInt(), ctx.currentIndex);

  // The visible order is the basename order of the returned paths. With the
  // pre-fix path sort this is 11.bin, 10.bin, ..., 00.bin (one subcollection
  // directory after another); a flat name sort interleaves them alphabetically.
  QStringList orderedNames;
  orderedNames.reserve(filePaths.size());
  for (const QString &path : filePaths) {
    orderedNames.append(QFileInfo(path).fileName());
  }

  QCOMPARE(orderedNames, expectedNames);
}

void TestQueryManagerShellCollectionSort::deferredFtsSort_data() {
  QTest::addColumn<int>("sortMode");
  QTest::addColumn<int>("collectionCount");
  QTest::addColumn<QList<int>>("expectedOrder");

  // The deferred build starts at 10 UUIDs, and switches to query_uuids above 500.
  QTest::newRow("date-ascending-in") << int(SortMode::DateAscending) << 10 << QList<int>{2, 1, 0};
  QTest::newRow("date-descending-temp")
      << int(SortMode::DateDescending) << 501 << QList<int>{1, 0, 2};
  QTest::newRow("size-ascending-temp")
      << int(SortMode::SizeAscending) << 501 << QList<int>{1, 0, 2};
  QTest::newRow("size-descending-in") << int(SortMode::SizeDescending) << 10 << QList<int>{2, 1, 0};
}

void TestQueryManagerShellCollectionSort::deferredFtsSort() {
  QFETCH(int, sortMode);
  QFETCH(int, collectionCount);
  QFETCH(QList<int>, expectedOrder);

  QTemporaryDir rootDir;
  QVERIFY(rootDir.isValid());
  auto *qm = m_qm;
  struct CacheResult {
    QList<int> positions;
    QStringList paths;
    QSqlError error;
  };
  std::promise<CacheResult> cacheResult;
  auto cacheFuture = cacheResult.get_future();

  const QDir dbDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
  KartendTest::InspectorDb inspector(dbDir.filePath(QStringLiteral("media.db")),
                                     QStringLiteral("test_shell_collection_fts_inspect"));
  QVERIFY(inspector.isOpen());
  QSqlDatabase db = inspector.db();
  QList<CollectionConfig> collections;
  const QStringList names{QStringLiteral("match-B"), QStringLiteral("match-a"),
                          QStringLiteral("match-c"), QStringLiteral("prematch"),
                          QStringLiteral("match-outside")};
  QStringList paths;
  {
    QVERIFY(db.transaction());
    QSqlQuery collection(db);
    QVERIFY(collection.exec(QStringLiteral("DELETE FROM items")));
    QVERIFY(collection.exec(QStringLiteral("DELETE FROM collections")));
    QVERIFY(collection.prepare(
        QStringLiteral("INSERT INTO collections (name, uuid, last_scanned) VALUES (?, ?, ?)")));
    QSqlQuery item(db);
    QVERIFY(item.prepare(QStringLiteral(
        "INSERT INTO items (collection_id, collection_uuid, path, rel_path, name, last_modified, "
        "file_size) VALUES (?, ?, ?, ?, ?, ?, ?)")));

    for (int i = 0; i <= collectionCount; ++i) {
      CollectionConfig config;
      config.name = QStringLiteral("Scope %1").arg(i);
      config.mediaDirectory = rootDir.path();
      if (i < collectionCount) {
        collections.append(config);
      }
      const QString uuid =
          CollectionUtils::computeCollectionUuid(config.name, config.mediaDirectory);
      collection.addBindValue(config.name);
      collection.addBindValue(uuid);
      collection.addBindValue(QStringLiteral("2026-01-03T00:00:00Z"));
      QVERIFY2(collection.exec(), qPrintable(collection.lastError().text()));

      // Seed three prefix hits, an infix-only miss, and a hit outside the UUID scope.
      const int itemIndex = i == collectionCount ? 4 : i;
      if (i >= 4 && i != collectionCount) {
        continue;
      }
      const QString fileName = names.at(itemIndex) + QStringLiteral(".bin");
      const QString path = rootDir.filePath(fileName);
      paths.append(path);
      item.addBindValue(collection.lastInsertId());
      item.addBindValue(uuid);
      item.addBindValue(path);
      item.addBindValue(fileName);
      item.addBindValue(names.at(itemIndex));
      item.addBindValue(itemIndex == 2 ? QStringLiteral("2026-01-01T00:00:00Z")
                                       : QStringLiteral("2026-01-02T00:00:00Z"));
      item.addBindValue(itemIndex == 2 ? 20 : 10);
      QVERIFY2(item.exec(), qPrintable(item.lastError().text()));
    }
    QVERIFY(db.commit());
  }
  QVERIFY(QMetaObject::invokeMethod(qm, &QueryManager::ensureItemsFtsReady,
                                    Qt::BlockingQueuedConnection));
  {
    QSqlQuery ready(db);
    QVERIFY2(ready.exec(QStringLiteral("SELECT value FROM meta WHERE key = 'items_fts_ready'")),
             qPrintable(ready.lastError().text()));
    QVERIFY(ready.next());
    QCOMPARE(ready.value(0).toString(), QStringLiteral("2"));
  }

  CollectionContext ctx;
  ctx.currentIndex = 0;
  ctx.config = collections.first();
  ctx.queryIncludeAllCollections = true;
  ctx.sortMode = static_cast<SortMode>(sortMode);
  QVERIFY(QMetaObject::invokeMethod(
      qm,
      [qm, ctx, collections]() {
        // Seeding replaced the items directly, without the scan completion
        // that normally invalidates the previous range cache.
        qm->invalidateQueryCaches();
        qm->fetchItemsRange(ctx, collections, UIConstants::Database::PRECOMPUTE_SORT_THRESHOLD, 100,
                            QStringLiteral("mat"));
      },
      Qt::BlockingQueuedConnection));

  // fetchItemsRange has already queued the build. Read its temp table in the
  // next worker invocation, where both the build and inspection are serialized.
  // Publish the result with synchronization visible to ThreadSanitizer even
  // when Qt's blocking queued connection is provided by an uninstrumented Qt.
  QVERIFY(QMetaObject::invokeMethod(
      qm,
      [connectionName = m_connectionName, &cacheResult]() {
        CacheResult result;
        QSqlQuery cached(QSqlDatabase::database(connectionName, /*open=*/false));
        if (cached.exec(QStringLiteral("SELECT position, path FROM sorted_items_cache "
                                       "ORDER BY position"))) {
          while (cached.next()) {
            result.positions.append(cached.value(0).toInt());
            result.paths.append(cached.value(1).toString());
          }
        }
        result.error = cached.lastError();
        cacheResult.set_value(std::move(result));
      },
      Qt::BlockingQueuedConnection));
  const auto cached = cacheFuture.get();
  QVERIFY2(!cached.error.isValid(), qPrintable(cached.error.text()));
  QStringList expectedPaths;
  for (int index : expectedOrder) {
    expectedPaths.append(paths.at(index));
  }
  QCOMPARE(cached.paths, expectedPaths);
  QCOMPARE(cached.positions, (QList<int>{0, 1, 2}));
}

QTEST_MAIN(TestQueryManagerShellCollectionSort)

#include "test_querymanager_shell_collection_sort.moc"
