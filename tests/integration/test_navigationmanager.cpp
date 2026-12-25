#include "test_navigationmanager.h"

#include "../support/inspectordb.h"
#include "applicationcontext.h"
#include "applicationmanager.h"
#include "collection/collectionconfig.h"
#include "collection/collectioncontext.h"
#include "collection/hierarchyhelpers.h"
#include "collection/typehelpers.h"
#include "databasemanager.h"
#include "detailspane.h"
#include "detailspanemanager.h"
#include "emptystatewidget.h"
#include "errorutils.h"
#include "idatabasemanager.h"
#include "interactionmanager.h"
#include "isettingsmanager.h"
#include "kartlink.h"
#include "launcherimportservice.h"
#include "loadingoverlay.h"
#include "mainwindow.h"
// Tests that load persisted settings or wait for database replies use the real fixture.
#include "mainwindowfixture.h"
// Kartend-xrj9r: the rest of this suite asserts only on in-memory coordinator
// state (never on persisted rows/INI), so it runs against the mocked fixture —
// no SQLite/QSettings setup per slot.
#include "mocks/mockedmainwindowfixture.h"
#include "navigationmanager.h"
#include "navigationstackmanager.h"
#include "preparedstatementcache.h"
#include "scanservice.h"
#include "scrollmanager.h"
#include "searchloadingoverlay.h"
#include "searchmanager.h"
#include "selectionmanager.h"
#include "sessionmanager.h"
#include "settingsmanager.h"
#include "settingsutils.h"

#include <algorithm>
#include <filesystem>
#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

namespace {

CollectionConfig makeCollectionStub(const QString &name, int parentIndex = -1) {
  CollectionConfig cfg;
  cfg.name = name;
  cfg.parentCollectionIndex = parentIndex;
  cfg.isSubcollection = (parentIndex >= 0);
  // mediaDirectory left empty intentionally — onSubcollectionEntered's
  // navigation attempt should fail validateCollectionIndex (no media, no
  // descendants), which is exactly the unwind-on-failure path we want to
  // exercise.
  return cfg;
}

CollectionConfig searchCollection(const QString &name, const QTemporaryDir &media) {
  auto cfg = makeCollectionStub(name);
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = media.path();
  cfg.extensions = {QStringLiteral("mp4")};
  // Use the directory signature to avoid repeat scans on subsecond mtimes.
  cfg.folderBrowsing.includeContentSubfolders = true;
  return cfg;
}

void seedSearchCollections(const QList<CollectionConfig> &collections) {
  ApplicationContext ctx;
  SettingsManager settings(&ctx);
  if (settings.saveCollections(collections).isError()) {
    qFatal("Failed to seed search collections");
  }
}

bool needsRescan(const KartendTest::InspectorDb &inspector, const CollectionConfig &cfg) {
  auto connection = inspector.db();
  PreparedStatementCache cache;
  cache.setDatabase(connection);
  int depth = 0;
  ScanService service(connection, cache, depth);
  return service.needsRescan(0, cfg);
}

} // namespace

void TestNavigationManager::testOnCollectionSelectedClearsNavigationStack() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();
  QVERIFY(nav);

  // Pre-load the stack so we can observe the clear() in onCollectionSelected.
  // The contract is that selecting a top-level collection always discards
  // any pending hierarchy traversal — otherwise "Back" from the new view
  // would jump into a stale parent path.
  nav->stackManager()->push(7);
  nav->stackManager()->push(11);
  QVERIFY(!nav->stackManager()->isEmpty());

  // collectionIndex is out of range for the empty m_collections, so
  // showCollectionItems short-circuits via validateCollectionIndex. The
  // contract under test is the clear() that runs *before* the navigation
  // attempt — it must execute regardless of whether the target is valid.
  nav->onCollectionSelected(0);

  QVERIFY(nav->stackManager()->isEmpty());
  QCOMPARE(nav->stackManager()->depth(), 0);
}

void TestNavigationManager::testOnSubcollectionEnteredIgnoresOutOfRangeIndex() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  // Seed a single in-range entry so we can assert that the only rejected
  // call paths are the out-of-range ones.
  win->m_collections.append(makeCollectionStub(QStringLiteral("Solo")));
  win->m_currentCollectionIndex = 0;
  nav->stackManager()->push(42); // sentinel — must remain after the calls

  nav->onSubcollectionEntered(-1);
  nav->onSubcollectionEntered(99);

  // Out-of-range indices fail the outer guard before any push/pop logic
  // runs, so the sentinel must survive untouched. A regression that pushed
  // on every call (or popped unconditionally) would change this.
  QCOMPARE(nav->stackManager()->size(), 1);
  QCOMPARE(nav->stackManager()->top(), 42);
}

void TestNavigationManager::testOnSubcollectionEnteredUnwindsPushOnNavigationFailure() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Parent")));
  win->m_collections.append(makeCollectionStub(QStringLiteral("Child"), /*parentIndex=*/0));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();

  QVERIFY(nav->stackManager()->isEmpty());

  // The child has no media directory and no descendants, so
  // validateCollectionIndex → showCollectionItems returns false. The slot
  // must undo the speculative push it performed before showCollectionItems
  // was called; otherwise the back-stack would accumulate entries for
  // navigations that never actually happened.
  nav->onSubcollectionEntered(1);

  QVERIFY(nav->stackManager()->isEmpty());
}

void TestNavigationManager::testOnSubcollectionEnteredSkipsPushWhenNoCurrentCollection() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Solo")));
  win->m_currentCollectionIndex = -1; // pre-startup: nothing selected yet
  QVERIFY(nav->stackManager()->isEmpty());

  // Even though the target index is in range, the stack push is gated on
  // `*m_currentCollectionIndex >= 0`. With no current collection, there is
  // nothing meaningful to "go back to," so the stack must stay empty even
  // after the navigation attempt fails and triggers the defensive pop.
  nav->onSubcollectionEntered(0);

  QVERIFY(nav->stackManager()->isEmpty());
}

void TestNavigationManager::testOnMediaLibraryErrorRendersErrorWidget() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();
  QWidget *gridContainer = win->m_gridContainer;
  QVERIFY(gridContainer);

  // Pre-existing noItemsWidget children must be removed by the slot so the
  // new error widget is the unambiguous result of this call. Insert a
  // sentinel and confirm it gets scheduled for deletion.
  auto *stale = new QWidget(gridContainer);
  stale->setObjectName(QStringLiteral("noItemsWidget"));
  QPointer<QWidget> stalePtr(stale);

  const auto error = ErrorUtils::ErrorContext::error(
      ErrorUtils::ErrorCode::DatabaseQueryFailed, QStringLiteral("integration test forced error"),
      QStringLiteral("TestNavigationManager"));

  // test_main.cpp installs an ErrorPresentation override that no-ops the
  // modal, so onMediaLibraryError returns synchronously without spinning a
  // nested QDialog::exec() loop. We just assert on the noItemsWidget tree
  // the slot builds in m_gridContainer (Kartend-hlnl).
  nav->onMediaLibraryError(error);

  // The stale sentinel was removed via deleteLater(); pump the queue so the
  // assertion observes the post-deletion state.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(stalePtr.isNull(), "Pre-existing noItemsWidget should have been deleteLater()'d");

  // Exactly one fresh error widget should now exist as a child of the grid
  // container, carrying the error message in a QLabel descendant.
  const auto labels = gridContainer->findChildren<QWidget *>(QStringLiteral("noItemsWidget"));
  QCOMPARE(labels.size(), 1);
  auto *errorLabel = labels.first()->findChild<QLabel *>();
  QVERIFY(errorLabel);
  QCOMPARE(errorLabel->text(), QStringLiteral("integration test forced error"));
}

void TestNavigationManager::testOnItemsLoadedShowsAndHidesCollectionEmptyState() {
  CollectionConfig sample = makeCollectionStub(QStringLiteral("Sample"));
  sample.type = QStringLiteral("video");
  sample.mediaDirectory = QStringLiteral("/sample-media");
  sample.extensions = {QStringLiteral("mp4")};
  KartendTest::MockedMainWindowFixture fixture({sample});
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();
  QVERIFY(nav);

  QCOMPARE(win->m_collections.size(), 1);
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();

  EmptyStateWidget *emptyState = win->m_loadingLabel;
  QVERIFY(emptyState);
  emptyState->hide();

  nav->onItemsLoaded({}, {});

  // Check explicit visibility because the fixture never shows the window.
  QVERIFY(!emptyState->isHidden());
  QList<const QLabel *> displayedLabels;
  const auto labels = emptyState->findChildren<QLabel *>();
  for (const QLabel *label : labels) {
    if (label->isVisibleTo(emptyState)) {
      displayedLabels.append(label);
    }
  }
  QVERIFY(displayedLabels.size() >= 2);
  QCOMPARE(displayedLabels[0]->text(), QStringLiteral("No items found"));
  QCOMPARE(displayedLabels[1]->text(), QStringLiteral("Add files to Sample's media directory."));

  const QString path = sample.mediaDirectory + QStringLiteral("/clip.mp4");
  nav->onItemsLoaded({path}, {{path, QStringLiteral("Clip")}});

  QVERIFY(emptyState->isHidden());
}

void TestNavigationManager::testUnsolicitedRangeBeforeRebuild() {
  KartendTest::MainWindowFixture fixture;
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *scroll = app->getScrollManager();
  auto *db = app->getDatabaseManager();
  QVERIFY(scroll && db);

  // Give the reply an in-bounds destination without pumping startup events
  // or rebuilding the navigation view. Its generation is still zero.
  CollectionContext context;
  context.currentIndex = 0;
  context.config = makeCollectionStub(QStringLiteral("A"));
  context.filePaths = {QStringLiteral("first.mp4"), QStringLiteral("second.mp4")};
  win->m_collections = {context.config};
  win->m_currentCollectionIndex = context.currentIndex;
  scroll->setupVirtualScrolling(2, context);
  QCOMPARE(scroll->getFilePaths(), context.filePaths);
  emit db->itemsRangeLoaded(1, {QStringLiteral("unsolicited.mp4")}, {}, {}, {}, {}, 0);
  QCOMPARE(scroll->getFilePaths(), context.filePaths);
}

void TestNavigationManager::testRangeOwnership_data() {
  QTest::addColumn<bool>("allCollections");
  QTest::addColumn<QString>("foreignFilter");
  QTest::newRow("collection-page") << false << QString();
  QTest::newRow("empty-foreign-page") << false << QStringLiteral("Zircon");
  QTest::newRow("cross-collection-page") << true << QString();
}

void TestNavigationManager::testRangeOwnership() {
  QFETCH(bool, allCollections);
  QFETCH(QString, foreignFilter);
  QTemporaryDir first;
  QTemporaryDir second;
  QVERIFY(first.isValid() && second.isValid());
  const QString jade = first.filePath(QStringLiteral("Jade.mp4"));
  const QString orbit = first.filePath(QStringLiteral("Orbit.mp4"));
  const QString pearl = second.filePath(QStringLiteral("Pearl.mp4"));
  for (const auto &path : {jade, orbit, pearl}) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("clip"), 4);
  }
  KartendTest::MainWindowFixture fixture([&] {
    seedSearchCollections({searchCollection(QStringLiteral("A"), first),
                           searchCollection(QStringLiteral("B"), second)});
  });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  QVERIFY(db && nav && scroll);

  // Let both scans finish. A search hosted by B can legitimately return A's Orbit.
  const QStringList firstPaths{jade, orbit};
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), firstPaths, 30000);
  QVERIFY(nav->showCollectionItems(1));
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{pearl}, 30000);
  if (allCollections) {
    nav->filterItemsAllCollections(QStringLiteral("Orbit"));
    QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{orbit}, 10000);
  }
  QCOMPARE(win->m_currentCollectionIndex, 1);
  const QStringList expected{allCollections ? orbit : pearl};
  const QStringList marker{second.filePath(QStringLiteral("cached.mp4"))};
  scroll->receiveItemsRange(0, marker, {}, {});
  QCOMPARE(scroll->getFilePaths(), marker);

  // MainWindow connected navigation first. Snapshot storage after each delivery
  // so a transient overwrite by A cannot be hidden by B's later reply.
  struct Reply {
    int offset;
    int host;
    QStringList paths;
    QHash<QString, int> owners;
    QStringList stored;
  };
  QList<Reply> replies;
  QObject observer;
  connect(db, &DatabaseManager::itemsRangeLoaded, &observer,
          [&](int offset, const QStringList &paths, const QHash<QString, QString> &,
              const QHash<QString, QString> &, const QHash<QString, QString> &,
              const QHash<QString, int> &owners, int host) {
            replies.append(Reply{offset, host, paths, owners, scroll->getFilePaths()});
          });
  QSignalSpy requests(db, &DatabaseManager::requestFetchItemsRange);
  QVERIFY(requests.isValid());
  CollectionContext a;
  a.currentIndex = 0;
  a.config = win->m_collections.at(0);
  db->fetchItemsRange(a, win->m_collections, 0, 1, foreignFilter);
  nav->fetchItemsRange(0, 1);
  QCOMPARE(requests.size(), 2);
  QVERIFY(replies.isEmpty());
  QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 2, 10000);
  QCOMPARE(requests.size(), 2);
  QCOMPARE(replies.at(0).offset, 0);
  QCOMPARE(replies.at(0).host, 0);
  QCOMPARE(replies.at(0).paths, foreignFilter.isEmpty() ? QStringList{jade} : QStringList{});
  QCOMPARE(replies.at(0).stored, marker);
  QCOMPARE(replies.at(1).offset, 0);
  QCOMPARE(replies.at(1).host, 1);
  QCOMPARE(replies.at(1).paths, expected);
  QCOMPARE(replies.at(1).owners.value(expected.first(), -1), allCollections ? 0 : 1);
  QCOMPARE(replies.at(1).stored, expected);

  // Repeat the same query outside navigation. A consumed request must not
  // allow a second delivery to replace newer storage.
  scroll->receiveItemsRange(0, marker, {}, {});
  const auto b = requests.at(1).at(0).value<CollectionContext>();
  db->fetchItemsRange(b, win->m_collections, 0, 1, requests.at(1).at(4).toString());
  QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 3, 10000);
  QCOMPARE(replies.at(2).offset, 0);
  QCOMPARE(replies.at(2).host, 1);
  QCOMPARE(replies.at(2).paths, expected);
  QCOMPARE(replies.at(2).stored, marker);
}

void TestNavigationManager::testBackgroundCountSuperseded_data() {
  QTest::addColumn<bool>("backgroundShrink");
  QTest::newRow("search-last-file") << false;
  QTest::newRow("newer-background-shrink") << true;
}

void TestNavigationManager::testBackgroundCountSuperseded() {
  QFETCH(bool, backgroundShrink);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QStringList paths{media.filePath(QStringLiteral("Jade.mp4")),
                          media.filePath(QStringLiteral("Orbit.mp4")),
                          media.filePath(QStringLiteral("Pearl.mp4"))};
  for (const auto &path : paths) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("clip"), 4);
  }
  const auto collection = searchCollection(QStringLiteral("Clips"), media);
  KartendTest::MainWindowFixture fixture([&] { seedSearchCollections({collection}); });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  QVERIFY(db && nav && scroll);
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), paths, 30000);
  QCOMPARE(win->m_currentCollectionIndex, 0);

  const QString uuid =
      CollectionUtils::computeCollectionUuid(collection.name, collection.mediaDirectory);
  if (backgroundShrink) {
    // Model a scan that pruned the last row. Leave the directory signature
    // unchanged so requesting the count doesn't start another scan.
    KartendTest::InspectorDb inspector(db->databaseFilePath(), QStringLiteral("count-shrink"));
    QVERIFY(inspector.isOpen());
    QSqlQuery query(inspector.db());
    QVERIFY(query.exec(QStringLiteral("PRAGMA busy_timeout=5000")));
    QVERIFY(
        query.prepare(QStringLiteral("DELETE FROM items WHERE collection_uuid = ? AND path = ?")));
    query.addBindValue(uuid);
    query.addBindValue(paths.last());
    QVERIFY(query.exec());
    QCOMPARE(query.numRowsAffected(), 1);
  }

  QSignalSpy requests(db, &DatabaseManager::requestFetchItemCount);
  QSignalSpy replies(db, &DatabaseManager::itemCountLoadedWithToken);
  QSignalSpy ranges(db, &DatabaseManager::requestFetchItemsRange);
  QSignalSpy rebuilds(scroll, &ScrollManager::virtualScrollSetupComplete);
  QVERIFY(requests.isValid() && replies.isValid() && ranges.isValid() && rebuilds.isValid());
  nav->onBackgroundCollectionScanCompleted(uuid);
  QCOMPARE(requests.size(), 1);
  QCOMPARE(requests.first().at(0).value<CollectionContext>().currentIndex, 0);
  QVERIFY(requests.first().at(2).toString().isEmpty());
  const int staleToken = requests.first().at(3).toInt();

  // Dispatch both requests in one GUI turn, before either worker reply can land.
  const QString filter = backgroundShrink ? QString() : QStringLiteral("Pearl");
  if (backgroundShrink) {
    nav->onBackgroundCollectionScanCompleted(uuid);
  } else {
    nav->filterItems(filter);
  }
  QCOMPARE(requests.size(), 2);
  QCOMPARE(requests.last().at(0).value<CollectionContext>().currentIndex, 0);
  QCOMPARE(requests.last().at(2).toString(), filter);
  const int freshToken = requests.last().at(3).toInt();
  QVERIFY(freshToken != staleToken);
  QVERIFY(replies.isEmpty());

  QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 2, 10000);
  QCOMPARE(replies.first().at(1).toInt(), staleToken);
  QCOMPARE(replies.first().at(0).toInt(), backgroundShrink ? 2 : 3);
  QCOMPARE(replies.last().at(1).toInt(), freshToken);
  QCOMPARE(replies.last().at(0).toInt(), backgroundShrink ? 2 : 1);
  if (backgroundShrink) {
    // The stale reply must not consume the newer refresh's in-place resize.
    QCOMPARE(scroll->getTotalItems(), 2);
    QCOMPARE(scroll->getFilePaths(), paths.mid(0, 2));
    QVERIFY(rebuilds.isEmpty());
    QVERIFY(ranges.isEmpty());
  } else {
    QCOMPARE(scroll->getTotalItems(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{paths.last()}, 10000);
    QVERIFY(std::ranges::any_of(ranges, [&](const auto &request) {
      return request.at(2).toInt() == 0 && request.at(4).toString() == filter;
    }));
  }
}

void TestNavigationManager::testFolderOnlyStaleCount_data() {
  QTest::addColumn<QString>("filter");
  QTest::addColumn<int>("expectedCount");
  QTest::newRow("collection") << QString() << 1;
  QTest::newRow("matching-search") << QStringLiteral("Orbit") << 1;
  QTest::newRow("empty-search-result") << QStringLiteral("Zircon") << 0;
}

void TestNavigationManager::testFolderOnlyStaleCount() {
  QFETCH(QString, filter);
  QFETCH(int, expectedCount);
  QTemporaryDir media;
  QTemporaryDir firstDir;
  QTemporaryDir secondDir;
  QVERIFY(media.isValid() && firstDir.isValid() && secondDir.isValid());
  const QString path = media.filePath(QStringLiteral("Orbit.mp4"));
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(file.write("clip"), 4);
  file.close();
  auto first = makeCollectionStub(QStringLiteral("First"), 1);
  auto second = makeCollectionStub(QStringLiteral("Second"), 1);
  first.mediaDirectory = firstDir.path();
  second.mediaDirectory = secondDir.path();
  KartendTest::MainWindowFixture fixture([&] {
    seedSearchCollections({searchCollection(QStringLiteral("A"), media),
                           makeCollectionStub(QStringLiteral("B")), first, second});
  });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  QVERIFY(db && nav && scroll && win->m_loadingLabel);
  // Wait for A's initial scan and range before starting the count under test.
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{path}, 30000);
  QCOMPARE(win->m_currentCollectionIndex, 0);

  QSignalSpy requests(db, &DatabaseManager::requestFetchItemCount);
  QSignalSpy replies(db, &DatabaseManager::itemCountLoadedWithToken);
  const auto receivedCount = [&](int token, int count) {
    return std::ranges::any_of(replies, [=](const auto &reply) {
      return reply.at(1).toInt() == token && reply.at(0).toInt() == count;
    });
  };
  if (filter.isEmpty()) {
    QVERIFY(nav->showCollectionItems(0));
  } else {
    nav->filterItems(filter);
  }
  QCOMPARE(requests.size(), 1);
  QCOMPARE(requests.first().at(0).value<CollectionContext>().currentIndex, 0);
  QCOMPARE(requests.first().at(2).toString(), filter);
  const int staleToken = requests.first().at(3).toInt();

  // Switch synchronously, before the worker reply can reach the GUI thread.
  QVERIFY(nav->showCollectionItems(1));
  QCOMPARE(requests.size(), 1);
  QVERIFY(replies.isEmpty());
  const auto checkFolder = [&] {
    QCOMPARE(win->m_currentCollectionIndex, 1);
    QVERIFY(win->m_loadingLabel->isHidden());
    QCOMPARE(scroll->getTotalItems(), 2);
    QCOMPARE(scroll->getSubcollectionCount(), 2);
    QCOMPARE(scroll->subcollectionIndexFromActual(0), 2);
    QCOMPARE(scroll->subcollectionIndexFromActual(1), 3);
    QVERIFY(scroll->getFilePaths().isEmpty());
  };
  checkFolder();
  QSignalSpy rebuilds(scroll, &ScrollManager::virtualScrollSetupComplete);
  QSignalSpy ranges(db, &DatabaseManager::requestFetchItemsRange);
  QVERIFY(rebuilds.isValid() && ranges.isValid());
  QTRY_VERIFY_WITH_TIMEOUT(receivedCount(staleToken, expectedCount), 10000);
  checkFolder();
  QVERIFY(rebuilds.isEmpty());
  QVERIFY(ranges.isEmpty());

  // A later range request must also have shed A's context and filter.
  nav->fetchItemsRange(0, 1);
  QCOMPARE(ranges.size(), 1);
  QCOMPARE(ranges.first().at(0).value<CollectionContext>().currentIndex, 1);
  QVERIFY(ranges.first().at(4).toString().isEmpty());

  QVERIFY(nav->showCollectionItems(0));
  QCOMPARE(requests.size(), 2);
  const int freshToken = requests.last().at(3).toInt();
  QVERIFY(freshToken != staleToken);
  QTRY_VERIFY_WITH_TIMEOUT(receivedCount(freshToken, 1), 10000);
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{path}, 10000);
  QCOMPARE(win->m_currentCollectionIndex, 0);
  QCOMPARE(scroll->getTotalItems(), 1);
  QCOMPARE(scroll->getSubcollectionCount(), 0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Root/Home view routing
// ─────────────────────────────────────────────────────────────────────────────

void TestNavigationManager::testLoadRootViewEntersRootState() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("RootA")));
  win->m_collections.append(makeCollectionStub(QStringLiteral("RootB")));
  win->m_collections.append(makeCollectionStub(QStringLiteral("ChildOfA"), /*parentIndex=*/0));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();
  nav->stackManager()->push(0); // stale traversal that Home must discard

  QVERIFY(!nav->isInRootView());

  nav->loadRootView();

  // The synthetic Home view has no host collection: index parks at -1, the
  // root-view flag drives search routing, and any pending hierarchy
  // traversal is discarded (Back from Home must not pop into stale state).
  QVERIFY(nav->isInRootView());
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QVERIFY(nav->stackManager()->isEmpty());

  // Default label when no custom homeViewLabel is configured.
  auto *titleLabel = win->m_itemsPage->findChild<QLabel *>(QStringLiteral("itemsTitleLabel"));
  QVERIFY(titleLabel);
  QCOMPARE(titleLabel->text(), QStringLiteral("Home"));
}

void TestNavigationManager::testLoadRootViewHonorsCustomHomeLabel() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Root")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();
  win->m_generalSettings.startup.homeViewLabel = QStringLiteral("  My Hub  ");

  nav->loadRootView();

  // The configured label is trimmed before display; only a (trimmed-)empty
  // value falls back to the localized "Home".
  auto *titleLabel = win->m_itemsPage->findChild<QLabel *>(QStringLiteral("itemsTitleLabel"));
  QVERIFY(titleLabel);
  QCOMPARE(titleLabel->text(), QStringLiteral("My Hub"));
}

void TestNavigationManager::testLoadRootViewWithNoCollectionsShowsEmptyState() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  QVERIFY(win->m_collections.isEmpty());

  nav->loadRootView();

  QVERIFY(nav->isInRootView());
  QCOMPARE(win->m_currentCollectionIndex, -1);

  // With zero root collections there are no tiles to render, so the empty
  // state widget must explain the situation instead of leaving a blank grid.
  QVERIFY(win->m_loadingLabel);
  bool found = false;
  const auto labels = win->m_loadingLabel->findChildren<QLabel *>();
  for (const QLabel *label : labels) {
    if (label->text().contains(QStringLiteral("No collections yet"))) {
      found = true;
      break;
    }
  }
  QVERIFY2(found, "EmptyStateWidget should carry the 'No collections yet' message");
}

void TestNavigationManager::testHomeSearch_data() {
  QTest::addColumn<QString>("query");
  QTest::addColumn<bool>("matches");
  QTest::newRow("across-collections") << QStringLiteral("Orbit") << true;
  QTest::newRow("no-matches") << QStringLiteral("Zircon") << false;
}

void TestNavigationManager::testHomeSearch() {
  QFETCH(QString, query);
  QFETCH(bool, matches);
  QTemporaryDir first;
  QTemporaryDir second;
  QVERIFY(first.isValid() && second.isValid());
  const QStringList firstPaths{first.filePath(QStringLiteral("Jade.mp4")),
                               first.filePath(QStringLiteral("Orbit Alpha.mp4"))};
  const QStringList secondPaths{second.filePath(QStringLiteral("Orbit Beta.mp4")),
                                second.filePath(QStringLiteral("Pearl.mp4")),
                                second.filePath(QStringLiteral("Quartz.mp4"))};
  for (const auto &path : firstPaths + secondPaths) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("clip"), 4);
  }
  KartendTest::MainWindowFixture fixture([&] {
    seedSearchCollections({searchCollection(QStringLiteral("A"), first),
                           searchCollection(QStringLiteral("B"), second)});
  });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  auto *search = app->getInteractionManager()->searchManager();
  auto *bar = win->findChild<QLineEdit *>(QStringLiteral("searchBar"));
  auto *overlay = scroll->findChild<SearchLoadingOverlay *>();
  QVERIFY(db && nav && search && bar && overlay && win->m_loadingOverlay && win->m_loadingLabel);

  // Filtered queries don't trigger scans. Wait for both collections' real
  // ranges before switching to Home so neither scan can race the search.
  win->show();
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), firstPaths, 30000);
  QVERIFY(nav->showCollectionItems(1));
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), secondPaths, 30000);
  nav->loadRootView();
  // Home also includes the built-in Favorites playlist.
  const auto homeTiles = [scroll] {
    QList<int> indices;
    for (int i = 0; i < scroll->getSubcollectionCount(); ++i) {
      indices.append(scroll->subcollectionIndexFromActual(i));
    }
    return indices;
  };
  const auto originalTiles = homeTiles();
  QVERIFY(originalTiles.contains(0) && originalTiles.contains(1));
  QCOMPARE(search->currentMode(), SearchMode::AllCollections);

  QSignalSpy requests(db, &DatabaseManager::requestFetchItemCount);
  QSignalSpy counts(db, &DatabaseManager::itemCountLoadedWithToken);
  QSignalSpy rangeRequests(db, &DatabaseManager::requestFetchItemsRange);
  QSignalSpy ranges(db, &DatabaseManager::itemsRangeLoaded);
  QVERIFY(rangeRequests.isValid() && ranges.isValid());
  const QStringList expected = matches ? QStringList{firstPaths[1], secondPaths[0]} : QStringList{};
  // Exercise completion with the general loading overlay active as well.
  win->m_loadingOverlay->show();
  QVERIFY(win->m_loadingOverlay->isActive());
  bar->setText(query);
  QTRY_COMPARE_WITH_TIMEOUT(requests.size(), 1, 10000);
  const auto context = requests.first().at(0).value<CollectionContext>();
  QVERIFY(context.isRootView && context.queryIncludeAllCollections);
  QCOMPARE(context.currentIndex, -1);
  QCOMPARE(requests.first().at(2).toString(), query);
  const int token = requests.first().at(3).toInt();
  const auto isSearchCount = [&](const auto &reply) {
    return reply.at(1).toInt() == token && reply.at(0).toInt() == expected.size();
  };
  QTRY_VERIFY_WITH_TIMEOUT(std::ranges::any_of(counts, isSearchCount), 10000);
  QCOMPARE(scroll->getTotalItems(), expected.size());
  QCOMPARE(scroll->getSubcollectionCount(), 0);
  QCOMPARE(scroll->getVirtualFolderCount(), 0);
  if (matches) {
    QVERIFY(win->m_loadingLabel->isHidden());
    const auto hasRange = [&](int offset, const QStringList &paths) {
      return std::ranges::any_of(ranges, [&](const auto &reply) {
        return reply.at(6).toInt() == -1 && reply.at(0).toInt() == offset &&
               reply.at(1).toStringList() == paths;
      });
    };
    QTRY_VERIFY_WITH_TIMEOUT(hasRange(0, expected), 10000);
    QCOMPARE(scroll->getFilePaths(), expected);
    // A later page must use the same cross-collection filter.
    nav->fetchItemsRange(1, 1);
    QTRY_VERIFY_WITH_TIMEOUT(hasRange(1, expected.mid(1, 1)), 10000);
  } else {
    QVERIFY(!win->m_loadingLabel->isHidden());
    const auto labels = win->m_loadingLabel->findChildren<QLabel *>();
    QVERIFY(std::ranges::any_of(labels, [&](const auto *label) {
      return label->isVisible() && label->text().contains(query);
    }));
    QVERIFY(rangeRequests.isEmpty());
    QVERIFY(ranges.isEmpty());
  }
  QCOMPARE(scroll->getFilePaths(), expected);
  // The search overlay stays visible until its fade-out finishes.
  QTRY_VERIFY_WITH_TIMEOUT(!overlay->isVisible(), 2000);
  QVERIFY(!win->m_loadingOverlay->isActive());
  QVERIFY(search->isSearchActive());
  QCOMPARE(bar->text(), query);
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QVERIFY(nav->isInRootView());

  bar->clear();
  QVERIFY(!search->isSearchActive());
  QVERIFY(nav->isInRootView());
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QVERIFY(win->m_loadingLabel->isHidden());
  QCOMPARE(scroll->getTotalItems(), originalTiles.size());
  QCOMPARE(homeTiles(), originalTiles);
  QVERIFY(scroll->getFilePaths().isEmpty());
  // The restored root context has index -1 but no all-collections query.
  rangeRequests.clear();
  nav->fetchItemsRange(0, 1);
  QVERIFY(rangeRequests.isEmpty());
}

void TestNavigationManager::testInvalidSearchContext_data() {
  QTest::addColumn<int>("invalidIndex");
  QTest::addColumn<bool>("allCollections");
  QTest::newRow("no-host-for-collection-query") << -1 << false;
  QTest::newRow("all-collections-lost-host") << -1 << true;
  QTest::newRow("below-home") << -2 << true;
  QTest::newRow("past-last-collection") << 99 << true;
}

void TestNavigationManager::testInvalidSearchContext() {
  QFETCH(int, invalidIndex);
  QFETCH(bool, allCollections);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString path = media.filePath(QStringLiteral("Orbit.mp4"));
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(file.write("clip"), 4);
  file.close();
  KartendTest::MainWindowFixture fixture(
      [&] { seedSearchCollections({searchCollection(QStringLiteral("Clips"), media)}); });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  QVERIFY(db && nav && scroll);
  QTRY_COMPARE_WITH_TIMEOUT(scroll->filePathForVisualIndex(0), path, 30000);

  QSignalSpy requests(db, &DatabaseManager::requestFetchItemCount);
  QSignalSpy counts(db, &DatabaseManager::itemCountLoadedWithToken);
  if (invalidIndex != -1) {
    nav->loadRootView();
  }
  if (allCollections) {
    nav->filterItemsAllCollections(QStringLiteral("Orbit"));
  } else {
    nav->filterItems(QStringLiteral("Orbit"));
  }
  QCOMPARE(requests.size(), 1);
  const int token = requests.first().at(3).toInt();
  // Lose the valid index before the worker reply can reach the GUI thread.
  QSignalSpy rebuilds(scroll, &ScrollManager::virtualScrollSetupComplete);
  QSignalSpy ranges(db, &DatabaseManager::requestFetchItemsRange);
  QVERIFY(rebuilds.isValid() && ranges.isValid());
  win->m_currentCollectionIndex = invalidIndex;
  nav->fetchItemsRange(0, 1);
  const auto isSearchCount = [token](const auto &reply) {
    return reply.at(1).toInt() == token && reply.at(0).toInt() == 1;
  };
  QTRY_VERIFY_WITH_TIMEOUT(std::ranges::any_of(counts, isSearchCount), 10000);
  QVERIFY(rebuilds.isEmpty());
  QVERIFY(ranges.isEmpty());
}

void TestNavigationManager::testGoBackIsNoOpInRootView() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Root")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();

  nav->loadRootView();
  QVERIFY(nav->isInRootView());

  // Home is the top of the navigation hierarchy: Back must not kick the
  // user into a root collection (the pre-root-view fallback behavior).
  nav->goBackToCollections();

  QVERIFY(nav->isInRootView());
  QCOMPARE(win->m_currentCollectionIndex, -1);
}

void TestNavigationManager::testGoBackEscapesToHomeViewForRootCollection() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Root")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();
  QVERIFY(nav->stackManager()->isEmpty());

  // Without the home-view opt-in, an empty-stack Back from a root collection
  // falls back to chooseFallbackCollectionIndex (stays put) — no root view.
  win->m_generalSettings.startup.useHomeView = false;
  nav->goBackToCollections();
  QVERIFY(!nav->isInRootView());
  QCOMPARE(win->m_currentCollectionIndex, 0);

  // With the opt-in, the same Back routes to the synthetic Home view rather
  // than re-entering the first root collection.
  win->m_generalSettings.startup.useHomeView = true;
  nav->goBackToCollections();
  QVERIFY(nav->isInRootView());
  QCOMPARE(win->m_currentCollectionIndex, -1);
}

void TestNavigationManager::testCollectionsModifiedClearsNavigationStack() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();
  ISettingsManager *settings = win->getApplicationManager()->getSettingsManager();
  QVERIFY(settings);

  nav->stackManager()->push(3);
  nav->stackManager()->push(5);
  QVERIFY(!nav->stackManager()->isEmpty());

  // The stack stores raw collection indices. A removal/reorder (announced by
  // the coarse collectionsModified signal) shifts them, so keeping the
  // history would silently retarget Back — the handler must drop it.
  emit settings->collectionsModified();

  QVERIFY(nav->stackManager()->isEmpty());
}

void TestNavigationManager::testGoBackFallsBackWhenPoppedTargetIsInvalid() {
  // Seeding ctor: this test pumps the event loop (QTRY below), so the window
  // must construct with a non-empty library — an empty one queues the modal
  // empty-collections prompt during construction, which would block the
  // pumped loop forever.
  KartendTest::MockedMainWindowFixture fixture({makeCollectionStub(QStringLiteral("Root"))});
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();
  win->m_generalSettings.startup.useHomeView = true;

  // A stack entry that no longer resolves to a valid collection (e.g. the
  // collection was removed while the user was browsing). The pop runs its
  // cleanup synchronously; the deferred showCollectionItems then fails
  // validation, and the lambda must reroute to handleNavigationFallback —
  // observable here as the home-view escape — instead of stopping silently
  // and stranding a blank items view.
  nav->stackManager()->push(99);
  nav->goBackToCollections();
  QVERIFY(nav->stackManager()->isEmpty());
  QVERIFY(!nav->isInRootView());

  // The view switch is deferred on a SHORT_DELAY timer; spin the event loop
  // until the fallback lands in the synthetic Home view.
  QTRY_VERIFY_WITH_TIMEOUT(nav->isInRootView(), 2000);
  QCOMPARE(win->m_currentCollectionIndex, -1);
}

void TestNavigationManager::testGoBackPopsNavigationStack() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("RootA")));
  win->m_collections.append(makeCollectionStub(QStringLiteral("RootB")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();

  nav->stackManager()->push(1);

  // A non-empty stack takes the pop branch: the entry is consumed
  // synchronously (the actual view switch is deferred on a timer that never
  // fires in this test), and the home-view escape is not consulted.
  win->m_generalSettings.startup.useHomeView = true; // must NOT divert to Home
  nav->goBackToCollections();

  QVERIFY(nav->stackManager()->isEmpty());
  QVERIFY(!nav->isInRootView());
}

// ─────────────────────────────────────────────────────────────────────────────
// Virtual-folder navigation
// ─────────────────────────────────────────────────────────────────────────────

void TestNavigationManager::testVirtualFolderNavigationUpdatesSubfolderPath() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Root")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();

  const auto subfolder = [&]() -> QString {
    return win->m_collections[0].folderBrowsing.currentSubfolder;
  };
  QCOMPARE(subfolder(), QString());

  // Descend two levels. Each entry updates the persisted subfolder scope on
  // the collection config (the reload itself is debounced and async).
  nav->onVirtualFolderEntered(QStringLiteral("Videos"));
  QCOMPARE(subfolder(), QStringLiteral("Videos"));
  nav->onVirtualFolderEntered(QStringLiteral("Videos/2024"));
  QCOMPARE(subfolder(), QStringLiteral("Videos/2024"));

  // Back walks up exactly one level per call...
  nav->goBackFromVirtualFolder();
  QCOMPARE(subfolder(), QStringLiteral("Videos"));
  nav->goBackFromVirtualFolder();
  QCOMPARE(subfolder(), QString());

  // ...and is a no-op at the collection root.
  nav->goBackFromVirtualFolder();
  QCOMPARE(subfolder(), QString());
}

void TestNavigationManager::testVirtualFolderEnterIgnoredWithoutCurrentCollection() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Root")));
  win->m_currentCollectionIndex = -1; // pre-startup / Home view: no host scope

  // With no current collection there is no config to scope the subfolder
  // to — the call must bail before mutating any collection entry.
  nav->onVirtualFolderEntered(QStringLiteral("Videos"));

  QCOMPARE(win->m_collections[0].folderBrowsing.currentSubfolder, QString());
}

void TestNavigationManager::testBreadcrumbLinksDriveSubfolderNavigation() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();

  win->m_collections.append(makeCollectionStub(QStringLiteral("Root")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();
  win->m_collections[0].folderBrowsing.currentSubfolder = QStringLiteral("Videos/2024/Q1");

  // A "subfolder:" link jumps straight to that level (not one-at-a-time).
  nav->onBreadcrumbLinkClicked(QStringLiteral("subfolder:Videos"));
  QCOMPARE(win->m_collections[0].folderBrowsing.currentSubfolder, QStringLiteral("Videos"));

  // A malformed link parses as Kind::Invalid and must change nothing.
  nav->onBreadcrumbLinkClicked(QStringLiteral("bogus-link"));
  QCOMPARE(win->m_collections[0].folderBrowsing.currentSubfolder, QStringLiteral("Videos"));

  // A "root:" link clears the subfolder scope entirely.
  nav->onBreadcrumbLinkClicked(QStringLiteral("root:"));
  QCOMPARE(win->m_collections[0].folderBrowsing.currentSubfolder, QString());
}

// Kartend-ic4h6: the boundary persist (safeReloadCollection, navigation,
// shutdown — all funnel through persistCurrentSelection) only wrote the
// SETTINGS store, while SelectionRestoreCoordinator::getSelectionRestoreIndex
// restores from the SESSION store. A selection moved through the bare
// ISelectionCore setter — the wheel-selection step does exactly this, and
// persists nothing per-move — therefore never reached the value the restore
// reads, so any background reload (e.g. Steam enrichment finishing on another
// collection) "restored" a stale index and visibly reverted the user's
// selection. The boundary persist must land the LIVE selection in the session
// store, under the same key the restore reads.
void TestNavigationManager::testBoundaryPersistWritesSessionStoreForRestore() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  auto *appMgr = win->getApplicationManager();
  NavigationManager *nav = appMgr->getNavigationManager();
  InteractionManager *im = appMgr->getInteractionManager();
  auto *session = appMgr->getSessionManager();
  QVERIFY(nav);
  QVERIFY(im);
  QVERIFY(session);
  QVERIFY(im->selectionManager());

  win->m_collections.append(makeCollectionStub(QStringLiteral("Films")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();

  // Move the selection through the bare setter — the wheel path's exact
  // write, which sets no flags and persists nothing on its own.
  im->selectionManager()->setSelectedIndex(42);

  // prepareForShutdown is the public wrapper over persistCurrentSelection,
  // the same boundary persist every reload and navigation runs.
  nav->prepareForShutdown();

  const QString key =
      CollectionUtils::selectionSessionKeyFor(win->m_collections[0], win->m_collections);
  QCOMPARE(session->getLastSelectedIndex(key), 42);
}

// Kartend-1fhgz: the rescan's cacheInvalidated wait was one-shot for the
// FIRST invalidation of anything — but the signal is shared, and since
// Kartend-xkdxn a background launcher enrichment routinely invalidates
// OTHER collections' caches. Firing on one of those ran the reload before
// this rescan's cache was actually cleared, silently serving stale rows.
// The handler must hold until ITS uuid echoes back.
void TestNavigationManager::testForceRescanWaitsForItsOwnCacheInvalidation() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  auto *appMgr = win->getApplicationManager();
  NavigationManager *nav = appMgr->getNavigationManager();
  auto *db = appMgr->getDatabaseManager();
  QVERIFY(nav);
  QVERIFY(db);

  win->m_collections.append(makeCollectionStub(QStringLiteral("Films")));
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();

  // The mock's invalidateCollectionCache is a no-op, so nothing echoes on
  // its own — the test controls exactly which invalidation arrives when.
  nav->forceRescanCollection(0);
  QCOMPARE(nav->pendingRescanCollectionIndexForTesting(), 0);

  // A DIFFERENT collection's invalidation lands first (the Kartend-xkdxn
  // background-enrichment case). The pending rescan must survive it.
  emit db->cacheInvalidated(QStringLiteral("not-our-uuid"));
  QCOMPARE(nav->pendingRescanCollectionIndexForTesting(), 0);

  // Our own uuid — derived exactly as forceRescanCollection derives it —
  // consumes the wait and hands off to the reload.
  const CollectionConfig &cfg = win->m_collections[0];
  const QString uuid = CollectionUtils::computeCollectionUuid(
      cfg.name, SettingsUtils::expandConfigVariables(cfg.mediaDirectory, cfg.name));
  emit db->cacheInvalidated(uuid);
  QCOMPARE(nav->pendingRescanCollectionIndexForTesting(), -1);
}

void TestNavigationManager::testWatchedRescanKeepsUsage() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString alpha = media.filePath(QStringLiteral("Alpha.mp4"));
  const QString beta = media.filePath(QStringLiteral("Beta.mp4"));
  const QString added = media.filePath(QStringLiteral("Gamma.mp4"));
  const auto createFile = [](const QString &path) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write("clip") == 4;
  };
  QVERIFY(createFile(alpha));
  QVERIFY(createFile(beta));
  const std::filesystem::path directory(media.path().toStdU16String());
  const auto originalMtime = std::filesystem::last_write_time(directory);

  auto cfg = searchCollection(QStringLiteral("Watched"), media);
  cfg.watchFilesystem = true;
  const QString uuid = CollectionUtils::computeCollectionUuid(cfg.name, cfg.mediaDirectory);
  KartendTest::MainWindowFixture fixture([&]() { seedSearchCollections({cfg}); });
  auto *db = fixture.window()->getApplicationManager()->getDatabaseManager();
  QVERIFY(db);
  QSignalSpy summaries(db, &IDatabaseManager::collectionScanSummary);
  QVERIFY(summaries.isValid());
  const auto sawSuccessfulScan = [&]() {
    return std::ranges::any_of(summaries, [&](const auto &summary) {
      return summary.at(0).toString() == uuid && summary.at(3).toBool();
    });
  };
  QTRY_VERIFY_WITH_TIMEOUT(sawSuccessfulScan(), 10000);

  KartendTest::InspectorDb inspector(db->databaseFilePath(), QStringLiteral("watched-rescan"));
  QVERIFY(inspector.isOpen());
  QSqlQuery query(inspector.db());
  QVERIFY(query.exec(QStringLiteral("PRAGMA busy_timeout=5000")));
  QSqlQuery read(inspector.db());
  QVERIFY(
      read.prepare(QStringLiteral("SELECT path FROM items WHERE collection_uuid=? ORDER BY path")));
  read.addBindValue(uuid);
  const auto paths = [&]() {
    QStringList result;
    if (read.exec()) {
      while (read.next()) {
        result.append(read.value(0).toString());
      }
    }
    return read.lastError().isValid() ? QStringList{} : result;
  };
  QCOMPARE(paths(), QStringList({alpha, beta}));

  // Keep the path needsRescan samples, so its missing-file check cannot force the scan.
  QVERIFY(query.prepare(QStringLiteral("SELECT path FROM items WHERE collection_uuid=? LIMIT 1")));
  query.addBindValue(uuid);
  QVERIFY(query.exec() && query.next());
  const QString retained = query.value(0).toString();
  const QString removed = retained == alpha ? beta : alpha;
  query.finish();
  QVERIFY(query.prepare(QStringLiteral("UPDATE items SET play_count=7, total_play_seconds=90 "
                                       "WHERE collection_uuid=? AND path=?")));
  query.addBindValue(uuid);
  query.addBindValue(retained);
  QVERIFY(query.exec());
  QCOMPARE(query.numRowsAffected(), 1);

  summaries.clear();
  QSignalSpy invalidations(db, &IDatabaseManager::cacheInvalidated);
  QVERIFY(createFile(added));
  QVERIFY(QFile::remove(removed));
  std::filesystem::last_write_time(directory, originalMtime);
  QVERIFY(std::filesystem::last_write_time(directory) == originalMtime);

  // Before the watcher gets its event-loop turn, the normal freshness checks still pass.
  QVERIFY(!needsRescan(inspector, cfg));
  QTRY_VERIFY_WITH_TIMEOUT(
      std::ranges::any_of(invalidations,
                          [&](const auto &reply) { return reply.at(0).toString() == uuid; }),
      10000);
  QTRY_VERIFY_WITH_TIMEOUT(sawSuccessfulScan(), 10000);
  QTRY_COMPARE_WITH_TIMEOUT(paths(), QStringList({retained, added}), 10000);
  QVERIFY(query.prepare(QStringLiteral("SELECT play_count, total_play_seconds FROM items "
                                       "WHERE collection_uuid=? AND path=?")));
  query.addBindValue(uuid);
  query.addBindValue(retained);
  QVERIFY(query.exec() && query.next());
  QCOMPARE(query.value(0).toInt(), 7);
  QCOMPARE(query.value(1).toInt(), 90);
  query.finish();
  QVERIFY(!needsRescan(inspector, cfg));
}

void TestNavigationManager::testManualRescan_data() {
  QTest::addColumn<bool>("lockMarker");
  QTest::addColumn<bool>("rejectStamp");
  QTest::newRow("locked-marker") << true << false;
  QTest::newRow("rejected-apply") << false << true;
  QTest::newRow("remove-last-file") << false << false;
}

void TestNavigationManager::testManualRescan() {
  QFETCH(bool, lockMarker);
  QFETCH(bool, rejectStamp);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString path = media.filePath(QStringLiteral("Original.mp4"));
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(file.write("clip"), 4);
  file.close();
  const auto cfg = searchCollection(QStringLiteral("Manual"), media);
  const QString uuid = CollectionUtils::computeCollectionUuid(cfg.name, cfg.mediaDirectory);
  KartendTest::MainWindowFixture fixture([&]() { seedSearchCollections({cfg}); });
  auto *app = fixture.window()->getApplicationManager();
  auto *db = app->getDatabaseManager();
  auto *nav = app->getNavigationManager();
  QTRY_COMPARE_WITH_TIMEOUT(app->getScrollManager()->getFilePaths(), QStringList{path}, 10000);

  KartendTest::InspectorDb inspector(db->databaseFilePath(), QStringLiteral("manual-rescan"));
  QVERIFY(inspector.isOpen());
  QSqlQuery query(inspector.db());
  QVERIFY(query.exec(QStringLiteral("PRAGMA busy_timeout=5000")));
  QVERIFY(query.exec(QStringLiteral("UPDATE items SET play_count=7, total_play_seconds=90")));
  QCOMPARE(query.numRowsAffected(), 1);
  if (rejectStamp) {
    // Reject the final stamp after the apply has pruned the missing file. The independent
    // collection preparation transaction must leave the force marker intact.
    QVERIFY(query.exec(QStringLiteral(
        "CREATE TRIGGER fail_stamp BEFORE UPDATE OF last_scanned ON collections "
        "WHEN NEW.last_scanned <> '' BEGIN SELECT RAISE(ABORT, 'reject scan stamp'); END")));
  }
  if (lockMarker) {
    // Hold the writer lock through the entire retry budget. Navigation must still get its reply.
    QVERIFY(query.exec(QStringLiteral("BEGIN IMMEDIATE")));
  } else {
    QVERIFY(QFile::remove(path));
  }

  QSignalSpy invalidations(db, &IDatabaseManager::cacheInvalidated);
  QSignalSpy summaries(db, &IDatabaseManager::collectionScanSummary);
  nav->forceRescanCollection(0);
  QTRY_COMPARE_WITH_TIMEOUT(invalidations.size(), 1, 10000);
  QCOMPARE(invalidations.first().at(0).toString(), uuid);
  QCOMPARE(nav->pendingRescanCollectionIndexForTesting(), -1);
  if (lockMarker) {
    QVERIFY(query.exec(QStringLiteral("ROLLBACK")));
  } else {
    QTRY_VERIFY_WITH_TIMEOUT(!summaries.isEmpty(), 10000);
    QCOMPARE(summaries.size(), 1);
    QCOMPARE(summaries.first().at(0).toString(), uuid);
    QCOMPARE(summaries.first().at(3).toBool(), !rejectStamp);
    if (!rejectStamp) {
      QVERIFY(query.exec(QStringLiteral("SELECT COUNT(*) FROM items")));
      QVERIFY(query.next());
      QCOMPARE(query.value(0).toInt(), 0);
      query.finish();
      QVERIFY(!needsRescan(inspector, cfg));
      return;
    }
  }

  QVERIFY(query.prepare(QStringLiteral("SELECT c.last_scanned, i.path, i.play_count, "
                                       "i.total_play_seconds FROM collections c JOIN items i "
                                       "ON i.collection_uuid=c.uuid WHERE c.uuid=?")));
  query.addBindValue(uuid);
  QVERIFY(query.exec() && query.next());
  QCOMPARE(query.value(0).toString().isEmpty(), !lockMarker);
  QCOMPARE(query.value(1).toString(), path);
  QCOMPARE(query.value(2).toInt(), 7);
  QCOMPARE(query.value(3).toInt(), 90);
  QVERIFY(!query.next());
}

// Kartend-rxaru: closing with the fifth of six items selected saves index 4,
// yet the next launch selected the first item. The start-up load takes the
// cached-viewport fast path, which scheduled the restore for the cached
// viewport's FIRST VISIBLE index (0 when all six tiles fit) instead of the
// remembered selection. Drive the real start-up entry (showCollectionItems
// with no current collection yet) and pin the index handed to the restore.
void TestNavigationManager::testStartupLoadSchedulesSavedSelectionRestore() {
  constexpr int kItemCount = 6;
  constexpr int kSavedIndex = 4;

  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  QStringList filePaths;
  QHash<QString, QString> fileNames;
  for (int i = 0; i < kItemCount; ++i) {
    const QString name = QStringLiteral("item%1.rom").arg(i);
    const QString path = mediaDir.filePath(name);
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    filePaths.append(path);
    fileNames[path] = name;
  }

  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  auto *appMgr = win->getApplicationManager();
  NavigationManager *nav = appMgr->getNavigationManager();
  auto *session = appMgr->getSessionManager();
  QVERIFY(nav);
  QVERIFY(session);
  QVERIFY(appMgr->getScrollManager());

  CollectionConfig cfg = makeCollectionStub(QStringLiteral("Library"));
  cfg.mediaDirectory = mediaDir.path();
  win->m_collections.append(cfg);
  win->m_currentCollectionIndex = -1;
  win->m_generalSettings.input.rememberSelection = true;
  win->rebuildHierarchyCache();

  // The session as the previous run left it: the fifth item remembered, and a
  // cached viewport whose first visible tile is item 0.
  const QString key =
      CollectionUtils::hierarchicalNameFor(win->m_collections[0], win->m_collections);
  session->setLastSelected(key, kSavedIndex, QStringLiteral("item4"));
  session->setCachedViewport(key, 0, kItemCount, filePaths, fileNames, {});
  QCOMPARE(session->getLastSelectedIndex(key), kSavedIndex);

  QVERIFY(nav->showCollectionItems(0));

  // The fast path really ran (the mock DB never answers the count query).
  QCOMPARE(appMgr->getScrollManager()->getTotalItems(), kItemCount);
  QCOMPARE(nav->startupSelectionRestoreIndexForTesting(), kSavedIndex);
}

void TestNavigationManager::startupSelectionByHierarchy_data() {
  QTest::addColumn<int>("root");
  QTest::addColumn<int>("firstChild");
  QTest::addColumn<int>("secondChild");
  QTest::newRow("all-saved") << 2 << 4 << 7;
  QTest::newRow("root-only") << 2 << -1 << -1;
  QTest::newRow("one-child-only") << -1 << 4 << -1;
}

void TestNavigationManager::startupSelectionByHierarchy() {
  QFETCH(int, root);
  QFETCH(int, firstChild);
  QFETCH(int, secondChild);

  QTemporaryDir media;
  QVERIFY(media.isValid());
  QList<CollectionConfig> collections{
      makeCollectionStub("Games"),    makeCollectionStub("A"),
      makeCollectionStub("Games", 1), makeCollectionStub("Longer"),
      makeCollectionStub("Games", 3), makeCollectionStub("Legacy", 1)};
  // Distinct media directories give the three Games collections distinct database IDs.
  for (auto &collection : collections) {
    collection.mediaDirectory =
        media.filePath(CollectionUtils::hierarchicalNameFor(collection, collections));
    QVERIFY(QDir().mkpath(collection.mediaDirectory));
  }

  KartendTest::MainWindowFixture fixture([&] {
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    QVERIFY(QStandardPaths::isTestModeEnabled());
    QVERIFY(cache.contains(QStringLiteral("qttest")));
    QVERIFY(KartendTest::MainWindowFixture::sandboxConfigPath().contains(QStringLiteral("qttest")));
    ApplicationContext ctx;
    SettingsManager settings(&ctx);
    QVERIFY(!settings.saveCollections(collections).isError());

    SessionManager session;
    session.setLastSelected("A", 1, "Legacy");
    session.setLastSelected("Longer", 0, "Games");
    if (root >= 0) session.setLastSelected("Games", root, "Root");
    if (firstChild >= 0) session.setLastSelected("A/Games", firstChild, "First");
    if (secondChild >= 0) session.setLastSelected("Longer/Games", secondChild, "Second");
    session.setLastSelected("Legacy", 3, "Old bare key");
    session.saveToDisk();
    QVERIFY(QFileInfo(cache + QStringLiteral("/kartend/metadata/session.json")).isFile());
  });

  const auto &loaded = fixture.window()->m_collections;
  const auto *settings = fixture.window()->getApplicationManager()->getSettingsManager();
  QHash<QString, int> selected;
  for (int i = 0; i < loaded.size(); ++i) {
    selected[CollectionUtils::hierarchicalNameFor(loaded[i], loaded)] =
        settings->getLastSelectedItem(i);
  }
  QCOMPARE(selected.size(), collections.size());
  QCOMPARE(selected.value("A"), 1);
  QCOMPARE(selected.value("Longer", -1), 0);
  QCOMPARE(selected.value("Games"), root);
  QCOMPARE(selected.value("A/Games"), firstChild);
  QCOMPARE(selected.value("Longer/Games"), secondChild);
  QCOMPARE(selected.value("A/Legacy"), 3);
}

// Kartend-rxaru follow-up: the handoff test above stops at the value given to
// the restore, because its mock DB never answers the background count query.
// Here the window's own start-up timer drives the load against the real
// sandboxed SQLite database: the cached viewport renders first, the worker
// scans and answers the count, and the remembered item must be the selection
// once that reply has been applied and the restore has finished.
void TestNavigationManager::testStartupSelectionRestoredAfterCountReply() {
  checkStartupSelection(StartupCase::Saved);
}

void TestNavigationManager::testStartupSelectionDisabledSelectsFirstItem() {
  checkStartupSelection(StartupCase::Disabled);
}

void TestNavigationManager::testStartupSelectionOutOfRangeSelectsValidItem() {
  checkStartupSelection(StartupCase::Shrunk);
}

void TestNavigationManager::testSelectionWhenSecondCountShrinks() {
  checkStartupSelection(StartupCase::SecondCount);
}

void TestNavigationManager::testStartupSelectionDisabledOnFolderTiles() {
  // Parents without media of their own render without a count query.
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  auto parent = makeCollectionStub(QStringLiteral("Parent"));
  parent.sidebar.sidebarVisible = true;
  auto child = makeCollectionStub(QStringLiteral("Child"), 0);
  child.mediaDirectory = mediaDir.path();
  KartendTest::MainWindowFixture fixture([&]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({parent, child}).isError()) {
      qFatal("failed to seed the folder-only parent");
    }
  });
  auto *win = fixture.window();
  win->m_generalSettings.input.rememberSelection = false;
  auto *app = win->getApplicationManager();
  QTRY_COMPARE_WITH_TIMEOUT(win->m_currentCollectionIndex, 0, 10000);
  QTRY_COMPARE_WITH_TIMEOUT(app->getScrollManager()->getTotalItems(), 1, 10000);
  QTRY_COMPARE_WITH_TIMEOUT(app->getInteractionManager()->currentSelectedIndex(), 0, 10000);

  // The Item tab should describe the highlighted child before any key press.
  auto *pane = win->getMetadataSidebar();
  QVERIFY(pane);
  auto *nameLabel = pane->findChild<QLabel *>(QStringLiteral("itemNameValue"));
  QVERIFY(nameLabel);
  QTRY_COMPARE_WITH_TIMEOUT(nameLabel->text(), child.name, 3000);
  // The cached-count reply refreshes the parent after the first layout.
  app->getDetailsPaneManager()->refreshCollectionSummary();
  QCOMPARE(nameLabel->text(), child.name);

  // With the only child hidden the parent should show its empty state.
  win->m_generalSettings.view.hideSubcollectionTiles = true;
  app->getNavigationManager()->onItemsLoaded({}, {});
  QVERIFY(!win->m_loadingLabel->isHidden());
}

void TestNavigationManager::checkStartupSelection(StartupCase scenario) {
  // Normally the saved item is outside the cached viewport (2..6) and
  // must load from disk. After a shrink the viewport still exists, but
  // the cached count and the saved index both exceed the real count.
  const bool shrunk = scenario == StartupCase::Shrunk;
  const bool remember = scenario != StartupCase::Disabled;
  const bool secondCount = scenario == StartupCase::SecondCount;
  const int cachedCount = shrunk || secondCount ? 9 : 12;
  const int itemCount = shrunk ? 5 : cachedCount;
  const int savedIndex = shrunk || secondCount ? 8 : 9;
  const int viewportStart = shrunk || secondCount ? 0 : 2;
  constexpr int kViewportSize = 5;

  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  QStringList filePaths;
  for (int i = 0; i < itemCount; ++i) {
    // Zero-padded names, so the name sort matches the creation order.
    const QString path =
        QDir(mediaDir.path())
            .filePath(QStringLiteral("clip%1.mp4").arg(i, 2, 10, QLatin1Char('0')));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("fake video bytes");
    file.close();
    filePaths.append(path);
  }

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};

  // The collection must be in the sandbox INI before MainWindow loads it: an
  // empty-collections start-up queues a modal prompt instead of the load.
  QList<CollectionConfig> collections{cfg};
  if (secondCount) {
    // A hidden child must not add a phantom row to the rebuilt grid.
    collections.append(makeCollectionStub(QStringLiteral("Hidden"), 0));
  }
  KartendTest::MainWindowFixture fixture([&collections]() {
    ApplicationContext seedCtx; // saveCollections never reads ctx
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections(collections).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  auto *appMgr = win->getApplicationManager();
  NavigationManager *nav = appMgr->getNavigationManager();
  InteractionManager *im = appMgr->getInteractionManager();
  ScrollManager *scroll = appMgr->getScrollManager();
  auto *session = appMgr->getSessionManager();
  IDatabaseManager *db = appMgr->getDatabaseManager();
  QVERIFY(nav);
  QVERIFY(im);
  QVERIFY(im->selectionManager());
  QVERIFY(scroll);
  QVERIFY(session);
  QVERIFY(db);
  QCOMPARE(win->m_collections.size(), collections.size());

  // Start-up has not run yet: it is queued on the event loop, which nothing
  // has pumped since construction, and no collection is current.
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QCOMPARE(nav->startupSelectionRestoreIndexForTesting(), -1);

  win->m_generalSettings.input.rememberSelection = remember;
  win->m_generalSettings.view.hideSubcollectionTiles = secondCount;
  const QString key =
      CollectionUtils::hierarchicalNameFor(win->m_collections[0], win->m_collections);
  QStringList viewportPaths;
  QHash<QString, QString> viewportNames;
  for (int i = viewportStart; i < viewportStart + kViewportSize; ++i) {
    viewportPaths.append(filePaths[i]);
    viewportNames[filePaths[i]] = QFileInfo(filePaths[i]).completeBaseName();
  }
  session->setLastSelected(key, savedIndex, QStringLiteral("clip0%1").arg(savedIndex));
  session->setCachedViewport(key, viewportStart, cachedCount, viewportPaths, viewportNames, {});
  QCOMPARE(session->getLastSelectedIndex(key), savedIndex);

  QSignalSpy countReplies(db, &IDatabaseManager::itemCountLoadedWithToken);
  QVERIFY(countReplies.isValid());

  // Wait for the real database reply before checking selection. Rendering
  // the cached viewport alone can transiently look like a successful restore.
  QTRY_COMPARE_WITH_TIMEOUT(win->m_currentCollectionIndex, 0, 10000);
  const auto sawFullCount = [&]() {
    for (const QList<QVariant> &reply : countReplies) {
      if (reply.at(0).toInt() == itemCount) {
        return true;
      }
    }
    return false;
  };
  QTRY_VERIFY_WITH_TIMEOUT(sawFullCount(), 30000);
  QCOMPARE(nav->startupSelectionRestoreIndexForTesting(), remember ? savedIndex : -1);

  SelectionManager *sel = im->selectionManager();
  const int expectedIndex = remember ? std::min(savedIndex, itemCount - 1) : 0;
  const auto settled = [&]() {
    return scroll->getTotalItems() == itemCount && !sel->isRestoringSelection() &&
           sel->currentSelectedIndex() == expectedIndex &&
           scroll->filePathForVisualIndex(expectedIndex) == filePaths[expectedIndex];
  };
  QTRY_VERIFY2_WITH_TIMEOUT(
      settled(),
      qPrintable(QStringLiteral("total=%1 selected=%2 expected=%3 restoring=%4")
                     .arg(scroll->getTotalItems())
                     .arg(sel->currentSelectedIndex())
                     .arg(expectedIndex)
                     .arg(sel->isRestoringSelection())),
      30000);

  if (secondCount) {
    // The count worker can see all nine rows before the scan commits a
    // removal. Deliver the completed scan after that first restore has
    // settled so this exercises a live selection as well as a pending one.
    // Remove clips 04..07. The last surviving path must now be clip08,
    // even though the cached viewport had clip04 in that slot.
    constexpr int remaining = 5;
    for (int i = remaining - 1; i < savedIndex; ++i) {
      QVERIFY(QFile::remove(filePaths[i]));
    }
    const QString uuid = CollectionUtils::computeCollectionUuid(cfg.name, cfg.mediaDirectory);
    KartendTest::InspectorDb inspector(db->databaseFilePath(), QStringLiteral("startup-shrink"));
    QVERIFY(inspector.isOpen());
    QSqlQuery query(inspector.db());
    QVERIFY(query.exec(QStringLiteral("PRAGMA busy_timeout=5000")));
    QVERIFY(query.prepare(
        QStringLiteral("DELETE FROM items WHERE collection_uuid = ? AND path >= ? AND path < ?")));
    query.addBindValue(uuid);
    query.addBindValue(filePaths[remaining - 1]);
    query.addBindValue(filePaths[savedIndex]);
    QVERIFY(query.exec());

    // A background scan can prune the same rows first, so the DELETE count
    // depends on timing. Both orders must leave exactly the same five paths.
    QVERIFY(query.prepare(
        QStringLiteral("SELECT path FROM items WHERE collection_uuid = ? ORDER BY path")));
    query.addBindValue(uuid);
    QVERIFY(query.exec());
    QStringList survivors;
    while (query.next()) {
      survivors.append(query.value(0).toString());
    }
    QStringList expectedPaths = filePaths.mid(0, remaining - 1);
    expectedPaths.append(filePaths[savedIndex]);
    QCOMPARE(survivors, expectedPaths);

    nav->onBackgroundCollectionScanCompleted(uuid);
    QTRY_COMPARE_WITH_TIMEOUT(scroll->getTotalItems(), remaining, 30000);
    QTRY_COMPARE_WITH_TIMEOUT(sel->currentSelectedIndex(), remaining - 1, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(scroll->filePathForVisualIndex(remaining - 1), filePaths[savedIndex],
                              10000);
  }
}

void TestNavigationManager::testLauncherSyncKeepsImportedItemsInParentGrid() {
#ifdef Q_OS_WIN
  QSKIP("The Desktop Menu launcher source uses XDG directories.");
#else
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString share = root.filePath(QStringLiteral("share"));
  QVERIFY(QDir().mkpath(share + QStringLiteral("/applications")));

  const QByteArray oldHome = qgetenv("XDG_DATA_HOME");
  const QByteArray oldDirs = qgetenv("XDG_DATA_DIRS");
  const auto restoreXdg = qScopeGuard([&]() {
    oldHome.isNull() ? qunsetenv("XDG_DATA_HOME") : qputenv("XDG_DATA_HOME", oldHome);
    oldDirs.isNull() ? qunsetenv("XDG_DATA_DIRS") : qputenv("XDG_DATA_DIRS", oldDirs);
  });
  QVERIFY(qputenv("XDG_DATA_HOME", share.toUtf8()));
  QVERIFY(qputenv("XDG_DATA_DIRS", share.toUtf8()));

  const auto writeDesktopEntry = [&](const QString &name) {
    QFile file(QDir(share).filePath(QStringLiteral("applications/%1.desktop").arg(name)));
    const QByteArray entry =
        "[Desktop Entry]\nType=Application\nExec=example-game\nCategories=Game;\nName=" +
        name.toUtf8() + '\n';
    return file.open(QIODevice::WriteOnly) && file.write(entry) == entry.size();
  };
  QVERIFY(writeDesktopEntry(QStringLiteral("Alpha")));

  auto parent = makeCollectionStub(QStringLiteral("Games"));
  parent.showAllSubcollectionItems = true;
  auto imported = makeCollectionStub(QStringLiteral("Desktop Menu"), 0);
  imported.mediaDirectory = root.filePath(QStringLiteral("stubs"));
  imported.extensions = {QStringLiteral("kartlink")};
  imported.importSource = QString::fromLatin1(LauncherImportService::kSourceXdg);
  const auto initialSync =
      LauncherImportService::syncSource(imported.importSource, imported.mediaDirectory, {},
                                        LauncherImportService::ImportScope::Installed);
  QCOMPARE(initialSync.syncedStubs.size(), 1);
  const QString existingPath = initialSync.syncedStubs.first().path;

  KartendTest::MainWindowFixture fixture([&]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({parent, imported}).isError()) {
      qFatal("failed to seed launcher collections");
    }
  });
  MainWindow *win = fixture.window();
  auto *appMgr = win->getApplicationManager();
  auto *scroll = appMgr->getScrollManager();
  auto *db = appMgr->getDatabaseManager();
  QTRY_COMPARE_WITH_TIMEOUT(win->m_currentCollectionIndex, 0, 10000);
  QTRY_COMPARE_WITH_TIMEOUT(scroll->filePathForVisualIndex(1), existingPath, 10000);
  QCOMPARE(scroll->getTotalItems(), 2); // the child collection tile plus its game

  KartendTest::InspectorDb inspector(db->databaseFilePath(), QStringLiteral("launcher-sync"));
  QVERIFY(inspector.isOpen());
  {
    QSqlQuery query(inspector.db());
    QVERIFY(query.exec(QStringLiteral("PRAGMA busy_timeout=5000")));
    QVERIFY(query.prepare(QStringLiteral("UPDATE items SET play_count=7 WHERE path=?")));
    query.addBindValue(existingPath);
    QVERIFY(query.exec());
    QCOMPARE(query.numRowsAffected(), 1);
  }

  QVERIFY(writeDesktopEntry(QStringLiteral("Beta")));
  QAction *syncAction = nullptr;
  for (auto *action : win->actions()) {
    if (action->text() == QStringLiteral("Sync Launcher Collections")) {
      syncAction = action;
      break;
    }
  }
  QVERIFY(syncAction);
  QSignalSpy invalidations(db, &IDatabaseManager::cacheInvalidated);
  syncAction->trigger();

  QTRY_VERIFY_WITH_TIMEOUT(
      win->statusBar()->currentMessage().startsWith(QStringLiteral("Launcher sync:")), 10000);
  // The controller has queued all its database work by the time it reports
  // completion. Wait for a later query on the same worker before checking
  // for an invalidation, even if a startup scan has already updated the grid.
  constexpr int probeToken = -1;
  QSignalSpy countReplies(db, &IDatabaseManager::itemCountLoadedWithToken);
  CollectionContext probe;
  probe.currentIndex = 0;
  probe.config = parent;
  db->fetchItemCount(probe, {parent, imported}, QStringLiteral("Alpha"), probeToken);
  QTRY_VERIFY_WITH_TIMEOUT(
      std::ranges::any_of(countReplies,
                          [](const auto &reply) { return reply.at(1).toInt() == probeToken; }),
      10000);
  QVERIFY(invalidations.isEmpty());

  QTRY_COMPARE_WITH_TIMEOUT(scroll->getTotalItems(), 3, 10000);
  QCOMPARE(win->m_currentCollectionIndex, 0);
  QTRY_COMPARE_WITH_TIMEOUT(scroll->filePathForVisualIndex(1), existingPath, 10000);
  QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(scroll->filePathForVisualIndex(2)).completeBaseName() ==
                               QStringLiteral("Beta"),
                           10000);

  QSqlQuery query(inspector.db());
  QVERIFY(query.prepare(QStringLiteral("SELECT play_count FROM items WHERE path=?")));
  query.addBindValue(existingPath);
  QVERIFY(query.exec() && query.next());
  QCOMPARE(query.value(0).toInt(), 7);
#endif
}

void TestNavigationManager::launcherImportedAfterStartup() {
#ifdef Q_OS_WIN
  QSKIP("The Desktop Menu launcher source uses XDG directories.");
#else
  QTemporaryDir root;
  QTemporaryDir videos;
  QVERIFY(root.isValid() && videos.isValid());
  const QString share = root.filePath(QStringLiteral("share"));
  const QString applications = QDir(share).filePath(QStringLiteral("applications"));
  QVERIFY(QDir().mkpath(applications));

  const QByteArray oldHome = qgetenv("XDG_DATA_HOME");
  const QByteArray oldDirs = qgetenv("XDG_DATA_DIRS");
  const auto restoreXdg = qScopeGuard([&]() {
    oldHome.isNull() ? qunsetenv("XDG_DATA_HOME") : qputenv("XDG_DATA_HOME", oldHome);
    oldDirs.isNull() ? qunsetenv("XDG_DATA_DIRS") : qputenv("XDG_DATA_DIRS", oldDirs);
  });
  QVERIFY(qputenv("XDG_DATA_HOME", share.toUtf8()));
  QVERIFY(qputenv("XDG_DATA_DIRS", share.toUtf8()));

  // Startup navigation needs an item in the non-launcher collection.
  QFile clip(videos.filePath(QStringLiteral("clip.mp4")));
  QVERIFY(clip.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(clip.write("clip"), 4);
  clip.close();
  KartendTest::MainWindowFixture fixture(
      [&] { seedSearchCollections({searchCollection(QStringLiteral("Videos"), videos)}); });
  auto *win = fixture.window();
  QCOMPARE(win->collections().size(), 1);
  QTRY_COMPARE_WITH_TIMEOUT(win->m_currentCollectionIndex, 0, 10000);
  // Startup also adds the built-in Favorites playlist.
  for (const auto &collection : win->collections()) {
    QVERIFY(collection.importSource.isEmpty());
  }

  auto imported = LauncherImportService::makeCollectionConfig(
      QString::fromLatin1(LauncherImportService::kSourceXdg));
  imported.mediaDirectory = root.filePath(QStringLiteral("stubs"));
  imported.artworkDirectory = root.filePath(QStringLiteral("artwork"));
  QVERIFY(QDir().mkpath(imported.mediaDirectory));
  QVERIFY(QDir().mkpath(imported.artworkDirectory));
  win->appendCollectionAndPersist(imported, /*navigate=*/false);

  // The fixture never starts the splash timer. Only a real directory change
  // after the import can cause the new game to be synced.
  const QString stubPath =
      QDir(imported.mediaDirectory).filePath(QStringLiteral("New Game.kartlink"));
  QVERIFY(!QFileInfo::exists(stubPath));
  const QString desktopPath = QDir(applications).filePath(QStringLiteral("new-game.desktop"));
  QFile desktop(desktopPath);
  QVERIFY(desktop.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  const QByteArray entry =
      "[Desktop Entry]\nType=Application\nExec=example-game\nCategories=Game;\nName=New Game\n";
  QCOMPARE(desktop.write(entry), entry.size());
  desktop.close();

  QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(stubPath), 45000);
  const auto link = KartLink::read(stubPath);
  QVERIFY(!link.isError());
  QCOMPARE(link.value().target, desktopPath);
#endif
}
