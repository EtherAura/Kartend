// Manages virtual scrolling, widget pooling, and grid layout for large item
// collections.
#include "scrollmanager.h"
#include "applicationcontext.h"
#include "arrowkeyscrollhelper.h"
#include "artworkpreviewoverlay.h"
#include "artworkutils.h"
#include "collection/gridlayoutpreferences.h"
#include "collection/listviewoptions.h"
#include "collection/validationhelpers.h"
#include "coverflowcontroller.h"
#include "datasourcemanager.h"
#include "filtermanager.h"
#include "gridlayoutcalculator.h"
#include "gridutils.h"
#include "iartworkmanager.h"
#include "idatabasemanager.h"
#include "interactionstateholder.h"
#include "itemwidget.h"
#include "itemwidgetfactory.h"
#include "loggingcategories.h"
#include "presearchstatemanager.h"
#include "scrolldatamanager.h"
#include "scrolleventhandler.h"
#include "searchloadingoverlay.h"
#include "selectioncoordinator.h"
#include "selectiondisplaymanager.h"
#include "selectionoverlaymanager.h"
#include "selectionstatetracker.h"
#include "timerutils.h"
#include "uiconstants/keyboard.h"
#include "uiconstants/mouse.h"
#include "uiconstants/scroll.h"
#include "uiconstants/timing.h"
#include "uiconstants/widget.h"
#include "virtualcontainermanager.h"
#include "virtualscrollengine.h"
#include "widgetpoolmanager.h"
#include <algorithm>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QPropertyAnimation>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QTextStream>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>

#include <QtGlobal>

#include <QLoggingCategory>
Q_LOGGING_CATEGORY(lcScrollManager, "kartend.scrollmanager")
#define debugLog(msg)                                                                              \
  do {                                                                                             \
    if (lcScrollManager().isDebugEnabled()) {                                                      \
      qCDebug(lcScrollManager) << msg;                                                             \
    }                                                                                              \
  } while (0)

// Initializes timers for throttle, arrow-key updates, and a short idle window
// to treat any scrollbar interaction as user-driven scrolling
ScrollManager::ScrollManager(QObject *parent) : IScrollManager(parent) {
  // Widget pool for recycling ItemWidgets
  m_widgetPool = std::make_unique<WidgetPoolManager>(this);

  // Virtual scrolling engine: owns layout / container / materialization
  // algorithms. Borrows ScrollManager state via friendship.
  m_engine = std::make_unique<VirtualScrollEngine>(this);

  // Data source manager: owns FilterManager + ScrollDataStore +
  // PreSearchStateCache + SearchLoadingOverlay.
  m_dataSource = std::make_unique<DataSourceCoordinator>(this);
  m_filterManager = m_dataSource->filterManager();
  m_dataManager = m_dataSource->dataManager();
  m_preSearchStateManager = m_dataSource->preSearchStateManager();
  m_searchLoadingOverlay = m_dataSource->searchLoadingOverlay();
  connect(m_dataSource.get(), &DataSourceCoordinator::filterChanged, this,
          &ScrollManager::filterChanged);

  // Selection display manager: owns overlay + state tracker + list header +
  // artwork preview overlay.
  m_selectionDisplay = std::make_unique<SelectionDisplayManager>(this);
  m_overlayManager = m_selectionDisplay->overlay();
  m_selectionState = m_selectionDisplay->state();

  // Forward list-mode signals from display manager out through ScrollManager.
  connect(m_selectionDisplay.get(), &SelectionDisplayManager::sortModeChangeRequested, this,
          &ScrollManager::sortModeChangeRequested);
  connect(m_selectionDisplay.get(), &SelectionDisplayManager::listColumnWidthChanged, this,
          &ScrollManager::listColumnWidthChanged);
  connect(m_selectionDisplay.get(), &SelectionDisplayManager::listArtworkColumnWidthChanged, this,
          &ScrollManager::listArtworkColumnWidthChanged);
  connect(m_selectionDisplay.get(), &SelectionDisplayManager::artworkPreviewLaunchRequested, this,
          &ScrollManager::artworkPreviewLaunchRequested);
  connect(m_selectionDisplay.get(), &SelectionDisplayManager::artworkPreviewVisibilityChanged, this,
          &ScrollManager::artworkPreviewVisibilityChanged);

  connect(m_overlayManager, &SelectionOverlayManager::animationFinished, this, [this]() {
    // Update widget selection states when animation finishes
    if (m_selectionState->needsCommitUpdate(m_selectionState->lastSelectedIndex())) {
      if (auto *prevSel =
              m_activeWidgets.value(m_selectionState->committedSelectedIndex(), nullptr)) {
        prevSel->setSelected(false);
      }
    }
    if (auto *newSel = m_activeWidgets.value(m_selectionState->lastSelectedIndex(), nullptr)) {
      newSel->setSelected(true);
    }
    m_selectionState->commitSelection(m_selectionState->lastSelectedIndex());

    // Hide overlay if not in force-visible mode
    if (!m_overlayManager->shouldKeepVisible()) {
      m_overlayManager->hide();
    } else {
      m_overlayManager->raise();
    }
    updateVirtualView();
  });

  // SearchLoadingOverlay is now owned by m_dataSource.

  // Virtual container manager for container lifecycle
  m_containerManager = std::make_unique<VirtualContainerManager>(this);
  m_containerManager->setOverlayManager(m_overlayManager);

  // Selection coordinator for selection state and movement analysis
  m_selectionCoordinator = std::make_unique<SelectionCoordinator>(this);
  m_selectionCoordinator->setOverlayManager(m_overlayManager);

  // Scroll event handler for scroll event wiring
  m_scrollEventHandler = std::make_unique<ScrollEventHandler>(this);
  connect(m_scrollEventHandler.get(), &ScrollEventHandler::scrollChanged, this,
          &ScrollManager::onScrollChanged);
  connect(m_scrollEventHandler.get(), &ScrollEventHandler::userScrollEnded, this,
          &ScrollManager::updateVirtualView);
  connect(m_scrollEventHandler.get(), &ScrollEventHandler::sliderMoved, this,
          &ScrollManager::onSliderMoved);

  // Item widget factory for creating and configuring widgets
  m_widgetFactory = std::make_unique<ItemWidgetFactory>(this);
  m_widgetFactory->setWidgetPool(m_widgetPool.get());
  connect(m_widgetFactory.get(), &ItemWidgetFactory::subcollectionDoubleClicked, this,
          &ScrollManager::onSubcollectionDoubleClicked);
  connect(m_widgetFactory.get(), &ItemWidgetFactory::virtualFolderDoubleClicked, this,
          &ScrollManager::onVirtualFolderDoubleClicked);
  connect(m_widgetFactory.get(), &ItemWidgetFactory::requestItemsRange, this,
          [this](int offset, int limit) {
            debugLog("requestItemsRange: offset="
                     << offset << "limit=" << limit << "totalItems=" << m_totalItems
                     << "mediaFileCount=" << (m_dataManager ? m_dataManager->fileCount() : -1));
            emit requestItemsRange(offset, limit);
          });
  // Kartend-eyfik: a tile deferred its cover because this directory was queued
  // in the artwork cache. Make good on that deferral — see the signal's docs.
  connect(m_widgetFactory.get(), &ItemWidgetFactory::requestArtworkPrewarm, this,
          &ScrollManager::schedulePrewarmAndReconfigure);

  // Arrow key scroll helper for centering animation
  m_arrowKeyScrollHelper = std::make_unique<ArrowKeyScrollHelper>(this);
  connect(m_arrowKeyScrollHelper.get(), &ArrowKeyScrollHelper::requestViewUpdate, this,
          &ScrollManager::updateVirtualView);

  // ScrollDataStore and PreSearchStateCache are now owned by m_dataSource
  // Raw aliases (m_dataManager, m_preSearchStateManager) were
  // set up at construction.

  // Note: SelectionStateTracker is now owned by m_selectionDisplay; the
  // m_selectionState raw alias was set up above.

  // Throttle timer - only fires once per interval, ignores subsequent triggers
  m_scrollTimer.setSingleShot(true);
  m_scrollTimer.setInterval(UIConstants::Timing::SCROLL_THROTTLE_DELAY_MS);
  connect(&m_scrollTimer, &QTimer::timeout, this, &ScrollManager::onThrottledUpdate);

  // Arrow key view update timer - delegates to helper
  m_arrowKeyViewUpdateTimer.setSingleShot(true);
  m_arrowKeyViewUpdateTimer.setInterval(UIConstants::Keyboard::VIEW_UPDATE_INTERVAL_MS);
  connect(&m_arrowKeyViewUpdateTimer, &QTimer::timeout, this, &ScrollManager::onArrowKeyViewUpdate);

  // Kartend-43ngf: reusable single-shot timers driven by setupScrollSuppression
  // / finalizeScrollChanges. start() restarts a running single-shot timer, so a
  // burst of scroll valueChanged events coalesces into one fire after settling
  // instead of allocating a fresh QTimer::singleShot per event. The lambdas read
  // state through m_ctx at fire time (no stale captures).
  m_arrowCenterClearTimer.setSingleShot(true);
  m_arrowCenterClearTimer.setInterval(UIConstants::Keyboard::ARROW_CENTER_CLEAR_CHECK_DELAY_MS);
  connect(&m_arrowCenterClearTimer, &QTimer::timeout, this, [this]() {
    auto *state = m_ctx ? m_ctx->interactionState() : nullptr;
    if (!state) {
      return;
    }
    // Don't clear if a newer suppression window is still open.
    qint64 suppressUntilMs = state->arrow().suppressArrowCenterUntilMs;
    if (suppressUntilMs > 0 && QDateTime::currentMSecsSinceEpoch() < suppressUntilMs) {
      return;
    }
    state->arrow().suppressArrowCenter = false;
  });

  m_scrollSettleTimer.setSingleShot(true);
  m_scrollSettleTimer.setInterval(UIConstants::Mouse::USER_SCROLL_ACTIVE_CLEAR_DELAY_MS);
  connect(&m_scrollSettleTimer, &QTimer::timeout, this, [this]() {
    if (auto *state = m_ctx ? m_ctx->interactionState() : nullptr) {
      state->scroll().userScrollActive = false;
    }
    // Kartend-43ngf: route the deferred post-scroll artwork refresh through the
    // debounced scheduler (was a direct updateViewportArtwork()) so it coalesces.
    if (auto *art = m_ctx ? m_ctx->artworkManager() : nullptr) {
      art->scheduleViewportUpdate();
    }
  });

  // Debounce timer - restarts on each trigger, fires after inactivity
  m_userScrollIdleTimer =
      new TimerUtils::DebouncedTimer(UIConstants::Mouse::USER_SCROLL_IDLE_TIMER_MS, this);
  connect(m_userScrollIdleTimer, &TimerUtils::DebouncedTimer::triggered, this, [this]() {
    if (m_scrollEventHandler) {
      m_scrollEventHandler->setUserScrollActive(false);
    }
  });

  // hideMissingArtwork baseline refresh — unloaded rows pass the filter as
  // "artwork unknown" (Kartend-l66sn), so once their real paths stream in the
  // baseline must be re-evaluated to hide the genuinely artless ones.
  // Trailing-edge debounced: one refresh per chunk burst.
  m_baselineRefilterTimer =
      new TimerUtils::DebouncedTimer(UIConstants::Scroll::HIDE_MISSING_REFILTER_DEBOUNCE_MS, this);
  connect(m_baselineRefilterTimer, &TimerUtils::DebouncedTimer::triggered, this,
          &ScrollManager::refreshHideMissingArtworkBaseline);

  // Prewarm timer - replenishes widget pool after scroll activity settles
  m_prewarmIdleTimer =
      new TimerUtils::DebouncedTimer(UIConstants::Widget::Pool::PREWARM_IDLE_MS, this);
  connect(m_prewarmIdleTimer, &TimerUtils::DebouncedTimer::triggered, this, [this]() {
    if (m_widgetPool) {
      // Prune stale widgets that weren't reused during collection switch
      // This reclaims memory from the soft-cleared pool
      m_widgetPool->pruneStaleWidgets();

      int visibleRows = (getLastVisibleRow() - getFirstVisibleRow()) + 1;
      m_widgetPool->setVisibleMetrics(visibleRows, m_metrics.itemsPerRow);
      // Use async prewarm to avoid blocking UI during idle replenishment
      m_widgetPool->prewarmAsync();
    }
  });

  // Cover-flow controller — owns the CoverFlowWidget. Its carousel signals
  // are forwarded straight through ScrollManager's own signals so external
  // wiring (MainWindow) keeps connecting to ScrollManager.
  m_coverFlow = std::make_unique<CoverFlowController>(this);
  connect(m_coverFlow.get(), &CoverFlowController::selectItemByIndex, this,
          &ScrollManager::selectItemByIndex);
  connect(m_coverFlow.get(), &CoverFlowController::subcollectionEntered, this,
          &ScrollManager::subcollectionEntered);
  connect(m_coverFlow.get(), &CoverFlowController::virtualFolderEntered, this,
          &ScrollManager::virtualFolderEntered);
  connect(m_coverFlow.get(), &CoverFlowController::itemActivated, this,
          &ScrollManager::coverFlowItemActivated);
  connect(m_coverFlow.get(), &CoverFlowController::activeChanged, this,
          &ScrollManager::coverFlowActiveChanged);
  // Gallery-strip double click → full-size preview (Kartend-5jtyw). Handled
  // here rather than forwarded onward: this manager already IS the preview
  // role (IArtworkPreviewScroll), so the shortest correct route is a direct
  // call on ourselves.
  connect(m_coverFlow.get(), &CoverFlowController::galleryPreviewRequested, this,
          [this](const QString &path, bool isVideo) { showPreviewAtPath(path, isVideo); });
}

FilterManager *ScrollManager::filterManager() const {
  return m_filterManager;
}

// Destructor disconnects scroll events, clears timers, deletes widgets and
// container
ScrollManager::~ScrollManager() {
  m_destroying = true;
  disconnectScrollEvents();

  TimerUtils::stopAndDisconnectTimers({&m_scrollTimer, &m_arrowKeyViewUpdateTimer});

  for (auto it = m_activeWidgets.begin(); it != m_activeWidgets.end(); ++it) {
    if (ItemWidget *widget = it.value()) {
      widget->hide();
      widget->deleteLater();
    }
  }
  clearActiveWidgets();

  // Discard any saved pre-search state (widgets will be cleaned up by manager)
  if (m_preSearchStateManager) {
    m_preSearchStateManager->discardSavedState();
  }

  if (m_widgetPool) {
    m_widgetPool->clear();
  }
  cleanupVirtualContainer();

  // Clean up list header (parented to viewport, not container) via the
  // display manager which owns it.
  if (m_selectionDisplay) {
    m_selectionDisplay->destroyListHeader();
  }
}

// Widget pool management - delegates to WidgetPoolManager/ItemWidgetFactory
ItemWidget *ScrollManager::acquireWidget() {
  if (!m_widgetPool) {
    return new ItemWidget(m_virtualContainer);
  }
  m_widgetPool->setWidgetParent(m_virtualContainer);
  return m_widgetPool->acquire();
}

void ScrollManager::releaseWidget(ItemWidget *widget, int visibleRows) {
  if (!widget) {
    return;
  }
  // Clear artwork state before returning widget to pool - prevents stale
  // pending entries from blocking new artwork when the widget is recycled
  if (auto *art = m_ctx ? m_ctx->artworkManager() : nullptr) {
    art->clearPendingArtworkForWidget(widget);
  }
  // Kartend-16al4: compute the visible-row count once (callers in the per-frame
  // eviction loop pass it in pre-computed; everyone else passes -1 → compute).
  if (visibleRows < 0) {
    visibleRows = (getLastVisibleRow() - getFirstVisibleRow()) + 1;
  }
  if (m_widgetFactory) {
    m_widgetFactory->releaseWidget(widget, visibleRows, m_metrics.itemsPerRow);
  } else if (m_widgetPool) {
    m_widgetPool->setVisibleMetrics(visibleRows, m_metrics.itemsPerRow);
    m_widgetPool->release(widget);
  } else {
    widget->deleteLater();
  }
}

// ScrollManagerSetup getter definitions (all resolve through ApplicationContext)
SETUP_GETTER_DEF_UI_CTX_ONLY(ScrollManagerSetup, QWidget *, GridContainer, gridContainer)
SETUP_GETTER_DEF_UI_CTX_ONLY(ScrollManagerSetup, QScrollArea *, MediaScrollArea, itemScrollArea)
SETUP_GETTER_DEF_MGR_CTX_ONLY(ScrollManagerSetup, IArtworkManager *, ArtworkManager, artworkManager)
SETUP_GETTER_DEF_COL_CTX_ONLY(ScrollManagerSetup, const QList<CollectionConfig> *, Collections,
                              collections)
SETUP_GETTER_DEF_COL_CTX_ONLY(ScrollManagerSetup, const CollectionHierarchyCache *, HierarchyCache,
                              hierarchyCache)
SETUP_GETTER_DEF_MGR_CTX_ONLY(ScrollManagerSetup, InteractionStateHolder *, InteractionState,
                              interactionState)
SETUP_GETTER_DEF_COL_CTX_ONLY(ScrollManagerSetup, const GeneralSettings *, GeneralSettings,
                              generalSettings)

// Kartend-wmxwg: attract mode's autoscroll drives the item scroll area's
// scrollbar, which Cover Flow hides outright. These two forward the equivalent
// carousel operations, so attract has one question to ask the view layer
// ("can you move, and did you hit an end") regardless of view type.
bool ScrollManager::coverFlowDriftable() const {
  return m_coverFlow && m_coverFlow->isDriftable();
}

bool ScrollManager::driftCoverFlow(qreal px) {
  return m_coverFlow && m_coverFlow->driftBy(px);
}

void ScrollManager::settleCoverFlow() {
  if (m_coverFlow) {
    m_coverFlow->settle();
  }
}

void ScrollManager::updateViewType(ViewType viewType) {
  if (m_context.config.viewType == viewType) {
    return;
  }
  m_context.config.viewType = viewType;

  // Update the factory's context as well
  if (m_widgetFactory) {
    m_widgetFactory->setCollectionContext(m_context);
  }

  // Reset scroll position before layout change - grid and list modes have
  // different row heights, so the old scroll position is meaningless. Reset
  // both scrollbars because Horizontal mode drives the
  // horizontal axis instead of the vertical one.
  if (m_mediaScrollArea) {
    if (m_mediaScrollArea->verticalScrollBar()) {
      m_mediaScrollArea->verticalScrollBar()->setValue(0);
    }
    if (m_mediaScrollArea->horizontalScrollBar()) {
      m_mediaScrollArea->horizontalScrollBar()->setValue(0);
    }
    // in Horizontal mode the items area needs a horizontal
    // scrollbar (modulo the user's hideHorizontalScrollbar preference).
    // Other modes leave the policy under the per-collection setting too —
    // applyHorizontalScrollbarSetting is the canonical path for that — but
    // configureHorizontalScrollbar in VirtualContainerManager will pin it
    // off again on overflow. Force it back on here when entering Horizontal.
    if (viewType == ViewType::Horizontal) {
      m_mediaScrollArea->setHorizontalScrollBarPolicy(
          m_context.config.gridLayout.horizontalScrollbarMode == ScrollbarMode::Hide
              ? Qt::ScrollBarAlwaysOff
              : Qt::ScrollBarAsNeeded);
    }
  }

  handleLayoutChange();

  // cover-flow uses a parallel widget tree; keep its config, card list, and
  // visibility in sync with the grid's.
  m_coverFlow->refreshForViewTypeChange();
}

void ScrollManager::onListViewOptionsChanged(int collectionIndex, const ListViewOptions &listView) {
  if (collectionIndex != m_context.currentIndex) {
    return;
  }
  m_context.config.listView = listView;
  // Push the row-color knobs into the static palette ItemWidget paints
  // against; otherwise the next list-view paint still reads the previous
  // hex string.
  ItemWidget::setListRowColor(listView.listRowColor);
  ItemWidget::setListAltRowColor(listView.listAltRowColor);
  // List mode is the only one that consults ListViewOptions; force a
  // repaint so the new font size + row height land immediately.
  if (m_context.config.viewType == ViewType::List) {
    updateVirtualView();
  }
}

void ScrollManager::onGridLayoutChanged(int collectionIndex,
                                        const GridLayoutPreferences &gridLayout) {
  // Active-collection guard — the per-cluster signal fires for any
  // collection's mutation, but ScrollManager only owns the live layout
  // for the currently-viewed one. Non-active collections get the new
  // GridLayoutPreferences applied on the next switchCollection through
  // the normal apply-context path; we don't shadow that here.
  if (collectionIndex != m_context.currentIndex) {
    return;
  }
  // Reuse the existing per-field setters so the calculator hooks fire.
  // gridWidth + horizontalGridHeight have their own update paths that
  // recompute metrics + reposition active widgets. Spacing / itemDim /
  // font / cornerRadius changes flow through the next recalculateMetrics
  // (which the setter cascade triggers).
  //
  // Kartend-utd3p: feed updateGridWidth the incoming cluster's EFFECTIVE
  // width (pane-hidden override while the sidebar is hidden in Expand mode),
  // as navigation does. Passing the primary gridWidth here routed it into the
  // active override field and reflowed the grid to the pane-open count on
  // every Settings Save; the cluster write below then restored the stored
  // override without re-laying out. Horizontal height is left as it was.
  CollectionConfig incoming = m_context.config;
  incoming.gridLayout = gridLayout;
  updateGridWidth(CollectionUtils::effectiveGridWidth(incoming, m_sidebarShrinkingActive));
  updateHorizontalGridHeight(gridLayout.horizontalGridHeight);
  // Cluster-wide write so subsequent reads (calculateMetrics, paint, etc.)
  // see the full new state without per-field setters for every knob.
  m_context.config.gridLayout = gridLayout;
}

void ScrollManager::updateGridWidth(int newGridWidth) {
  // route the write to whichever field is currently active, so
  // calculateMetrics (which reads via the effective-value helpers) picks it up
  // on the next recompute. When the alt field is 0 (= "inherit primary") and
  // we're shrinking, treat the alt as "newly configured" and store there
  // instead of overwriting the primary — that way Ctrl+/- while sidebar is
  // hidden specializes the alt the moment the user diverges from the primary.
  int &target = (m_sidebarShrinkingActive && m_context.config.gridLayout.gridWidthSidebarHidden > 0)
                    ? m_context.config.gridLayout.gridWidthSidebarHidden
                    : m_context.config.gridLayout.gridWidth;
  if (target == newGridWidth) {
    return;
  }
  target = newGridWidth;
  if (!m_virtualContainer) {
    return;
  }
  calculateVirtualMetrics();
  positionVirtualContainer();
  for (auto it = m_activeWidgets.begin(); it != m_activeWidgets.end(); ++it) {
    ItemWidget *widget = it.value();
    if (!widget) {
      continue;
    }
    QPoint position = getItemPosition(it.key());
    widget->setGeometry(position.x(), position.y(), m_metrics.itemWidth, m_metrics.itemHeight);
  }
  updateVirtualView();
}

void ScrollManager::updateHorizontalGridHeight(int newHorizontalGridHeight) {
  // same active-field routing as updateGridWidth.
  int &target = (m_sidebarShrinkingActive &&
                 m_context.config.gridLayout.horizontalGridHeightSidebarHidden > 0)
                    ? m_context.config.gridLayout.horizontalGridHeightSidebarHidden
                    : m_context.config.gridLayout.horizontalGridHeight;
  if (target == newHorizontalGridHeight) {
    return;
  }
  target = newHorizontalGridHeight;
  // Only Horizontal view consults this field — other modes can absorb the
  // setting change silently and pick it up the next time they switch in.
  if (m_context.config.viewType != ViewType::Horizontal || !m_virtualContainer) {
    return;
  }
  // Re-flow the existing widgets against the new fixed-axis count. Same
  // pattern as updateGridWidth — the metric recompute drops the totalRows
  // (= column count) along the long axis, then we reposition active widgets.
  calculateVirtualMetrics();
  positionVirtualContainer();
  for (auto it = m_activeWidgets.begin(); it != m_activeWidgets.end(); ++it) {
    ItemWidget *widget = it.value();
    if (!widget) {
      continue;
    }
    QPoint position = getItemPosition(it.key());
    widget->setGeometry(position.x(), position.y(), m_metrics.itemWidth, m_metrics.itemHeight);
  }
  updateVirtualView();
}

// Updates active widgets for current viewport and triggers artwork updates
// unless suppression is enforced without selection allowance
auto ScrollManager::getEffectiveHorizontalSpacing() const -> int {
  return m_context.config.gridLayout.horizontalSpacing;
}

auto ScrollManager::getFirstVisibleRow() const -> int {
  if (!m_mediaScrollArea) {
    return 0;
  }
  // in Horizontal mode the long axis is X, so we read the
  // horizontal scrollbar and the viewport width instead.
  int scrollPos;
  int viewportSize;
  if (m_metrics.isHorizontal) {
    scrollPos = m_mediaScrollArea->horizontalScrollBar()->value();
    viewportSize = m_mediaScrollArea->viewport()->width();
  } else {
    scrollPos = m_mediaScrollArea->verticalScrollBar()->value();
    viewportSize = m_mediaScrollArea->viewport()->height();
  }
  auto [firstRow, lastRow] =
      GridLayoutCalculator::getVisibleRowRange(scrollPos, viewportSize, m_metrics, 0);
  return firstRow;
}

auto ScrollManager::getLastVisibleRow() const -> int {
  if (!m_mediaScrollArea) {
    return 0;
  }
  int scrollPos;
  int viewportSize;
  if (m_metrics.isHorizontal) {
    scrollPos = m_mediaScrollArea->horizontalScrollBar()->value();
    viewportSize = m_mediaScrollArea->viewport()->width();
  } else {
    scrollPos = m_mediaScrollArea->verticalScrollBar()->value();
    viewportSize = m_mediaScrollArea->viewport()->height();
  }
  auto [firstRow, lastRow] =
      GridLayoutCalculator::getVisibleRowRange(scrollPos, viewportSize, m_metrics, 0);
  return lastRow;
}

auto ScrollManager::getSubcollectionName(int subcollectionIndex) const -> QString {
  if ((!m_collections) || subcollectionIndex < 0 || subcollectionIndex >= m_collections->size()) {
    return {};
  }
  return (*m_collections)[subcollectionIndex].name;
}

void ScrollManager::setPendingSelectionRestoreByPath(const QString &filePath) {
  // Just store the path - we'll query the database after the collection reloads
  // (in setupVirtualScrolling) when the context and data are ready
  m_pendingRestoreFilePath = filePath;
}

void ScrollManager::onVisualIndexForPathLoaded(int visualIndex, const QString &filePath) {
  // Only process if this is the path we're waiting for
  if (filePath != m_pendingRestoreFilePath) {
    return;
  }

  m_pendingRestoreFilePath.clear();

  if (visualIndex >= 0) {
    // The database returns position among media items only. In the UI,
    // subcollections and virtual folders appear before media items. Prefer the
    // store's own path lookup — it accounts for the prefix bands AND the
    // unified-sort permutation, where a flat prefix offset lands on the wrong
    // tile. Fall back to prefix arithmetic when the path row hasn't been
    // loaded yet (on-demand views, where unified sort is never active).
    int adjustedIndex = m_dataManager ? m_dataManager->visualIndexFromFilePath(filePath) : -1;
    if (adjustedIndex < 0) {
      int prefixCount =
          m_dataManager
              ? (m_dataManager->subcollectionCount() + m_dataManager->virtualFolderCount())
              : 0;
      adjustedIndex = visualIndex + prefixCount;
    }
    // Both branches above produce a store-space actual index, but when an
    // in-memory filter is active (search text, hideMissingArtwork, …)
    // selectItemByIndex addresses the filtered VISUAL space. Map through the
    // filter's index list; when the restored item is filtered out, skip the
    // restore entirely rather than selecting whichever tile happens to sit at
    // that position.
    if (m_filterManager && m_filterManager->isFiltered()) {
      adjustedIndex = m_filterManager->filteredIndices().indexOf(adjustedIndex);
      if (adjustedIndex < 0) {
        return;
      }
    }
    // Kartend-ic4h6: this is an ASYNC database callback. Its only guard is
    // that the resolved path still matches the one requested — nothing checks
    // whether the user (or attract mode) has moved the selection while the
    // query was in flight, so a late restore silently overrides a newer
    // selection. Log what it is overriding so a "selection reverted" sighting
    // can be attributed rather than guessed at.
    if (lcPerfTrace().isDebugEnabled()) {
      const int current = m_selectionState ? m_selectionState->lastSelectedIndex() : -1;
      qCDebug(lcPerfTrace) << "Selection RESTORE-BY-PATH applying index=" << adjustedIndex
                           << "path=" << filePath << "| selection at this moment=" << current
                           << (current >= 0 && current != adjustedIndex
                                   ? "<-- OVERRIDING A DIFFERENT SELECTION"
                                   : "");
    }
    emit selectItemByIndex(adjustedIndex);
  }
}

bool ScrollManager::isArtworkPreviewVisible() const {
  return m_selectionDisplay && m_selectionDisplay->isArtworkPreviewVisible();
}

bool ScrollManager::hideArtworkPreview() {
  return m_selectionDisplay && m_selectionDisplay->hideArtworkPreview();
}

int ScrollManager::subcollectionIndexFromActual(int actualIndex) const {
  return m_dataManager ? m_dataManager->subcollectionIndexFromActual(actualIndex) : -1;
}

void ScrollManager::recenterVirtualContainer() {
  positionVirtualContainer();
}

auto ScrollManager::getCurrentAlignment() const -> HorizontalAlignment {
  if ((!m_collections) || m_context.currentIndex < 0 ||
      m_context.currentIndex >= m_collections->size()) {
    return HorizontalAlignment::Center;
  }
  return (*m_collections)[m_context.currentIndex].horizontalAlignment;
}

auto ScrollManager::getScrollbarWidth() const -> int {
  if (!m_mediaScrollArea) {
    return 0;
  }
  QScrollBar *verticalScrollbar = m_mediaScrollArea->verticalScrollBar();
  if (!verticalScrollbar) {
    return 0;
  }
  if (verticalScrollbar->isVisible()) {
    return verticalScrollbar->width();
  }
  if (willNeedVerticalScrollbar()) {
    int barWidth = verticalScrollbar->sizeHint().width();
    static constexpr int DEFAULT_SCROLLBAR_WIDTH = 16;
    return barWidth > 0 ? barWidth : DEFAULT_SCROLLBAR_WIDTH;
  }
  return 0;
}

auto ScrollManager::willNeedVerticalScrollbar() const -> bool {
  if (!m_mediaScrollArea) {
    return false;
  }
  // Horizontal mode shows a horizontal scrollbar instead, so
  // the vertical scrollbar prediction is always false there.
  if (m_metrics.isHorizontal) {
    return false;
  }
  return m_metrics.totalHeight > m_mediaScrollArea->viewport()->height();
}

auto ScrollManager::getTotalItems() const -> int {
  return m_totalItems;
}

void ScrollManager::notifyUserActivity() {
  if (auto *art = m_ctx ? m_ctx->artworkManager() : nullptr) {
    art->updateUserActivity();
  }
}

auto ScrollManager::getCurrentGridWidth() const -> int {
  // Sidebar visibility can change before the next layout pass. Read the
  // live preference and capacity so navigation never uses a stale stride.
  if (m_mediaScrollArea && m_mediaScrollArea->isVisible() &&
      (m_context.config.viewType == ViewType::Grid ||
       m_context.config.viewType == ViewType::Horizontal)) {
    return GridLayoutCalculator::calculateMetrics(m_context.config, 0, m_sidebarShrinkingActive,
                                                  m_mediaScrollArea->viewport()->size())
        .itemsPerRow;
  }
  return CollectionUtils::effectiveGridWidth(m_context.config, m_sidebarShrinkingActive);
}

void ScrollManager::setSidebarShrinkingActive(bool active) {
  if (m_sidebarShrinkingActive == active) {
    return;
  }
  m_sidebarShrinkingActive = active;
  // The actual relayout is driven by the existing recalculateContainerMetrics
  // path that MainWindow already runs after sidebar-visibility changes — we
  // just need the flag in place before that runs. No need to trigger here.
}

auto ScrollManager::getEffectiveViewportWidth() const -> int {
  if (!m_mediaScrollArea) {
    return 0;
  }
  int viewportWidth = m_mediaScrollArea->viewport()->width();
  return qMax(UIConstants::Scroll::MIN_EFFECTIVE_VIEWPORT_WIDTH, viewportWidth);
}

void ScrollManager::updateListHeader() {
  if (!m_selectionDisplay) {
    return;
  }
  m_selectionDisplay->setVirtualContainer(m_virtualContainer);
  m_selectionDisplay->updateListHeader();
}

// Forwarder: artwork preview overlay lives on SelectionDisplayManager.
void ScrollManager::onArtworkPreviewRequested(const QString &filePath, const QString &artworkDir) {
  showArtworkPreview(filePath, artworkDir);
}

// Public entry point used by InteractionManager for expand-mode activation.
// Identical behavior to onArtworkPreviewRequested but exposed as a public
// API for callers that don't go through the widget signal chain.
void ScrollManager::showArtworkPreview(const QString &filePath, const QString &artworkDir) {
  if (!m_selectionDisplay) {
    return;
  }
  // A hand-linked cover wins here for the same reason it wins on the tile
  // (Kartend-1js9j): showArtworkPreview resolves by NAME under artworkDir, so
  // a link-only item — or one whose link points somewhere else entirely —
  // would open the auto-discovered cover or nothing at all. Routing through
  // the exact-path entry point is what lets LIST MODE flag those rows at all
  // (Kartend-ni68u); without it the button opens an empty overlay.
  if (!m_manualCoverPaths.isEmpty()) {
    const QString manualCover = m_manualCoverPaths.value(filePath);
    if (!manualCover.isEmpty() && m_selectionDisplay->showPreviewAtPath(manualCover, false)) {
      return;
    }
  }
  m_selectionDisplay->showArtworkPreview(filePath, artworkDir);
}

// Video-first preview entry point. Used by expand-mode and
// middle-click; falls back to artwork when no video matches.
bool ScrollManager::showMediaPreview(const QString &filePath, const QString &artworkDir,
                                     const QString &videoDir) {
  return m_selectionDisplay && m_selectionDisplay->showMediaPreview(filePath, artworkDir, videoDir);
}

// Exact-path preview entry point. Used by cover flow's gallery strip, which
// already holds the resolved path for the variant the user double-clicked.
bool ScrollManager::showPreviewAtPath(const QString &path, bool isVideo) {
  return m_selectionDisplay && m_selectionDisplay->showPreviewAtPath(path, isVideo);
}

void ScrollManager::setArtworkPreviewGallery(
    const QList<ArtworkPreviewOverlay::GalleryEntry> &entries) {
  if (m_selectionDisplay) {
    m_selectionDisplay->setArtworkPreviewGallery(entries);
  }
}

// Prime the container with target collection metrics before items are loaded
// Creates and positions widget for given visual index, handling both
auto ScrollManager::getItemPosition(int visualIndex) const -> QPoint {
  bool isFiltered = m_filterManager && m_filterManager->isFiltered();
  QPoint pos =
      GridLayoutCalculator::getItemPosition(visualIndex, m_metrics, isFiltered, m_totalItems);

  // For very large grids that exceed Qt's size limit, position widgets
  // relative to the viewport. The scrollbar is in clamped (widget) space,
  // but we calculate which rows are visible using logical scroll position.
  // Place widgets so they appear at the correct viewport-relative position.
  if (m_metrics.isClipped && m_mediaScrollArea) {
    if (m_metrics.isHorizontal) {
      int widgetScrollX = m_mediaScrollArea->horizontalScrollBar()->value();
      int viewportWidth = m_mediaScrollArea->viewport()->width();
      int logicalScrollX = m_metrics.toLogicalScrollY(widgetScrollX, viewportWidth);
      int relativeX = widgetScrollX + (pos.x() - logicalScrollX);
      return QPoint(relativeX, pos.y());
    }
    int widgetScrollY = m_mediaScrollArea->verticalScrollBar()->value();
    int viewportHeight = m_mediaScrollArea->viewport()->height();
    // Convert clamped scroll position to logical scroll position with viewport
    // for precise endpoint mapping (scrollbar max reaches end of collection)
    int logicalScrollY = m_metrics.toLogicalScrollY(widgetScrollY, viewportHeight);
    // Widget appears at (logicalY - logicalScrollY) pixels from viewport top,
    // which means placing it at widgetScrollY + (logicalY - logicalScrollY)
    // in container coordinates
    int relativeY = widgetScrollY + (pos.y() - logicalScrollY);
    return QPoint(pos.x(), relativeY);
  }

  return pos;
}
