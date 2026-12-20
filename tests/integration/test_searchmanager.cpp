#include "test_searchmanager.h"

#include "applicationcontext.h"
#include "applicationmanager.h"
#include "collection/collectionconfig.h"
#include "collection/typehelpers.h"
#include "databasemanager.h"
#include "interactionmanager.h"
#include "mainwindow.h"
#include "mainwindowfixture.h"
#include "mocks/mockedmainwindowfixture.h"
#include "navigationmanager.h"
#include "scrollmanager.h"
#include "searchloadingoverlay.h"
#include "searchmanager.h"
#include "searchutils.h"
#include "settingsmanager.h"
#include "timerutils.h"

#include <algorithm>
#include <QFile>
#include <QLineEdit>
#include <QList>
#include <QMetaObject>
#include <QSignalSpy>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QTest>

namespace {

CollectionConfig makeRoot(const QString &name) {
  CollectionConfig cfg;
  cfg.name = name;
  cfg.parentCollectionIndex = -1;
  cfg.isSubcollection = false;
  // mediaDirectory left empty — hasDirectItemsForIndex returns false without
  // touching disk, which keeps allowAllFor's "other root with direct items"
  // lookup deterministic for these tests.
  return cfg;
}

CollectionConfig makeChild(const QString &name, int parentIndex) {
  CollectionConfig cfg;
  cfg.name = name;
  cfg.parentCollectionIndex = parentIndex;
  cfg.isSubcollection = true;
  return cfg;
}

} // namespace

void TestSearchManager::testInitialStateDefaults() {
  SearchManager mgr;
  // The default mode is the per-collection scope so opening the app on a
  // collection-with-items doesn't accidentally search the whole library.
  QCOMPARE(mgr.currentMode(), SearchMode::CurrentCollection);
  QVERIFY(!mgr.isSearchActive());
  QCOMPARE(mgr.currentSearchText(), QString());
  QCOMPARE(mgr.preSearchCollectionIndex(), -1);
  QCOMPARE(mgr.preSearchSelectedIndex(), -1);
  QCOMPARE(mgr.preSearchMode(), SearchMode::CurrentCollection);
}

void TestSearchManager::testSetCurrentModeRoundtrip() {
  SearchManager mgr;
  // Each enum value must round-trip through the inline setter. A regression
  // that silently mapped one of the three modes to a default would surface
  // here as a mismatched read.
  mgr.setCurrentMode(SearchMode::AllCollections);
  QCOMPARE(mgr.currentMode(), SearchMode::AllCollections);
  mgr.setCurrentMode(SearchMode::CurrentAndSubcollections);
  QCOMPARE(mgr.currentMode(), SearchMode::CurrentAndSubcollections);
  mgr.setCurrentMode(SearchMode::CurrentCollection);
  QCOMPARE(mgr.currentMode(), SearchMode::CurrentCollection);
}

void TestSearchManager::testSetSearchActiveRoundtrip() {
  SearchManager mgr;
  mgr.setSearchActive(true);
  QVERIFY(mgr.isSearchActive());
  mgr.setSearchActive(false);
  QVERIFY(!mgr.isSearchActive());
}

void TestSearchManager::testSetCurrentSearchTextRoundtrip() {
  SearchManager mgr;
  mgr.setCurrentSearchText(QStringLiteral("Tetris"));
  QCOMPARE(mgr.currentSearchText(), QStringLiteral("Tetris"));
  // Empty is the canonical cleared state — round-trip that too so a setter
  // that ignored empty strings (a tempting micro-optimization) is caught.
  mgr.setCurrentSearchText(QString());
  QCOMPARE(mgr.currentSearchText(), QString());
}

void TestSearchManager::testPreSearchAccessorsRoundtrip() {
  SearchManager mgr;
  // Pre-search state is the three-tuple SearchManager snapshots when the
  // user starts typing, so cancelling search can return them to the prior
  // collection / mode / selected row. Each accessor is independent.
  mgr.setPreSearchCollectionIndex(3);
  mgr.setPreSearchMode(SearchMode::AllCollections);
  mgr.setPreSearchSelectedIndex(7);
  QCOMPARE(mgr.preSearchCollectionIndex(), 3);
  QCOMPARE(mgr.preSearchMode(), SearchMode::AllCollections);
  QCOMPARE(mgr.preSearchSelectedIndex(), 7);
}

void TestSearchManager::testDebounceTimerExists() {
  SearchManager mgr;
  // Ctor wires the debounce timer up before any setupReferences() call so
  // InteractionManager can grab it during signal connection setup. A null
  // here would surface as a crash inside connectSearchManagerSignals.
  QVERIFY(mgr.debounceTimer() != nullptr);
}

void TestSearchManager::testItemsLoadedConnectionAccessorIsWritable() {
  SearchManager mgr;
  // itemsLoadedConnection() returns a mutable reference because the
  // performDebouncedSearch path installs a one-shot connection per query
  // and stores its handle here for later disconnect(). If the accessor
  // ever drifted to a copy-by-value, the disconnect would silently
  // become a no-op — verify the reference identity.
  QMetaObject::Connection &slot = mgr.itemsLoadedConnection();
  QMetaObject::Connection &slot2 = mgr.itemsLoadedConnection();
  QCOMPARE(&slot, &slot2);
}

void TestSearchManager::testUpdateSearchBarPlaceholderReflectsMode() {
  SearchManager mgr;
  QLineEdit bar;
  SearchManagerSetup setup;
  setup.searchBar = &bar;
  mgr.setupReferences(setup);

  // The three placeholders are user-visible labels for each scope; a typo
  // or regression in one of the switch arms would mislead the user about
  // which collections their query is hitting.
  mgr.setCurrentMode(SearchMode::CurrentCollection);
  mgr.updateSearchBarPlaceholder();
  QCOMPARE(bar.placeholderText(), QStringLiteral("Search current collection..."));

  mgr.setCurrentMode(SearchMode::CurrentAndSubcollections);
  mgr.updateSearchBarPlaceholder();
  QCOMPARE(bar.placeholderText(), QStringLiteral("Search current + subcollections..."));

  mgr.setCurrentMode(SearchMode::AllCollections);
  mgr.updateSearchBarPlaceholder();
  QCOMPARE(bar.placeholderText(), QStringLiteral("Search all collections..."));
}

void TestSearchManager::testToggleSearchModeEmitsOnModeChange() {
  SearchManager mgr;
  // Non-root collection: SearchHelpers::allowAllFor returns true via the
  // (hasSubs || isLeaf) branch — for a leaf child the cycle becomes
  // [CurrentCollection, AllCollections]. Toggling from Current must
  // advance to All and emit searchModeChanged exactly once.
  QList<CollectionConfig> collections;
  collections.append(makeRoot(QStringLiteral("Root")));
  collections.append(makeChild(QStringLiteral("Child"), /*parentIndex=*/0));
  int currentIndex = 1;

  SearchManagerSetup setup;
  setup.collections = &collections;
  setup.currentCollectionIndex = &currentIndex;
  mgr.setupReferences(setup);

  QSignalSpy spy(&mgr, &SearchManager::searchModeChanged);
  QCOMPARE(mgr.currentMode(), SearchMode::CurrentCollection);

  mgr.toggleSearchMode();

  QCOMPARE(mgr.currentMode(), SearchMode::AllCollections);
  QCOMPARE(spy.count(), 1);
  const QList<QVariant> args = spy.takeFirst();
  QCOMPARE(args.at(0).value<SearchMode>(), SearchMode::AllCollections);
}

void TestSearchManager::testToggleSearchModeNoSignalWhenSingleElementCycleMatchesCurrent() {
  SearchManager mgr;
  // Single root collection with no subs: cycle reduces to
  // [CurrentCollection] because allowAllFor's root branch requires
  // *another* root with direct items, and there isn't one. Toggling
  // when the cycle is one element and matches the current mode must
  // leave the mode untouched and emit nothing — otherwise the user
  // would see spurious mode-changed UI flicker on a no-op cycle.
  QList<CollectionConfig> collections;
  collections.append(makeRoot(QStringLiteral("OnlyRoot")));
  int currentIndex = 0;

  SearchManagerSetup setup;
  setup.collections = &collections;
  setup.currentCollectionIndex = &currentIndex;
  mgr.setupReferences(setup);

  QSignalSpy spy(&mgr, &SearchManager::searchModeChanged);
  QCOMPARE(mgr.currentMode(), SearchMode::CurrentCollection);

  mgr.toggleSearchMode();

  QCOMPARE(mgr.currentMode(), SearchMode::CurrentCollection);
  QCOMPARE(spy.count(), 0);
}

void TestSearchManager::testFixtureExposesSearchManagerInDefaultState() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  auto *interaction = win->getApplicationManager()->getInteractionManager();
  QVERIFY(interaction);

  // The live wiring exposes SearchManager via InteractionManager::searchManager()
  // after setupReferences(). A regression in InteractionManager::setupReferences
  // (interactionmanager_setup.cpp) that skipped the SearchManager setup would
  // surface either as a null pointer or as default state that drifted from
  // the spec the bare-construction tests above lock in.
  SearchManager *search = interaction->searchManager();
  QVERIFY(search);
  QCOMPARE(search->currentMode(), SearchMode::CurrentCollection);
  QVERIFY(!search->isSearchActive());
  QCOMPARE(search->currentSearchText(), QString());
  QVERIFY(search->debounceTimer() != nullptr);
}

void TestSearchManager::testSearchModeRescan() {
  QTemporaryDir currentMedia;
  QTemporaryDir siblingMedia;
  QVERIFY(currentMedia.isValid());
  QVERIFY(siblingMedia.isValid());

  CollectionConfig current = makeRoot(QStringLiteral("Current"));
  current.mediaDirectory = currentMedia.path();
  current.extensions = {QStringLiteral("mp4")};
  CollectionConfig sibling = makeRoot(QStringLiteral("Sibling"));
  sibling.mediaDirectory = siblingMedia.path();
  sibling.extensions = {QStringLiteral("mp4")};
  QFile unrelated(siblingMedia.filePath(QStringLiteral("Clip.mp4.bak")));
  QVERIFY(unrelated.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  unrelated.close();

  KartendTest::MainWindowFixture fixture;
  auto *win = fixture.window();
  win->m_collections = {current, sibling};
  win->m_currentCollectionIndex = 0;
  win->rebuildHierarchyCache();
  auto *app = win->getApplicationManager();
  auto *db = app->getDatabaseManager();
  auto *settings = app->getSettingsManager();
  auto *search = app->getInteractionManager()->searchManager();
  QVERIFY(db && settings && search);
  const QString uuid = CollectionUtils::computeCollectionUuid(sibling);
  const auto offersAll = [search]() {
    return search->buildSearchModeCycle(search->computeSearchContext())
        .contains(SearchMode::AllCollections);
  };

  // Both negative and positive probes should stay cached until the scan completes.
  QVERIFY(!offersAll());
  QFile clip(siblingMedia.filePath(QStringLiteral("Clip.mp4")));
  QVERIFY(clip.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  clip.close();
  QVERIFY(!offersAll());
  emit db->collectionScanCompleted(uuid);
  QVERIFY(offersAll());

  QVERIFY(clip.remove());
  QVERIFY(offersAll());
  emit db->collectionScanCompleted(uuid);
  QVERIFY(!offersAll());

  // A filter change can make the remaining file eligible without a scan.
  win->m_collections[1].extensions = {QStringLiteral("bak")};
  QVERIFY(!offersAll());
  emit settings->collectionsModified();
  QVERIFY(offersAll());
}

void TestSearchManager::testClearInFlightSearch_data() {
  QTest::addColumn<bool>("home");
  QTest::addColumn<QString>("clearText");
  const QString whitespace = QStringLiteral(" \t\n ");
  QTest::newRow("collection-empty") << false << QString();
  QTest::newRow("collection-whitespace") << false << whitespace;
  QTest::newRow("home-empty") << true << QString();
  QTest::newRow("home-whitespace") << true << whitespace;
}

void TestSearchManager::testClearInFlightSearch() {
  QFETCH(bool, home);
  QFETCH(QString, clearText);

  // Only one file matches, so applying a late search count would shrink the collection.
  QTemporaryDir media;
  QVERIFY(media.isValid());
  for (const auto &name :
       {QStringLiteral("Amber.mp4"), QStringLiteral("Jade.mp4"), QStringLiteral("Quartz.mp4")}) {
    QFile file(media.filePath(name));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("clip"), 4);
  }
  CollectionConfig cfg = makeRoot(QStringLiteral("Clips"));
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = media.path();
  cfg.extensions = {QStringLiteral("mp4")};
  // Use the directory signature so a fresh directory's subsecond mtime
  // cannot trigger repeated scans and extra count requests during the test.
  cfg.folderBrowsing.includeContentSubfolders = true;
  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext ctx;
    SettingsManager settings(&ctx);
    if (settings.saveCollections({cfg}).isError()) {
      qFatal("Failed to seed the search collection");
    }
  });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  auto *search = app->getInteractionManager()->searchManager();
  auto *bar = win->findChild<QLineEdit *>(QStringLiteral("searchBar"));
  auto *overlay = scroll->findChild<SearchLoadingOverlay *>();
  QVERIFY(db && nav && search && bar && overlay);

  win->show();
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getTotalItems(), 3, 30000);
  QTRY_VERIFY(!scroll->getActiveWidgets().isEmpty());
  if (home) {
    nav->loadRootView();
  }
  const int originalTotal = scroll->getTotalItems();
  QVERIFY(originalTotal > 0);
  QCOMPARE(scroll->getSubcollectionCount(), home ? originalTotal : 0);
  QCOMPARE(search->currentMode(),
           home ? SearchMode::AllCollections : SearchMode::CurrentCollection);
  QVERIFY(!overlay->isVisible());

  QSignalSpy requests(db, &DatabaseManager::requestFetchItemCount);
  QSignalSpy replies(db, &DatabaseManager::itemCountLoadedWithToken);
  bar->setText(QStringLiteral("Quartz"));
  QVERIFY(search->isSearchActive());
  QCOMPARE(scroll->hasPreSearchState(), !home);
  // Fire the debounce synchronously. The worker's reply cannot reach the GUI
  // thread until we return to the event loop, even on a very fast database.
  search->performDebouncedSearch();
  QVERIFY(overlay->isVisible());
  QCOMPARE(requests.size(), 1);
  QCOMPARE(requests.first().at(2).toString(), QStringLiteral("Quartz"));
  const int token = requests.first().at(3).toInt();
  bar->setText(clearText);
  QVERIFY(replies.isEmpty());
  QVERIFY(!search->isSearchActive());
  QVERIFY(!scroll->hasPreSearchState());
  QCOMPARE(scroll->getTotalItems(), originalTotal);

  const auto isSearchReply = [token](const auto &reply) {
    return reply.at(1).toInt() == token && reply.at(0).toInt() == 1;
  };
  QTRY_VERIFY_WITH_TIMEOUT(std::ranges::any_of(replies, isSearchReply), 10000);
  QTRY_VERIFY_WITH_TIMEOUT(!overlay->isVisible(), 2000);
  QVERIFY(!search->isSearchActive());
  QCOMPARE(nav->isInRootView(), home);
  QCOMPARE(scroll->getSubcollectionCount(), home ? originalTotal : 0);
  QCOMPARE(scroll->getTotalItems(), originalTotal);
}
