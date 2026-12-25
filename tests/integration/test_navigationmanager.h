/**
 * @file test_navigationmanager.h
 * @brief: integration tests for NavigationManager's
 *        signal-driven coordination surface.
 *
 * Covers the slots that cannot be exercised in pure unit tests because
 * NavigationManager directly includes ui_mainwindow.h and references the
 * full MainWindow widget graph: onCollectionSelected, onSubcollectionEntered,
 * and the DatabaseManager error forwarding via onMediaLibraryError. The
 * helper logic (NavigationStackManager, navigationhelpers) is already
 * covered by tests/test_navigationstackmanager and tests/test_navigationhelpers.
 */

#ifndef KARTEND_TESTS_TEST_NAVIGATIONMANAGER_H
#define KARTEND_TESTS_TEST_NAVIGATIONMANAGER_H

#include <QObject>

class TestNavigationManager : public QObject {
  Q_OBJECT

private slots:
  void testOnCollectionSelectedClearsNavigationStack();
  void testOnSubcollectionEnteredIgnoresOutOfRangeIndex();
  void testOnSubcollectionEnteredUnwindsPushOnNavigationFailure();
  void testOnSubcollectionEnteredSkipsPushWhenNoCurrentCollection();
  void testOnMediaLibraryErrorRendersErrorWidget();
  void testOnItemsLoadedShowsAndHidesCollectionEmptyState();
  void testUnsolicitedRangeBeforeRebuild();
  void testRangeOwnership_data();
  void testRangeOwnership();
  void testBackgroundCountSuperseded_data();
  void testBackgroundCountSuperseded();
  void testFolderOnlyStaleCount_data();
  void testFolderOnlyStaleCount();

  // Root/Home view routing (Kartend-ood0m): loadRootView's synchronous state
  // transition and goBackToCollections' three dispatch branches (root-view
  // no-op, home-view escape, stack pop).
  void testLoadRootViewEntersRootState();
  void testLoadRootViewHonorsCustomHomeLabel();
  void testLoadRootViewWithNoCollectionsShowsEmptyState();
  void testHomeSearch_data();
  void testHomeSearch();
  void testInvalidSearchContext_data();
  void testInvalidSearchContext();
  void testGoBackIsNoOpInRootView();
  void testGoBackEscapesToHomeViewForRootCollection();
  void testGoBackPopsNavigationStack();

  // Stack invalidation on collection edits: raw indices in the stack can't
  // survive removal/reorder, so collectionsModified drops the history and a
  // pop whose target fails validation reroutes to the fallback.
  void testCollectionsModifiedClearsNavigationStack();
  void testGoBackFallsBackWhenPoppedTargetIsInvalid();

  // Virtual-folder navigation (Kartend-ood0m): the currentSubfolder state
  // machine driven by onVirtualFolderEntered / goBackFromVirtualFolder /
  // onBreadcrumbLinkClicked.
  void testVirtualFolderNavigationUpdatesSubfolderPath();
  void testVirtualFolderEnterIgnoredWithoutCurrentCollection();
  void testBreadcrumbLinksDriveSubfolderNavigation();
  // Kartend-ic4h6
  void testBoundaryPersistWritesSessionStoreForRestore();

  // Kartend-1fhgz: forceRescanCollection's one-shot cacheInvalidated wait
  // must ignore OTHER collections' invalidations (routine background noise
  // since Kartend-xkdxn) and fire only on its own uuid's echo.
  void testForceRescanWaitsForItsOwnCacheInvalidation();
  void testWatchedRescanKeepsUsage();
  void testWatchedRescanAtHome();
  void testOverlappingOffscreenRescans();
  void testRescanAfterCollectionEdits();
  void testOffscreenRescanSettlement_data();
  void testOffscreenRescanSettlement();
  void testRescanViewScope_data();
  void testRescanViewScope();
  void testRescanAfterClearedSearch_data();
  void testRescanAfterClearedSearch();
  void testManualRescan_data();
  void testManualRescan();

  // Kartend-rxaru: the start-up load (cached-viewport fast path) must hand the
  // session's remembered selection to the restore, not the viewport's first
  // visible index. Registered on its own as startup_selection_restore_session.
  void testStartupLoadSchedulesSavedSelectionRestore();
  void startupSelectionByHierarchy_data();
  void startupSelectionByHierarchy();
  // Kartend-rxaru follow-up: the same start-up on the real on-disk database,
  // checked after the background count reply has landed and the restore has
  // finished. Registered on its own as startup_selection_restore_after_count.
  void testStartupSelectionRestoredAfterCountReply();
  void testStartupSelectionDisabledSelectsFirstItem();
  void testStartupSelectionOutOfRangeSelectsValidItem();
  void testSelectionWhenSecondCountShrinks();
  void testStartupSelectionDisabledOnFolderTiles();
  void testLauncherSyncKeepsImportedItemsInParentGrid();
  void launcherImportedAfterStartup();

private:
  enum class StartupCase { Saved, Disabled, Shrunk, SecondCount };
  void checkStartupSelection(StartupCase scenario);
};

#endif // KARTEND_TESTS_TEST_NAVIGATIONMANAGER_H
