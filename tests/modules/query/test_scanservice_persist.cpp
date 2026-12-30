// Round-trip persistence tests for ScanService (Kartend-7vubk).
//
// tests/integration/test_scanservice.cpp covers only the filesystem walk
// (scanMediaDirectory) and the cancel flag. The persist/reconcile half —
// saveItemsToDatabase -> commitStagedScanResults / prepareCollectionForItemsInsert
// and the deleteItemsMissingFromScan prune step — was untested.
//
// These tests drive the full scan -> persist -> prune pipeline against a REAL
// on-disk SQLite database (the project forbids DB mocking) seeded with the
// production schema (DatabaseSchema::createTables/createIndexes — exactly what
// DatabaseManager::initDatabase runs). ScanService persistence is standalone:
// it only borrows a QSqlDatabase + a PreparedStatementCache, so no
// DatabaseManager/QueryManager is needed. We assert:
//   1. files -> scan -> rows land in `items`
//   2. delete a file -> rescan -> its row is pruned
//   3. a cancelled save applies nothing — the last committed state is intact
#include <filesystem>
#include <memory>
#include <system_error>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

#include "../../support/inspectordb.h"
#include "batchsizes.h"
#include "collection/collectionconfig.h"
#include "collection/typehelpers.h"
#include "databaseschema.h"
#include "errorutils.h"
#include "historystore.h"
#include "itemartwork.h"
#include "itemmetadata.h"
#include "playlistio.h"
#include "preparedstatementcache.h"
#include "querymanager.h"
#include "querymanagerhelpers.h"
#include "querymanagersql.h"
#include "scanservice.h"
#include "usagestatsstore.h"

namespace {

// Real on-disk SQLite + the production schema wired to a standalone
// ScanService. Each instance owns a private temp dir for the db file, so
// parallel test processes never share state.
class PersistFixture {
public:
  explicit PersistFixture(const QString &dbPath = {}) {
    m_dbPath = dbPath.isEmpty() ? m_tmp.filePath(QStringLiteral("scan.db")) : dbPath;
    m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                     QStringLiteral("test_scanservice_persist"));
    m_db.setDatabaseName(m_dbPath);
    m_opened = m_db.open();
    if (m_opened) {
      // Mirror DatabaseManager::initDatabase: pragmas, then schema + indexes.
      DatabaseSchema::applyConnectionPragmas(m_db);
      DatabaseSchema::createTables(m_db);
      DatabaseSchema::createIndexes(m_db);
    }
    m_cache = std::make_unique<PreparedStatementCache>();
    m_cache->setDatabase(m_db);
    m_svc = std::make_unique<ScanService>(m_db, *m_cache, m_txnDepth);
  }
  ~PersistFixture() {
    // Tear down everything that holds the connection (ScanService's queries
    // and the prepared-statement cache) before removeDatabase, otherwise Qt
    // warns the connection is still in use.
    m_svc.reset();
    m_cache.reset();
    if (m_opened) m_db.close();
    m_db = QSqlDatabase();
    QSqlDatabase::removeDatabase(QStringLiteral("test_scanservice_persist"));
  }
  PersistFixture(const PersistFixture &) = delete;
  PersistFixture &operator=(const PersistFixture &) = delete;

  ScanService *service() { return m_svc.get(); }
  [[nodiscard]] bool opened() const { return m_opened; }
  QSqlDatabase &db() { return m_db; }

private:
  QTemporaryDir m_tmp;
  QString m_dbPath;
  QSqlDatabase m_db;
  bool m_opened = false;
  std::unique_ptr<PreparedStatementCache> m_cache;
  // Stands in for QueryManager::m_txnDepth (the guard's shared depth counter).
  int m_txnDepth = 0;
  std::unique_ptr<ScanService> m_svc;
};

bool writeFile(const QString &path, const QByteArray &bytes) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) return false;
  f.write(bytes);
  f.close();
  return true;
}

// The test db holds a single collection, so an unfiltered count is the
// collection's item count.
int itemCount(QSqlDatabase &db) {
  QSqlQuery q(db);
  if (!q.exec(QStringLiteral("SELECT COUNT(*) FROM items")) || !q.next()) return -1;
  return q.value(0).toInt();
}

QSet<QString> itemBaseNames(QSqlDatabase &db) {
  QSet<QString> names;
  QSqlQuery q(db);
  if (q.exec(QStringLiteral("SELECT path FROM items"))) {
    while (q.next()) {
      names.insert(QFileInfo(q.value(0).toString()).fileName());
    }
  }
  return names;
}

CollectionConfig makeConfig(const QString &mediaDir) {
  CollectionConfig cfg;
  cfg.name = QStringLiteral("RoundTrip");
  cfg.mediaDirectory = mediaDir;
  cfg.extensions = QStringList{QStringLiteral("bin")};
  return cfg;
}

bool markStale(QSqlDatabase &db, const CollectionConfig &cfg) {
  QSqlQuery q(db);
  if (!q.prepare(QuerySQL::MARK_COLLECTION_FOR_RESCAN)) return false;
  q.addBindValue(CollectionUtils::computeCollectionUuid(cfg.name, cfg.mediaDirectory));
  return q.exec() && q.numRowsAffected() == 1;
}

bool canDenyListing() {
#ifdef Q_OS_UNIX
  return ::geteuid() != 0;
#else
  return false;
#endif
}

auto restorePermissionsOnExit(const QString &path) {
  return qScopeGuard(
      [path, mode = QFile::permissions(path)] { QFile::setPermissions(path, mode); });
}

// Verify a real open failure, not just what the permission bits suggest.
bool denyListing(const QString &path) {
  if (!QFile::setPermissions(path, {})) return false;
  std::error_code error;
  (void)std::filesystem::directory_iterator(QDir(path).filesystemPath(), error);
  return error == std::errc::permission_denied;
}

// Full scan + save round trip, exactly as the app's load-or-scan path does:
// scanMediaDirectory returns the relative paths + timestamps + signature that
// saveItemsToDatabase consumes verbatim. Returns that first walk's list so a
// test can pin it alongside what the save-time walk persisted; existing
// callers ignore it.
QStringList scanAndSave(ScanService *svc, const CollectionConfig &cfg) {
  QHash<QString, QDateTime> timestamps;
  QString signature;
  const QStringList found = svc->scanMediaDirectory(cfg, timestamps, &signature);
  svc->saveItemsToDatabase(/*collectionIndex=*/0, found, timestamps, cfg, signature);
  return found;
}

// File names (case preserved) of the paths a scan returned, as a set for
// order-independent comparison.
QSet<QString> baseNames(const QStringList &paths) {
  QSet<QString> names;
  for (const QString &p : paths) {
    names.insert(QFileInfo(p).fileName());
  }
  return names;
}

QStringList samplePaths(const QString &json) {
  QStringList paths;
  const auto samples =
      QJsonDocument::fromJson(json.toUtf8()).object().value(QStringLiteral("s")).toArray();
  for (const auto &sample : samples) {
    paths.append(sample.toObject().value(QStringLiteral("p")).toString(QStringLiteral("?")));
  }
  paths.sort();
  return paths;
}

struct SignatureWalkProbe {
  class Iterator : public QDirIterator {
  public:
    Iterator(const QString &path, QDir::Filters filters, IteratorFlags flags, QStringList &visited)
        : QDirIterator(path, filters | QDir::Hidden, flags), m_visited(visited) {}

    QString next() {
      const QString path = QDirIterator::next();
      m_visited.append(path);
      return path;
    }

  private:
    QStringList &m_visited;
  };

  auto makeIterator() {
    return [this](const QString &path, QDir::Filters filters, QDirIterator::IteratorFlags flags) {
      opened.append(path);
      return std::make_unique<Iterator>(path, filters, flags, visited);
    };
  }

  QStringList opened;
  QStringList visited;
};

} // namespace

class TestScanServicePersist : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void scanThenSave_persistsMatchingFiles();
  void recursiveScanAndSeed_ignoreDotDirectories();
  void mediaSeed_prunesDotSubtreesAndBoundsInspections();
  void recursiveWalk_neverOpensDotSubtreesWhenExposed();
  void recursiveWalk_scansButDoesNotDescendSymlinkedDirectories();
  void unreadableChild_preservesCommittedScan_data();
  void unreadableChild_preservesCommittedScan();
  void unreadableUnindexedChild_allowsScanAndPrune_data();
  void unreadableUnindexedChild_allowsScanAndPrune();
  void unreadableChild_failedLookupIsNotEmpty();
  void unreadableChild_preservesMultiDiscRelease();
  void unreadableRoot_isIncomplete_data();
  void unreadableRoot_isIncomplete();
  void vanishedChild_allowsPruning_data();
  void vanishedChild_allowsPruning();
  void directoryListingFailed_checksTypeAfterOpenError();
  void artworkSeed_preservesNativeDirectoryPolicy();
  void scanThenSave_matchesExtensionCaseInsensitively();
  void deleteThenRescan_prunesMissingFile();
  void pruneAndReadd_preservesIndependentReferences();
  void cancelledSave_leavesCommittedStateIntact();
  void cancelledScan_doesNotPoisonRescan();
  void cancelAtIndexingProgress_rollsBackApply_data();
  void cancelAtIndexingProgress_rollsBackApply();
  void rescan_afterConcurrentCommit_preservesBothWrites();
  void persistentWriterLock_reportsPrepareFailureOnce();
  void failedStagingReset_doesNotApplyStaleRows_data();
  void failedStagingReset_doesNotApplyStaleRows();
  void genuineScanFailure_poisonsUuidForSession();
  void emptiedDirectoryRescan_prunesAllAndStampsMetadata();
  void missingDirectoryScan_reportsNotCompleted();
  void fileSize_persistsAndUpdatesOnRescan();
  void metaUpdateFailure_isReportedAndRolledBack();
  void lockContentionApply_retriesBoundedAndReportsOnce();
};

void TestScanServicePersist::initTestCase() {
  // Keep any incidental QStandardPaths use off the real profile; the db/media
  // themselves live in per-test QTemporaryDirs.
  QStandardPaths::setTestModeEnabled(true);
}

void TestScanServicePersist::scanThenSave_persistsMatchingFiles() {
  PersistFixture fx;
  QVERIFY2(fx.opened(), "failed to open + seed the test SQLite database");

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("game-a.bin")), "a"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("game-b.bin")), "bb"));
  // Wrong extension — must not be persisted.
  QVERIFY(writeFile(dir.filePath(QStringLiteral("art.png")), "png"));

  scanAndSave(fx.service(), makeConfig(media.path()));

  QCOMPARE(itemCount(fx.db()), 2);
  QCOMPARE(itemBaseNames(fx.db()),
           (QSet<QString>{QStringLiteral("game-a.bin"), QStringLiteral("game-b.bin")}));
}

void TestScanServicePersist::recursiveScanAndSeed_ignoreDotDirectories() {
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(QDir(media.path()).filePath(QStringLiteral(".selected-root")));
  QVERIFY(dir.mkpath(QStringLiteral(".cache/child")));
  QVERIFY(dir.mkpath(QStringLiteral("visible.pack/.nested")));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("root.bin")), "root"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("visible.pack/visible.bin")), "visible"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral(".cache/cache.bin")), "cache"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral(".cache/child/child.bin")), "child"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("visible.pack/.nested/nested.bin")), "nested"));

  CollectionConfig cfg = makeConfig(dir.absolutePath());
  cfg.folderBrowsing.includeContentSubfolders = true;
  QHash<QString, QDateTime> timestamps;
  QString signature;
  bool completed = false;
  QStringList found = fx.service()->scanMediaDirectory(cfg, timestamps, &signature, &completed);
  QVERIFY(completed);
  found.sort();
  QCOMPARE(found,
           (QStringList{QStringLiteral("root.bin"), QStringLiteral("visible.pack/visible.bin")}));

  const QStringList expectedSamples{QString(), QStringLiteral("visible.pack")};
  QCOMPARE(samplePaths(signature), expectedSamples);

  fx.service()->saveItemsToDatabase(0, found, timestamps, cfg, signature);
  QCOMPARE(itemCount(fx.db()), 2);
  QCOMPARE(itemBaseNames(fx.db()),
           (QSet<QString>{QStringLiteral("root.bin"), QStringLiteral("visible.bin")}));

  // Simulate an older collection with items but no stored directory signature.
  {
    QSqlQuery clear(fx.db());
    QVERIFY(clear.exec(QStringLiteral("UPDATE collections SET dir_signature = ''")));
    QCOMPARE(clear.numRowsAffected(), 1);
  }
  QVERIFY(!fx.service()->needsRescan(0, cfg));
  QSqlQuery seeded(fx.db());
  QVERIFY(seeded.exec(QStringLiteral("SELECT dir_signature FROM collections")));
  QVERIFY(seeded.next());
  QCOMPARE(samplePaths(seeded.value(0).toString()), expectedSamples);
}

void TestScanServicePersist::mediaSeed_prunesDotSubtreesAndBoundsInspections() {
  using namespace QueryManagerInternal;
  constexpr int cap = UIConstants::Database::DIR_SIGNATURE_SEED_MAX_DIRS;
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const QDir root(QDir(temp.path()).filePath(QStringLiteral(".selected-root")));
  const QString dot = QStringLiteral(".cache");
  const QString visible = QStringLiteral("visible.pack");
  const QString nested = QStringLiteral("visible.pack/nested");
  QVERIFY(root.mkpath(nested));
  QVERIFY(writeFile(root.filePath(QStringLiteral("ordinary.bin")), "file"));
  for (int i = 0; i <= cap; ++i) {
    QVERIFY(root.mkpath(dot + QStringLiteral("/child-%1").arg(i)));
  }

  QStringList expectedVisited{root.filePath(dot), root.filePath(visible), root.filePath(nested)};
  QStringList expectedSamples{QString(), visible, nested};
#ifdef Q_OS_UNIX
  const QDir tempRoot(temp.path());
  QVERIFY(tempRoot.mkpath(QStringLiteral("target/child")));
  const QString link = QStringLiteral("linked-directory");
  QVERIFY(QFile::link(tempRoot.filePath(QStringLiteral("target")), root.filePath(link)));
  expectedVisited.append(root.filePath(link));
  expectedSamples.append(link);
#endif
  SignatureWalkProbe walk;
  const QString selectedRoot = QDir::current().relativeFilePath(root.path());
  const QString seeded = seedDirSignatureFromFilesystem(
      selectedRoot, DirSignatureTraversal::MediaSubfolders, walk.makeIterator());
  QCOMPARE(walk.visited.size(), expectedVisited.size());
  walk.visited.sort();
  expectedVisited.sort();
  QCOMPARE(walk.visited, expectedVisited);
  QCOMPARE(walk.opened, (QStringList{root.path(), root.filePath(visible), root.filePath(nested)}));
  expectedSamples.sort();
  QCOMPARE(samplePaths(seeded), expectedSamples);

  SignatureWalkProbe artwork;
  const QString artworkSeed = seedDirSignatureFromFilesystem(
      root.path(), DirSignatureTraversal::ArtworkSubfolders, artwork.makeIterator());
  QCOMPARE(artwork.visited.size(), cap);
  QCOMPARE(samplePaths(artworkSeed).size(), UIConstants::Database::DIR_SIGNATURE_SAMPLE_COUNT);

  // Rejected candidates must also spend the budget. These siblings have no
  // eligible samples, so the sample count cannot serve as the stopping rule.
  const QDir wide(QDir(temp.path()).filePath(QStringLiteral("wide")));
  for (int i = 0; i <= cap; ++i) {
    QVERIFY(wide.mkpath(QStringLiteral(".cache-%1").arg(i)));
  }
  SignatureWalkProbe capped;
  const QString cappedSeed = seedDirSignatureFromFilesystem(
      wide.path(), DirSignatureTraversal::MediaSubfolders, capped.makeIterator());
  QCOMPARE(capped.visited.size(), cap);
  QCOMPARE(capped.opened, QStringList{wide.path()});
  QCOMPARE(samplePaths(cappedSeed), QStringList{QString()});

  SignatureWalkProbe missing;
  QVERIFY(seedDirSignatureFromFilesystem(root.filePath(QStringLiteral("missing")),
                                         DirSignatureTraversal::MediaSubfolders,
                                         missing.makeIterator())
              .isEmpty());
  QVERIFY(missing.opened.isEmpty());
  QVERIFY(missing.visited.isEmpty());
}

// Kartend-hnczr: the parallel walk must prune a dot directory before listing
// it, independently of Qt's native hidden filter (which already hides dot
// names on Linux and macOS but not on Windows). The probe adds QDir::Hidden so
// .cache is listed here as it is on Windows, and records every directory the
// walk opens.
void TestScanServicePersist::recursiveWalk_neverOpensDotSubtreesWhenExposed() {
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  // A dot-named root is the user's choice and is still scanned.
  const QDir root(QDir(media.path()).filePath(QStringLiteral(".selected-root")));
  QVERIFY(root.mkpath(QStringLiteral("eligible/deep.v2")));
  QVERIFY(root.mkpath(QStringLiteral("eligible/.cache/inner")));
  QVERIFY(root.mkpath(QStringLiteral(".cache/a/b")));
  QVERIFY(writeFile(root.filePath(QStringLiteral("root.bin")), "root"));
  QVERIFY(writeFile(root.filePath(QStringLiteral("eligible/eligible.bin")), "eligible"));
  QVERIFY(writeFile(root.filePath(QStringLiteral("eligible/deep.v2/deep.bin")), "deep"));
  QVERIFY(writeFile(root.filePath(QStringLiteral("eligible/.cache/inner/inner.bin")), "inner"));
  QVERIFY(writeFile(root.filePath(QStringLiteral(".cache/cache.bin")), "cache"));
  QVERIFY(writeFile(root.filePath(QStringLiteral(".cache/a/a.bin")), "a"));
  QVERIFY(writeFile(root.filePath(QStringLiteral(".cache/a/b/b.bin")), "b"));

  // The seam really exposes the dot folder to a listing on this platform.
  QStringList exposed;
  QDirIterator listing(root.absolutePath(), QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden);
  while (listing.hasNext()) {
    exposed.append(QFileInfo(listing.next()).fileName());
  }
  QVERIFY(exposed.contains(QStringLiteral(".cache")));

  QStringList opened;
  ScanService::DirectoryWalkProbe probe;
  probe.exposeHidden = true;
  probe.directoryOpened = [&opened, &root](const QString &path) {
    opened.append(root.relativeFilePath(path));
  };
  fx.service()->setDirectoryWalkProbeForTest(probe);

  CollectionConfig cfg = makeConfig(root.absolutePath());
  cfg.folderBrowsing.includeContentSubfolders = true;
  QHash<QString, QDateTime> timestamps;
  QString signature;
  bool completed = false;
  QStringList found = fx.service()->scanMediaDirectory(cfg, timestamps, &signature, &completed);
  QVERIFY(completed);
  found.sort();
  QCOMPARE(found,
           (QStringList{QStringLiteral("eligible/deep.v2/deep.bin"),
                        QStringLiteral("eligible/eligible.bin"), QStringLiteral("root.bin")}));
  QCOMPARE(samplePaths(signature), (QStringList{QString(), QStringLiteral("eligible"),
                                                QStringLiteral("eligible/deep.v2")}));
  // (a) + (b): one listing per eligible directory, none at or under a dot one.
  const QStringList expectedOpened{QStringLiteral("."), QStringLiteral("eligible"),
                                   QStringLiteral("eligible/deep.v2")};
  QStringList firstWalk = opened;
  firstWalk.sort();
  QCOMPARE(firstWalk, expectedOpened);

  // The streaming (staging) walk of a real rescan shares the same pruning.
  opened.clear();
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QStringList secondWalk = opened;
  secondWalk.sort();
  QCOMPARE(secondWalk, expectedOpened);

  // (c) nothing from .cache reaches the database.
  QCOMPARE(itemCount(fx.db()), 3);
  QCOMPARE(itemBaseNames(fx.db()),
           (QSet<QString>{QStringLiteral("root.bin"), QStringLiteral("eligible.bin"),
                          QStringLiteral("deep.bin")}));
  QSqlQuery paths(fx.db());
  QVERIFY(paths.exec(QStringLiteral("SELECT path FROM items")));
  while (paths.next()) {
    const QString rel = root.relativeFilePath(paths.value(0).toString());
    QVERIFY2(!rel.startsWith(QLatin1Char('.')) && !rel.contains(QStringLiteral("/.")),
             qPrintable(rel));
  }
  QSqlQuery collections(fx.db());
  QVERIFY(collections.exec(QStringLiteral("SELECT COUNT(*) FROM collections")));
  QVERIFY(collections.next());
  QCOMPARE(collections.value(0).toInt(), 1);
}

// The explicit-stack walk keeps QDirIterator::Subdirectories' symlink policy:
// a linked directory is scanned itself but never descended into, and a
// dot-named link is pruned like any dot directory.
void TestScanServicePersist::recursiveWalk_scansButDoesNotDescendSymlinkedDirectories() {
#ifdef Q_OS_WIN
  QSKIP("QFile::link creates .lnk shortcuts on Windows, not directory links");
#else
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir root(media.path());
  QVERIFY(root.mkpath(QStringLiteral("real/sub")));
  QVERIFY(writeFile(root.filePath(QStringLiteral("real/real.bin")), "real"));
  QVERIFY(writeFile(root.filePath(QStringLiteral("real/sub/sub.bin")), "sub"));
  QVERIFY(
      QFile::link(root.filePath(QStringLiteral("real")), root.filePath(QStringLiteral("link"))));
  QVERIFY(QFile::link(root.filePath(QStringLiteral("real")),
                      root.filePath(QStringLiteral(".dotlink"))));

  QStringList opened;
  ScanService::DirectoryWalkProbe probe;
  probe.exposeHidden = true;
  probe.directoryOpened = [&opened, &root](const QString &path) {
    opened.append(root.relativeFilePath(path));
  };
  fx.service()->setDirectoryWalkProbeForTest(probe);

  CollectionConfig cfg = makeConfig(root.absolutePath());
  cfg.folderBrowsing.includeContentSubfolders = true;
  QHash<QString, QDateTime> timestamps;
  QString signature;
  bool completed = false;
  QStringList found = fx.service()->scanMediaDirectory(cfg, timestamps, &signature, &completed);
  QVERIFY(completed);
  found.sort();
  QCOMPARE(found, (QStringList{QStringLiteral("link/real.bin"), QStringLiteral("real/real.bin"),
                               QStringLiteral("real/sub/sub.bin")}));
  opened.sort();
  QCOMPARE(opened,
           (QStringList{QStringLiteral("."), QStringLiteral("real"), QStringLiteral("real/sub")}));
#endif
}

void TestScanServicePersist::unreadableChild_preservesCommittedScan_data() {
  QTest::addColumn<bool>("linked");
  QTest::newRow("child") << false;
  // No descent into a link: only the pool task lists this directory.
  QTest::newRow("linked-child") << true;
}

void TestScanServicePersist::unreadableChild_preservesCommittedScan() {
  if (!canDenyListing()) QSKIP("Directory permission denial requires a non-root POSIX user");
  QFETCH(bool, linked);
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QTemporaryDir target;
  QVERIFY(media.isValid() && target.isValid());
  const QDir root(media.path());
  const QString child = root.filePath(QStringLiteral("Jeux_日本%\nGames"));
  if (linked) {
    QVERIFY(QFile::link(target.path(), child));
  } else {
    QVERIFY(root.mkdir(child));
  }
  const QString childFile = QDir(child).filePath(QStringLiteral("child.bin"));
  const QString rootFile = root.filePath(QStringLiteral("root.BIN"));
  QVERIFY(writeFile(rootFile, "root"));
  QVERIFY(writeFile(childFile, "child"));
  CollectionConfig cfg = makeConfig(media.path());
  cfg.folderBrowsing.includeContentSubfolders = true;
  auto *svc = fx.service();
  QVERIFY(svc->ensureCollectionScanned(0, cfg));
  QCOMPARE(itemBaseNames(fx.db()), (QSet<QString>{"root.BIN", "child.bin"}));
  QSqlQuery q(fx.db());
  QVERIFY(q.exec("SELECT dir_signature FROM collections"));
  QVERIFY(q.next());
  const QString committedSignature = q.value(0).toString();
  QVERIFY(!committedSignature.isEmpty());
  q.finish();
  if (linked) {
    // An absolute item key must suffice even without a browse key.
    QVERIFY(q.exec("UPDATE items SET rel_path = NULL"));
    QCOMPARE(q.numRowsAffected(), 2);
  }

  const QString denied = linked ? target.path() : child;
  {
    const auto restore = restorePermissionsOnExit(denied);
    QVERIFY(denyListing(denied));
    // Make a partial apply observable even on filesystems with coarse mtimes.
    QVERIFY(root.mkdir("new-folder"));
    QVERIFY(writeFile(rootFile, "changed"));
    QVERIFY(markStale(fx.db(), cfg));
    QSignalSpy summaries(svc, &ScanService::collectionScanSummary);
    QSignalSpy completions(svc, &ScanService::collectionScanCompleted);
    QVERIFY(!svc->ensureCollectionScanned(0, cfg));
    QVERIFY(!svc->isScanCancelled());
    QCOMPARE(summaries.count(), 1);
    QCOMPARE(summaries.first().at(0).toString(), CollectionUtils::computeCollectionUuid(cfg));
    QCOMPARE(summaries.first().at(2).toInt(), 0);
    QVERIFY(!summaries.first().at(3).toBool());
    QCOMPARE(completions.count(), 1);
    QCOMPARE(completions.first().first(), summaries.first().first());
    QVERIFY(!svc->ensureCollectionScanned(0, cfg));
    QCOMPARE(summaries.count(), 1);
    QCOMPARE(completions.count(), 1);

    QHash<QString, QDateTime> timestamps{{"old", QDateTime::currentDateTime()}};
    QString signature = committedSignature;
    bool completed = true;
    bool readFailed = false;
    QVERIFY(
        svc->scanMediaDirectory(cfg, timestamps, &signature, &completed, &readFailed).isEmpty());
    QVERIFY(!completed);
    QVERIFY(readFailed);
    QVERIFY(timestamps.isEmpty());
    QVERIFY(signature.isEmpty());
    QVERIFY(q.exec("SELECT last_scanned, dir_signature FROM collections"));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toString(), QStringLiteral(""));
    QCOMPARE(q.value(1).toString(), committedSignature);
    QVERIFY(q.exec("SELECT path, file_size FROM items ORDER BY name"));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toString(), childFile);
    QCOMPARE(q.value(1).toInt(), 5);
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toString(), rootFile);
    QCOMPARE(q.value(1).toInt(), 4);
    QVERIFY(!q.next());
  }

  // Restored, still present but now really empty: a new session may prune.
  QVERIFY(QFile::remove(childFile));
  QVERIFY(QDir(child).exists());
  PreparedStatementCache cache;
  cache.setDatabase(fx.db());
  int depth = 0;
  ScanService retry(fx.db(), cache, depth);
  QVERIFY(retry.ensureCollectionScanned(0, cfg));
  QCOMPARE(itemBaseNames(fx.db()), QSet<QString>{"root.BIN"});
  QVERIFY(q.exec("SELECT last_scanned FROM collections"));
  QVERIFY(q.next());
  QVERIFY(!q.value(0).toString().isEmpty());
}

void TestScanServicePersist::unreadableUnindexedChild_allowsScanAndPrune_data() {
  QTest::addColumn<QString>("denied");
  QTest::newRow("sibling-prefix") << QStringLiteral("Games");
  QTest::newRow("literal-wildcards") << QStringLiteral("Game%_");
}

void TestScanServicePersist::unreadableUnindexedChild_allowsScanAndPrune() {
  if (!canDenyListing()) QSKIP("Directory permission denial requires a non-root POSIX user");
  QFETCH(QString, denied);
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir root(media.path());
  QVERIFY(root.mkdir(denied));
  QVERIFY(root.mkdir("Games2"));
  QVERIFY(writeFile(root.filePath("Games2/kept.bin"), "kept"));
  QVERIFY(writeFile(root.filePath("old.bin"), "old"));
  const auto restore = restorePermissionsOnExit(root.filePath(denied));
  QVERIFY(denyListing(root.filePath(denied)));

  CollectionConfig cfg = makeConfig(media.path());
  cfg.folderBrowsing.includeContentSubfolders = true;
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QCOMPARE(itemBaseNames(fx.db()), (QSet<QString>{"kept.bin", "old.bin"}));
  QVERIFY(QFile::remove(root.filePath("old.bin")));
  QVERIFY(writeFile(root.filePath("new.bin"), "new"));
  QVERIFY(markStale(fx.db(), cfg));
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QCOMPARE(itemBaseNames(fx.db()), (QSet<QString>{"kept.bin", "new.bin"}));
}

void TestScanServicePersist::unreadableChild_failedLookupIsNotEmpty() {
  if (!canDenyListing()) QSKIP("Directory permission denial requires a non-root POSIX user");
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  CollectionConfig cfg = makeConfig(media.path());
  cfg.folderBrowsing.includeContentSubfolders = true;
  const QString child = media.filePath("child");
  QVERIFY(QDir().mkdir(child));
  const auto restore = restorePermissionsOnExit(child);
  QVERIFY(denyListing(child));
  QSqlQuery q(fx.db());
  QVERIFY(q.exec("DROP TABLE items"));
  QHash<QString, QDateTime> timestamps;
  bool completed = true;
  QVERIFY(fx.service()->scanMediaDirectory(cfg, timestamps, nullptr, &completed).isEmpty());
  QVERIFY(!completed);
}

void TestScanServicePersist::unreadableChild_preservesMultiDiscRelease() {
  if (!canDenyListing()) QSKIP("Directory permission denial requires a non-root POSIX user");

  // Put the fixture in a private test AppDataLocation so the real inline load
  // can open the same media.db and exercise the stored playlist path override.
  const QString location = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  QVERIFY(QDir().mkpath(QFileInfo(location).absolutePath()));
  QTemporaryDir data(location + "-XXXXXX");
  QVERIFY(data.isValid());
  const auto restoreName = qScopeGuard(
      [name = QCoreApplication::applicationName()] { QCoreApplication::setApplicationName(name); });
  QCoreApplication::setApplicationName(QDir(data.path()).dirName());
  QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), data.path());
  PersistFixture fx(data.filePath("media.db"));
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir root(media.path());
  QVERIFY(root.mkpath("Games/Box"));
  QVERIFY(writeFile(root.filePath("Games/Box/Pair (Disc 1).bin"), "1"));
  QVERIFY(writeFile(root.filePath("Games/Box/Pair (Disc 2).bin"), "2"));
  CollectionConfig cfg = makeConfig(media.path());
  cfg.folderBrowsing.includeContentSubfolders = true;
  cfg.groupMultiDisc = true;
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QSqlQuery q(fx.db());
  QVERIFY(q.exec("SELECT path, rel_path FROM items"));
  QVERIFY(q.next());
  const QString playlist = q.value(0).toString();
  QCOMPARE(q.value(1).toString(), QStringLiteral("Games/Box/Pair.m3u"));
  QVERIFY(!q.next());
  QVERIFY(!playlist.startsWith(media.path()));
  QVERIFY(QFileInfo::exists(playlist));

  const auto restore = restorePermissionsOnExit(root.filePath("Games"));
  QVERIFY(denyListing(root.filePath("Games")));
  // Enough readable files to flush a real staging batch before the failure.
  for (int i = 0; i < KartendDb::BatchSizes::FilesystemScanBatch; ++i) {
    QVERIFY(writeFile(root.filePath(QStringLiteral("new-%1.bin").arg(i)), "new"));
  }
  QVERIFY(markStale(fx.db(), cfg));
  QVERIFY(!fx.service()->ensureCollectionScanned(0, cfg));
  QVERIFY(q.exec("SELECT COUNT(*) FROM temp.scanned_items"));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toInt(), 0);
  q.finish();

  QueryManager query(nullptr, QStringLiteral("test_inline_load"));
  QSignalSpy loaded(&query, &QueryManager::itemsLoaded);
  query.loadAllCollections({cfg});
  QCOMPARE(loaded.count(), 1);
  QCOMPARE(loaded.takeFirst().first().toStringList(), QStringList{playlist});
  // A cancellation, unlike the failed listing, must not fall back to the DB.
  query.requestCancelScan();
  query.loadAllCollections({cfg});
  QCOMPARE(loaded.count(), 1);
  QVERIFY(loaded.takeFirst().first().toStringList().isEmpty());

  QVERIFY(q.exec("SELECT last_scanned FROM collections"));
  QVERIFY(q.next());
  QVERIFY(q.value(0).toString().isEmpty());
  QVERIFY(q.exec("SELECT path FROM items"));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toString(), playlist);
  QVERIFY(!q.next());
  QVERIFY(QFileInfo::exists(playlist));
}

void TestScanServicePersist::unreadableRoot_isIncomplete_data() {
  QTest::addColumn<bool>("recursive");
  QTest::newRow("recursive") << true;
  QTest::newRow("flat") << false;
}

void TestScanServicePersist::unreadableRoot_isIncomplete() {
  if (!canDenyListing()) QSKIP("Directory permission denial requires a non-root POSIX user");
  QFETCH(bool, recursive);
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  CollectionConfig cfg = makeConfig(media.path());
  cfg.folderBrowsing.includeContentSubfolders = recursive;
  const auto restore = restorePermissionsOnExit(media.path());
  QVERIFY(denyListing(media.path()));
  QSignalSpy summaries(fx.service(), &ScanService::collectionScanSummary);
  QVERIFY(!fx.service()->ensureCollectionScanned(0, cfg));
  QCOMPARE(summaries.count(), 1);
  QVERIFY(!summaries.first().at(3).toBool());
  QHash<QString, QDateTime> timestamps;
  QString signature;
  bool completed = true;
  bool readFailed = false;
  QVERIFY(fx.service()
              ->scanMediaDirectory(cfg, timestamps, &signature, &completed, &readFailed)
              .isEmpty());
  QVERIFY(!completed);
  QVERIFY(readFailed);
  QVERIFY(signature.isEmpty());
}

void TestScanServicePersist::vanishedChild_allowsPruning_data() {
  QTest::addColumn<bool>("replaceWithFile");
  QTest::newRow("removed") << false;
  QTest::newRow("replaced-by-file") << true;
}

void TestScanServicePersist::vanishedChild_allowsPruning() {
  QFETCH(bool, replaceWithFile);
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir root(media.path());
  QVERIFY(root.mkdir("child"));
  QVERIFY(writeFile(root.filePath("child/gone.bin"), "gone"));
  CollectionConfig cfg = makeConfig(media.path());
  cfg.folderBrowsing.includeContentSubfolders = true;
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QCOMPARE(itemCount(fx.db()), 1);
  QVERIFY(markStale(fx.db(), cfg));
  bool removed = false;
  ScanService::DirectoryWalkProbe probe;
  probe.directoryOpened = [&](const QString &path) {
    if (path != root.path()) return;
    removed = QDir(root.filePath("child")).removeRecursively();
    if (replaceWithFile && removed) removed = writeFile(root.filePath("child"), "file");
  };
  fx.service()->setDirectoryWalkProbeForTest(probe);
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QVERIFY(removed);
  QCOMPARE(itemCount(fx.db()), 0);
}

void TestScanServicePersist::directoryListingFailed_checksTypeAfterOpenError() {
  using QueryManagerInternal::directoryListingFailed;
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString child = media.filePath("child");
  const auto path = QDir(child).filesystemPath();
  const auto unexpected = std::make_error_code(std::errc::invalid_argument);
  QVERIFY(QDir().mkdir(child));
  QVERIFY(directoryListingFailed(path, unexpected));
  QVERIFY(directoryListingFailed(path, std::make_error_code(std::errc::permission_denied)));
  QVERIFY(QDir().rmdir(child));
  QVERIFY(!directoryListingFailed(path, unexpected));
  QVERIFY(writeFile(child, "file"));
  QVERIFY(!directoryListingFailed(path, unexpected));
}

void TestScanServicePersist::artworkSeed_preservesNativeDirectoryPolicy() {
  using namespace QueryManagerInternal;
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const QDir root(temp.path());
  const QString dot = QStringLiteral(".cache");
  const QString child = QStringLiteral(".cache/child");
  const QString visible = QStringLiteral("visible.pack");
  QVERIFY(root.mkpath(child));
  QVERIFY(root.mkpath(visible));
  QVERIFY(writeFile(root.filePath(QStringLiteral("game.bin")), "game"));

  SignatureWalkProbe media;
  QCOMPARE(samplePaths(seedDirSignatureFromFilesystem(
               root.path(), DirSignatureTraversal::MediaSubfolders, media.makeIterator())),
           (QStringList{QString(), visible}));
  SignatureWalkProbe artwork;
  QCOMPARE(samplePaths(seedDirSignatureFromFilesystem(
               root.path(), DirSignatureTraversal::ArtworkSubfolders, artwork.makeIterator())),
           (QStringList{QString(), dot, child, visible}));
  QCOMPARE(artwork.opened, QStringList{root.path()});
  QCOMPARE(artwork.visited.size(), 3);

  // Exercise the actual artwork writer through the save path. Its stored
  // samples must match Qt's native recursive enumeration on this platform.
  CollectionConfig cfg = makeConfig(root.path());
  cfg.artworkDirectory = root.path();
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QCOMPARE(itemCount(fx.db()), 1);
  QStringList nativeSamples{QString()};
  QDirIterator native(root.path(), QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
  while (native.hasNext()) {
    nativeSamples.append(root.relativeFilePath(native.next()));
  }
  nativeSamples.sort();
#ifdef Q_OS_WIN
  QVERIFY(nativeSamples.contains(dot));
  QVERIFY(nativeSamples.contains(child));
#endif
  QVERIFY(nativeSamples.contains(visible));
  QSqlQuery stored(fx.db());
  QVERIFY(stored.exec(QStringLiteral("SELECT artwork_signature FROM collections")));
  QVERIFY(stored.next());
  QCOMPARE(samplePaths(stored.value(0).toString()), nativeSamples);
}

void TestScanServicePersist::scanThenSave_matchesExtensionCaseInsensitively() {
  // Kartend-fbuxd: ExtensionUtils stores configured extensions lowercased
  // and ScanService builds its QDirIterator name filters without
  // QDir::CaseSensitive, so a suffix that differs only in case must match
  // while any other suffix must not — in both the first walk
  // (scanMediaDirectory) and the save-time stageFlatScan walk.
  PersistFixture fx;
  QVERIFY2(fx.opened(), "failed to open + seed the test SQLite database");

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("lower.bin")), QByteArray()));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("UPPER.BIN")), QByteArray()));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("Mixed.Bin")), QByteArray()));
  // Other suffixes, whatever their case — must not be matched.
  QVERIFY(writeFile(dir.filePath(QStringLiteral("art.png")), QByteArray()));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("COVER.PNG")), QByteArray()));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("notes.txt")), QByteArray()));

  const QStringList found = scanAndSave(fx.service(), makeConfig(media.path()));

  const QSet<QString> expected{QStringLiteral("lower.bin"), QStringLiteral("UPPER.BIN"),
                               QStringLiteral("Mixed.Bin")};
  QCOMPARE(found.size(), 3);
  QCOMPARE(baseNames(found), expected);
  QCOMPARE(itemCount(fx.db()), 3);
  QCOMPARE(itemBaseNames(fx.db()), expected);
}

void TestScanServicePersist::deleteThenRescan_prunesMissingFile() {
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "a"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("b.bin")), "b"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("c.bin")), "c"));

  const CollectionConfig cfg = makeConfig(media.path());
  scanAndSave(fx.service(), cfg);
  QCOMPARE(itemCount(fx.db()), 3);

  // Remove one file on disk, then rescan: its row must be pruned, the others
  // must survive.
  QVERIFY(QFile::remove(dir.filePath(QStringLiteral("b.bin"))));
  scanAndSave(fx.service(), cfg);

  QCOMPARE(itemCount(fx.db()), 2);
  const QSet<QString> names = itemBaseNames(fx.db());
  QVERIFY2(!names.contains(QStringLiteral("b.bin")), "deleted file's row should be pruned");
  QVERIFY(names.contains(QStringLiteral("a.bin")));
  QVERIFY(names.contains(QStringLiteral("c.bin")));
}

void TestScanServicePersist::pruneAndReadd_preservesIndependentReferences() {
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  const QString fileName = QStringLiteral("player's game.bin");
  const QString path = dir.filePath(fileName);
  const QString artwork = dir.filePath(QStringLiteral("custom-cover.png"));
  QVERIFY(writeFile(path, "game"));
  QVERIFY(writeFile(artwork, "cover"));

  const CollectionConfig first = makeConfig(media.path());
  CollectionConfig second = first;
  second.name += QStringLiteral(" Shared");
  const QString firstUuid = CollectionUtils::computeCollectionUuid(first);
  const QString secondUuid = CollectionUtils::computeCollectionUuid(second);
  QVERIFY(firstUuid != secondUuid);

  QSignalSpy errors(fx.service(), &ScanService::errorOccurred);
  QCOMPARE(baseNames(scanAndSave(fx.service(), first)), QSet<QString>{fileName});
  QCOMPARE(baseNames(scanAndSave(fx.service(), second)), QSet<QString>{fileName});
  QCOMPARE(itemCount(fx.db()), 2);

  const QString firstPlayed = QStringLiteral("2025-01-02T03:04:05Z");
  const QString secondPlayed = QStringLiteral("2025-02-03T04:05:06Z");
  const QDateTime firstStamp = QDateTime::fromString(firstPlayed, Qt::ISODate);
  const QDateTime secondStamp = QDateTime::fromString(secondPlayed, Qt::ISODate);
  for (int i = 0; i < 3; ++i) {
    QVERIFY(UsageStatsStore::recordLaunch(fx.db(), firstUuid, path, firstStamp).valueOr(false));
  }
  QVERIFY(UsageStatsStore::recordPlaySession(fx.db(), firstUuid, path, 90).valueOr(false));
  for (int i = 0; i < 7; ++i) {
    QVERIFY(UsageStatsStore::recordLaunch(fx.db(), secondUuid, path, secondStamp).valueOr(false));
  }
  QVERIFY(UsageStatsStore::recordPlaySession(fx.db(), secondUuid, path, 240).valueOr(false));

  ItemMetadataStore::ItemMetadata metadata;
  metadata.collectionUuid = firstUuid;
  metadata.path = path;
  metadata.rating = 4;
  QVERIFY(ItemMetadataStore::save(fx.db(), metadata).valueOr(false));
  const ItemArtworkStore::ItemArtwork front{firstUuid, path, QStringLiteral("front"), artwork, {}};
  QVERIFY(ItemArtworkStore::save(fx.db(), front).valueOr(false));
  const QString historyName = QStringLiteral("Original\nlaunch title");
  QVERIFY(
      HistoryStore::recordLaunch(fx.db(), firstUuid, path, historyName, firstStamp).valueOr(false));

  // PlaylistManager opens its own AppDataLocation/media.db. Create the lists here,
  // then give PlaylistIo the already resolved UUID/path for each membership.
  const QString manualId = QStringLiteral("manual");
  const QString favoritesId = QStringLiteral("favorites");
  QSqlQuery playlists(fx.db());
  QVERIFY2(
      playlists.prepare(QStringLiteral("INSERT INTO playlists (id, name, reserved_kind) "
                                       "VALUES (?, 'Manual', ''), (?, 'Favorites', 'favorites')")),
      qPrintable(playlists.lastError().text()));
  playlists.addBindValue(manualId);
  playlists.addBindValue(favoritesId);
  QVERIFY2(playlists.exec(), qPrintable(playlists.lastError().text()));
  QCOMPARE(playlists.numRowsAffected(), 2);
  for (const QString &id : {manualId, favoritesId}) {
    const auto error = PlaylistIo::insertResolvedM3UItems(fx.db(), id, {{firstUuid, path}});
    if (error) QFAIL(qPrintable(error->message));
  }

  const auto checkRows = [&fx, &path](const QString &sql, const QString &uuid,
                                      const QList<QVariantList> &expected) {
    QSqlQuery q(fx.db());
    QVERIFY2(q.prepare(sql), qPrintable(q.lastError().text()));
    q.addBindValue(uuid);
    q.addBindValue(path);
    QVERIFY2(q.exec(), qPrintable(q.lastError().text()));
    QList<QVariantList> rows;
    while (q.next()) {
      QVariantList row;
      for (int i = 0; i < q.record().count(); ++i) row.append(q.value(i));
      rows.append(row);
    }
    QVERIFY2(!q.lastError().isValid(), qPrintable(q.lastError().text()));
    QCOMPARE(rows, expected);
  };
  const QString usage =
      QStringLiteral("SELECT play_count, last_played, total_play_seconds FROM items "
                     "WHERE collection_uuid = ? AND path = ?");
  const auto checkReferences = [&] {
    checkRows(
        QStringLiteral("SELECT rating FROM item_metadata WHERE collection_uuid = ? AND path = ?"),
        firstUuid, {{4}});
    if (QTest::currentTestFailed()) return;
    checkRows(QStringLiteral("SELECT artwork_type, manual_path FROM item_artwork "
                             "WHERE collection_uuid = ? AND path = ?"),
              firstUuid, {{QStringLiteral("front"), artwork}});
    if (QTest::currentTestFailed()) return;
    checkRows(QStringLiteral("SELECT name, launched_at FROM launch_history "
                             "WHERE collection_uuid = ? AND path = ?"),
              firstUuid, {{historyName, firstPlayed}});
    if (QTest::currentTestFailed()) return;
    checkRows(
        QStringLiteral("SELECT p.id, p.reserved_kind, p.is_smart, pi.position "
                       "FROM playlist_items pi JOIN playlists p ON p.id = pi.playlist_id "
                       "WHERE pi.source_collection_uuid = ? AND pi.source_path = ? ORDER BY p.id"),
        firstUuid,
        {{favoritesId, QStringLiteral("favorites"), 0, 0}, {manualId, QStringLiteral(""), 0, 0}});
    if (QTest::currentTestFailed()) return;
    QFile cover(artwork);
    QVERIFY(cover.open(QIODevice::ReadOnly));
    QCOMPARE(cover.readAll(), QByteArray("cover"));
  };

  checkRows(usage, firstUuid, {{3, firstPlayed, 90}});
  if (QTest::currentTestFailed()) return;
  checkRows(usage, secondUuid, {{7, secondPlayed, 240}});
  if (QTest::currentTestFailed()) return;
  checkReferences();
  if (QTest::currentTestFailed()) return;

  QVERIFY(QFile::remove(path));
  QVERIFY(scanAndSave(fx.service(), first).isEmpty());
  QCOMPARE(itemCount(fx.db()), 1);
  checkRows(usage, firstUuid, {});
  if (QTest::currentTestFailed()) return;
  checkRows(usage, secondUuid, {{7, secondPlayed, 240}});
  if (QTest::currentTestFailed()) return;
  checkReferences();
  if (QTest::currentTestFailed()) return;

  QVERIFY(writeFile(path, "replacement game"));
  QCOMPARE(baseNames(scanAndSave(fx.service(), first)), QSet<QString>{fileName});
  QCOMPARE(itemCount(fx.db()), 2);
  // These are the same UUID/path keys used by the reference checks above.
  checkRows(
      QStringLiteral("SELECT play_count, last_played IS NULL, total_play_seconds, artwork_path "
                     "FROM items WHERE collection_uuid = ? AND path = ?"),
      firstUuid, {{0, 1, 0, artwork}});
  if (QTest::currentTestFailed()) return;
  checkRows(usage, secondUuid, {{7, secondPlayed, 240}});
  if (QTest::currentTestFailed()) return;
  checkReferences();
  if (QTest::currentTestFailed()) return;
  QCOMPARE(errors.count(), 0);
}

void TestScanServicePersist::cancelledSave_leavesCommittedStateIntact() {
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "a"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("b.bin")), "b"));

  const CollectionConfig cfg = makeConfig(media.path());
  // First scan commits two items.
  scanAndSave(fx.service(), cfg);
  QCOMPARE(itemCount(fx.db()), 2);

  // Add a third file, then request cancellation before the next save. The
  // apply phase is gated on !isScanCancelled(), so saveItemsToDatabase must
  // apply nothing: no new row for c.bin and no prune — the items table stays
  // exactly at the last committed state.
  QVERIFY(writeFile(dir.filePath(QStringLiteral("c.bin")), "c"));
  fx.service()->requestCancelScan();
  QVERIFY(fx.service()->isScanCancelled());
  scanAndSave(fx.service(), cfg);

  QCOMPARE(itemCount(fx.db()), 2);
  const QSet<QString> names = itemBaseNames(fx.db());
  QVERIFY2(!names.contains(QStringLiteral("c.bin")), "a cancelled scan must not apply staged rows");
  QVERIFY(names.contains(QStringLiteral("a.bin")));
  QVERIFY(names.contains(QStringLiteral("b.bin")));
}

void TestScanServicePersist::cancelledScan_doesNotPoisonRescan() {
  // Kartend-n0daq: a user-cancelled scan also returns false from
  // scanAndSaveItemsToDatabase, but it must NOT land in m_failedScanUuids —
  // poisoning the uuid would block rescanning the collection until restart.
  // The next ensureCollectionScanned pass must retry and succeed.
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "a"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("b.bin")), "b"));

  const CollectionConfig cfg = makeConfig(media.path());

  // Cancel the moment the scan starts. ensureCollectionScanned resets the
  // cancel token BEFORE emitting scanStarting, so a synchronous
  // requestCancelScan() from the slot survives into the staging/apply
  // isScanCancelled() bails — the same ordering as a user cancelling
  // mid-scan from the UI.
  const QMetaObject::Connection cancelOnStart =
      QObject::connect(fx.service(), &ScanService::scanStarting, fx.service(),
                       [&fx]() { fx.service()->requestCancelScan(); });
  QVERIFY2(!fx.service()->ensureCollectionScanned(0, cfg),
           "a cancelled scan must report failure to the caller");
  QObject::disconnect(cancelOnStart);
  QCOMPARE(itemCount(fx.db()), 0); // the cancelled scan applied nothing

  // The uuid must not be poisoned: the next pass retries and lands both rows.
  QVERIFY2(fx.service()->ensureCollectionScanned(0, cfg),
           "a rescan after user cancellation must run and succeed");
  QCOMPARE(itemCount(fx.db()), 2);
  QCOMPARE(itemBaseNames(fx.db()),
           (QSet<QString>{QStringLiteral("a.bin"), QStringLiteral("b.bin")}));
}

void TestScanServicePersist::cancelAtIndexingProgress_rollsBackApply_data() {
  QTest::addColumn<int>("stagedCount");
  QTest::newRow("empty-stage") << 0;
  QTest::newRow("nonempty-stage") << 1;
}

void TestScanServicePersist::cancelAtIndexingProgress_rollsBackApply() {
  QFETCH(int, stagedCount);
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  const QString a = QStringLiteral("a.bin");
  const QString b = QStringLiteral("b.bin");
  const QString c = QStringLiteral("c.bin");
  QVERIFY(writeFile(dir.filePath(a), "a"));
  QVERIFY(writeFile(dir.filePath(b), "b"));

  const CollectionConfig cfg = makeConfig(media.path());
  auto *svc = fx.service();
  QVERIFY(svc->ensureCollectionScanned(0, cfg));
  QCOMPARE(itemBaseNames(fx.db()), (QSet<QString>{a, b}));

  // Make both stamp values distinguishable from a rescan without waiting for
  // the clock or filesystem timestamp to tick.
  const QString previousTime = QStringLiteral("2000-01-01T00:00:00Z");
  const QString previousSignature = QStringLiteral("previous-scan");
  {
    QSqlQuery stamp(fx.db());
    QVERIFY(stamp.prepare(
        QStringLiteral("UPDATE collections SET last_scanned = ?, dir_signature = ?")));
    stamp.addBindValue(previousTime);
    stamp.addBindValue(previousSignature);
    QVERIFY(stamp.exec());
    QCOMPARE(stamp.numRowsAffected(), 1);
  }

  QVERIFY(QFile::remove(dir.filePath(a)));
  QVERIFY(QFile::remove(dir.filePath(b)));
  if (stagedCount > 0) {
    QVERIFY(writeFile(dir.filePath(c), "c"));
  }

  QSignalSpy summaries(svc, &ScanService::collectionScanSummary);
  bool cancellationRequested = false;
  // The direct slot runs on the test thread inside the scan's progress
  // emission, so the flag is set before apply can proceed to pruning.
  const auto cancelOnIndexing = connect(
      svc, &ScanService::scanItemsProgress, this,
      [&](int applied, int total) {
        if (applied == stagedCount && total == stagedCount) {
          svc->requestCancelScan();
          cancellationRequested = true;
        }
      },
      Qt::DirectConnection);
  const bool success = svc->ensureCollectionScanned(0, cfg);
  disconnect(cancelOnIndexing);
  QVERIFY(cancellationRequested);
  QCOMPARE(summaries.count(), 1);
  QCOMPARE(summaries.first().at(1).toInt(), stagedCount);
  QVERIFY(!summaries.first().at(3).toBool());
  QCOMPARE(summaries.first().at(2).toInt(), 0);
  QVERIFY(!success);
  QCOMPARE(itemCount(fx.db()), 2);
  QCOMPARE(itemBaseNames(fx.db()), (QSet<QString>{a, b}));
  {
    QSqlQuery stamp(fx.db());
    QVERIFY(stamp.exec(QStringLiteral("SELECT last_scanned, dir_signature FROM collections")));
    QVERIFY(stamp.next());
    QCOMPARE(stamp.value(0).toString(), previousTime);
    QCOMPARE(stamp.value(1).toString(), previousSignature);
  }

  QVERIFY(svc->ensureCollectionScanned(0, cfg));
  QCOMPARE(summaries.count(), 2);
  QVERIFY(summaries.last().at(3).toBool());
  QCOMPARE(summaries.last().at(2).toInt(), stagedCount);
  QCOMPARE(itemCount(fx.db()), stagedCount);
  QCOMPARE(itemBaseNames(fx.db()), (stagedCount == 0 ? QSet<QString>{} : QSet<QString>{c}));
}

void TestScanServicePersist::rescan_afterConcurrentCommit_preservesBothWrites() {
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  QVERIFY(writeFile(media.filePath(QStringLiteral("a.bin")), "a"));
  CollectionConfig cfg = makeConfig(media.path());
  scanAndSave(fx.service(), cfg);
  QCOMPARE(itemCount(fx.db()), 1);

  // Changing the extension list forces a rescan regardless of filesystem
  // timestamp resolution. Commit a play count on a second connection after
  // needsRescan reads the collection and before the scan starts writing.
  cfg.extensions.append(QStringLiteral("rom"));
  QVERIFY(writeFile(media.filePath(QStringLiteral("b.rom")), "b"));
  KartendTest::InspectorDb writer(fx.db().databaseName(), QStringLiteral("scan-writer"));
  QVERIFY(writer.isOpen());
  bool committed = false;
  connect(fx.service(), &ScanService::scanStarting, this, [&]() {
    QSqlQuery update(writer.db());
    committed = update.exec(QStringLiteral("UPDATE items SET play_count = 7")) &&
                update.numRowsAffected() == 1;
  });
  QSignalSpy errors(fx.service(), &ScanService::errorOccurred);
  const bool scanned = fx.service()->ensureCollectionScanned(0, cfg);
  QVERIFY(committed);
  QCOMPARE(errors.count(), 0);
  QVERIFY(scanned);
  QCOMPARE(itemBaseNames(fx.db()),
           (QSet<QString>{QStringLiteral("a.bin"), QStringLiteral("b.rom")}));
  QSqlQuery check(writer.db());
  QVERIFY(check.prepare(QStringLiteral("SELECT play_count FROM items WHERE path = ?")));
  check.addBindValue(media.filePath(QStringLiteral("a.bin")));
  QVERIFY(check.exec());
  QVERIFY(check.next());
  QCOMPARE(check.value(0).toInt(), 7);
}

void TestScanServicePersist::persistentWriterLock_reportsPrepareFailureOnce() {
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  QVERIFY(writeFile(media.filePath(QStringLiteral("a.bin")), "a"));

  // Unlike a stale read snapshot, a live writer must still exhaust the
  // bounded retries and report a real failure. Skip only SQLite's own waits.
  QSqlQuery setup(fx.db());
  QVERIFY(setup.exec(QStringLiteral("PRAGMA busy_timeout=0")));
  KartendTest::InspectorDb writer(fx.db().databaseName(), QStringLiteral("scan-lock"));
  QVERIFY(writer.isOpen());
  QSqlQuery lock(writer.db());
  QVERIFY(lock.exec(QStringLiteral("BEGIN IMMEDIATE")));
  QSignalSpy errors(fx.service(), &ScanService::errorOccurred);
  QVERIFY(!fx.service()->ensureCollectionScanned(0, makeConfig(media.path())));
  QVERIFY(lock.exec(QStringLiteral("ROLLBACK")));
  QCOMPARE(errors.count(), 1);
  const auto err = errors.at(0).at(0).value<ErrorUtils::ErrorContext>();
  QCOMPARE(err.source, QStringLiteral("ScanService::prepareCollectionForItemsInsert"));
  QVERIFY2(err.details.contains(QStringLiteral("locked")), qPrintable(err.details));
  QCOMPARE(itemCount(fx.db()), 0);
}

void TestScanServicePersist::failedStagingReset_doesNotApplyStaleRows_data() {
  QTest::addColumn<bool>("streaming");
  QTest::newRow("streaming") << true;
  QTest::newRow("in-memory") << false;
}

void TestScanServicePersist::failedStagingReset_doesNotApplyStaleRows() {
  QFETCH(bool, streaming);
  PersistFixture fx;
  QVERIFY(fx.opened());
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  const QString previousPath = dir.filePath(QStringLiteral("previous.bin"));
  const QString freshPath = dir.filePath(QStringLiteral("fresh.bin"));
  const QString stalePath = dir.filePath(QStringLiteral("stale.bin"));
  const CollectionConfig cfg = makeConfig(media.path());
  QVERIFY(writeFile(previousPath, "previous"));
  QVERIFY(fx.service()->ensureCollectionScanned(0, cfg));
  QCOMPARE(itemCount(fx.db()), 1);

  // Leave the staging row behind across the failed save and the retry.
  const QString previousTime = QStringLiteral("2000-01-01T00:00:00Z");
  const QString previousSignature = QStringLiteral("previous-scan");
  QSqlQuery q(fx.db());
  QVERIFY(q.prepare(QStringLiteral("UPDATE collections SET last_scanned = ?, dir_signature = ?")));
  q.addBindValue(previousTime);
  q.addBindValue(previousSignature);
  QVERIFY(q.exec());
  QCOMPARE(q.numRowsAffected(), 1);
  QVERIFY(q.prepare(QStringLiteral("INSERT INTO temp.scanned_items "
                                   "(path, rel_path, name, last_modified, file_size) "
                                   "VALUES (?, 'stale.bin', 'stale', ?, 5)")));
  q.addBindValue(stalePath);
  q.addBindValue(previousTime);
  QVERIFY(q.exec());
  QVERIFY(q.exec(
      QStringLiteral("CREATE TEMP TRIGGER fail_staging_reset BEFORE DELETE ON temp.scanned_items "
                     "BEGIN SELECT RAISE(ABORT, 'injected staging reset failure'); END")));
  QVERIFY(QFile::remove(previousPath));
  QVERIFY(writeFile(freshPath, "fresh"));

  QSignalSpy errors(fx.service(), &ScanService::errorOccurred);
  if (streaming) {
    QSignalSpy summaries(fx.service(), &ScanService::collectionScanSummary);
    QVERIFY(!fx.service()->ensureCollectionScanned(0, cfg));
    QCOMPARE(summaries.count(), 1);
    QCOMPARE(summaries.first().at(1).toInt(), 0);
    QCOMPARE(summaries.first().at(2).toInt(), 0);
    QVERIFY(!summaries.first().at(3).toBool());
  } else {
    QCOMPARE(scanAndSave(fx.service(), cfg), QStringList{QStringLiteral("fresh.bin")});
  }
  QCOMPARE(errors.count(), 1);
  const auto error = errors.first().first().value<ErrorUtils::ErrorContext>();
  QCOMPARE(error.code, ErrorUtils::ErrorCode::DatabaseQueryFailed);
  QVERIFY2(error.message.contains(QStringLiteral("scan staging table")), qPrintable(error.message));

  QVERIFY(q.exec(QStringLiteral("SELECT path FROM temp.scanned_items")));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toString(), stalePath);
  QVERIFY(!q.next());
  QVERIFY(q.exec(QStringLiteral("SELECT path FROM items")));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toString(), previousPath);
  QVERIFY(!q.next());
  QVERIFY(q.exec(QStringLiteral("SELECT last_scanned, dir_signature FROM collections")));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toString(), previousTime);
  QCOMPARE(q.value(1).toString(), previousSignature);
  q.finish();
  QVERIFY(q.exec(QStringLiteral("DROP TRIGGER temp.fail_staging_reset")));

  // A genuine streaming failure suppresses retries for the collection on
  // that service. Keep the connection (and its TEMP row) for the retry.
  PreparedStatementCache retryCache;
  retryCache.setDatabase(fx.db());
  int retryTxnDepth = 0;
  ScanService retry(fx.db(), retryCache, retryTxnDepth);
  QSignalSpy retryErrors(&retry, &ScanService::errorOccurred);
  if (streaming) {
    QVERIFY(retry.ensureCollectionScanned(0, cfg));
  } else {
    QCOMPARE(scanAndSave(&retry, cfg), QStringList{QStringLiteral("fresh.bin")});
  }
  QCOMPARE(retryErrors.count(), 0);
  QVERIFY(q.exec(QStringLiteral("SELECT path FROM items")));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toString(), freshPath);
  QVERIFY(!q.next());
  QVERIFY(q.exec(QStringLiteral("SELECT last_scanned, dir_signature FROM collections")));
  QVERIFY(q.next());
  QVERIFY(!q.value(0).toString().isEmpty());
  QVERIFY(q.value(0).toString() != previousTime);
  QVERIFY(!q.value(1).toString().isEmpty());
  QVERIFY(q.value(1).toString() != previousSignature);
}

void TestScanServicePersist::genuineScanFailure_poisonsUuidForSession() {
  // Counterpart to cancelledScan_doesNotPoisonRescan: a deterministic scan
  // failure must still poison the uuid so reload-driven passes do not spin an
  // unbreakable scan->fail->reload loop (the original m_failedScanUuids
  // contract).
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "a"));

  const CollectionConfig cfg = makeConfig(media.path());

  // Deterministic genuine failure: without the items table the apply phase
  // cannot upsert and the scan rolls back.
  {
    QSqlQuery drop(fx.db());
    QVERIFY(drop.exec(QStringLiteral("DROP TABLE items")));
  }

  QSignalSpy startSpy(fx.service(), &ScanService::scanStarting);
  QVERIFY(!fx.service()->ensureCollectionScanned(0, cfg));
  QCOMPARE(startSpy.count(), 1);

  // Repair the schema; a non-poisoned uuid would now scan successfully. The
  // poisoned uuid must instead be skipped without even emitting scanStarting.
  DatabaseSchema::createTables(fx.db());
  DatabaseSchema::createIndexes(fx.db());
  QVERIFY2(!fx.service()->ensureCollectionScanned(0, cfg),
           "a genuinely failed scan must stay skipped for the session");
  QCOMPARE(startSpy.count(), 1);
  QCOMPARE(itemCount(fx.db()), 0);
}

void TestScanServicePersist::emptiedDirectoryRescan_prunesAllAndStampsMetadata() {
  // Kartend-fys4o: a directory the user emptied is a COMPLETED zero-file
  // scan — it must persist (prune every stale row + stamp last_scanned) so
  // the items disappear from DB-backed counts and needsRescan stops
  // re-walking the directory on every load.
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "a"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("b.bin")), "b"));

  const CollectionConfig cfg = makeConfig(media.path());
  scanAndSave(fx.service(), cfg);
  QCOMPARE(itemCount(fx.db()), 2);

  // Empty the directory (it still exists) and rescan, mirroring
  // loadOrScanCollection's gating: persist a completed scan even when empty.
  QVERIFY(QFile::remove(dir.filePath(QStringLiteral("a.bin"))));
  QVERIFY(QFile::remove(dir.filePath(QStringLiteral("b.bin"))));

  QHash<QString, QDateTime> timestamps;
  QString signature;
  bool scanCompleted = false;
  const QStringList found =
      fx.service()->scanMediaDirectory(cfg, timestamps, &signature, &scanCompleted);
  QVERIFY(found.isEmpty());
  QVERIFY2(scanCompleted, "empty result from an existing directory is a completed scan");

  fx.service()->saveItemsToDatabase(/*collectionIndex=*/0, found, timestamps, cfg, signature);

  QCOMPARE(itemCount(fx.db()), 0);
  // Scan metadata was stamped: last_scanned is no longer NULL/empty.
  QSqlQuery q(fx.db());
  QVERIFY(q.exec(QStringLiteral("SELECT last_scanned FROM collections LIMIT 1")));
  QVERIFY(q.next());
  QVERIFY2(!q.value(0).toString().isEmpty(), "last_scanned must be stamped by the empty save");
}

void TestScanServicePersist::missingDirectoryScan_reportsNotCompleted() {
  // Kartend-fys4o: a missing / unmounted directory must NOT be treated as a
  // completed zero-file scan — loadOrScanCollection's gate would otherwise
  // prune the whole collection while a network share is briefly down.
  PersistFixture fx;
  QVERIFY(fx.opened());

  CollectionConfig cfg = makeConfig(QStringLiteral("/nonexistent/kartend-test-missing-dir"));
  QHash<QString, QDateTime> timestamps;
  QString signature;
  bool scanCompleted = true; // must be reset to false by the call
  bool readFailed = true;
  const QStringList found =
      fx.service()->scanMediaDirectory(cfg, timestamps, &signature, &scanCompleted, &readFailed);
  QVERIFY(found.isEmpty());
  QVERIFY2(!scanCompleted, "missing directory must not report a completed scan");
  QVERIFY2(!readFailed, "a missing root must not trigger the cached fallback");
}

void TestScanServicePersist::fileSize_persistsAndUpdatesOnRescan() {
  // Kartend-3gb7e: the streaming pipeline staged file_size into scanned_items
  // but the commitStagedScanResults INSERT omitted the column, so every row
  // it persisted kept file_size DEFAULT 0 — the ORDER BY file_size fast
  // paths silently degraded to name order and the metadata sort path had to
  // stat-fallback. file_size must land on first scan AND be refreshed by the
  // ON CONFLICT update on rescan (sizes change, unlike date_added).
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "aaa"));   // 3 bytes
  QVERIFY(writeFile(dir.filePath(QStringLiteral("b.bin")), "bbbbb")); // 5 bytes

  const CollectionConfig cfg = makeConfig(media.path());
  scanAndSave(fx.service(), cfg);

  const auto sizeOf = [&fx](const QString &baseName) -> qint64 {
    QSqlQuery q(fx.db());
    q.prepare(QStringLiteral("SELECT file_size FROM items WHERE path LIKE ?"));
    q.addBindValue(QStringLiteral("%/") + baseName);
    if (!q.exec() || !q.next()) return -1;
    return q.value(0).toLongLong();
  };
  QCOMPARE(sizeOf(QStringLiteral("a.bin")), qint64(3));
  QCOMPARE(sizeOf(QStringLiteral("b.bin")), qint64(5));

  // Grow a.bin and rescan: the conflict-update arm must refresh the stored
  // size for the existing row (a stale value is as bad as a missing one).
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "aaaaaaaaaa")); // 10 bytes
  scanAndSave(fx.service(), cfg);
  QCOMPARE(sizeOf(QStringLiteral("a.bin")), qint64(10));
  QCOMPARE(sizeOf(QStringLiteral("b.bin")), qint64(5));
}

void TestScanServicePersist::metaUpdateFailure_isReportedAndRolledBack() {
  // The legacy save pipeline used to run `metaOk = meta.exec()` and, on
  // failure, simply skip the commit: the guard's dtor rolled back with no log
  // and no errorOccurred, last_scanned never advanced, and needsRescan
  // re-walked the directory on every load — invisibly. The failure must now
  // be surfaced through errorOccurred and the whole apply rolled back.
  PersistFixture fx;
  QVERIFY2(fx.opened(), "failed to open + seed the test SQLite database");

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "a"));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("b.bin")), "b"));

  // Deterministic meta-only fault injection with real SQLite (no mocking):
  // the metadata stamp is the only apply statement that touches last_scanned,
  // so a RAISE trigger scoped to that column fails meta.exec() while leaving
  // prepareCollectionForItemsInsert (name/ext_signature upsert) and the items
  // writes untouched.
  {
    QSqlQuery trig(fx.db());
    QVERIFY(trig.exec(
        QStringLiteral("CREATE TRIGGER fail_meta BEFORE UPDATE OF last_scanned ON collections "
                       "BEGIN SELECT RAISE(ABORT, 'injected meta failure'); END")));
  }

  const CollectionConfig cfg = makeConfig(media.path());
  QSignalSpy errorSpy(fx.service(), &ScanService::errorOccurred);
  scanAndSave(fx.service(), cfg);

  // A non-lock failure reports immediately (no retry ladder churn): exactly
  // one errorOccurred, carrying the meta step's message + driver details.
  QCOMPARE(errorSpy.count(), 1);
  const auto err = errorSpy.at(0).at(0).value<ErrorUtils::ErrorContext>();
  QVERIFY2(err.message.contains(QStringLiteral("collection scan metadata")),
           qPrintable(err.message));
  QVERIFY2(err.details.contains(QStringLiteral("injected meta failure")), qPrintable(err.details));

  // The whole apply rolled back: no items landed and last_scanned still holds
  // the epoch-0 stamp prepareCollectionForItemsInsert seeds a new row with.
  QCOMPARE(itemCount(fx.db()), 0);
  {
    QSqlQuery q(fx.db());
    QVERIFY(q.exec(QStringLiteral("SELECT last_scanned FROM collections LIMIT 1")));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toString(), QDateTime::fromSecsSinceEpoch(0).toString(Qt::ISODate));
  }

  // Self-heals once the fault clears: the next save applies and stamps.
  {
    QSqlQuery drop(fx.db());
    QVERIFY(drop.exec(QStringLiteral("DROP TRIGGER fail_meta")));
  }
  scanAndSave(fx.service(), cfg);
  QCOMPARE(errorSpy.count(), 1); // no new error
  QCOMPARE(itemCount(fx.db()), 2);
}

void TestScanServicePersist::lockContentionApply_retriesBoundedAndReportsOnce() {
  // A failure classified as lock contention (KartendDb::isLockContentionError
  // matches on "locked" in the details) must engage the bounded retry ladder:
  // non-final attempts stay quiet (debug-only), and only the exhausted final
  // attempt reports through errorOccurred — mirroring the streaming twin.
  PersistFixture fx;
  QVERIFY(fx.opened());

  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir dir(media.path());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("a.bin")), "a"));

  // Persistent injected fault whose text classifies as lock contention. A
  // RAISE aborts the statement, so all three attempts fail identically.
  {
    QSqlQuery trig(fx.db());
    QVERIFY(trig.exec(
        QStringLiteral("CREATE TRIGGER fail_meta BEFORE UPDATE OF last_scanned ON collections "
                       "BEGIN SELECT RAISE(ABORT, 'database is locked'); END")));
  }

  const CollectionConfig cfg = makeConfig(media.path());
  QSignalSpy errorSpy(fx.service(), &ScanService::errorOccurred);
  scanAndSave(fx.service(), cfg);

  // Three attempts ran, but only the final one may report.
  QCOMPARE(errorSpy.count(), 1);
  const auto err = errorSpy.at(0).at(0).value<ErrorUtils::ErrorContext>();
  QVERIFY2(err.details.contains(QStringLiteral("database is locked")), qPrintable(err.details));
  QCOMPARE(itemCount(fx.db()), 0); // every attempt rolled back completely
}

QTEST_MAIN(TestScanServicePersist)
#include "test_scanservice_persist.moc"
