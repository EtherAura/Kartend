// Unit tests for artwork directory collection and asynchronous catalog builds.
#include "artworkpathcatalog.h"

#include "collection/collectionconfig.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFile>
#include <QFuture>
#include <QList>
#include <QScopeGuard>
#include <QSemaphore>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>

namespace {
CollectionConfig makeCollection(const QString &name, const QString &artworkDir, int parentIndex) {
  CollectionConfig c;
  c.name = name;
  c.artworkDirectory = artworkDir;
  c.parentCollectionIndex = parentIndex;
  return c;
}
} // namespace

class TestArtworkPathCatalog : public QObject {
  Q_OBJECT
private slots:
  void collectsRootOnlyWhenDescendantsDisabled();
  void collectsRootAndDescendantsAcyclic();
  void cyclicParentIndexTerminates();
  void selfParentTerminates();
  void clearingSupersedesScan_data();
  void clearingSupersedesScan();
  void abandonPendingBuildsIsIdempotentAndBounded();
};

void TestArtworkPathCatalog::collectsRootOnlyWhenDescendantsDisabled() {
  const QList<CollectionConfig> collections = {
      makeCollection("root", "/art/root", -1),
      makeCollection("child", "/art/child", 0),
  };
  const QStringList dirs = ArtworkPathCatalog::collectArtworkDirs(&collections, 0, false);
  QCOMPARE(dirs.size(), 1);
  QVERIFY(dirs.contains(QStringLiteral("/art/root")));
  QVERIFY(!dirs.contains(QStringLiteral("/art/child")));
}

void TestArtworkPathCatalog::collectsRootAndDescendantsAcyclic() {
  // root(0) -> child(1) -> grandchild(2), plus a sibling(3) directly under root.
  const QList<CollectionConfig> collections = {
      makeCollection("root", "/art/root", -1),
      makeCollection("child", "/art/child", 0),
      makeCollection("grandchild", "/art/grand", 1),
      makeCollection("sibling", "/art/sib", 0),
  };
  const QStringList dirs = ArtworkPathCatalog::collectArtworkDirs(&collections, 0, true);
  QCOMPARE(dirs.size(), 4);
  for (const QString &d : QStringList{"/art/root", "/art/child", "/art/grand", "/art/sib"}) {
    QVERIFY2(dirs.contains(d), qPrintable(d));
  }
}

void TestArtworkPathCatalog::cyclicParentIndexTerminates() {
  // 0's parent is 1 and 1's parent is 0 — a cycle. The walk must terminate (the
  // old recursive version overflowed the stack) and still report both dirs.
  const QList<CollectionConfig> collections = {
      makeCollection("a", "/art/a", 1),
      makeCollection("b", "/art/b", 0),
  };
  const QStringList dirs = ArtworkPathCatalog::collectArtworkDirs(&collections, 0, true);
  QCOMPARE(dirs.size(), 2);
  QVERIFY(dirs.contains(QStringLiteral("/art/a")));
  QVERIFY(dirs.contains(QStringLiteral("/art/b")));
}

void TestArtworkPathCatalog::selfParentTerminates() {
  // A collection whose parent is itself must not loop forever.
  const QList<CollectionConfig> collections = {
      makeCollection("self", "/art/self", 0),
  };
  const QStringList dirs = ArtworkPathCatalog::collectArtworkDirs(&collections, 0, true);
  QCOMPARE(dirs.size(), 1);
  QVERIFY(dirs.contains(QStringLiteral("/art/self")));
}

void TestArtworkPathCatalog::clearingSupersedesScan_data() {
  QTest::addColumn<bool>("clearAll");
  QTest::newRow("stop-silent-loading") << false;
  QTest::newRow("clear-all") << true;
}

void TestArtworkPathCatalog::clearingSupersedesScan() {
  QFETCH(bool, clearAll);
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString pendingPath = tmp.filePath("pending.png");
  const QString cachedPath = tmp.filePath("cached.png");
  // A 1×1 PNG fixture. The catalog enumerates files by extension.
  const QByteArray png = QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0"
                                                "lEQVR42mP8/x8AAwMCAO+ip1sAAAAASUVORK5CYII=");
  {
    QFile fixture(pendingPath);
    QVERIFY(fixture.open(QIODevice::WriteOnly));
    QCOMPARE(fixture.write(png), png.size());
    QVERIFY(fixture.flush());
  }
  QVERIFY(QFile::copy(pendingPath, cachedPath));
  const QList<CollectionConfig> collections = {makeCollection("root", tmp.path(), -1)};

  ArtworkPathCatalog catalog;
  QCOMPARE(catalog.filterAndMarkPending({pendingPath}), QStringList{pendingPath});
  catalog.markSilentlyCached(cachedPath);

  QFuture<void> staleBuild;
  {
    QThreadPool *pool = QThreadPool::globalInstance();
    const int previousMax = pool->maxThreadCount();
    QSemaphore releaseWorker;
    pool->setMaxThreadCount(1);
    pool->start([&releaseWorker] { releaseWorker.acquire(); });
    const auto releaseGate = qScopeGuard([&] {
      releaseWorker.release();
      pool->waitForDone();
      pool->setMaxThreadCount(previousMax);
    });

    staleBuild = catalog.buildFromCollection(&collections, 0);
    QVERIFY(!staleBuild.isFinished());
    if (clearAll) {
      catalog.clearAll();
    } else {
      catalog.clearPathsAndPending();
    }
  }

  QVERIFY(staleBuild.isFinished());
  QVERIFY2(catalog.isEmpty(), "The superseded scan published paths after the catalog was cleared");
  QVERIFY(catalog.isExhausted());

  QFuture<void> freshBuild = catalog.buildFromCollection(&collections, 0);
  freshBuild.waitForFinished();
  QCOMPARE(catalog.totalPaths(), 2);
  QVERIFY(!catalog.isExhausted());
  const QStringList eligible = catalog.filterAndMarkPending(catalog.takeNextBatch(2));
  QVERIFY(eligible.contains(pendingPath));
  QCOMPARE(eligible.contains(cachedPath), clearAll);
  QVERIFY(catalog.isExhausted());
}

void TestArtworkPathCatalog::abandonPendingBuildsIsIdempotentAndBounded() {
  // The shared-teardown-deadline entry point: draining against an expired
  // deadline must abandon rather than wait, repeat calls must no-op, and the
  // destructor after an explicit drain must not wait again. The build scans a
  // real (empty) directory so the future completes quickly regardless.
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QList<CollectionConfig> collections = {
      makeCollection("root", tmp.path(), -1),
  };

  QElapsedTimer timer;
  timer.start();
  {
    ArtworkPathCatalog catalog;
    const QFuture<void> build = catalog.buildFromCollection(&collections, 0);
    Q_UNUSED(build)
    catalog.abandonPendingBuilds(QDeadlineTimer(0)); // already expired: no stacking wait
    catalog.abandonPendingBuilds(QDeadlineTimer(0)); // idempotent
    // destructor drains what's left with its standalone budget
  }
  // Way below the 2000ms standalone budget: nothing stacked sequential waits.
  QVERIFY2(timer.elapsed() < 1500, "abandonPendingBuilds must not stack drain budgets");
}

QTEST_GUILESS_MAIN(TestArtworkPathCatalog)
#include "test_artworkpathcatalog.moc"
