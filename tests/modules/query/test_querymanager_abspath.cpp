// Regression tests for Kartend-4te3: items.path now stores the ABSOLUTE
// filesystem path app-wide; items.rel_path holds the media-dir-relative form
// that the subfolder / virtual-folder queries need.
//
//   scanStoresAbsolutePathAndRelPath
//     A fresh scan of a flat file plus a nested-subdir file must persist an
//     absolute items.path and a media-dir-relative items.rel_path.
//
//   reconcileAbsolutizesExistingRowsPreservingStats
//     A pre-v13 items row (relative path, NULL rel_path, non-zero play_count
//     / date_added) must be rewritten in place by
//     QueryManager::maybeAbsolutizeItemPaths — exercised here via the call it
//     makes at the top of loadAllCollections — with path becoming absolute,
//     rel_path backfilled, and every other column preserved.

#include <QCoreApplication>
#include <QDateTime>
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
#include "collection/typehelpers.h"
#include "querymanager.h"
#include "querymanagerhelpers.h"
#include "sessionmanager.h"

class TestQueryManagerAbsPath : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void scanStoresAbsolutePathAndRelPath();
  void wordSearch_data();
  void wordSearch();
  void visualIndexForAbsolutePath_data();
  void visualIndexForAbsolutePath();
  void reconcileAbsolutizesExistingRowsPreservingStats();
  void cachedLoadUsesStoredPathWhenRelPathPointsElsewhere();
};

void TestQueryManagerAbsPath::initTestCase() {
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-abspath"));
}

void TestQueryManagerAbsPath::scanStoresAbsolutePathAndRelPath() {
  QTemporaryDir mediaDir;
  QVERIFY2(mediaDir.isValid(), "Failed to create temporary media directory");

  const QDir dir(mediaDir.path());

  // Flat file at the collection root.
  {
    QFile flat(dir.filePath(QStringLiteral("flat.bin")));
    QVERIFY(flat.open(QIODevice::WriteOnly));
    flat.write("flat");
    flat.close();
  }

  // Nested file inside a subdirectory.
  QVERIFY(dir.mkpath(QStringLiteral("sub")));
  {
    QFile nested(dir.filePath(QStringLiteral("sub/nested.bin")));
    QVERIFY(nested.open(QIODevice::WriteOnly));
    nested.write("nested");
    nested.close();
  }

  CollectionConfig collection;
  collection.name = QStringLiteral("AbsPathCollection");
  collection.mediaDirectory = mediaDir.path();
  collection.folderBrowsing.includeContentSubfolders = true; // so the nested file is scanned
  collection.extensions = {QStringLiteral("bin")};

  QList<CollectionConfig> allCollections;
  allCollections.append(collection);

  CollectionContext ctx;
  ctx.currentIndex = 0;
  ctx.config = collection;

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
  KartendTest::InspectorDb inspector(dbFilePath, QStringLiteral("test_qm_abspath_scan_inspect"));
  QVERIFY2(inspector.isOpen(), "Failed to open inspector database");
  QSqlDatabase inspectDb = inspector.db();

  // Clean slate so prior runs don't contaminate the assertions.
  {
    QSqlQuery q(inspectDb);
    QVERIFY(q.exec(QStringLiteral("DELETE FROM items")));
    QVERIFY(q.exec(QStringLiteral("DELETE FROM collections")));
  }

  const QString uuid =
      CollectionUtils::computeCollectionUuid(collection.name, collection.mediaDirectory);

  // WorkerSignalSpy (not QSignalSpy): qm lives on the worker thread, and
  // Qt 6.4's QSignalSpy connects DirectConnection with no locking, so it
  // would mutate its list on the worker thread while this thread reads it.
  WorkerSignalSpy scanCompletedSpy(qm, &QueryManager::collectionScanCompleted);
  QVERIFY(scanCompletedSpy.isValid());

  QMetaObject::invokeMethod(
      qm, [qm, ctx, allCollections]() { qm->ensureScannedForContext(ctx, allCollections); },
      Qt::QueuedConnection);

  QVERIFY2(scanCompletedSpy.wait(10'000), "Timed out waiting for collectionScanCompleted");

  QSqlQuery q(inspectDb);
  q.prepare(QStringLiteral(
      "SELECT path, rel_path FROM items WHERE collection_uuid = ? ORDER BY rel_path"));
  q.addBindValue(uuid);
  QVERIFY(q.exec());

  QHash<QString, QString> relToAbs;
  while (q.next()) {
    const QString absPath = q.value(0).toString();
    const QString relPath = q.value(1).toString();
    QVERIFY2(QDir::isAbsolutePath(absPath), qPrintable("items.path must be absolute: " + absPath));
    QVERIFY2(!relPath.isEmpty(), "items.rel_path must be populated by the scanner");
    QVERIFY2(!QDir::isAbsolutePath(relPath),
             qPrintable("items.rel_path must be media-dir-relative: " + relPath));
    relToAbs.insert(relPath, absPath);
  }

  QCOMPARE(relToAbs.size(), 2);

  // Flat file: rel_path is the bare filename, path is mediaDir/flat.bin.
  QVERIFY(relToAbs.contains(QStringLiteral("flat.bin")));
  QCOMPARE(relToAbs.value(QStringLiteral("flat.bin")),
           dir.absoluteFilePath(QStringLiteral("flat.bin")));

  // Nested file: rel_path keeps the subdir component, path is fully absolute.
  QVERIFY(relToAbs.contains(QStringLiteral("sub/nested.bin")));
  QCOMPARE(relToAbs.value(QStringLiteral("sub/nested.bin")),
           dir.absoluteFilePath(QStringLiteral("sub/nested.bin")));
}

void TestQueryManagerAbsPath::wordSearch_data() {
  QTest::addColumn<QString>("folder");
  QTest::addColumn<QString>("filter");
  QTest::addColumn<bool>("largeScope");
  QTest::addColumn<QStringList>("expected");

  const QString folder = QStringLiteral("Set_1");
  const QString word = QStringLiteral("Nova");
  const QString played = QStringLiteral("Nova played:true");
  const QString tagged = QStringLiteral("Nova tag:blue");
  const QStringList inside{"Set_1/Bravo Nova.bin", "Set_1/Sub/Charlie Nova.bin"};
  QTest::newRow("root") << QString() << word << false
                        << QStringList{"Alpha Nova.bin", inside.first(), inside.last(),
                                       "Set_10/Delta Nova.bin", "SetX1/Echo Nova.bin"};
  QTest::newRow("root-played") << QString() << played << false
                               << QStringList{"Alpha Nova.bin", inside.last()};
  QTest::newRow("folder") << folder << word << false << inside;
  QTest::newRow("folder-multiline")
      << folder << QStringLiteral("Bravo\nNova") << false << QStringList{inside.first()};
  QTest::newRow("folder-no-match") << folder << QStringLiteral("Delta") << false << QStringList{};
  QTest::newRow("folder-played") << folder << played << false << QStringList{inside.last()};
  QTest::newRow("folder-tag") << folder << tagged << false << QStringList{inside.first()};
  QTest::newRow("folder-temp") << folder << word << true << inside;
  QTest::newRow("folder-temp-tag") << folder << tagged << true << QStringList{inside.first()};
}

void TestQueryManagerAbsPath::wordSearch() {
  QFETCH(QString, folder);
  QFETCH(QString, filter);
  QFETCH(bool, largeScope);
  QFETCH(QStringList, expected);
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QDir dir(root.path());
  QVERIFY(dir.mkpath("Set_1/Sub"));
  QVERIFY(dir.mkpath("Set_10"));
  QVERIFY(dir.mkpath("SetX1"));
  // The substring fallback would also find Supernova, which has no word starting with Nova.
  for (const QString &path :
       QStringList{"Alpha Nova.bin", "Set_1/Bravo Nova.bin", "Set_1/Sub/Charlie Nova.bin",
                   "Set_10/Delta Nova.bin", "SetX1/Echo Nova.bin", "Set_1/Supernova.bin",
                   "Set_1/Sub/Other.bin"}) {
    QFile file(root.filePath(path));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("game"), 4);
  }
  for (QString &path : expected) {
    path = root.filePath(path);
  }

  SessionManager sessionManager;
  auto *qm = new QueryManager(&sessionManager);
  QThread worker;
  qm->moveToThread(&worker);
  QObject::connect(&worker, &QThread::finished, qm, &QObject::deleteLater);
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
  KartendTest::InspectorDb inspector(dbDir.filePath("media.db"), "test_qm_word_search");
  QVERIFY(inspector.isOpen());
  QSqlQuery q(inspector.db());
  QVERIFY(q.exec("DELETE FROM item_metadata"));
  QVERIFY(q.exec("DELETE FROM items"));
  QVERIFY(q.exec("DELETE FROM collections"));

  CollectionContext ctx;
  ctx.currentIndex = 0;
  ctx.sortMode = SortMode::NameAscending;
  ctx.config.name = QStringLiteral("Games");
  ctx.config.mediaDirectory = root.path();
  ctx.config.folderBrowsing.includeContentSubfolders = true;
  ctx.config.extensions = {QStringLiteral("bin")};
  const QList<CollectionConfig> collections{ctx.config};
  WorkerSignalSpy scan(qm, &QueryManager::collectionScanSummary);
  WorkerSignalSpy errors(qm, &QueryManager::errorOccurred);
  QVERIFY(scan.isValid() && errors.isValid());
  QVERIFY(QMetaObject::invokeMethod(
      qm, [qm, ctx, collections]() { qm->ensureScannedForContext(ctx, collections); },
      Qt::QueuedConnection));
  QVERIFY(scan.wait(10'000));
  QVERIFY(scan.takeFirst().at(3).toBool());
  QVERIFY(q.exec("UPDATE items SET play_count = 1 WHERE rel_path IN "
                 "('Alpha Nova.bin', 'Set_1/Sub/Charlie Nova.bin')"));
  QCOMPARE(q.numRowsAffected(), 2);
  QVERIFY(q.exec("INSERT INTO item_metadata (collection_uuid, path, tags) "
                 "SELECT collection_uuid, path, '[\"blue\"]' FROM items WHERE rel_path = "
                 "'Set_1/Bravo Nova.bin'"));
  QCOMPARE(q.numRowsAffected(), 1);
  QVERIFY(QMetaObject::invokeMethod(qm, &QueryManager::ensureItemsFtsReady,
                                    Qt::BlockingQueuedConnection));
  QVERIFY(q.exec("SELECT value FROM meta WHERE key = 'items_fts_ready'"));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toString(), QStringLiteral("2"));
  q.finish();

  ctx.config.folderBrowsing.currentSubfolder = folder;
  if (largeScope) {
    // More than 500 UUIDs switches the filter from IN to the query_uuids temp table.
    ctx.queryIncludeDescendants = true;
    ctx.precomputedDescendantUuids
        << CollectionUtils::computeCollectionUuid(ctx.config.name, root.path());
    for (int i = 0; i < 500; ++i) {
      ctx.precomputedDescendantUuids << QStringLiteral("empty-%1").arg(i);
    }
  }
  WorkerSignalSpy counts(qm, &QueryManager::itemCountLoaded);
  WorkerSignalSpy ranges(qm, &QueryManager::itemsRangeLoaded);
  QVERIFY(counts.isValid() && ranges.isValid());
  QVERIFY(QMetaObject::invokeMethod(
      qm,
      [qm, ctx, collections, filter]() {
        qm->fetchItemCount(ctx, collections, filter);
        qm->fetchItemsRange(ctx, collections, 0, 10, filter);
      },
      Qt::QueuedConnection));
  QVERIFY(ranges.wait(10'000));
  QCOMPARE(ranges.takeFirst().at(1).toStringList(), expected);
  QCOMPARE(counts.count(), 1);
  QCOMPARE(counts.takeFirst().at(0).toInt(), expected.size());
  QCOMPARE(errors.count(), 0);
}

void TestQueryManagerAbsPath::visualIndexForAbsolutePath_data() {
  QTest::addColumn<bool>("isPlaylist");
  QTest::addColumn<QStringList>("expected");

  const QStringList both{"Games/Alpha.bin", "Games/Beta.bin"};
  QTest::newRow("static-playlist") << true << both;
  QTest::newRow("uncached-source") << false << both;
  // Alpha is scanned, but must neither take a position nor shift Beta's index.
  QTest::newRow("beta-only") << true << QStringList{"Games/Beta.bin"};
  QTest::newRow("empty-playlist") << true << QStringList{};
  QTest::newRow("same-name-in-another-source")
      << true << QStringList{"Games Extra/Alpha.bin", "Games/Beta.bin"};
  QTest::newRow("nested-source") << true << QStringList{"Games/Sub/Alpha.bin", "Games/Beta.bin"};
}

void TestQueryManagerAbsPath::visualIndexForAbsolutePath() {
  QFETCH(bool, isPlaylist);
  QFETCH(QStringList, expected);
  const int alphaCount = expected.filter("Alpha.bin").size();
  QTemporaryDir root;
  QVERIFY(root.isValid());
  for (QString &path : expected) {
    path = root.filePath(path);
  }

  QList<CollectionConfig> collections;
  for (const QString &folder : QStringList{"Games", "Games Extra", "Games/Sub"}) {
    CollectionConfig source;
    source.mediaDirectory = root.filePath(folder);
    source.name = QDir(source.mediaDirectory).dirName();
    source.folderBrowsing.includeContentSubfolders = false;
    source.extensions = {QStringLiteral("bin")};
    QVERIFY(QDir().mkpath(source.mediaDirectory));
    collections.append(source);
  }
  const QStringList scanned{root.filePath("Games/Alpha.bin"), root.filePath("Games/Beta.bin"),
                            root.filePath("Games Extra/Alpha.bin"),
                            root.filePath("Games/Sub/Alpha.bin")};
  for (const QString &path : scanned) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("game"), 4);
  }

  SessionManager sessionManager;
  auto *qm = new QueryManager(&sessionManager);
  QThread worker;
  qm->moveToThread(&worker);
  QObject::connect(&worker, &QThread::finished, qm, &QObject::deleteLater);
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
  KartendTest::InspectorDb inspector(dbDir.absoluteFilePath("media.db"),
                                     QStringLiteral("test_qm_abspath_index_inspect"));
  QVERIFY(inspector.isOpen());
  QSqlQuery q(inspector.db());
  QVERIFY(q.exec("DELETE FROM playlist_items"));
  QVERIFY(q.exec("DELETE FROM playlists"));
  QVERIFY(q.exec("DELETE FROM items"));
  QVERIFY(q.exec("DELETE FROM collections"));

  WorkerSignalSpy scanSpy(qm, &QueryManager::collectionScanSummary);
  CollectionContext ctx;
  ctx.sortMode = SortMode::NameAscending;
  for (int i = 0; i < collections.size(); ++i) {
    ctx.currentIndex = i;
    ctx.config = collections.at(i);
    QVERIFY(QMetaObject::invokeMethod(
        qm, [qm, ctx, collections]() { qm->ensureScannedForContext(ctx, collections); },
        Qt::QueuedConnection));
    QVERIFY(scanSpy.wait(10'000));
    QVERIFY(scanSpy.takeFirst().at(3).toBool());
  }

  ctx.currentIndex = 0;
  if (isPlaylist) {
    QVERIFY(q.exec("INSERT INTO playlists (id, name, is_smart) VALUES ('p', 'Picks', 0)"));
    // Insert in reverse order so only the name sort gives the expected positions.
    QVERIFY(
        q.prepare("INSERT INTO playlist_items (playlist_id, position, source_collection_uuid, "
                  "source_path) SELECT 'p', ?, collection_uuid, path FROM items WHERE path = ?"));
    for (int i = 0; i < expected.size(); ++i) {
      q.bindValue(0, i);
      q.bindValue(1, expected.at(expected.size() - 1 - i));
      QVERIFY2(q.exec(), qPrintable(q.lastError().text()));
      QCOMPARE(q.numRowsAffected(), 1);
    }
    CollectionConfig playlist;
    playlist.name = QStringLiteral("Picks");
    playlist.isPlaylist = true;
    playlist.playlistId = QStringLiteral("p");
    ctx.currentIndex = collections.size();
    collections.append(playlist);
  }
  ctx.config = collections.at(ctx.currentIndex);

  // Both unfiltered and indexed counts must restrict playlist membership
  // by the path on the items row.
  QVERIFY(QMetaObject::invokeMethod(qm, &QueryManager::ensureItemsFtsReady,
                                    Qt::BlockingQueuedConnection));
  WorkerSignalSpy countSpy(qm, &QueryManager::itemCountLoaded);
  const auto checkCount = [&](const QString &filter, int expectedCount) {
    QVERIFY(QMetaObject::invokeMethod(
        qm, [qm, ctx, collections, filter]() { qm->fetchItemCount(ctx, collections, filter); },
        Qt::QueuedConnection));
    QVERIFY(countSpy.wait());
    QCOMPARE(countSpy.takeFirst().at(0).toInt(), expectedCount);
  };
  checkCount({}, expected.size());
  checkCount(QStringLiteral("Alpha"), alphaCount);

  WorkerSignalSpy rangeSpy(qm, &QueryManager::itemsRangeLoaded);
  QVERIFY(QMetaObject::invokeMethod(
      qm, [qm, ctx, collections]() { qm->fetchItemsRange(ctx, collections, 0, 10, {}); },
      Qt::QueuedConnection));
  QVERIFY(rangeSpy.wait());
  const QStringList paths = rangeSpy.takeFirst().at(1).toStringList();
  QCOMPARE(paths, expected);

  WorkerSignalSpy indexSpy(qm, &QueryManager::visualIndexForPathLoaded);
  const auto checkIndex = [&](const QString &path, int expectedIndex) {
    QVERIFY(QMetaObject::invokeMethod(
        qm, [qm, ctx, collections, path]() { qm->fetchVisualIndexForPath(ctx, collections, path); },
        Qt::QueuedConnection));
    QVERIFY(indexSpy.wait());
    const auto result = indexSpy.takeFirst();
    QCOMPARE(result.at(1).toString(), path);
    QCOMPARE(result.at(0).toInt(), expectedIndex);
  };
  for (int i = 0; i < paths.size(); ++i) {
    checkIndex(paths.at(i), i);
  }
  checkIndex(root.filePath("Games/Missing.bin"), -1);
  checkIndex(QStringLiteral("Alpha.bin"), -1);
  checkIndex(root.filePath("Games/Alpha.bin.bak"), -1);
  checkIndex(root.filePath("Games/Alpha.bin\n"), -1);
  checkIndex(QString(), -1);
  for (const QString &path : scanned) {
    if (!paths.contains(path)) {
      checkIndex(path, -1);
    }
  }
}

void TestQueryManagerAbsPath::reconcileAbsolutizesExistingRowsPreservingStats() {
  QTemporaryDir mediaDir;
  QVERIFY2(mediaDir.isValid(), "Failed to create temporary media directory");

  const QDir dir(mediaDir.path());

  // The file must exist on disk so the post-reconcile scan keeps the row
  // (deleteMissingItemsByUuidUsingScannedItems would otherwise prune it).
  {
    QFile real(dir.filePath(QStringLiteral("legacy.bin")));
    QVERIFY(real.open(QIODevice::WriteOnly));
    real.write("legacy");
    real.close();
  }

  CollectionConfig collection;
  collection.name = QStringLiteral("ReconcileCollection");
  collection.mediaDirectory = mediaDir.path();
  collection.folderBrowsing.includeContentSubfolders = false;
  collection.extensions = {QStringLiteral("bin")};

  QList<CollectionConfig> allCollections;
  allCollections.append(collection);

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
  KartendTest::InspectorDb inspector(dbFilePath,
                                     QStringLiteral("test_qm_abspath_reconcile_inspect"));
  QVERIFY2(inspector.isOpen(), "Failed to open inspector database");
  QSqlDatabase inspectDb = inspector.db();

  const QString uuid =
      CollectionUtils::computeCollectionUuid(collection.name, collection.mediaDirectory);

  // Seed a pre-v13 row: relative path, NULL rel_path, non-zero usage stats and
  // date_added — exactly what an upgraded database carries before the
  // reconcile runs. Reset the meta gate to '0' so maybeAbsolutizeItemPaths
  // actually executes on the next load.
  constexpr qint64 kDateAdded = 1'700'000'000;
  constexpr qint64 kPlayCount = 7;
  {
    QSqlQuery q(inspectDb);
    QVERIFY(q.exec(QStringLiteral("DELETE FROM items")));
    QVERIFY(q.exec(QStringLiteral("DELETE FROM collections")));

    // A collections row to satisfy the items.collection_id FK; its legacy id
    // is irrelevant to the path reconcile. last_scanned stays in the past so
    // the post-reconcile scan still re-stamps the row.
    QSqlQuery col(inspectDb);
    col.prepare(
        QStringLiteral("INSERT INTO collections (name, uuid, last_scanned) VALUES (?, ?, ?)"));
    col.addBindValue(collection.name);
    col.addBindValue(uuid);
    col.addBindValue(QStringLiteral("1970-01-01T00:00:00Z"));
    QVERIFY2(col.exec(), qPrintable(col.lastError().text()));
    const qint64 legacyId = col.lastInsertId().toLongLong();

    QSqlQuery ins(inspectDb);
    ins.prepare(QStringLiteral(
        "INSERT INTO items (collection_id, collection_uuid, path, rel_path, name, "
        "last_modified, play_count, date_added) VALUES (?, ?, ?, NULL, ?, ?, ?, ?)"));
    ins.addBindValue(legacyId);
    ins.addBindValue(uuid);
    ins.addBindValue(QStringLiteral("legacy.bin")); // RELATIVE path (pre-v13)
    ins.addBindValue(QStringLiteral("legacy"));
    ins.addBindValue(QStringLiteral("2020-01-01T00:00:00Z"));
    ins.addBindValue(kPlayCount);
    ins.addBindValue(kDateAdded);
    QVERIFY2(ins.exec(), qPrintable(ins.lastError().text()));

    QSqlQuery meta(inspectDb);
    QVERIFY(meta.exec(
        QStringLiteral("INSERT INTO meta(key, value) VALUES('items_paths_absolutized', '0') "
                       "ON CONFLICT(key) DO UPDATE SET value='0'")));
  }

  // loadAllCollections calls maybeAbsolutizeItemPaths before its scan loop.
  // WorkerSignalSpy (not QSignalSpy): see the threading note above.
  WorkerSignalSpy itemsLoadedSpy(qm, &QueryManager::itemsLoaded);
  QVERIFY(itemsLoadedSpy.isValid());

  QMetaObject::invokeMethod(
      qm, [qm, allCollections]() { qm->loadAllCollections(allCollections); }, Qt::QueuedConnection);

  QVERIFY2(itemsLoadedSpy.wait(10'000), "Timed out waiting for itemsLoaded");

  // The row must now hold an absolute path + the backfilled rel_path, with the
  // usage stats / date_added preserved untouched.
  QSqlQuery q(inspectDb);
  q.prepare(QStringLiteral(
      "SELECT path, rel_path, play_count, date_added FROM items WHERE collection_uuid = ?"));
  q.addBindValue(uuid);
  QVERIFY(q.exec());
  QVERIFY2(q.next(), "Reconciled row went missing");

  const QString absPath = q.value(0).toString();
  const QString relPath = q.value(1).toString();
  QCOMPARE(absPath, dir.absoluteFilePath(QStringLiteral("legacy.bin")));
  QVERIFY2(QDir::isAbsolutePath(absPath), "items.path must be absolute after reconcile");
  QCOMPARE(relPath, QStringLiteral("legacy.bin"));
  QCOMPARE(q.value(2).toLongLong(), kPlayCount);
  QCOMPARE(q.value(3).toLongLong(), kDateAdded);
  QVERIFY2(!q.next(), "Reconcile must not duplicate the row");

  // The meta gate must now be flipped so subsequent loads skip the reconcile.
  QSqlQuery flag(inspectDb);
  QVERIFY(
      flag.exec(QStringLiteral("SELECT value FROM meta WHERE key = 'items_paths_absolutized'")));
  QVERIFY(flag.next());
  QCOMPARE(flag.value(0).toString(), QStringLiteral("1"));
}

void TestQueryManagerAbsPath::cachedLoadUsesStoredPathWhenRelPathPointsElsewhere() {
  // Kartend-yxahw, at the layer the bug lived in. Every consumer of the cached
  // load re-derives an item's absolute path by joining its media-dir-relative
  // key onto the collection's media directory. That holds for every ordinary
  // row and is DELIBERATELY false for the collapsed multi-disc item, whose
  // path is a generated playlist under <appDataDir>/multi-disc/<uuid>/ while
  // its rel_path places it beside its discs for folder browsing. The join
  // produced a file that does not exist, and everything downstream — launch,
  // details pane, artwork — got that nonexistent path.
  //
  // Driven through the pure helper rather than a live load: the alternative is
  // to craft the row in SQLite and then defeat every rescan heuristic to reach
  // the cached branch, which tests the heuristics more than the fix.
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  const QDir dir(mediaDir.path());

  CollectionConfig collection;
  collection.name = QStringLiteral("OverrideCollection");
  collection.mediaDirectory = mediaDir.path();

  // What the cached load hands over: media-dir-relative keys.
  const QStringList filePaths = {QStringLiteral("ordinary.bin"), QStringLiteral("Recital.m3u")};
  // ...plus the true path for the one row the join cannot reconstruct.
  const QString playlistPath = QStringLiteral("/somewhere/else/multi-disc/abc123/Recital.m3u");
  QHash<QString, QString> storedAbsByKey;
  storedAbsByKey.insert(QStringLiteral("Recital.m3u"), playlistPath);

  QStringList allFilePaths;
  QHash<QString, QString> allFileNames;
  QHash<QString, QString> fileToArtworkDir;
  QHash<QString, QString> fileToMediaDir;
  QHash<QString, int> fileToCollectionIndex;

  QueryManagerInternal::appendFileMapsAndListCanonical(
      0, collection, collection.artworkDirectory, filePaths, allFilePaths, allFileNames,
      fileToArtworkDir, fileToMediaDir, fileToCollectionIndex, false, &storedAbsByKey);

  // The ordinary row still resolves by joining — unchanged behaviour.
  QVERIFY2(allFilePaths.contains(dir.absoluteFilePath(QStringLiteral("ordinary.bin"))),
           qPrintable(QStringLiteral("ordinary row must still join: %1")
                          .arg(allFilePaths.join(QStringLiteral(", ")))));

  // The collapsed row resolves to its real playlist, NOT to the rejoin.
  QVERIFY2(allFilePaths.contains(playlistPath),
           qPrintable(QStringLiteral("expected the stored path %1, got: %2")
                          .arg(playlistPath, allFilePaths.join(QStringLiteral(", ")))));
  QVERIFY2(!allFilePaths.contains(dir.absoluteFilePath(QStringLiteral("Recital.m3u"))),
           "rel_path was rejoined onto the media dir for the collapsed item");

  // And its display name comes from the key, so the tile still reads "Recital"
  // rather than anything derived from the playlist's location.
  QCOMPARE(allFileNames.value(playlistPath), QStringLiteral("Recital"));
}

QTEST_MAIN(TestQueryManagerAbsPath)

#include "test_querymanager_abspath.moc"
