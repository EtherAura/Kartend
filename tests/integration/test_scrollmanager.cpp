#include "test_scrollmanager.h"

#include "applicationmanager.h"
#include "artworkutils.h"
#include "collection/collectioncontext.h"
#include "filtermanager.h"
#include "itemwidget.h"
#include "mainwindow.h"
#include "mainwindowfixture.h"
#include "mocks/mockdatabasemanager.h"
#include "mocks/mockedmainwindowfixture.h"
#include "scrollmanager.h"

#include <QFile>
#include <QHBoxLayout>
#include <QPixmap>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

void TestScrollManager::getTotalItems_isZeroOnFreshFixture() {
  KartendTest::MockedMainWindowFixture fixture;
  // Sanity check: confirm the factory hooks actually substituted the mock.
  // Without this, a regression that broke the factory plumbing would leave
  // tests silently exercising the real SQLite-backed DatabaseManager.
  QVERIFY(qobject_cast<KartendTest::MockDatabaseManager *>(
      fixture.window()->getApplicationManager()->getDatabaseManager()));
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);
  // No collections have been loaded into the fixture's MainWindow, so
  // setupVirtualScrolling has never been called and the data model is
  // empty. getTotalItems must reflect that.
  QCOMPARE(sm->getTotalItems(), 0);
}

void TestScrollManager::getCurrentGridWidth_returnsPositive() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);
  // Even without a collection loaded, getCurrentGridWidth falls back to
  // the default constant. Asserting >0 catches a regression where the
  // fallback path returns 0 (which would break layout math downstream).
  QVERIFY2(sm->getCurrentGridWidth() > 0, "getCurrentGridWidth must return a positive default");
}

void TestScrollManager::sidebarShrinkingActive_roundTripsThroughSetter() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  const bool initial = sm->sidebarShrinkingActive();
  sm->setSidebarShrinkingActive(!initial);
  QCOMPARE(sm->sidebarShrinkingActive(), !initial);
  sm->setSidebarShrinkingActive(initial);
  QCOMPARE(sm->sidebarShrinkingActive(), initial);
}

void TestScrollManager::hasPendingSelectionRestoreByPath_isFalseInitially() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);
  QVERIFY(!sm->hasPendingSelectionRestoreByPath());
}

void TestScrollManager::hasPendingSelectionRestoreByPath_flipsAfterSet() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  sm->setPendingSelectionRestoreByPath(QStringLiteral("/some/path/file.bin"));
  QVERIFY(sm->hasPendingSelectionRestoreByPath());
  // Setting empty path clears the pending restore — guards against the
  // sort-change handler leaving stale restore state after the user
  // navigates elsewhere.
  sm->setPendingSelectionRestoreByPath(QString());
  QVERIFY(!sm->hasPendingSelectionRestoreByPath());
}

void TestScrollManager::hasPreSearchState_isFalseBeforeSave() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);
  // savePreSearchState must be called explicitly before hasPreSearchState
  // returns true; the fresh fixture has never entered search mode.
  QVERIFY(!sm->hasPreSearchState());
}

void TestScrollManager::filterChange_clearOnEmptyStateIsSafe() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);
  // clearFilter() on a manager that never applied a filter must be a
  // safe no-op. Without this guarantee, search-bar focus/blur cycles in
  // the empty-state widget could crash on first launch.
  sm->clearFilter();
  // Same for applyFilter with empty text.
  sm->applyFilter(QString());
  QCOMPARE(sm->getTotalItems(), 0);
}

void TestScrollManager::visualIndexForPathRestore_mapsThroughActiveFilter() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  // Three preloaded media items, no subcollections / virtual folders — the
  // store's actual-index space is [Alpha 0, Beta 1, Gamma 2].
  CollectionContext context;
  context.filePaths =
      QStringList{QStringLiteral("/items/Alpha.bin"), QStringLiteral("/items/Beta.bin"),
                  QStringLiteral("/items/Gamma.bin")};
  context.fileNames.insert(context.filePaths.at(0), QStringLiteral("Alpha"));
  context.fileNames.insert(context.filePaths.at(1), QStringLiteral("Beta"));
  context.fileNames.insert(context.filePaths.at(2), QStringLiteral("Gamma"));
  sm->setupVirtualScrolling(context.filePaths.size(), context);
  QCOMPARE(sm->getTotalItems(), 3);

  // In-memory filter keeps only Gamma: filtered visual slot 0 → actual 2.
  sm->applyFilter(QStringLiteral("gamma"));
  QCOMPARE(sm->getTotalItems(), 1);

  QSignalSpy spy(sm, &ScrollManager::selectItemByIndex);

  // The DB answers with Gamma's media-only position (2). The restore must
  // emit the FILTERED visual index 0 — emitting the store-space 2 would
  // select a tile that does not exist in the filtered view.
  sm->setPendingSelectionRestoreByPath(context.filePaths.at(2));
  sm->onVisualIndexForPathLoaded(2, context.filePaths.at(2));
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 0);

  // Beta is filtered out: the restore must be skipped, not land on a wrong
  // tile.
  sm->setPendingSelectionRestoreByPath(context.filePaths.at(1));
  sm->onVisualIndexForPathLoaded(1, context.filePaths.at(1));
  QCOMPARE(spy.count(), 1);
}

void TestScrollManager::filterChange_clearKeepsHideMissingArtworkBaselineCount() {
  // Drop the temp directory's cached listing on every exit path so later
  // tests don't see stale entries for a deleted path.
  const auto cacheCleanup = qScopeGuard([] { ArtworkUtils::DirectoryCache::instance().clear(); });

  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  for (const QString &name : {QStringLiteral("Alpha.png"), QStringLiteral("Gamma.png")}) {
    QFile art(artDir.filePath(name));
    QVERIFY(art.open(QIODevice::WriteOnly));
    art.write("x");
    art.close();
  }
  // Warm the full lookup cascade so the artless verdict for Beta is
  // authoritative instead of failing open.
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));

  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  CollectionContext context;
  context.config.hideMissingArtwork = true;
  context.config.artworkDirectory = artDir.path();
  context.filePaths =
      QStringList{QStringLiteral("/items/Alpha.bin"), QStringLiteral("/items/Beta.bin"),
                  QStringLiteral("/items/Gamma.bin")};
  context.fileNames.insert(context.filePaths.at(0), QStringLiteral("Alpha"));
  context.fileNames.insert(context.filePaths.at(1), QStringLiteral("Beta"));
  context.fileNames.insert(context.filePaths.at(2), QStringLiteral("Gamma"));
  sm->setupVirtualScrolling(context.filePaths.size(), context);
  // Beta has no artwork, so the artwork-only baseline hides it.
  QCOMPARE(sm->getTotalItems(), 2);

  // Clearing a search returns to the artwork-only baseline, not to the full
  // store count (Kartend-v3ecx).
  sm->applyFilter(QStringLiteral("a"));
  sm->clearFilter();
  QVERIFY(sm->filterManager()->isFiltered());
  QCOMPARE(sm->getTotalItems(), sm->filterManager()->filteredCount());
  QCOMPARE(sm->getTotalItems(), 2);
}

namespace {

/// Builds a preloaded context of @p count media items named "Item NNN"
/// (no subcollections / virtual folders), mirroring the shape the DB load
/// path hands to setupVirtualScrolling for an already-fetched collection.
CollectionContext makePopulatedContext(int count) {
  CollectionContext context;
  for (int i = 0; i < count; ++i) {
    const QString path = QStringLiteral("/items/Item %1.bin").arg(i, 3, 10, QLatin1Char('0'));
    context.filePaths.append(path);
    context.fileNames.insert(path, QStringLiteral("Item %1").arg(i, 3, 10, QLatin1Char('0')));
  }
  return context;
}

} // namespace

void TestScrollManager::setupVirtualScrolling_populatedItemsProduceScrollableLayout() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  constexpr int kItemCount = 120;
  const CollectionContext context = makePopulatedContext(kItemCount);
  sm->setupVirtualScrolling(kItemCount, context);
  QCOMPARE(sm->getTotalItems(), kItemCount);

  // The computed geometry must be internally consistent: rows follow from
  // the configured items-per-row, and the container height covers them.
  const GridMetrics &metrics = sm->getMetrics();
  QCOMPARE(metrics.itemsPerRow, sm->getCurrentGridWidth());
  QVERIFY(metrics.itemsPerRow > 0);
  const int expectedRows = (kItemCount + metrics.itemsPerRow - 1) / metrics.itemsPerRow;
  QCOMPARE(metrics.totalRows, expectedRows);
  QVERIFY(metrics.itemHeight > 0);
  QVERIFY2(metrics.totalHeight >= metrics.totalRows * metrics.itemHeight,
           "container height must cover every computed row");

  // 30 default-height rows tower over any viewport this fixture can have:
  // the scrollbar prediction (which drives MainWindow's scrollbar-policy
  // routing) must say a vertical scrollbar is coming.
  QVERIFY(sm->willNeedVerticalScrollbar());
}

void TestScrollManager::sidebarWidthRelayout_preservesVisibleArtwork() {
  KartendTest::MainWindowFixture fixture;
  auto *window = fixture.window();
  auto *scroll = window->getAppContext().scrollManager();
  QVERIFY(scroll);

  auto *area = window->findChild<QScrollArea *>(QStringLiteral("itemScrollArea"));
  auto *pane = window->findChild<QWidget *>(QStringLiteral("detailsPaneWidget"));
  auto *layout = window->findChild<QHBoxLayout *>(QStringLiteral("m_mainHorizontalLayout"));
  auto *pages = window->findChild<QStackedWidget *>(QStringLiteral("stackedWidget"));
  auto *itemsPage = window->findChild<QWidget *>(QStringLiteral("itemsPage"));
  QVERIFY(area && pane && layout && pages && itemsPage);
  pages->setCurrentWidget(itemsPage);
  // Dock the pane next to the grid so changing its width resizes the viewport.
  QVERIFY(pane->parent() == layout->parentWidget());
  if (layout->indexOf(pane) == -1) {
    layout->addWidget(pane);
  }
  pane->setFixedWidth(300);
  pane->show();
  window->resize(1200, 800);
  window->show();
  layout->activate();

  constexpr int kItemCount = 120;
  CollectionContext context = makePopulatedContext(kItemCount);
  context.config.viewType = ViewType::Grid;
  scroll->setupVirtualScrolling(kItemCount, context);
  scroll->handleLayoutChange(); // Complete the initial structural layout.

  const GridMetrics before = scroll->getMetrics();
  auto *viewport = area->viewport();
  QCOMPARE(scroll->getCurrentGridWidth(), before.itemsPerRow);
  QVERIFY(before.totalWidth <= viewport->width());
  const auto intersectsViewport = [viewport](ItemWidget *tile) {
    return tile && tile->isVisibleTo(viewport) && viewport->isAncestorOf(tile) &&
           viewport->rect().intersects(QRect(tile->mapTo(viewport, QPoint()), tile->size()));
  };
  auto *tile = scroll->getActiveWidgets().value(0);
  QVERIFY(intersectsViewport(tile));
  const QString mediaPath = context.filePaths.first();
  QCOMPARE(tile->getFilePath(), mediaPath);
  QVERIFY(!tile->hasStoredArtwork());
  QPixmap cover(32, 48);
  cover.fill(Qt::red);
  QVERIFY(!cover.isNull());
  tile->setArtworkPixmap(cover);
  QVERIFY(tile->hasStoredArtwork());

  const QSize viewportBefore = viewport->size();
  pane->setFixedWidth(pane->width() + 24);
  layout->activate();
  QVERIFY(viewport->width() < viewportBefore.width());
  QCOMPARE(viewport->height(), viewportBefore.height());
  scroll->handleLayoutChange();

  const GridMetrics &after = scroll->getMetrics();
  QCOMPARE(after.itemsPerRow, before.itemsPerRow);
  QCOMPARE(after.totalRows, before.totalRows);
  QCOMPARE(after.itemWidth, before.itemWidth);
  QCOMPARE(after.itemHeight, before.itemHeight);
  tile = scroll->getActiveWidgets().value(0);
  QVERIFY(intersectsViewport(tile));
  QCOMPARE(tile->getFilePath(), mediaPath);
  // The pool can return the same widget after clearing its cover. Check the
  // stored artwork before the event loop can deliver any deferred reload.
  QVERIFY(tile->hasStoredArtwork());
}

void TestScrollManager::applyFilter_shrinksLayoutExtentAndClearRestoresIt() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  constexpr int kItemCount = 120;
  sm->setupVirtualScrolling(kItemCount, makePopulatedContext(kItemCount));
  const int unfilteredHeight = sm->getMetrics().totalHeight;
  const int unfilteredRows = sm->getMetrics().totalRows;
  QVERIFY(unfilteredRows > 1);

  // One match ("Item 007") → a single row whose container is strictly
  // shorter than the unfiltered grid. applyFilter recalculates the metrics
  // in place, so the layout must shrink immediately, not on the next
  // collection switch.
  sm->applyFilter(QStringLiteral("Item 007"));
  QCOMPARE(sm->getTotalItems(), 1);
  QCOMPARE(sm->getMetrics().totalRows, 1);
  QVERIFY2(sm->getMetrics().totalHeight < unfilteredHeight,
           "filtered container must be shorter than the unfiltered grid");

  // Clearing the filter restores the full extent (same row count and
  // container height as before the search).
  sm->clearFilter();
  QCOMPARE(sm->getTotalItems(), kItemCount);
  QCOMPARE(sm->getMetrics().totalRows, unfilteredRows);
  QCOMPARE(sm->getMetrics().totalHeight, unfilteredHeight);
}

void TestScrollManager::getFilePaths_isEmptyOnFreshFixture() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);
  QVERIFY(sm->getFilePaths().isEmpty());
}

void TestScrollManager::willNeedVerticalScrollbar_returnsBoolWithoutCrash() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);
  // With zero items the scrollbar shouldn't be needed; this also exercises
  // the metrics path that callers (MainWindow resize / scrollbar policy
  // routing) hit on every layout event.
  const bool needed = sm->willNeedVerticalScrollbar();
  QVERIFY(!needed);
}

void TestScrollManager::gridLayoutChanged_appliesToActiveCollection() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  const int baseline = sm->getCurrentGridWidth();
  QVERIFY(baseline > 0);
  // Emit the per-cluster signal for the active collection (currentIndex
  // defaults to -1 in the empty fixture; the slot's guard reads
  // m_context.currentIndex). Use -1 so the slot treats the diff as
  // matching the (uninitialized) active context.
  GridLayoutPreferences newGrid;
  newGrid.gridWidth = baseline + 3;
  sm->onGridLayoutChanged(-1, newGrid);
  // updateGridWidth ran → calculateMetrics picks up the new value via
  // m_context.config.gridLayout.gridWidth, which getCurrentGridWidth
  // reads. So the gating worked: the alternate-save path applied.
  QCOMPARE(sm->getCurrentGridWidth(), baseline + 3);
}

void TestScrollManager::gridLayoutChanged_ignoresNonActiveCollection() {
  KartendTest::MockedMainWindowFixture fixture;
  ScrollManager *sm = fixture.window()->getApplicationManager()->getScrollManager();
  QVERIFY(sm);

  const int baseline = sm->getCurrentGridWidth();
  GridLayoutPreferences otherGrid;
  otherGrid.gridWidth = baseline + 5;
  // Signal targets collectionIndex=42 — definitely not the active one
  // (currentIndex == -1 in the empty fixture). The guard must drop the
  // diff so the active layout stays put.
  sm->onGridLayoutChanged(42, otherGrid);
  QCOMPARE(sm->getCurrentGridWidth(), baseline);
}
