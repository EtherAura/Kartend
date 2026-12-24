// Regression test for Kartend-h7xnr.11: loadItemDetail's preview-video lookup
// must use the documented two-root chain — the explicit videoDirectory first,
// then {artworkDir}/video/, the single-root layout the scraper writes to.
//
//   videoLookupUsesTwoRootChain
//     With no explicit videoDirectory, a video under {artworkDir}/video/ must
//     resolve; with both roots populated, the explicit videoDirectory wins.
//
// Kartend-a955n: the manual lookup follows the same chain as the details pane —
// the per-item link, then manualDirectory, then {artworkDir}/manual/, where the
// scraper writes manuals.
//
//   manualLookup, one row per case. The three main ones:
//     "artwork manual folder without a manualDir": {artworkDir}/manual/ resolves.
//     "manualDir wins over the artwork folder": both folders have a match.
//     "missing stored link stays broken": the fallback must not mask a stored
//     link to a file that is gone.
//   The other rows cover a manualDir without a match, a blank and a working
//   stored link, an empty artworkDir, a file in place of the manual folder, a
//   manual of a longer-named item and an item without a collection uuid.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include "../../support/inspectordb.h"
#include "../../support/scopeexit.h"
#include "../../support/testsandbox.h"
#include "../../support/workersignalspy.h"
#include "itemdetaildata.h"
#include "itemmetadata.h"
#include "querymanager.h"
#include "sessionmanager.h"

namespace {
void writeStubFile(const QString &path) {
  QFile f(path);
  QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable("Failed to create " + path));
  f.write("stub");
  f.close();
}
} // namespace

class TestQueryManagerItemDetailVideo : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void videoLookupUsesTwoRootChain();
  void manualLookup_data();
  void manualLookup();
};

void TestQueryManagerItemDetailVideo::initTestCase() {
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-itemdetail-video"));
}

void TestQueryManagerItemDetailVideo::videoLookupUsesTwoRootChain() {
  QTemporaryDir mediaDir;
  QVERIFY2(mediaDir.isValid(), "Failed to create temporary media directory");
  QTemporaryDir artworkDir;
  QVERIFY2(artworkDir.isValid(), "Failed to create temporary artwork directory");
  QTemporaryDir videoDir;
  QVERIFY2(videoDir.isValid(), "Failed to create temporary video directory");

  const QString filePath = QDir(mediaDir.path()).absoluteFilePath(QStringLiteral("sample.bin"));
  writeStubFile(filePath);

  // The scraper's single-root layout: {artworkDir}/video/{baseName}.mp4.
  QVERIFY(QDir(artworkDir.path()).mkpath(QStringLiteral("video")));
  const QString scrapedVideo =
      QDir(artworkDir.path()).absoluteFilePath(QStringLiteral("video/sample.mp4"));
  writeStubFile(scrapedVideo);

  // A competing match under the explicit videoDirectory root.
  const QString explicitVideo =
      QDir(videoDir.path()).absoluteFilePath(QStringLiteral("sample.mp4"));
  writeStubFile(explicitVideo);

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

  // WorkerSignalSpy (not QSignalSpy): qm lives on the worker thread, and
  // Qt 6.4's QSignalSpy connects DirectConnection with no locking.
  WorkerSignalSpy detailSpy(qm, &QueryManager::itemDetailLoaded);
  QVERIFY(detailSpy.isValid());

  // No explicit videoDirectory: the {artworkDir}/video/ fallback must resolve.
  QMetaObject::invokeMethod(
      qm,
      [qm, filePath, art = artworkDir.path()]() {
        qm->loadItemDetail(1, QString(), filePath, art, QString(), QString());
      },
      Qt::QueuedConnection);
  QVERIFY2(detailSpy.wait(10'000), "Timed out waiting for itemDetailLoaded (fallback root)");
  {
    const QList<QVariant> args = detailSpy.takeFirst();
    QCOMPARE(args.at(1).toInt(), 1);
    const auto data = args.at(0).value<ItemDetailData>();
    QVERIFY2(data.valid, "loadItemDetail must produce a valid payload");
    QCOMPARE(data.videoPath, scrapedVideo);
  }

  // Both roots populated: the explicit videoDirectory takes priority.
  QMetaObject::invokeMethod(
      qm,
      [qm, filePath, art = artworkDir.path(), vid = videoDir.path()]() {
        qm->loadItemDetail(2, QString(), filePath, art, vid, QString());
      },
      Qt::QueuedConnection);
  QVERIFY2(detailSpy.wait(10'000), "Timed out waiting for itemDetailLoaded (explicit root)");
  {
    const QList<QVariant> args = detailSpy.takeFirst();
    QCOMPARE(args.at(1).toInt(), 2);
    const auto data = args.at(0).value<ItemDetailData>();
    QVERIFY2(data.valid, "loadItemDetail must produce a valid payload");
    QCOMPARE(data.videoPath, explicitVideo);
  }
}

// Paths are relative to the row's own temporary directory; blank ones are
// passed on as they are.
void TestQueryManagerItemDetailVideo::manualLookup_data() {
  QTest::addColumn<QString>("collectionUuid");
  QTest::addColumn<QString>("storedLink");
  QTest::addColumn<QString>("manualDir");
  QTest::addColumn<QString>("artworkDir");
  QTest::addColumn<QStringList>("files");
  QTest::addColumn<QString>("expected");

  const QString uuid = QStringLiteral("uuid-manual");
  const QString none;
  const QString art = QStringLiteral("art");
  const QString manuals = QStringLiteral("manuals");
  const QString inArt = QStringLiteral("art/manual/sample.pdf");
  const QString inManuals = QStringLiteral("manuals/sample.pdf");
  const QString linked = QStringLiteral("linked/guide.pdf");

  QTest::newRow("artwork manual folder without a manualDir")
      << uuid << none << none << art << QStringList{inArt} << inArt;
  QTest::newRow("manualDir wins over the artwork folder")
      << uuid << none << manuals << art << QStringList{inArt, inManuals} << inManuals;
  QTest::newRow("missing stored link stays broken")
      << uuid << linked << none << art << QStringList{inArt} << none;

  QTest::newRow("manualDir without a match")
      << uuid << none << manuals << art << QStringList{inArt, QStringLiteral("manuals/other.pdf")}
      << inArt;
  QTest::newRow("blank stored link")
      << uuid << QStringLiteral("   ") << none << art << QStringList{inArt} << inArt;
  QTest::newRow("working stored link wins")
      << uuid << linked << manuals << art << QStringList{inArt, inManuals, linked} << linked;
  // The temporary directory is the current one, so a lookup in a bare
  // "manual/" would find this file.
  QTest::newRow("empty artworkDir")
      << uuid << none << none << none << QStringList{QStringLiteral("manual/sample.pdf")} << none;
  QTest::newRow("file in place of the manual folder")
      << uuid << none << none << art << QStringList{QStringLiteral("art/manual")} << none;
  QTest::newRow("manual of a longer-named item")
      << uuid << none << none << art << QStringList{QStringLiteral("art/manual/sample 2.pdf")}
      << none;
  QTest::newRow("no collection uuid") << none << none << none << art << QStringList{inArt} << none;
}

void TestQueryManagerItemDetailVideo::manualLookup() {
  QFETCH(QString, collectionUuid);
  QFETCH(QString, storedLink);
  QFETCH(QString, manualDir);
  QFETCH(QString, artworkDir);
  QFETCH(QStringList, files);
  QFETCH(QString, expected);

  QTemporaryDir rootDir;
  QVERIFY2(rootDir.isValid(), "Failed to create temporary directory");
  const QDir root(rootDir.path());
  const auto inRoot = [&root](const QString &path) {
    return path.trimmed().isEmpty() ? path : root.absoluteFilePath(path);
  };
  for (const QString &file : files) {
    QVERIFY(root.mkpath(QFileInfo(file).path()));
    writeStubFile(inRoot(file));
  }

  const QString previousDir = QDir::currentPath();
  const auto currentDirCleanup =
      KartendTest::makeScopeExit([&previousDir]() { QDir::setCurrent(previousDir); });
  QVERIFY(QDir::setCurrent(rootDir.path()));

  SessionManager sessionManager;
  auto *qm = new QueryManager(&sessionManager);
  QThread worker;
  qm->moveToThread(&worker);
  worker.start();

  const auto workerCleanup = KartendTest::makeScopeExit([&]() {
    qm->requestCancelScan();
    qm->deleteLater();
    worker.quit();
    if (!worker.wait(10'000)) {
      worker.terminate();
      worker.wait(10'000);
    }
  });

  QMetaObject::invokeMethod(qm, &QueryManager::initDatabase, Qt::BlockingQueuedConnection);

  const QString filePath = inRoot(QStringLiteral("sample.bin"));
  if (!storedLink.isEmpty()) {
    // Seed the link through a second connection onto the same file, as the app
    // does: it saves metadata on the main thread and reads it on the worker.
    const QString dbDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    KartendTest::InspectorDb inspector(QDir(dbDir).absoluteFilePath(QStringLiteral("media.db")),
                                       QStringLiteral("test_qm_itemdetail_seed"));
    QVERIFY2(inspector.isOpen(), "Failed to open seeding database connection");
    QSqlDatabase seedDb = inspector.db();
    ItemMetadataStore::ItemMetadata metadata;
    metadata.collectionUuid = collectionUuid;
    metadata.path = filePath;
    metadata.manualPath = inRoot(storedLink);
    QVERIFY2(ItemMetadataStore::save(seedDb, metadata).isOk(), "Failed to seed the manual link");
  }

  WorkerSignalSpy detailSpy(qm, &QueryManager::itemDetailLoaded);
  QVERIFY(detailSpy.isValid());

  QMetaObject::invokeMethod(
      qm,
      [qm, collectionUuid, filePath, art = inRoot(artworkDir), man = inRoot(manualDir)]() {
        qm->loadItemDetail(1, collectionUuid, filePath, art, QString(), man);
      },
      Qt::QueuedConnection);
  QVERIFY2(detailSpy.wait(10'000), "Timed out waiting for itemDetailLoaded");

  const QList<QVariant> args = detailSpy.takeFirst();
  QCOMPARE(args.at(1).toInt(), 1);
  const auto data = args.at(0).value<ItemDetailData>();
  QVERIFY2(data.valid, "loadItemDetail must produce a valid payload");
  // The stored link must have reached the worker, or its rows prove nothing.
  QCOMPARE(data.metadata.manualPath, inRoot(storedLink));
  QCOMPARE(data.manualPath, inRoot(expected));
}

QTEST_MAIN(TestQueryManagerItemDetailVideo)

#include "test_querymanager_itemdetail_video.moc"
