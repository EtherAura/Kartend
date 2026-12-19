// Signal/slot wiring for MainWindow's owned managers.
//
// This file is the single source of truth for how managers communicate at
// runtime. Connections are organized as a flat table per sender — every
// QObject::connect() call uses a member-function pointer (no inline lambdas)
// so the manager graph can be read top-to-bottom and grep'd mechanically.
//
// Convention: high-frequency signals (DatabaseManager::itemsLoaded /
// itemsRangeLoaded, ScrollManager scroll/sort/filter signals, ArtworkManager
// TimerUtils::Coordinator viewport/layout signals) use Qt::UniqueConnection
// so that if a `connect*Manager()` ever runs a second time (dynamic
// reconfiguration, test re-init), the duplicate connection is silently
// skipped instead of firing the slot twice per emit. New connects to these
// senders should follow the same pattern. UniqueConnection can't dedup
// lambda or non-UniqueConnection edges, so each connect*Manager() table is
// additionally guarded by a one-bool early return — a second invocation is
// a no-op rather than a double-wire.
//
// Ordering: when one signal has several receivers, Qt invokes them in
// connect order — i.e. line order in the connect*() tables below — so
// receiver order in this file is a behavioural contract, not formatting.
// DatabaseManager::itemsLoaded is the edge that leans on it. Its three
// receivers run (1) NavigationManager::onItemsLoaded (rebuilds the item
// grid), (2) MainWindow::refreshItemStateFlagsRegistry (dispatches the
// async badge-flags fetch), (3) DbEventsController::
// refreshFilterToolbarOnItemsLoaded (rebuilds the filter popup).
// Receivers (2) and (3) share a precondition: by the time itemsLoaded
// fires, MainWindow::m_currentCollectionIndex already points at the
// collection whose items just loaded — NavigationManager updates that
// index through a raw pointer (no Qt signal) before it dispatches the
// load, which makes itemsLoaded the earliest reliable post-switch hook
// (see the comment in DbEventsController::refreshFilterToolbarOnItemsLoaded).
// Wire new itemsLoaded receivers after NavigationManager's, and don't
// reorder the existing three without re-checking those assumptions.
//
// The slot handlers that those connections target live in companion TUs
// extracted by responsibility:
//
//   * dbeventscontroller.{h,cpp}  — DatabaseManager scan/count handlers
//                                    (releaseStartupOverlaySuppressionIfIdle,
//                                    refreshTitleCountsIfActive, onScan*,
//                                    onCollectionScanCompleted*,
//                                    refreshCollectionSummaryOnScanCompleted,
//                                    refreshFilterToolbarOnItemsLoaded)
//   * scrolleventscontroller.{h,cpp} — ScrollManager view-mode / column-resize /
//                                    CoverFlow event handlers
//                                    (onSortModeChangeRequested,
//                                    onSelectItemByIndex,
//                                    onCoverFlow*, onArtworkPreviewVisibilityChanged,
//                                    onList*ColumnWidthChanged).
//                                    Extracted from MainWindow per Kartend-hzef.
//   * mainwindow_scraper.cpp      — IMainWindow scraper / DAT-audit forwarders
//                                    (openScraperDialog,
//                                    promptResumePendingScrapeIfAny,
//                                    openDatAuditDialog…). Implementation lives
//                                    in scrapercontroller.{h,cpp} /
//                                    datauditcontroller.{h,cpp}. The marquee
//                                    shims (applyMarqueeSettings,
//                                    updateMarqueeArtwork) live in
//                                    mainwindow.cpp's grab-bag.
//
// This TU keeps:
//   - the connect*() tables (the flat manager graph)
//   - the small artwork / sidebar / selection-driven slot handlers that
//     are too small to justify their own file and naturally read alongside
//     their wiring
//   - updateScrollManagerSidebarShrinking + refreshFilterToolbar +
//     connectFilterToolbar — the wiring-adjacent setup helpers that
//     existing call sites still expect to find in this TU.
//
// Manager graph (sender → receiver edges):
//
//   DatabaseManager → NavigationManager
//     itemsLoaded               → onItemsLoaded
//     itemCountLoadedWithToken  → onItemCountLoaded
//     collectionScanCompleted   → onBackgroundCollectionScanCompleted
//     itemsRangeLoaded          → onItemsRangeLoaded
//     errorOccurred             → onMediaLibraryError
//   DatabaseManager → ScrollManager
//     visualIndexForPathLoaded  → onVisualIndexForPathLoaded
//   DatabaseManager → MainWindow (item-state badge registry — handlers in this TU)
//     itemsLoaded               → refreshItemStateFlagsRegistry
//     itemStateFlagsLoaded      → onItemStateFlagsLoaded
//   DatabaseManager → MainWindow (UI/title/overlay state — handlers in dbeventscontroller.cpp)
//     itemCountLoaded           → releaseStartupOverlaySuppressionIfIdle
//     cachedCountsUpdated       → refreshTitleCountsIfActive
//     itemsLoaded               → refreshFilterToolbarOnItemsLoaded
//     scanProgress              → onScanProgress
//     scanStarting              → onScanStarting
//     collectionScanCompleted   → onCollectionScanCompleted
//     scanItemsProgress         → onScanItemsProgress
//   DatabaseManager → DetailsPaneManager (collection summary refresh)
//     collectionScanCompleted   → refreshCollectionSummaryOnScanCompleted
//     cachedCountsUpdated       → refreshCollectionSummary
//
//   NavigationManager → MainWindow
//     mediaLibraryErrorRaised   → onMediaLibraryErrorRaised
//
//   SettingsManager → MainWindow / DetailsPaneManager
//     collectionsModified       → rebuildHierarchyCache
//     collectionsModified       → refreshCollectionSummary
//     collectionsModified       → refreshCollectionWarningBadge
//     launcherProfileChanged    → refreshCollectionWarningBadge
//
//   ScrollManager → NavigationManager
//     subcollectionEntered      → onSubcollectionEntered
//     virtualFolderEntered      → onVirtualFolderEntered
//     requestItemsRange         → fetchItemsRange
//   ScrollManager → InteractionManager
//     artworkPreviewLaunchRequested → onArtworkPreviewLaunchRequested
//   ScrollManager → ScrollEventsController (Kartend-hzef extraction)
//     sortModeChangeRequested   → onSortModeChangeRequested
//     selectItemByIndex         → onSelectItemByIndex
//     coverFlowActiveChanged    → onCoverFlowActiveChanged
//     artworkPreviewVisibilityChanged → onArtworkPreviewVisibilityChanged
//     coverFlowItemActivated    → onCoverFlowItemActivated
//     listColumnWidthChanged    → onListColumnWidthChanged
//     listArtworkColumnWidthChanged → onListArtworkColumnWidthChanged
//   ScrollManager → MainWindow
//     filterChanged             → onScrollFilterChanged
//
//   ArtworkManager::TimerCoordinator → MainWindow
//     viewportUpdateRequested   → onArtworkViewportUpdateRequested
//     layoutUpdateRequested     → onArtworkLayoutUpdateRequested
//
//   InteractionManager → MainWindow
//     selectionChanged          → onInteractionSelectionChanged
//
//   DetailsPaneManager → MainWindow
//     sidebarVisibilityChanged  → onSidebarVisibilityChanged
//     sidebarLayoutChanged      → onSidebarLayoutChanged
//
//   ToolbarController → InteractionManager
//     searchModeAction.triggered → toggleSearchMode
//
//   QScrollBar (item area V/H) → NavigationManager
//     valueChanged              → onViewportChanged
//
// =====================================================================
// Organizational contract (watch item — Kartend-dkgr).
// =====================================================================
//
// 1. **Emitter-keyed**, not receiver-keyed. Each connect*() function below
//    groups every outgoing connection from one sender. Adding a new edge
//    means locating the sender's block, not the receiver's. The manager
//    graph above mirrors this grouping so the file and the doc stay in
//    sync mechanically.
//
// 2. **Member-function-pointer slots only.** No inline lambdas in this TU.
//    Every connect() resolves to a named MainWindow::on*() / refresh*() /
//    apply*() member so the manager graph above stays grep'able and so
//    new edges can't smuggle behaviour into the wiring file.
//
// 3. **Slot bodies live elsewhere when they outgrow one screen.** The
//    extracted Controllers (DbEventsController, ScrollEventsController per
//    Kartend-hzef, ScraperController) own the larger
//    responsibility-segmented handlers; the small
//    wiring-adjacent slots that read naturally next to their connect()
//    stay here. When a new slot would push this TU's inline-handler
//    section over ~150 LOC, extract a sibling TU keyed by its emitter
//    (e.g. mainwindow_artworkevents.cpp) or — preferred for new work —
//    a sibling Controller class under src/core/.
//
// 4. **Growth ceiling: ~800 LOC.** Above that, split the connect() tables
//    by emitter family:
//       * mainwindow_wiring_data.cpp  — DatabaseManager, CacheManager,
//         SessionManager, SettingsManager, PlaylistManager, KartManager,
//         DetailPageManager emissions
//       * mainwindow_wiring_input.cpp — NavigationManager, ScrollManager,
//         InteractionManager, ArtworkManager::TimerCoordinator,
//         DetailsPaneManager, ToolbarController emissions
//    Keep the manager-graph doc in this preamble even after the split so
//    there's still one place to read the full edge list.

#include <QAction>
#include <QApplication>
#include <QScrollBar>
#include <QStatusBar>
#include <QTimer>

#include "applicationmanager.h"
#include "artworkmanager.h"
#include "attractmanager.h"
#include "collection/collectionconfig.h"
#include "collection/enumstringhelpers.h"
#include "collection/typehelpers.h"
#include "databasemanager.h"
#include "datauditcontroller.h"
#include "dbeventscontroller.h"
#include "detailspanemanager.h"
#include "errorpresentation.h"
#include "errorutils.h"
#include "gridwidthdebouncer.h"
#include "interactionmanager.h"
#include "itemwidget.h"
#include "launcherimportcontroller.h"
#include "librarytoolscontroller.h"
#include "mainwindow.h"
#include "marqueecontroller.h"
#include "navigationmanager.h"
#include "pathutils.h"
#include "scrapercontroller.h"
#include "scrolleventscontroller.h"
#include "scrollmanager.h"
#include "settingsmanager.h"
#include "settingsutils.h"
#include "timerutils.h"
#include "toolbarcontroller.h"
#include "ui_mainwindow.h"
#include "uiconstants/detailspaneconstants.h"

// =====================================================================
// Small slot handlers that live alongside their connect()s — too small
// to justify their own TU. Larger responsibility-segmented handlers live
// in extracted Controllers under src/core/ (DbEventsController,
// ScrollEventsController, ScraperController).
// =====================================================================

void MainWindow::onArtworkViewportUpdateRequested() {
  if (!QApplication::closingDown() && m_appManager->getArtworkManager()) {
    m_appManager->getArtworkManager()->updateViewportArtwork();
  }
}

void MainWindow::onArtworkLayoutUpdateRequested() {
  if (!QApplication::closingDown() && m_appManager->getScrollManager()) {
    m_appManager->getScrollManager()->handleLayoutChange();
  }
}

void MainWindow::onMediaLibraryErrorRaised(const ErrorUtils::ErrorContext &error) {
  ErrorPresentation::showError(window(), error);
}

void MainWindow::refreshCollectionWarningBadge() {
  if (m_toolbarController) {
    m_toolbarController->refreshCollectionWarningBadge();
  }
}

void MainWindow::onScrollFilterChanged(int visible, int total) {
  if (!QApplication::closingDown()) {
    updateWindowTitleWithFilter(visible, total);
  }
}

void MainWindow::onInteractionSelectionChanged(int /*index*/) {
  // Refresh the top-bar "pos / total" label on selection and collection-size
  // transitions. The filterChanged connection already calls
  // updateItemPositionLabel via updateWindowTitleWithFilter; this also updates
  // on direct selection moves.
  if (!QApplication::closingDown()) {
    updateItemPositionLabel();
    // Push the new selection's artwork to the marquee through the controller's
    // debounced refresh so a wheel/arrow storm coalesces into a single
    // trailing-edge update.
    if (m_marqueeController) {
      m_marqueeController->requestArtworkRefresh();
    }
  }
}

namespace {
void refreshSelectedItemMetadata(ApplicationManager &app) {
  auto *scroll = app.getScrollManager();
  auto *interaction = app.getInteractionManager();
  auto *pane = app.getDetailsPaneManager();
  if (!scroll || !interaction || !pane) {
    return;
  }
  const int selected = interaction->currentSelectedIndex();
  if (selected < 0 || selected >= scroll->getTotalItems()) {
    return;
  }
  // Folder tiles have no file path. Resolve the visible child even before
  // its widget exists, without displacing a newer item on a delayed layout.
  const int child = scroll->subcollectionIndexFromActual(scroll->getFilteredIndex(selected));
  if (child >= 0) {
    if (!pane->hasPendingOrDisplayedItem()) {
      pane->showSubcollectionSummary(child);
    }
    return;
  }
  auto *widget = scroll->getActiveWidgets().value(selected, nullptr);
  if (widget && !widget->isSubcollection() && !widget->getFilePath().isEmpty()) {
    pane->updateSidebarMetadata(widget);
  }
}
} // namespace

void MainWindow::onSidebarVisibilityChanged(bool visible) {
  if (visible) {
    refreshSelectedItemMetadata(*m_appManager);
  }
  // Push the "sidebar hidden AND would shrink" predicate into ScrollManager so
  // the upcoming metrics recompute picks the right gridWidth /
  // horizontalGridHeight pair. Overlay mode never shrinks (the sidebar
  // floats), so it stays on the primary values.
  updateScrollManagerSidebarShrinking();
  // Delay metrics recalculation to allow sidebar animation to complete before
  // recalculating grid layout dimensions.
  QTimer::singleShot(UIConstants::DetailsPane::METRICS_RECALC_DELAY_MS, this, [this]() {
    if (m_appManager->getScrollManager()) {
      m_appManager->getScrollManager()->recalculateContainerMetrics();
    }
  });
}

void MainWindow::onSidebarLayoutChanged() {
  if (m_appManager->getScrollManager()) {
    m_appManager->getScrollManager()->recalculateContainerMetrics();
  }
  if (auto *pane = m_appManager->getDetailsPaneManager(); pane && pane->isSidebarVisible()) {
    refreshSelectedItemMetadata(*m_appManager);
  }
}

// =====================================================================
// Connection tables — every connect is a one-liner using member-function
// pointers. Read top-to-bottom for the manager graph.
// =====================================================================

void MainWindow::connectDatabaseManager() {
  // One-shot wiring (called once from setup). Several edges below lack
  // Qt::UniqueConnection and would double-fire on a second run: two scan
  // overlays, two rebuildHierarchyCache, two error dialogs. Make the function
  // idempotent rather than sprinkle UniqueConnection on every low-frequency
  // connect (Kartend-x8spn).
  if (m_databaseManagerConnected) {
    return;
  }
  m_databaseManagerConnected = true;

  auto *db = m_appManager->getDatabaseManager();
  auto *nav = m_appManager->getNavigationManager();
  auto *scroll = m_appManager->getScrollManager();
  auto *settings = m_appManager->getSettingsManager();
  auto *details = m_appManager->getDetailsPaneManager();

  // DatabaseManager → NavigationManager
  QObject::connect(db, &DatabaseManager::itemsLoaded, nav, &NavigationManager::onItemsLoaded,
                   Qt::UniqueConnection);
  // Kartend-elte: refresh the per-item state-flag registry whenever a
  // collection's items reload so the badges paint without a per-tile DB
  // hop. The slot dispatches the flags query to the query worker
  // (Kartend-h7xnr.6); the result lands on itemStateFlagsLoaded below.
  // Slot bodies live in refreshItemStateFlagsRegistry() /
  // onItemStateFlagsLoaded() so this TU stays lambda-free per the
  // file-header convention.
  QObject::connect(db, &DatabaseManager::itemsLoaded, this,
                   &MainWindow::refreshItemStateFlagsRegistry, Qt::UniqueConnection);
  QObject::connect(db, &DatabaseManager::itemStateFlagsLoaded, this,
                   &MainWindow::onItemStateFlagsLoaded, Qt::UniqueConnection);
  QObject::connect(db, &DatabaseManager::itemCountLoadedWithToken, nav,
                   &NavigationManager::onItemCountLoaded, Qt::UniqueConnection);
  QObject::connect(db, &DatabaseManager::collectionScanCompleted, nav,
                   &NavigationManager::onBackgroundCollectionScanCompleted, Qt::UniqueConnection);
  QObject::connect(db, &DatabaseManager::itemsRangeLoaded, nav,
                   &NavigationManager::onItemsRangeLoaded, Qt::UniqueConnection);
  QObject::connect(db, &DatabaseManager::errorOccurred, nav,
                   &NavigationManager::onMediaLibraryError);
  // NavigationManager raises media-library errors as a signal; MainWindow owns
  // the ErrorDialog so the input layer stays free of UI-chrome includes.
  QObject::connect(nav, &NavigationManager::mediaLibraryErrorRaised, this,
                   &MainWindow::onMediaLibraryErrorRaised);

  // DatabaseManager → ScrollManager
  QObject::connect(db, &DatabaseManager::visualIndexForPathLoaded, scroll,
                   &ScrollManager::onVisualIndexForPathLoaded);

  // DatabaseManager → DbEventsController (extracted from MainWindow,
  // Kartend-hzef step 2). Context is wired here because every manager and
  // callback the controller reads back is already resolved above.
  DbEventsControllerContext dec;
  dec.getLoadingOverlay = [this]() { return m_loadingOverlay; };
  dec.getNavigationManager = [this]() { return m_appManager->getNavigationManager(); };
  dec.getDetailsPaneManager = [this]() { return m_appManager->getDetailsPaneManager(); };
  dec.getCurrentCollectionIndex = [this]() { return m_currentCollectionIndex; };
  dec.getCollections = [this]() -> const QList<CollectionConfig> * { return &m_collections; };
  dec.refreshTitleCounts = [this]() { refreshTitleCounts(); };
  dec.refreshFilterToolbar = [this]() { refreshFilterToolbar(); };
  dec.setWindowTitle = [this](const QString &title) { setWindowTitle(title); };
  m_dbEventsController->setContext(dec);

  auto *decCtl = m_dbEventsController.get();
  QObject::connect(db, &DatabaseManager::itemCountLoaded, decCtl,
                   &DbEventsController::releaseStartupOverlaySuppressionIfIdle);
  QObject::connect(db, &DatabaseManager::cachedCountsUpdated, decCtl,
                   &DbEventsController::refreshTitleCountsIfActive);
  QObject::connect(db, &DatabaseManager::itemsLoaded, decCtl,
                   &DbEventsController::refreshFilterToolbarOnItemsLoaded, Qt::UniqueConnection);
  QObject::connect(db, &DatabaseManager::scanProgress, decCtl, &DbEventsController::onScanProgress);
  QObject::connect(db, &DatabaseManager::scanStarting, decCtl, &DbEventsController::onScanStarting);
  QObject::connect(db, &DatabaseManager::collectionScanCompleted, decCtl,
                   &DbEventsController::onCollectionScanCompleted);
  QObject::connect(db, &DatabaseManager::scanItemsProgress, decCtl,
                   &DbEventsController::onScanItemsProgress);

  // SettingsManager → MainWindow / DetailsPaneManager
  QObject::connect(settings, &SettingsManager::collectionsModified, this,
                   &MainWindow::rebuildHierarchyCache);

  // Kartend-2hzy: SettingsManager → per-cluster hot-reload receivers. Each
  // signal carries the collectionIndex + the diffed leaf-struct value; the
  // receiver slot is active-collection-guarded. Covers the alternate save
  // paths (kart import, right-click edits, toolbar inline edits) that
  // bypass the settings dialog's handleLayoutChanges flow. Reuses `scroll`
  // and `nav` from the outer scope rather than shadowing — both were
  // resolved above for the existing connect()s.
  if (scroll) {
    QObject::connect(settings, &SettingsManager::gridLayoutChanged, scroll,
                     &ScrollManager::onGridLayoutChanged);
    QObject::connect(settings, &SettingsManager::listViewOptionsChanged, scroll,
                     &ScrollManager::onListViewOptionsChanged);
  }
  if (details) {
    QObject::connect(settings, &SettingsManager::sidebarAppearanceChanged, details,
                     &DetailsPaneManager::onSidebarAppearanceChanged);
  }
  if (nav) {
    QObject::connect(settings, &SettingsManager::collectionBackgroundChanged, nav,
                     &NavigationManager::onCollectionBackgroundChanged);
    QObject::connect(settings, &SettingsManager::collectionFilterPreferencesChanged, nav,
                     &NavigationManager::onCollectionFilterPreferencesChanged);
    QObject::connect(settings, &SettingsManager::folderBrowsingOptionsChanged, nav,
                     &NavigationManager::onFolderBrowsingOptionsChanged);
  }
  // launcherProfileChanged: drive the items-toolbar warning badge so an
  // edit to the launcher block in Settings → Launchers re-resolves paths
  // and clears/raises the chip without waiting for the user to switch
  // collections. archiveOptionsChanged has no UI surface yet (LaunchManager
  // reads collections fresh per launch — see docs/dev/settings-hotreload.md).
  if (m_toolbarController) {
    QObject::connect(settings, &SettingsManager::launcherProfileChanged, this,
                     &MainWindow::refreshCollectionWarningBadge);
    QObject::connect(settings, &SettingsManager::collectionsModified, this,
                     &MainWindow::refreshCollectionWarningBadge);
  }
  // scraperOptionsChanged / scraperOverridesChanged: ScreenScraperProvider
  //   re-reads ctx-routed scraper options on every fetch, and ScraperService
  //   re-reads scraperOverrides per item via the active collection. No
  //   connect needed today; see docs/dev/settings-hotreload.md.

  // DatabaseManager / SettingsManager → DetailsPaneManager (sidebar summary)
  if (details) {
    QObject::connect(db, &DatabaseManager::collectionScanCompleted, decCtl,
                     &DbEventsController::refreshCollectionSummaryOnScanCompleted);
    QObject::connect(db, &DatabaseManager::cachedCountsUpdated, details,
                     &DetailsPaneManager::refreshCollectionSummary);
    QObject::connect(settings, &SettingsManager::collectionsModified, details,
                     &DetailsPaneManager::refreshCollectionSummary);
  }

  // Kartend-hzef step 3: wire the ScraperController's context here too —
  // every closure target manager is already resolved above.
  if (m_scraperController) {
    ScraperControllerContext sc;
    sc.getParentWindow = [this]() -> QWidget * { return this; };
    sc.getCollections = [this]() { return &m_collections; };
    sc.getGeneralSettings = [this]() { return &m_generalSettings; };
    sc.getCurrentCollectionIndex = [this]() { return m_currentCollectionIndex; };
    sc.getApplicationContext = [this]() -> const ApplicationContext * { return &m_appContext; };
    sc.getDatabaseManager = [this]() { return m_appManager->getDatabaseManager(); };
    sc.getNavigationManager = [this]() { return m_appManager->getNavigationManager(); };
    sc.getDetailsPaneManager = [this]() { return m_appManager->getDetailsPaneManager(); };
    sc.getInteractionManager = [this]() { return m_appManager->getInteractionManager(); };
    sc.getScrollManager = [this]() { return m_appManager->getScrollManager(); };
    m_scraperController->setContext(sc);
  }

  if (m_datAuditController) {
    DatAuditControllerContext dc;
    dc.getParentWindow = [this]() -> QWidget * { return this; };
    dc.getCollections = [this]() { return &m_collections; };
    // DAT-library hooks (Kartend-m6qsb.5). Attach writes through to the
    // collections INI; linked audit profiles see the change automatically
    // because their DAT lists are derived (Kartend-m6qsb.2).
    dc.getDatLibraryPath = [this]() { return m_generalSettings.scraper.options.datLibraryPath; };
    dc.getQuarantineDefaultDir = [this]() {
      return m_generalSettings.scraper.options.quarantineDefaultDir;
    };
    dc.saveDatLibraryPath = [this](const QString &root) {
      if (m_generalSettings.scraper.options.datLibraryPath == root) {
        return;
      }
      m_generalSettings.scraper.options.datLibraryPath = root;
      if (auto saved = m_appManager->getSettingsManager()->saveGeneralSettings(m_generalSettings);
          saved.isError()) {
        ErrorUtils::logError(saved.error());
      }
    };
    dc.attachDatToCollection = [this](const QString &collectionUuid, const QString &datPath) {
      for (CollectionConfig &c : m_collections) {
        const QString expanded = PathUtils::validateAndExpandPath(c.mediaDirectory, c.name);
        if (CollectionUtils::computeCollectionUuid(c.name, expanded) != collectionUuid) {
          continue;
        }
        if (!c.scraperOverrides.datFilePaths.contains(datPath)) {
          c.scraperOverrides.datFilePaths.append(datPath);
          // Deliberately immediate, not debounced: a DAT attach is a
          // one-shot dialog-driven commit, and the audit/scrape flows that
          // follow may re-read the persisted config right away.
          if (auto saved = m_appManager->getSettingsManager()->saveCollections(m_collections);
              saved.isError()) {
            ErrorUtils::logError(saved.error());
          }
        }
        return;
      }
    };
    dc.getNewCollectionForDat = [this](const QString &datPath) {
      return createCollectionForDat(datPath);
    };
    // Re-scrape after a Fix renamed files (Kartend-m6qsb.27): map the audit's
    // collection uuid back to its index and open the scraper scoped to it.
    dc.openScraperForCollection = [this](const QString &collectionUuid) {
      for (int i = 0; i < m_collections.size(); ++i) {
        const CollectionConfig &c = m_collections.at(i);
        const QString expanded = PathUtils::validateAndExpandPath(c.mediaDirectory, c.name);
        if (CollectionUtils::computeCollectionUuid(c.name, expanded) == collectionUuid) {
          openScraperDialog(i);
          return;
        }
      }
    };
    dc.showStatusMessage = [this](const QString &message) {
      statusBar()->showMessage(message, 10000);
    };
    m_datAuditController->setContext(dc);
  }

  // LibraryToolsController — the per-collection tool flows extracted from
  // mainwindow_dialogs.cpp. Same closure-context shape as the two above.
  if (m_libraryToolsController) {
    LibraryToolsControllerContext lt;
    lt.getParentWindow = [this]() -> QWidget * { return this; };
    lt.getCollections = [this]() { return &m_collections; };
    lt.getCurrentCollectionIndex = [this]() { return m_currentCollectionIndex; };
    lt.getDatabaseManager = [this]() { return m_appManager->getDatabaseManager(); };
    lt.getNavigationManager = [this]() { return m_appManager->getNavigationManager(); };
    lt.getInteractionManager = [this]() { return m_appManager->getInteractionManager(); };
    // The variant dialog's select handler — navigateToItem needs MainWindow's
    // collection-switch + async visual-index plumbing, so it stays a closure.
    lt.navigateToItem = [this](const QString &filePath) { navigateToItem(filePath); };
    // Stock-modal runners for the controller's active-collection guard
    // prompts; headless tests stub these instead of fighting a modal.
    lt.dialogs = makeDialogRunners();
    m_libraryToolsController->setContext(lt);
  }

  // LauncherImportController (Kartend-wuq2c) — same closure-context shape as
  // the controllers above.
  if (m_launcherImportController) {
    LauncherImportControllerContext lic;
    lic.getParentWindow = [this]() -> QWidget * { return this; };
    lic.getCollections = [this]() { return &m_collections; };
    lic.appendCollectionAndPersist = [this](const CollectionConfig &config, bool navigate) {
      appendCollectionAndPersist(config, navigate);
    };
    lic.persistCollections = [this]() {
      if (m_appManager->getSettingsManager()) {
        ErrorPresentation::reportSaveResult(
            m_appManager->getSettingsManager()->saveCollections(m_collections), "collections",
            true);
      }
    };
    lic.refreshCollection = [this](int collectionIndex) {
      if (m_currentCollectionIndex < 0 || m_currentCollectionIndex >= m_collections.size()) {
        return;
      }
      const auto &current = m_collections.at(m_currentCollectionIndex);
      const bool showsImportedItems =
          collectionIndex == m_currentCollectionIndex ||
          (current.showAllSubcollectionItems &&
           m_hierarchyCache.allDescendants(m_currentCollectionIndex).contains(collectionIndex));
      // Opening an off-screen collection checks the stub directory for changes.
      // Clearing its database rows here would remove play counts and ratings
      // and leave views with counts based on the missing rows.
      if (auto *navManager = m_appManager->getNavigationManager();
          navManager && showsImportedItems) {
        navManager->safeReloadCollection(m_currentCollectionIndex);
      }
    };
    lic.showStatusMessage = [this](const QString &message) {
      statusBar()->showMessage(message, 10000);
    };
    lic.getDatabaseManager = [this]() -> IDatabaseManager * {
      return m_appManager->getDatabaseManager();
    };
    lic.getApplicationContext = [this]() -> const ApplicationContext * { return &m_appContext; };
    m_launcherImportController->setContext(lic);
  }
}

void MainWindow::connectScrollManager() {
  // One-shot wiring, same idempotence guard as connectDatabaseManager():
  // the subcollectionEntered / virtualFolderEntered /
  // artworkPreviewLaunchRequested / selectionChanged edges below don't use
  // Qt::UniqueConnection, so a second run (dynamic reconfiguration, test
  // re-init) would double-fire navigation entry and launch-from-preview.
  if (m_scrollManagerConnected) {
    return;
  }
  m_scrollManagerConnected = true;

  auto *scroll = m_appManager->getScrollManager();
  auto *nav = m_appManager->getNavigationManager();
  auto *interaction = m_appManager->getInteractionManager();
  auto *artwork = m_appManager->getArtworkManager();

  // ScrollManager → NavigationManager
  QObject::connect(scroll, &ScrollManager::subcollectionEntered, nav,
                   &NavigationManager::onSubcollectionEntered);
  QObject::connect(scroll, &ScrollManager::virtualFolderEntered, nav,
                   &NavigationManager::onVirtualFolderEntered);
  QObject::connect(scroll, &ScrollManager::requestItemsRange, nav,
                   &NavigationManager::fetchItemsRange, Qt::UniqueConnection);

  // ScrollManager → InteractionManager (expand-mode artwork preview launch)
  if (interaction) {
    QObject::connect(scroll, &ScrollManager::artworkPreviewLaunchRequested, interaction,
                     &InteractionManager::onArtworkPreviewLaunchRequested);
  }

  // ScrollManager → ScrollEventsController (extracted from MainWindow,
  // Kartend-hzef). Context is wired here because every manager pointer
  // the controller needs is already resolved above.
  ScrollEventsControllerContext sec;
  sec.getNavigationManager = [this]() { return m_appManager->getNavigationManager(); };
  sec.getInteractionManager = [this]() { return m_appManager->getInteractionManager(); };
  sec.getScrollManager = [this]() { return m_appManager->getScrollManager(); };
  sec.getSettingsManager = [this]() { return m_appManager->getSettingsManager(); };
  sec.getDetailsPaneManager = [this]() { return m_appManager->getDetailsPaneManager(); };
  sec.getDatabaseManager = [this]() { return m_appManager->getDatabaseManager(); };
  sec.getGeneralSettings = [this]() { return &m_generalSettings; };
  sec.getCurrentCollectionIndex = [this]() { return m_currentCollectionIndex; };
  // Column-width drags persist through the debounced saver (one INI write per
  // settled drag, flushed in closeEvent) instead of one write per mouse move.
  sec.scheduleSettingsSave = [this]() { scheduleGeneralSettingsSave(); };
  m_scrollEventsController->setContext(sec);

  auto *secCtl = m_scrollEventsController.get();
  QObject::connect(scroll, &ScrollManager::sortModeChangeRequested, secCtl,
                   &ScrollEventsController::onSortModeChangeRequested, Qt::UniqueConnection);
  QObject::connect(scroll, &ScrollManager::selectItemByIndex, secCtl,
                   &ScrollEventsController::onSelectItemByIndex, Qt::UniqueConnection);
  QObject::connect(scroll, &ScrollManager::coverFlowActiveChanged, secCtl,
                   &ScrollEventsController::onCoverFlowActiveChanged, Qt::UniqueConnection);
  QObject::connect(scroll, &ScrollManager::artworkPreviewVisibilityChanged, secCtl,
                   &ScrollEventsController::onArtworkPreviewVisibilityChanged,
                   Qt::UniqueConnection);
  QObject::connect(scroll, &ScrollManager::coverFlowItemActivated, secCtl,
                   &ScrollEventsController::onCoverFlowItemActivated, Qt::UniqueConnection);
  QObject::connect(scroll, &ScrollManager::listColumnWidthChanged, secCtl,
                   &ScrollEventsController::onListColumnWidthChanged, Qt::UniqueConnection);
  QObject::connect(scroll, &ScrollManager::listArtworkColumnWidthChanged, secCtl,
                   &ScrollEventsController::onListArtworkColumnWidthChanged, Qt::UniqueConnection);
  QObject::connect(scroll, &ScrollManager::filterChanged, this, &MainWindow::onScrollFilterChanged,
                   Qt::UniqueConnection);

  // ArtworkManager::TimerCoordinator → MainWindow
  if (artwork) {
    QObject::connect(artwork->getTimerCoordinator(),
                     &TimerUtils::Coordinator::viewportUpdateRequested, this,
                     &MainWindow::onArtworkViewportUpdateRequested, Qt::UniqueConnection);
    QObject::connect(artwork->getTimerCoordinator(),
                     &TimerUtils::Coordinator::layoutUpdateRequested, this,
                     &MainWindow::onArtworkLayoutUpdateRequested, Qt::UniqueConnection);
  }

  // InteractionManager → MainWindow
  if (interaction) {
    QObject::connect(interaction, &InteractionManager::selectionChanged, this,
                     &MainWindow::onInteractionSelectionChanged);
  }
}

void MainWindow::connectSidebarManager() {
  // One-shot wiring, same idempotence guard as connectDatabaseManager():
  // neither edge uses Qt::UniqueConnection, so a second run would
  // double-fire the sidebar visibility/layout refresh handlers.
  if (m_sidebarManagerConnected) {
    return;
  }
  m_sidebarManagerConnected = true;

  auto *details = m_appManager->getDetailsPaneManager();
  // DetailsPaneManager → MainWindow
  QObject::connect(details, &DetailsPaneManager::sidebarVisibilityChanged, this,
                   &MainWindow::onSidebarVisibilityChanged);
  QObject::connect(details, &DetailsPaneManager::sidebarLayoutChanged, this,
                   &MainWindow::onSidebarLayoutChanged);
}

void MainWindow::updateScrollManagerSidebarShrinking() {
  if (!m_appManager->getScrollManager() || !m_appManager->getDetailsPaneManager()) {
    return;
  }
  // Use DetailsPaneManager's tracked index rather than MainWindow::m_currentCollectionIndex
  // because this can be called from inside applySidebarStateForCollection (via
  // its sidebarVisibilityChanged emission) before MainWindow has caught up to
  // the new index after a collection switch.
  const int idx = m_appManager->getDetailsPaneManager()->currentCollectionIndex();
  if (idx < 0 || idx >= m_collections.size()) {
    m_appManager->getScrollManager()->setSidebarShrinkingActive(false);
    return;
  }
  const CollectionConfig &collection = m_collections[idx];
  // Overlay mode never shrinks the grid (the sidebar floats over content), so
  // the alt gridWidth only applies in Expand mode while the sidebar is hidden.
  if (collection.sidebar.sidebarMode != DetailsPaneMode::Expand) {
    m_appManager->getScrollManager()->setSidebarShrinkingActive(false);
    return;
  }
  const bool sidebarHidden = !m_appManager->getDetailsPaneManager()->isSidebarVisible();
  // The pane only shrinks the grid along its own dock axis. A vertical-axis
  // dock (Top/Bottom) takes height, so vertical-scrolling views (Grid/List/
  // CoverFlow) — whose layout dimension is items-per-row, i.e. horizontal —
  // are unaffected by it. Symmetrically, an L/R dock leaves Horizontal view's
  // items-per-column dimension untouched. When the pane doesn't reduce the
  // relevant axis at all, the alt-when-hidden value should stay in effect
  // even while the pane is visible — toggling it never reclaimed any space
  // along that axis, so the user's "more items" value isn't a hidden-only
  // arrangement, it's the only correct one for that combo.
  const bool paneIsHorizontalDock =
      CollectionUtils::isDetailsPaneHorizontal(collection.sidebar.sidebarPosition);
  const bool relevantAxisIsHorizontal = (collection.viewType != ViewType::Horizontal);
  const bool paneAffectsRelevantAxis =
      relevantAxisIsHorizontal ? !paneIsHorizontalDock : paneIsHorizontalDock;
  m_appManager->getScrollManager()->setSidebarShrinkingActive(sidebarHidden ||
                                                              !paneAffectsRelevantAxis);
}

void MainWindow::connectSearchComponents() {
  // Search-mode toggle lives inside the QLineEdit as a QAction owned by the
  // ToolbarController. Wire it to InteractionManager's existing toggle slot
  // so the cycling behavior remains identical to the legacy QPushButton.
  // Member-function-pointer edge, so Qt::UniqueConnection alone makes a
  // re-run of this block a no-op (see the connect*Manager() guards above).
  if (m_toolbarController && m_toolbarController->searchModeAction() &&
      m_appManager->getInteractionManager()) {
    QObject::connect(m_toolbarController->searchModeAction(), &QAction::triggered,
                     m_appManager->getInteractionManager(), &InteractionManager::toggleSearchMode,
                     Qt::UniqueConnection);
  }
}

void MainWindow::refreshFilterToolbar() {
  if (m_toolbarController) {
    m_toolbarController->refreshFilterToolbar();
  }
}

void MainWindow::refreshItemStateFlagsRegistry() {
  // Runs inside the itemsLoaded cascade, so it must stay cheap: resolve the
  // collection uuid (relies on the itemsLoaded ordering contract in the file
  // header — m_currentCollectionIndex already points at the new collection)
  // and hand the SQL to the query worker. The stale registry from the
  // previous collection is harmless in the interim — it's keyed by absolute
  // filePath, so the new collection's tiles simply find no entries until
  // onItemStateFlagsLoaded() publishes the fresh hash a beat later.
  if (m_currentCollectionIndex < 0 || m_currentCollectionIndex >= m_collections.size()) {
    ItemWidget::clearStateFlagsRegistry();
    return;
  }
  const CollectionConfig &cfg = m_collections.at(m_currentCollectionIndex);
  const QString expanded = PathUtils::validateAndExpandPath(cfg.mediaDirectory, cfg.name);
  const QString uuid = CollectionUtils::computeCollectionUuid(cfg.name, expanded);
  IDatabaseManager *db = m_appManager ? m_appManager->getDatabaseManager() : nullptr;
  if (uuid.isEmpty() || !db) {
    ItemWidget::clearStateFlagsRegistry();
    return;
  }
  db->fetchItemStateFlagsForCollection(uuid);
}

void MainWindow::onItemStateFlagsLoaded(const QString &collectionUuid,
                                        const QStringList &pinnedPaths,
                                        const QStringList &hiddenPaths,
                                        const QStringList &continueLaterPaths) {
  // Apply only when the echoed uuid still matches the collection being
  // viewed — the user may have switched again while the worker query was in
  // flight, and a stale reply must not overwrite the newer dispatch's result.
  if (m_currentCollectionIndex < 0 || m_currentCollectionIndex >= m_collections.size()) {
    return;
  }
  const CollectionConfig &cfg = m_collections.at(m_currentCollectionIndex);
  const QString expanded = PathUtils::validateAndExpandPath(cfg.mediaDirectory, cfg.name);
  if (collectionUuid != CollectionUtils::computeCollectionUuid(cfg.name, expanded)) {
    return;
  }
  QHash<QString, ItemWidget::StateFlags> registry;
  registry.reserve(pinnedPaths.size() + hiddenPaths.size() + continueLaterPaths.size());
  for (const QString &path : pinnedPaths) {
    registry[path].pinned = true;
  }
  for (const QString &path : hiddenPaths) {
    registry[path].hidden = true;
  }
  for (const QString &path : continueLaterPaths) {
    registry[path].continueLater = true;
  }
  ItemWidget::setStateFlagsRegistry(registry);
}

void MainWindow::connectFilterToolbar() {
  if (m_toolbarController) {
    m_toolbarController->connectFilterToolbar();
  }
}

void MainWindow::connectScrollBars() {
  if (!ui->itemScrollArea || !m_appManager->getNavigationManager()) {
    return;
  }
  // Member-function-pointer edges, so Qt::UniqueConnection alone makes a
  // re-run of this block a no-op (see the connect*Manager() guards above).
  if (const QScrollBar *vScrollBar = ui->itemScrollArea->verticalScrollBar()) {
    QObject::connect(vScrollBar, &QScrollBar::valueChanged, m_appManager->getNavigationManager(),
                     &NavigationManager::onViewportChanged, Qt::UniqueConnection);
  }
  if (const QScrollBar *hScrollBar = ui->itemScrollArea->horizontalScrollBar()) {
    QObject::connect(hScrollBar, &QScrollBar::valueChanged, m_appManager->getNavigationManager(),
                     &NavigationManager::onViewportChanged, Qt::UniqueConnection);
  }
}

void MainWindow::requestDebouncedCollectionsSave() {
  // IMainWindow role: single funnel for interactive per-click collections
  // saves (toolbar filter toggles, sidebar drag/tab commits, menu radio
  // switches, palette view toggles). Rides the GridWidthDebouncer's save
  // stage so a burst of clicks coalesces into one INI rewrite; the caller
  // has already mutated m_collections, so only the disk write is deferred
  // and ApplicationManager::shutdown's synchronous saveCollections covers a
  // save still pending at quit. The fallback keeps the historical inline
  // save for the pre-setup window where the debouncer doesn't exist yet.
  if (m_gridWidthDebouncer) {
    m_gridWidthDebouncer->triggerSave();
    return;
  }
  if (m_appManager->getSettingsManager()) {
    ErrorPresentation::reportSaveResult(
        m_appManager->getSettingsManager()->saveCollections(m_collections), "collections", false);
  }
}
