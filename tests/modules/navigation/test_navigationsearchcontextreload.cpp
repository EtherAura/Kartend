#include "../../support/inspectordb.h"
#include "../../support/machomesandbox.h"
#include "applicationcontext.h"
#include "applicationmanager.h"
#include "collection/collectioncontext.h"
#include "collection/typehelpers.h"
#include "databasemanager.h"
#include "mainwindow.h"
#include "mainwindowfixture.h"
#include "navigationmanager.h"
#include "scrollmanager.h"
#include "searchutils.h"
#include "settingsmanager.h"

#include <algorithm>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

namespace {

enum class Action { Enter, Back, Breadcrumb, Root, Sort, Toolbar };

CollectionConfig clips(const QString &directory) {
  CollectionConfig config;
  config.name = QStringLiteral("Clips");
  config.mediaDirectory = directory;
  config.type = QStringLiteral("video");
  config.extensions = {QStringLiteral("mp4")};
  config.folderBrowsing.includeContentSubfolders = true;
  return config;
}

void seedCollection(const QString &directory) {
  ApplicationContext ctx;
  SettingsManager settings(&ctx);
  if (settings.saveCollections({clips(directory)}).isError()) {
    qFatal("Could not seed the search collection");
  }
}

void search(NavigationManager *nav, SearchMode scope, const QString &filter) {
  switch (scope) {
  case SearchMode::CurrentCollection:
    nav->filterItems(filter);
    break;
  case SearchMode::CurrentAndSubcollections:
    nav->filterItemsCurrentAndSubcollections(filter);
    break;
  case SearchMode::AllCollections:
    nav->filterItemsAllCollections(filter);
    break;
  }
}

} // namespace

class TestNavigationSearchContextReload : public QObject {
  Q_OBJECT
private slots:
  void reload_data();
  void reload();
  void cacheInputs();
};

void TestNavigationSearchContextReload::reload_data() {
  QTest::addColumn<Action>("action");
  QTest::addColumn<SearchMode>("scope");
  QTest::addColumn<QString>("filter");
  const QString literal = QStringLiteral("++");
  const QString word = QStringLiteral("Nova");
  const QString orbit = QStringLiteral("Orbit");
  QTest::newRow("enter") << Action::Enter << SearchMode::CurrentCollection << literal;
  QTest::newRow("back") << Action::Back << SearchMode::CurrentAndSubcollections << literal;
  QTest::newRow("breadcrumb-folder")
      << Action::Breadcrumb << SearchMode::CurrentCollection << literal;
  QTest::newRow("breadcrumb-root")
      << Action::Root << SearchMode::AllCollections << QStringLiteral("!");
  QTest::newRow("descending") << Action::Sort << SearchMode::CurrentCollection << orbit;
  QTest::newRow("toolbar") << Action::Toolbar << SearchMode::CurrentAndSubcollections << orbit;
  QTest::newRow("enter-word") << Action::Enter << SearchMode::CurrentCollection << word;
  QTest::newRow("back-word") << Action::Back << SearchMode::CurrentAndSubcollections << word;
  QTest::newRow("breadcrumb-folder-word")
      << Action::Breadcrumb << SearchMode::CurrentCollection << word;
}

void TestNavigationSearchContextReload::reload() {
  QFETCH(Action, action);
  QFETCH(SearchMode, scope);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString leaf = QStringLiteral("Shows/Season/Disc");
  QVERIFY(QDir(media.path()).mkpath(leaf));
  const QStringList root{media.filePath("Amber Orbit++.mp4"), media.filePath("Birch Nova!.mp4"),
                         media.filePath("Cedar Orbit++.mp4")};
  const QStringList disc{media.filePath(leaf + "/Gale Supernova!.mp4"),
                         media.filePath(leaf + "/Halo++.mp4"),
                         media.filePath(leaf + "/Iris Nova+.mp4")};
  const QStringList season = QStringList{media.filePath("Shows/Season/Fox Nova++.mp4")} + disc;
  const QStringList shows =
      QStringList{media.filePath("Shows/Delta++.mp4"), media.filePath("Shows/Elm Nova+.mp4")} +
      season;
  for (const auto &path : root + shows) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("clip"), 4);
  }

  KartendTest::MainWindowFixture fixture([&] { seedCollection(media.path()); });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  QVERIFY(db && nav && scroll);
  QSignalSpy counts(db, &DatabaseManager::requestFetchItemCount);
  QSignalSpy totals(db, &DatabaseManager::itemCountLoadedWithToken);
  QSignalSpy ranges(db, &DatabaseManager::requestFetchItemsRange);
  QSignalSpy replies(db, &DatabaseManager::itemsRangeLoaded);
  QVERIFY(counts.isValid() && totals.isValid() && ranges.isValid() && replies.isValid());
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), root, 30000);
  QCOMPARE(win->m_currentCollectionIndex, 0);
  auto &view = win->m_generalSettings.view;
  QCOMPARE(view.sortMode, SortMode::NameAscending);
  QVERIFY(!view.excludeSubfoldersFromSort && !view.hideSubcollectionTiles);
  QVERIFY(view.collectionTypeFilter.isEmpty());

  // Each phase starts at its own request boundary. Keep the entire history:
  // a range already queued on the query worker can still reply during the next phase.
  const auto checkPage = [&](const auto &trigger, const QString &folder, const QStringList &paths,
                             const QString &filter = {},
                             SearchMode mode = SearchMode::CurrentCollection) {
    const auto firstCount = counts.size();
    const auto firstRange = ranges.size();
    const auto expectedView = view;
    trigger();
    QCOMPARE(win->m_collections.at(0).folderBrowsing.currentSubfolder, folder);
    const auto matches = [&](const CollectionContext &ctx) {
      return ctx.currentIndex == 0 && ctx.config.folderBrowsing.currentSubfolder == folder &&
             ctx.sortMode == expectedView.sortMode &&
             ctx.excludeSubfoldersFromSort == expectedView.excludeSubfoldersFromSort &&
             ctx.collectionTypeFilter == expectedView.collectionTypeFilter &&
             ctx.hideSubcollectionTiles == expectedView.hideSubcollectionTiles &&
             ctx.queryIncludeDescendants == (mode == SearchMode::CurrentAndSubcollections) &&
             ctx.queryIncludeAllCollections == (mode == SearchMode::AllCollections) &&
             ctx.hasSubcollectionOverride == (mode == SearchMode::AllCollections) &&
             ctx.subcollectionOverride.isEmpty() &&
             ctx.suppressVirtualFolders == (mode == SearchMode::AllCollections);
    };
    if (!filter.isEmpty()) {
      // Filter dispatch is synchronous. Check its own count before yielding to any timers.
      QCOMPARE(counts.size(), firstCount + 1);
      const auto ctx = counts.at(firstCount).at(0).value<CollectionContext>();
      QCOMPARE(counts.at(firstCount).at(2).toString(), filter);
      QCOMPARE(ctx.config.folderBrowsing.currentSubfolder, folder);
      QCOMPARE(ctx.sortMode, expectedView.sortMode);
      QCOMPARE(ctx.collectionTypeFilter, expectedView.collectionTypeFilter);
      QVERIFY(matches(ctx));
    }
    const auto countCompleted = [&] {
      for (auto i = firstCount; i < counts.size(); ++i) {
        const auto &request = counts.at(i);
        if (request.at(2).toString() != filter ||
            !matches(request.at(0).value<CollectionContext>())) {
          continue;
        }
        const int token = request.at(3).toInt();
        if (std::ranges::any_of(totals, [&](const auto &reply) {
              return reply.at(1).toInt() == token && reply.at(0).toInt() == paths.size();
            })) {
          return true;
        }
      }
      return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(countCompleted(), 10000);
    // itemsRangeLoaded has no token. One query worker handles all valid range requests
    // in FIFO order, emitting one reply each. Pair by ordinal from before startup.
    const auto pageIndex = [&]() -> qsizetype {
      for (auto i = firstRange; i < ranges.size(); ++i) {
        const auto &request = ranges.at(i);
        if (request.at(2).toInt() == 0 && request.at(4).toString() == filter &&
            matches(request.at(0).value<CollectionContext>())) {
          return i;
        }
      }
      return -1;
    };
    QTRY_VERIFY_WITH_TIMEOUT(pageIndex() >= 0, 10000);
    const auto page = pageIndex();
    QTRY_VERIFY_WITH_TIMEOUT(replies.size() > page, 10000);
    QCOMPARE(replies.at(page).at(6).toInt(), 0);
    QCOMPARE(replies.at(page).at(0).toInt(), 0);
    QCOMPARE(replies.at(page).at(1).toStringList(), paths);
    QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), paths, 10000);
  };

  const bool nested =
      action == Action::Back || action == Action::Breadcrumb || action == Action::Root;
  if (nested) {
    checkPage([&] { nav->onVirtualFolderEntered(leaf); }, leaf, disc);
    if (QTest::currentTestFailed()) return;
  }
  // Punctuation exercises SQLite's literal title match in virtual folders.
  const QString prime = nested ? QStringLiteral("+") : QStringLiteral("Orbit");
  const QStringList orbit{root.at(0), root.at(2)};
  const QStringList primed = nested ? disc.mid(1) : orbit;
  const auto primeRequest = counts.size();
  checkPage([&] { nav->filterItems(prime); }, nested ? leaf : QString(), primed, prime);
  if (QTest::currentTestFailed()) return;

  // Leave a real, distinguishable reply from the old query in flight during the debounce.
  const auto oldPage = ranges.size();
  db->fetchItemsRange(counts.at(primeRequest).at(0).value<CollectionContext>(), win->m_collections,
                      0, 1, prime);
  QCOMPARE(ranges.size(), oldPage + 1);
  QVERIFY(replies.size() <= oldPage);
  QString folder;
  QStringList reloaded = root;
  QStringList expected = orbit;
  QFETCH(QString, filter);
  const bool wordInFolder = filter == QStringLiteral("Nova");
  if (action == Action::Enter || action == Action::Breadcrumb) {
    folder = QStringLiteral("Shows");
    reloaded = shows;
    expected = wordInFolder ? QStringList{shows.at(1), season.at(0), disc.at(2)}
                            : QStringList{shows.at(0), season.at(0), disc.at(1)};
  } else if (action == Action::Back) {
    folder = QStringLiteral("Shows/Season");
    reloaded = season;
    expected = {season.at(0), disc.at(wordInFolder ? 2 : 1)};
  } else if (action == Action::Root) {
    expected = {root.at(1), disc.at(0)};
  } else if (action == Action::Sort) {
    view.sortMode = SortMode::NameDescending;
    std::ranges::reverse(reloaded);
    std::ranges::reverse(expected);
  } else {
    view.excludeSubfoldersFromSort = true;
    view.collectionTypeFilter = QStringLiteral("video");
    view.hideSubcollectionTiles = true;
  }
  checkPage(
      [&] {
        switch (action) {
        case Action::Enter:
          nav->onVirtualFolderEntered(folder);
          break;
        case Action::Back:
          nav->goBackFromVirtualFolder();
          break;
        case Action::Breadcrumb:
          nav->onBreadcrumbLinkClicked("subfolder:Shows");
          break;
        case Action::Root:
          nav->onBreadcrumbLinkClicked("root:");
          break;
        case Action::Sort:
        case Action::Toolbar:
          nav->safeReloadCollection(0);
          break;
        }
      },
      folder, reloaded);
  if (QTest::currentTestFailed()) return;
  QCOMPARE(replies.at(oldPage).at(1).toStringList(), primed.mid(0, 1));
  if (wordInFolder) {
    // Only generation 2 marks the committed rebuild. The LIKE fallback would also find Supernova.
    const QDir dbDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    KartendTest::InspectorDb inspector(dbDir.filePath("media.db"), "test_navigation_fts");
    QVERIFY(inspector.isOpen());
    const auto indexReady = [&] {
      QSqlQuery q(inspector.db());
      return q.exec("SELECT value FROM meta WHERE key = 'items_fts_ready'") && q.next() &&
             q.value(0).toString() == QStringLiteral("2");
    };
    QTRY_VERIFY_WITH_TIMEOUT(indexReady(), 10000);
  }
  checkPage([&] { search(nav, scope, filter); }, folder, expected, filter, scope);
}

void TestNavigationSearchContextReload::cacheInputs() {
  QTemporaryDir media, child, moved;
  QVERIFY(media.isValid() && child.isValid() && moved.isValid());
  const QString path = media.filePath("Orbit.mp4");
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(file.write("clip"), 4);
  file.close();
  KartendTest::MainWindowFixture fixture([&] { seedCollection(media.path()); });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = qobject_cast<DatabaseManager *>(app->getDatabaseManager());
  auto *nav = app->getNavigationManager();
  QVERIFY(db && nav && app->getScrollManager());
  QTRY_COMPARE_WITH_TIMEOUT(app->getScrollManager()->getFilePaths(), QStringList{path}, 30000);
  auto sub = clips(child.path());
  sub.name = QStringLiteral("Child");
  sub.parentCollectionIndex = 0;
  sub.isSubcollection = true;
  const int index = win->m_collections.size();
  win->m_collections.append(sub);
  win->rebuildHierarchyCache();

  // Check just the synchronous dispatch of each keystroke. Hierarchy rebuilds
  // and reloads between keystrokes don't contribute to these counts.
  QSignalSpy counts(db, &DatabaseManager::requestFetchItemCount);
  QVERIFY(counts.isValid());
  const auto capture = [&](CollectionContext &result, const QString &filter,
                           SearchMode mode = SearchMode::CurrentCollection) {
    const auto start = counts.size();
    search(nav, mode, filter);
    QCOMPARE(counts.size(), start + 1);
    QCOMPARE(counts.at(start).at(2).toString(), filter);
    result = counts.at(start).at(0).value<CollectionContext>();
    QCOMPARE(result.currentIndex, 0);
    QCOMPARE(result.queryIncludeDescendants, mode == SearchMode::CurrentAndSubcollections);
    QCOMPARE(result.queryIncludeAllCollections, mode == SearchMode::AllCollections);
  };

  CollectionContext first, next;
  capture(first, "O", SearchMode::CurrentAndSubcollections);
  capture(next, "Or");
  QVERIFY(first.queryIncludeDescendants && !next.queryIncludeDescendants);
  QCOMPARE(first.precomputedDescendants, QList<int>{index});
  const auto oldUuid = CollectionUtils::computeCollectionUuid(sub.name, child.path());
  QCOMPARE(first.precomputedUuidToMediaDir.value(oldUuid), child.path());
  QVERIFY(first.precomputedDescendantUuids.isSharedWith(next.precomputedDescendantUuids));
  QVERIFY(first.precomputedUuidToMediaDir.isSharedWith(next.precomputedUuidToMediaDir));
  QVERIFY(first.precomputedUuidToArtworkDir.isSharedWith(next.precomputedUuidToArtworkDir));
  QVERIFY(
      first.precomputedUuidToCollectionIndex.isSharedWith(next.precomputedUuidToCollectionIndex));
  win->m_collections[index].mediaDirectory = moved.path();
  win->rebuildHierarchyCache();
  CollectionContext rebuilt;
  capture(rebuilt, "Orb", SearchMode::CurrentAndSubcollections);
  const auto newUuid = CollectionUtils::computeCollectionUuid(sub.name, moved.path());
  QCOMPARE(rebuilt.precomputedDescendants, first.precomputedDescendants);
  QVERIFY(!rebuilt.precomputedDescendantUuids.contains(oldUuid));
  QCOMPARE(rebuilt.precomputedUuidToMediaDir.value(newUuid), moved.path());
  QCOMPARE(rebuilt.precomputedUuidToCollectionIndex.value(newUuid, -1), index);

  win->m_collections[0].folderBrowsing.showHiddenFolders = true;
  CollectionContext hidden;
  capture(hidden, "Orbi");
  QVERIFY(!rebuilt.config.folderBrowsing.showHiddenFolders);
  QVERIFY(hidden.config.folderBrowsing.showHiddenFolders);

  // Both requests are sent before the GUI event loop can fire the reload timer.
  nav->safeReloadCollection(0);
  CollectionContext reloaded, descending;
  capture(reloaded, "Orbit", SearchMode::AllCollections);
  win->m_generalSettings.view.sortMode = SortMode::NameDescending;
  capture(descending, "Orbit");
  QVERIFY(!hidden.precomputedUuidToMediaDir.isSharedWith(reloaded.precomputedUuidToMediaDir));
  QVERIFY(reloaded.queryIncludeAllCollections && !descending.queryIncludeAllCollections);
  QCOMPARE(reloaded.sortMode, SortMode::NameAscending);
  QCOMPARE(descending.sortMode, SortMode::NameDescending);
}

int main(int argc, char **argv) {
  KartendTest::installMacHomeSandbox();
  QStandardPaths::setTestModeEnabled(true);
  // Pin the default settings path before the fixture's real-path snapshot, as in test_main.
  { QSettings pin(QStringLiteral("kartend"), QStringLiteral("ui-state")); }
  QApplication app(argc, argv);
  TestNavigationSearchContextReload test;
  return QTest::qExec(&test, argc, argv);
}

#include "test_navigationsearchcontextreload.moc"
