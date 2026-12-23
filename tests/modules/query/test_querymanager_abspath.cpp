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
#include "uiconstants/database.h"

class TestQueryManagerAbsPath : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void scanStoresAbsolutePathAndRelPath();
  void wordSearch_data();
  void wordSearch();
  void sortedCache_data();
  void sortedCache();
  void randomFolderNavigation();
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

namespace {
struct SearchFixture {
  QTemporaryDir root;
  SessionManager sessionManager;
  QThread worker;
  const QString connection = QStringLiteral("test_qm_search_worker");
  QueryManager *qm = new QueryManager(&sessionManager, connection);
  WorkerSignalSpy errors{qm, &QueryManager::errorOccurred};
  WorkerSignalSpy counts{qm, &QueryManager::itemCountLoaded};
  WorkerSignalSpy ranges{qm, &QueryManager::itemsRangeLoaded};
  CollectionContext ctx;
  QList<CollectionConfig> collections;

  SearchFixture() {
    qm->moveToThread(&worker);
    QObject::connect(&worker, &QThread::finished, qm, &QObject::deleteLater);
    worker.start();
  }

  ~SearchFixture() {
    worker.quit();
    if (!worker.wait(10'000)) {
      worker.terminate();
      worker.wait(10'000);
    }
  }

  void init(int uuidCount);

  [[nodiscard]] QStringList absolutePaths(QStringList paths) const {
    for (QString &path : paths) {
      path = root.filePath(path);
    }
    return paths;
  }

  void fetchRange(int offset, int limit, const QString &filter = {}, bool withCount = false) {
    QVERIFY(QMetaObject::invokeMethod(
        qm,
        [this, offset, limit, filter, withCount]() {
          if (withCount) qm->fetchItemCount(ctx, collections, filter);
          qm->fetchItemsRange(ctx, collections, offset, limit, filter);
        },
        Qt::QueuedConnection));
    QVERIFY(ranges.wait(10'000));
    QCOMPARE(ranges.count(), 1);
    QCOMPARE(ranges.at(0).at(0).toInt(), offset);
    QCOMPARE(errors.count(), 0);
  }

  // A failed cache build falls back to the ordinary range query. Check the
  // actual temp table on its owning connection, including for an empty result.
  void readCache(QStringList &paths) {
    bool ok = false;
    QVERIFY(QMetaObject::invokeMethod(
        qm,
        [&]() {
          QSqlQuery q(QSqlDatabase::database(connection));
          if (!q.exec("SELECT path FROM sorted_items_cache ORDER BY position")) return;
          while (q.next()) {
            paths.append(q.value(0).toString());
          }
          ok = !q.lastError().isValid();
        },
        Qt::BlockingQueuedConnection));
    QVERIFY(ok);
  }
};

void SearchFixture::init(int uuidCount) {
  QVERIFY(root.isValid());
  const QDir dir(root.path());
  QVERIFY(dir.mkpath("Set_1/Sub"));
  QVERIFY(dir.mkpath("Set_10"));
  QVERIFY(dir.mkpath("SetX1"));
  QVERIFY(dir.mkpath("Set%1"));
  // The substring fallback would also find Supernova, which has no word starting with Nova.
  for (const QString &path :
       QStringList{"Alpha Nova.bin", "Set_1/Bravo Nova.bin", "Set_1/Sub/Charlie Nova.bin",
                   "Set_10/Delta Nova.bin", "SetX1/Echo Nova.bin", "Set_1/Supernova.bin",
                   "Set_1/Sub/Other.bin", "Set_1/Sub/100%.bin", "Set%1/Extra.bin",
                   "Set_10/Twin.bin", "Second.bin", "SetX1/100%.bin"}) {
    QFile file(root.filePath(path));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("game"), 4);
  }

  QVERIFY(QMetaObject::invokeMethod(qm, &QueryManager::initDatabase, Qt::BlockingQueuedConnection));
  const QDir dbDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
  KartendTest::InspectorDb inspector(dbDir.filePath("media.db"), "test_qm_word_search");
  QVERIFY(inspector.isOpen());
  QSqlQuery q(inspector.db());
  QVERIFY(q.exec("DELETE FROM item_metadata"));
  QVERIFY(q.exec("DELETE FROM items"));
  QVERIFY(q.exec("DELETE FROM collections"));

  ctx.currentIndex = 0;
  ctx.sortMode = SortMode::NameAscending;
  ctx.config.name = QStringLiteral("Games");
  ctx.config.mediaDirectory = root.path();
  ctx.config.folderBrowsing.includeContentSubfolders = true;
  ctx.config.extensions = {QStringLiteral("bin")};
  collections = {ctx.config};
  WorkerSignalSpy scan(qm, &QueryManager::collectionScanSummary);
  QVERIFY(scan.isValid() && errors.isValid());
  QVERIFY(counts.isValid() && ranges.isValid());
  QVERIFY(QMetaObject::invokeMethod(
      qm, [this]() { qm->ensureScannedForContext(ctx, collections); }, Qt::QueuedConnection));
  QVERIFY(scan.wait(10'000));
  QVERIFY(scan.takeFirst().at(3).toBool());
  QVERIFY(q.exec("UPDATE items SET play_count = 1 WHERE rel_path IN "
                 "('Alpha Nova.bin', 'Set_1/Sub/Charlie Nova.bin')"));
  QCOMPARE(q.numRowsAffected(), 2);
  QVERIFY(q.exec("INSERT INTO item_metadata (collection_uuid, path, tags) "
                 "SELECT collection_uuid, path, '[\"blue\"]' FROM items WHERE rel_path IN "
                 "('Set_1/Bravo Nova.bin', 'SetX1/Echo Nova.bin', 'Set_1/Sub/100%.bin')"));
  QCOMPARE(q.numRowsAffected(), 3);
  QVERIFY(QMetaObject::invokeMethod(qm, &QueryManager::ensureItemsFtsReady,
                                    Qt::BlockingQueuedConnection));
  QVERIFY(q.exec("SELECT value FROM meta WHERE key = 'items_fts_ready'"));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toString(), QStringLiteral("2"));
  q.finish();

  if (uuidCount > 1) {
    // Ten UUIDs allow a deferred range build, more than 500 use query_uuids.
    ctx.queryIncludeDescendants = true;
    ctx.precomputedDescendantUuids
        << CollectionUtils::computeCollectionUuid(ctx.config.name, root.path());
    for (int i = 1; i < uuidCount; ++i) {
      ctx.precomputedDescendantUuids << QStringLiteral("empty-%1").arg(i);
    }
  }
}
} // namespace

void TestQueryManagerAbsPath::wordSearch() {
  QFETCH(QString, folder);
  QFETCH(QString, filter);
  QFETCH(bool, largeScope);
  QFETCH(QStringList, expected);
  SearchFixture f;
  f.init(largeScope ? 501 : 1);
  if (QTest::currentTestFailed()) return;
  f.ctx.config.folderBrowsing.currentSubfolder = folder;
  f.fetchRange(0, 10, filter, /*withCount=*/true);
  if (QTest::currentTestFailed()) return;
  QCOMPARE(f.ranges.takeFirst().at(1).toStringList(), f.absolutePaths(expected));
  QCOMPARE(f.counts.count(), 1);
  QCOMPARE(f.counts.takeFirst().at(0).toInt(), expected.size());
  QCOMPARE(f.errors.count(), 0);
}

void TestQueryManagerAbsPath::sortedCache_data() {
  QTest::addColumn<int>("sortMode");
  QTest::addColumn<int>("uuidCount");
  QTest::addColumn<QString>("folder");
  QTest::addColumn<bool>("showAll");
  QTest::addColumn<QString>("filter");
  QTest::addColumn<QStringList>("expected");

  const int randomSort = int(SortMode::Random);
  const int byName = int(SortMode::NameAscending);
  const int bySize = int(SortMode::SizeAscending);
  const QString folder = QStringLiteral("Set_1");
  const QString word = QStringLiteral("Nova");
  const QString played = QStringLiteral("Nova played:true");
  const QString tagged = QStringLiteral("Nova tag:blue");
  const QStringList hits{"Set_1/Bravo Nova.bin", "Set_1/Sub/Charlie Nova.bin"};
  const QStringList inside{"Set_1/Sub/100%.bin", hits.first(), hits.last(), "Set_1/Sub/Other.bin",
                           "Set_1/Supernova.bin"};
  const QStringList root{"Alpha Nova.bin", "Second.bin"};
  const QStringList others{"Set_10/Delta Nova.bin", "Set_10/Twin.bin", "SetX1/Echo Nova.bin",
                           "SetX1/100%.bin", "Set%1/Extra.bin"};
  QTest::newRow("random-folder") << randomSort << 1 << folder << false << QString() << inside;
  QTest::newRow("random-word") << randomSort << 1 << folder << false << word << hits;
  QTest::newRow("random-played") << randomSort << 1 << folder << false << played
                                 << QStringList{hits.last()};
  QTest::newRow("random-temp") << randomSort << 501 << folder << false << word << hits;
  QTest::newRow("random-temp-tag")
      << randomSort << 501 << folder << false << tagged << QStringList{hits.first()};
  QTest::newRow("random-multiline") << randomSort << 1 << folder << true
                                    << QStringLiteral("Bravo\nNova") << QStringList{hits.first()};
  QTest::newRow("random-empty") << randomSort << 1 << folder << false << QStringLiteral("Delta")
                                << QStringList{};
  QTest::newRow("random-percent-folder") << randomSort << 1 << QStringLiteral("Set%1") << false
                                         << QString() << QStringList{others.last()};
  QTest::newRow("random-root") << randomSort << 1 << QString() << false << QString() << root;
  QTest::newRow("random-show-all")
      << randomSort << 1 << QString() << true << QString() << (root + inside + others);
  QTest::newRow("random-root-token")
      << randomSort << 1 << QString() << false << QStringLiteral("played:true")
      << QStringList{root.first(), hits.last()};
  QTest::newRow("random-root-played")
      << randomSort << 1 << QString() << false << played << QStringList{root.first(), hits.last()};
  QTest::newRow("random-root-ignored-token")
      << randomSort << 1 << QString() << false << QStringLiteral("unknown:value") << root;
  QTest::newRow("name-folder") << byName << 10 << folder << false << QString() << inside;
  QTest::newRow("name-temp-played")
      << byName << 501 << folder << false << played << QStringList{hits.last()};
  // Punctuation alone has no FTS terms, so these use an escaped LIKE bind.
  QTest::newRow("name-temp-like-tag")
      << byName << 501 << folder << false << QStringLiteral("% tag:blue")
      << QStringList{inside.first()};
  QTest::newRow("joined-like") << bySize << 10 << folder << false << QStringLiteral("%")
                               << QStringList{inside.first()};
  QTest::newRow("joined-temp") << bySize << 501 << folder << false << QString()
                               << QStringList{hits.first(), inside.first(), hits.last(),
                                              "Set_1/Sub/Other.bin", "Set_1/Supernova.bin"};
  QTest::newRow("joined-word") << bySize << 10 << folder << false << word << hits;
  QTest::newRow("joined-temp-tag")
      << bySize << 501 << folder << false << tagged << QStringList{hits.first()};
  QTest::newRow("joined-root") << int(SortMode::CollectionAscending) << 10 << QString() << false
                               << QString() << root;
}

void TestQueryManagerAbsPath::sortedCache() {
  QFETCH(int, sortMode);
  QFETCH(int, uuidCount);
  QFETCH(QString, folder);
  QFETCH(bool, showAll);
  QFETCH(QString, filter);
  QFETCH(QStringList, expected);
  SearchFixture f;
  f.init(uuidCount);
  if (QTest::currentTestFailed()) return;
  f.ctx.sortMode = static_cast<SortMode>(sortMode);
  f.ctx.config.folderBrowsing.currentSubfolder = folder;
  f.ctx.config.folderBrowsing.showAllSubfolderItems = showAll;
  expected = f.absolutePaths(expected);

  // Queue the deferred build at a high offset even with a small fixture.
  const bool randomSort = f.ctx.sortMode == SortMode::Random;
  const int offset = randomSort ? 0 : UIConstants::Database::PRECOMPUTE_SORT_THRESHOLD;
  f.fetchRange(offset, 20, filter, /*withCount=*/true);
  if (QTest::currentTestFailed()) return;
  QCOMPARE(f.counts.count(), 1);
  QCOMPARE(f.counts.takeFirst().at(0).toInt(), expected.size());
  if (!randomSort) {
    QVERIFY(f.ranges.takeFirst().at(1).toStringList().isEmpty());
    f.fetchRange(0, 20, filter);
    if (QTest::currentTestFailed()) return;
  }
  QStringList paths = f.ranges.takeFirst().at(1).toStringList();
  QStringList cached;
  f.readCache(cached);
  QCOMPARE(cached, paths);
  if (randomSort) {
    paths.sort();
    expected.sort();
  }
  QCOMPARE(paths, expected);
  QCOMPARE(f.errors.count(), 0);
}

void TestQueryManagerAbsPath::randomFolderNavigation() {
  SearchFixture f;
  f.init(1);
  if (QTest::currentTestFailed()) return;
  f.ctx.sortMode = SortMode::Random;
  WorkerSignalSpy indices(f.qm, &QueryManager::visualIndexForPathLoaded);
  QVERIFY(indices.isValid());
  const auto checkPages = [&](const QString &folder, QStringList expected) {
    f.ctx.config.folderBrowsing.currentSubfolder = folder;
    expected = f.absolutePaths(expected);
    QStringList pages;
    QStringList cached;
    for (int i = 0; i < expected.size(); ++i) {
      f.fetchRange(i, 1);
      if (QTest::currentTestFailed()) return;
      const QStringList page = f.ranges.takeFirst().at(1).toStringList();
      QCOMPARE(page.size(), 1);
      pages.append(page.first());
      // Check before requesting page two. A slow first page can happen to
      // match a later shuffle, but would leave the cache empty or stale.
      if (i == 0) f.readCache(cached);
    }
    f.fetchRange(0, 20, {}, /*withCount=*/true);
    if (QTest::currentTestFailed()) return;
    QCOMPARE(f.counts.count(), 1);
    QCOMPARE(f.counts.takeFirst().at(0).toInt(), expected.size());
    QCOMPARE(f.ranges.takeFirst().at(1).toStringList(), pages);
    QCOMPARE(cached, pages);
    QVERIFY(QMetaObject::invokeMethod(
        f.qm,
        [&f, path = pages.first()]() { f.qm->fetchVisualIndexForPath(f.ctx, f.collections, path); },
        Qt::QueuedConnection));
    QVERIFY(indices.wait(10'000));
    QCOMPARE(indices.takeFirst().at(0).toInt(), 0);
    pages.sort();
    expected.sort();
    QCOMPARE(pages, expected);
  };
  const QStringList root{"Alpha Nova.bin", "Second.bin"};
  checkPages({}, root);
  if (QTest::currentTestFailed()) return;
  checkPages("Set_1", {"Set_1/Bravo Nova.bin", "Set_1/Sub/Charlie Nova.bin", "Set_1/Sub/Other.bin",
                       "Set_1/Supernova.bin", "Set_1/Sub/100%.bin"});
  if (QTest::currentTestFailed()) return;
  checkPages("Set_10", {"Set_10/Delta Nova.bin", "Set_10/Twin.bin"});
  if (QTest::currentTestFailed()) return;
  checkPages({}, root);
  QCOMPARE(f.errors.count(), 0);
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
