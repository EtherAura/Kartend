#include "test_librarytoolscontroller.h"

#include "applicationcontext.h"
#include "collection/collectionconfig.h"
#include "collection/typehelpers.h" // CollectionUtils::computeCollectionUuid
#include "databasemanager.h"
#include "idatabasemanager.h"
#include "librarytoolscontroller.h"
#include "sessionmanager.h"

#include <QDialog>
#include <QFileInfo>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

namespace {

/// Headless harness: the guard prompts route through stubbed DialogRunners
/// (so no modal ever opens) and the database getter records each resolution
/// while returning null (so no flow proceeds past the guard).
struct LibraryToolsHarness {
  QWidget host;
  QList<CollectionConfig> collections;
  int currentIndex = -1;
  int databaseResolutions = 0;
  /// Returned by the database getter; null unless a case wires a real one.
  IDatabaseManager *database = nullptr;
  QStringList infoTitles;
  QStringList warnTitles;
  LibraryToolsController controller;

  LibraryToolsHarness() {
    LibraryToolsControllerContext ctx;
    ctx.getParentWindow = [this]() -> QWidget * { return &host; };
    ctx.getCollections = [this]() { return &collections; };
    ctx.getCurrentCollectionIndex = [this]() { return currentIndex; };
    ctx.getDatabaseManager = [this]() -> IDatabaseManager * {
      ++databaseResolutions;
      return database;
    };
    ctx.dialogs.info = [this](const QString &title, const QString &) { infoTitles.append(title); };
    ctx.dialogs.warn = [this](const QString &title, const QString &) { warnTitles.append(title); };
    controller.setContext(ctx);
  }

  void runAllToolFlows() {
    controller.showCollectionHealthInteractive();
    controller.showVariantGroupingInteractive();
    controller.bulkEditInteractive();
    controller.reviewMissingMetadataInteractive();
    controller.artworkWizardInteractive();
  }
};

/// The five flows' guard titles, in runAllToolFlows() order.
QStringList expectedGuardTitles() {
  return {QStringLiteral("Collection health"), QStringLiteral("Duplicates and variants"),
          QStringLiteral("Bulk edit"), QStringLiteral("Review missing metadata"),
          QStringLiteral("Assign missing artwork")};
}

} // namespace

void TestLibraryToolsController::toolFlows_withoutCollections_promptToOpenOne() {
  LibraryToolsHarness h; // no collections, index stays -1

  h.runAllToolFlows();

  // Every flow funnels through the shared guard: one "open a collection
  // first" prompt each, delivered through the stubbed runner (never a modal),
  // no identity warning, and no tool dialog constructed under the host.
  QCOMPARE(h.infoTitles, expectedGuardTitles());
  QVERIFY(h.warnTitles.isEmpty());
  QVERIFY(h.host.findChildren<QDialog *>().isEmpty());
}

void TestLibraryToolsController::toolFlows_withOutOfRangeIndex_promptToOpenOne() {
  LibraryToolsHarness h;
  CollectionConfig videos;
  videos.name = QStringLiteral("Videos");
  h.collections = {videos};
  h.currentIndex = 3; // stale index past the end — same guard as "none open"

  h.runAllToolFlows();

  QCOMPARE(h.infoTitles, expectedGuardTitles());
  QVERIFY(h.host.findChildren<QDialog *>().isEmpty());
}

void TestLibraryToolsController::toolFlows_withoutActiveCollection_skipDatabaseResolution() {
  LibraryToolsHarness h;

  h.runAllToolFlows();

  // The guard validates the collection index before touching managers — with
  // nothing open, the database getter must never be invoked.
  QCOMPARE(h.databaseResolutions, 0);
}

void TestLibraryToolsController::toolFlows_withNullDatabaseManager_stopSilently() {
  LibraryToolsHarness h;
  CollectionConfig videos;
  videos.name = QStringLiteral("Videos");
  videos.mediaDirectory = QStringLiteral("/media/videos");
  h.collections = {videos};
  h.currentIndex = 0;

  h.runAllToolFlows();

  // Active collection + resolvable uuid, but no database manager: each flow
  // must reach the db null-guard (five resolutions) and stop without any
  // prompt or dialog — mirrors the pre-wiring window during startup.
  QCOMPARE(h.databaseResolutions, 5);
  QVERIFY(h.infoTitles.isEmpty());
  QVERIFY(h.warnTitles.isEmpty());
  QVERIFY(h.host.findChildren<QDialog *>().isEmpty());
}

void TestLibraryToolsController::toolFlows_withEmptyCollection_reportNothingToDo() {
  // Real DatabaseManager on the binary's sandboxed on-disk SQLite file — the
  // flows get past the db null-guard and query it for the collection's rows.
  SessionManager session;
  ApplicationContext appCtx;
  appCtx.managers.sessionManager = &session;
  DatabaseManager db(&appCtx);
  db.initDatabase();
  appCtx.managers.databaseManager = &db;
  QVERIFY2(!db.databaseFilePath().isEmpty(), "database was not initialised");
  QVERIFY(QFileInfo::exists(db.databaseFilePath()));

  // A real (empty) media directory so the collection's uuid resolves; no
  // items were ever scanned into it and no artwork directory is configured.
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  CollectionConfig videos;
  videos.name = QStringLiteral("Videos");
  videos.mediaDirectory = mediaDir.path();
  videos.artworkDirectory.clear();
  QVERIFY(!CollectionUtils::computeCollectionUuid(videos).isEmpty());

  LibraryToolsHarness h;
  h.database = &db;
  h.collections = {videos};
  h.currentIndex = 0;

  // Collection health execs its report dialog even for an empty collection,
  // so it is left out; the other four stop at their "nothing to do" box.
  h.controller.showVariantGroupingInteractive();
  h.controller.bulkEditInteractive();
  h.controller.reviewMissingMetadataInteractive();
  h.controller.artworkWizardInteractive();

  // Each post-guard box goes through the ctx runner (never a stock modal),
  // none of them is a warning, and no tool dialog was built under the host.
  QCOMPARE(h.databaseResolutions, 4);
  const QStringList expected{QStringLiteral("Duplicates and variants"), QStringLiteral("Bulk edit"),
                             QStringLiteral("Review missing metadata"),
                             QStringLiteral("Assign missing artwork")};
  QCOMPARE(h.infoTitles, expected);
  QVERIFY(h.warnTitles.isEmpty());
  QVERIFY(h.host.findChildren<QDialog *>().isEmpty());
}
