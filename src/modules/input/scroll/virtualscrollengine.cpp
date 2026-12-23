// VirtualScrollEngine: drives virtual-scrolling layout, container lifecycle,
// and widget materialization for ScrollManager. Promoted from
// scrollmanagervirtual.cpp.
#include "virtualscrollengine.h"

#include "applicationcontext.h"
#include "arrowkeyscrollhelper.h"
#include "artworkutils.h"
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
#include "scrollmanager.h"
#include "searchloadingoverlay.h"
#include "searchmanager.h"
#include "selectioncoordinator.h"
#include "selectiondisplaymanager.h"
#include "selectionoverlaymanager.h"
#include "selectionstatetracker.h"
#include "textzoom.h"
#include "timerutils.h"
#include "virtualcontainermanager.h"
#include "virtualscrollmath.h"
#include "widgetpoolmanager.h"

#include <algorithm>
#include <QApplication>
#include <QElapsedTimer>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QtGlobal>
#include <QWidget>

#include <QLoggingCategory>
Q_DECLARE_LOGGING_CATEGORY(lcScrollManager)
#define debugLog(msg)                                                                              \
  do {                                                                                             \
    if (lcScrollManager().isDebugEnabled()) {                                                      \
      qCDebug(lcScrollManager) << msg;                                                             \
    }                                                                                              \
  } while (0)

VirtualScrollEngine::VirtualScrollEngine(ScrollManager *owner) : QObject(owner), m_owner(owner) {}

void VirtualScrollEngine::updateVirtualView() {
  if (m_owner->m_destroying || QApplication::closingDown()) {
    return;
  }
  if ((!m_owner->m_virtualContainer) || (!m_owner->m_mediaScrollArea)) {
    if (m_owner->m_emptyViewDebugBudget > 0) {
      --m_owner->m_emptyViewDebugBudget;
      debugLog("updateVirtualView: early return - missing container/scrollArea "
               "(virtualContainer="
               << static_cast<bool>(m_owner->m_virtualContainer)
               << " scrollArea=" << static_cast<bool>(m_owner->m_mediaScrollArea) << ")");
    }
    return;
  }
  if (m_owner->m_metrics.itemsPerRow <= 0) {
    if (m_owner->m_emptyViewDebugBudget > 0) {
      --m_owner->m_emptyViewDebugBudget;
      debugLog("updateVirtualView: early return - itemsPerRow<=0 (itemsPerRow="
               << m_owner->m_metrics.itemsPerRow << ")");
    }
    return;
  }

  // Perf trace — fires once per QPropertyAnimation::valueChanged step
  // during smooth scroll (~60fps), so cumulative cost matters here even
  // when each call is cheap. Drives the diagnosis for vertical-grid
  // animation jerkiness reported during Kartend-jxp5 follow-up.
  const bool perfTrace = lcPerfTrace().isDebugEnabled();
  QElapsedTimer perfWall;
  qint64 perfCalcMs = 0, perfEnsureMs = 0, perfRemoveMs = 0, perfArtMs = 0;
  if (perfTrace) {
    perfWall.start();
  }

  QElapsedTimer perfCalcTimer;
  if (perfTrace) perfCalcTimer.start();
  const NeededRange needed = calculateNeededIndices();
  if (perfTrace) perfCalcMs = perfCalcTimer.elapsed();

  if (needed.isEmpty()) {
    if (m_owner->m_emptyViewDebugBudget > 0) {
      --m_owner->m_emptyViewDebugBudget;
      debugLog("updateVirtualView: needed is EMPTY (totalItems="
               << m_owner->m_totalItems << "itemsPerRow=" << m_owner->m_metrics.itemsPerRow
               << "itemWxH=" << m_owner->m_metrics.itemWidth << "x" << m_owner->m_metrics.itemHeight
               << ")");
    }
    // An empty band still needs to evict stale widgets (e.g. the item count
    // dropped to 0); with nothing needed this releases everything.
    removeUnneededWidgets(needed);
    return;
  }

  // Detect whether the per-widget visual config changed since the last pass.
  // When it hasn't (the common smooth-scroll case), ensureWidgetForIndex skips
  // re-pushing title/font/corner/dimension setters to every visible widget and
  // only repositions them (Kartend-8ucd).
  const WidgetVisualConfig currentConfig = currentWidgetVisualConfig();
  m_widgetVisualConfigDirty = (currentConfig != m_lastWidgetVisualConfig);

  QElapsedTimer perfEnsureTimer;
  if (perfTrace) perfEnsureTimer.start();
  for (int visualIndex = needed.firstIndex; visualIndex <= needed.lastIndex; ++visualIndex) {
    ensureWidgetForIndex(visualIndex);
  }
  if (perfTrace) perfEnsureMs = perfEnsureTimer.elapsed();
  m_lastWidgetVisualConfig = currentConfig;

  if (m_owner->m_activeWidgets.isEmpty() && m_owner->m_emptyViewDebugBudget > 0) {
    --m_owner->m_emptyViewDebugBudget;
    debugLog("updateVirtualView: NO widgets materialized (needed="
             << needed.size() << "firstRow=" << m_owner->getFirstVisibleRow()
             << "lastRow=" << m_owner->getLastVisibleRow() << "totalItems=" << m_owner->m_totalItems
             << "itemsPerRow=" << m_owner->m_metrics.itemsPerRow
             << "itemWxH=" << m_owner->m_metrics.itemWidth << "x" << m_owner->m_metrics.itemHeight
             << "virtualContainer=" << static_cast<bool>(m_owner->m_virtualContainer)
             << "scrollArea=" << static_cast<bool>(m_owner->m_mediaScrollArea) << ")");
  }

  {
    QElapsedTimer t;
    if (perfTrace) t.start();
    removeUnneededWidgets(needed);
    if (perfTrace) perfRemoveMs = t.elapsed();
  }
  {
    QElapsedTimer t;
    if (perfTrace) t.start();
    updateArtworkIfAllowed();
    if (perfTrace) perfArtMs = t.elapsed();
  }

  if (m_owner->m_overlayManager) {
    if (m_owner->m_overlayManager->isForceVisible() && m_owner->m_selectionState->hasSelection()) {
      m_owner->refreshSelectionOverlayState();
    }
    // QPropertyAnimation::valueChanged drives updateVirtualView at ~60 Hz
    // during smooth scroll. QWidget::raise() does a full re-stacking and
    // emits a paint on the overlay + siblings — skip it on animation
    // frames where the selection hasn't moved (Kartend-eukc). Whenever
    // the committed index actually changes, the overlay is re-raised and
    // its sibling order is published again.
    const int committedIndex = m_owner->m_selectionState->committedSelectedIndex();
    if (committedIndex != m_lastRaisedSelectionIndex) {
      m_owner->m_overlayManager->raise();
      m_lastRaisedSelectionIndex = committedIndex;
    }
  }

  if (perfTrace) {
    // Log every call (no >Nms filter) — we need to count frequency, not just
    // tail values. Round-13 trace produced only 5 lines here vs 49 artwork
    // batches; need to confirm whether updateVirtualView really runs 5x or
    // we're filtering out many sub-2ms calls.
    const qint64 total = perfWall.elapsed();
    // Inter-call interval — diagnoses Qt animation timer drift on Wayland
    // (Kartend-9q8d round 4). If updateVirtualView fires from
    // QPropertyAnimation::valueChanged at vsync intervals (~16.67ms on
    // 60Hz), drift will show up here as variance — values jumping 12 / 18 /
    // 14 / 21 ms instead of a clean ~16ms cadence. Even cadence + still
    // jerky == paint pipeline; uneven cadence == animation timer drift.
    static thread_local QElapsedTimer s_interval;
    static thread_local bool s_intervalStarted = false;
    qint64 intervalMs = -1;
    if (s_intervalStarted) {
      intervalMs = s_interval.elapsed();
    } else {
      s_intervalStarted = true;
    }
    s_interval.restart();
    qCDebug(lcPerfTrace).nospace()
        << "VirtualScrollEngine::updateVirtualView: total=" << total << " interval=" << intervalMs
        << " (calc=" << perfCalcMs << " ensure=" << perfEnsureMs << " remove=" << perfRemoveMs
        << " art=" << perfArtMs << ") needed=" << needed.size()
        << " active=" << m_owner->m_activeWidgets.size();
  }
}

auto VirtualScrollEngine::calculateNeededIndices() const -> NeededRange {
  // Kartend-gro2: rows are contiguous and item indices are monotonic, so the
  // needed widgets form a single half-open band (no per-index QSet).
  // Kartend-tacgk: the overscan + clamp arithmetic lives in the pure,
  // unit-tested VirtualScrollMath::neededIndexBand; here we just feed it the
  // current viewport rows and collection size from the owning ScrollManager.
  const VirtualScrollMath::IndexBand band = VirtualScrollMath::neededIndexBand(
      m_owner->getFirstVisibleRow(), m_owner->getLastVisibleRow(), m_owner->m_metrics.itemsPerRow,
      m_owner->m_totalItems);
  return NeededRange{band.firstIndex, band.lastIndex};
}

// WIDGETREL diagnostic: a released widget loses its artwork (the pool's reset
// clears storedPixmap), so it comes back as a placeholder until the debounced
// artwork pass repaints it — visible as a flash. Each release SITE logs its
// reason and count so the trigger can be named instead of guessed at.
// Enable with QT_LOGGING_RULES='kartend.scrollmanager.debug=true'.
void VirtualScrollEngine::removeUnneededWidgets(const NeededRange &needed) {
  // Kartend-16al4: the visible-row range is constant across this pass, so
  // compute it once (lazily, only if something is actually evicted) and hand it
  // to releaseWidget instead of having each call recompute getVisibleRowRange.
  int visibleRows = -1;
  int releasedCount = 0;
  for (auto it = m_owner->m_activeWidgets.begin(); it != m_owner->m_activeWidgets.end();
       /* advance inside */) {
    if (!needed.contains(it.key())) {
      if (ItemWidget *widget = it.value()) {
        if (visibleRows < 0) {
          visibleRows = (m_owner->getLastVisibleRow() - m_owner->getFirstVisibleRow()) + 1;
        }
        m_owner->releaseWidget(widget, visibleRows);
        m_owner->m_widgetToIndex.remove(widget);
        ++releasedCount;
      }
      it = m_owner->m_activeWidgets.erase(it);
    } else {
      ++it;
    }
  }
  if (releasedCount > 0) {
    qCDebug(lcScrollManager).nospace()
        << "WIDGETREL reason=evicted-outside-band n=" << releasedCount
        << " band=" << needed.firstIndex << ".." << needed.lastIndex
        << " rows=" << m_owner->getFirstVisibleRow() << ".." << m_owner->getLastVisibleRow()
        << " perRow=" << m_owner->m_metrics.itemsPerRow;
  }
}

void VirtualScrollEngine::updateArtworkIfAllowed() {
  IArtworkManager *art = m_owner->m_ctx ? m_owner->m_ctx->artworkManager() : nullptr;
  InteractionStateHolder *state = m_owner->m_ctx ? m_owner->m_ctx->interactionState() : nullptr;
  if (!QApplication::closingDown() && art) {
    const bool suppressArtwork = state && state->artwork().suppressArtwork;
    const bool allowDuringSelection = state && state->artwork().allowDuringSelection;
    if (!suppressArtwork || allowDuringSelection) {
      // Route through the debounced TimerCoordinator (100ms) instead of
      // calling updateViewportArtwork() directly (Kartend-9q8d). This is
      // called from updateVirtualView, which fires on every animation
      // step (~60Hz during a smooth scroll) — the previous direct call
      // accumulated to 312ms of GUI-thread time per scroll session, with
      // 4 outlier frames at 45-65ms each that the user perceived as
      // jerkiness. Coalescing multiple per-frame triggers into one
      // trailing-edge update flattens those spikes. Trade-off: during
      // continuous scroll (longer than the debounce window) art doesn't
      // load until the user stops; that's the same UX as the existing
      // async load (which was already 'popping in' after worker decode).
      art->scheduleViewportUpdate();
    }
  }
}

void VirtualScrollEngine::enforceScrollContentConstraints() {
  if ((!m_owner->m_gridContainer) || (!m_owner->m_mediaScrollArea)) {
    return;
  }
  // Use totalHeight (clamped to Qt's QWIDGETSIZE_MAX) for container.
  // Scrollbar stays at clamped range - scroll scaling maps to logical
  // positions.
  m_owner->m_gridContainer->setMinimumHeight(m_owner->m_metrics.totalHeight);
  m_owner->m_gridContainer->setMaximumHeight(m_owner->m_metrics.totalHeight);
  // in Horizontal mode the long axis is X, so pin the container's
  // width too so the scroll area's horizontal scrollbar reflects the full
  // collection extent. Other modes leave width up to layout / VirtualContainerManager.
  if (m_owner->m_metrics.isHorizontal) {
    m_owner->m_gridContainer->setMinimumWidth(m_owner->m_metrics.totalWidth);
    m_owner->m_gridContainer->setMaximumWidth(m_owner->m_metrics.totalWidth);
  }
}

void VirtualScrollEngine::recreateLayout() {
  // m_owner is a QPointer (Kartend-kovt); cache to a raw alias so the
  // clang-analyzer flow analysis doesn't re-assume null after each
  // intermediate member-function call (which it can't prove leaves the
  // back-pointer intact even though Qt's parent ownership guarantees it).
  ScrollManager *owner = m_owner.data();
  if (!owner) {
    return;
  }
  if (owner->m_dataManager->filePaths().isEmpty() &&
      owner->m_dataManager->subcollections().isEmpty()) {
    return;
  }
  calculateVirtualMetrics();
  positionVirtualContainer();
  bool isListMode = (owner->m_context.config.viewType == ViewType::List);
  int fontSize = isListMode ? owner->m_context.config.listView.listFontSize
                            : owner->m_context.config.gridLayout.fontSize;
  // scale before push so item titles match the active zoom.
  fontSize = TextZoom::zoomedFontSize(fontSize);
  for (auto it = owner->m_activeWidgets.begin(); it != owner->m_activeWidgets.end(); ++it) {
    ItemWidget *widget = it.value();
    if (!widget) {
      continue;
    }
    widget->setHideTitles(owner->m_context.config.hideTitles);
    widget->setHideSubcollectionTitles(owner->m_context.config.hideSubcollectionTitles);
    widget->setFontSize(fontSize);
    widget->setCornerRadius(owner->m_context.config.gridLayout.cornerRadius);
    widget->setItemDimensions(owner->m_metrics.itemWidth, owner->m_metrics.itemHeight);
    // Kartend-ari1x: the tile PITCH, which is what neighbours are actually
    // spaced by. Only differs from the cell under negative spacing, and that is
    // the case where artwork could otherwise grow into the next tile.
    widget->setGridPitch(owner->m_metrics.itemWidth + owner->m_metrics.horizontalSpacing,
                         owner->m_metrics.itemHeight + owner->m_metrics.verticalSpacing);
    QPoint position = owner->getItemPosition(it.key());
    widget->setGeometry(position.x(), position.y(), owner->m_metrics.itemWidth,
                        owner->m_metrics.itemHeight);
  }
  updateVirtualView();
}

void VirtualScrollEngine::centerHorizontalScrollbar() {
  positionVirtualContainer();
}

void VirtualScrollEngine::handleLayoutChange() {
  if (m_owner->m_destroying || QApplication::closingDown()) {
    return;
  }

  // Kartend-8pxzi: compute the new metrics FIRST, then release only when the
  // change is STRUCTURAL. A released widget loses its artwork — the pool's
  // reset clears storedPixmap — so it comes back a placeholder until the
  // debounced artwork pass repaints it ~100ms later. Releasing everything on a
  // geometry-only relayout therefore flashes every visible tile at once.
  //
  // Dragging the details-pane divider lands here via DetailsPaneManager ->
  // scheduleLayoutUpdate -> MainWindow::onArtworkLayoutUpdateRequested, and it
  // is purely geometric: the widgets are structurally identical, only their
  // positions move. Measured in the guest before this gate, one drag emitted
  // `WIDGETREL reason=handleLayoutChange-release-ALL n=35` — all 35 live tiles.
  // Same shape as the gate 651ff1a4 added one layer up in
  // ScrollManager::eventFilter.
  const GridMetrics previous = m_owner->m_metrics;
  const std::optional<ViewType> previousViewType = m_lastLaidOutViewType;
  calculateVirtualMetrics();
  const GridMetrics &current = m_owner->m_metrics;
  const ViewType currentViewType = m_owner->m_context.config.viewType;
  m_lastLaidOutViewType = currentViewType;

  // What actually demands FRESH widgets: a view-type switch (list mode builds
  // no image label, so construction differs) or a change in the per-widget
  // geometry the factory bakes in at configure time. A wider sidebar or a
  // narrower grid is neither — updateVirtualView's ensureWidgetForIndex
  // already repositions every live widget on each pass, so a reflow suffices
  // and the artwork survives.
  const bool structural = !previousViewType.has_value() || *previousViewType != currentViewType ||
                          previous.isHorizontal != current.isHorizontal ||
                          previous.itemsPerRow != current.itemsPerRow ||
                          previous.itemWidth != current.itemWidth ||
                          previous.itemHeight != current.itemHeight;

  if (structural) {
    const int visibleRows = (m_owner->getLastVisibleRow() - m_owner->getFirstVisibleRow()) + 1;
    qCDebug(lcScrollManager).nospace()
        << "WIDGETREL reason=handleLayoutChange-release-ALL n=" << m_owner->m_activeWidgets.size();
    for (auto it = m_owner->m_activeWidgets.begin(); it != m_owner->m_activeWidgets.end(); ++it) {
      if (ItemWidget *widget = it.value()) {
        m_owner->releaseWidget(widget, visibleRows);
      }
    }
    m_owner->clearActiveWidgets();
  } else {
    qCDebug(lcScrollManager).nospace()
        << "WIDGETREL reason=handleLayoutChange-geometry-only-KEPT n="
        << m_owner->m_activeWidgets.size();
  }

  // Update factory with new metrics before creating widgets
  // Critical for view type changes where item dimensions differ significantly
  if (m_owner->m_widgetFactory) {
    m_owner->m_widgetFactory->setMetrics(m_owner->m_metrics);
  }

  positionVirtualContainer();
  updateVirtualView();

  // Clear user scroll state after layout change - scroll position changes
  // during resize should not block subsequent programmatic centering
  if (auto *state = m_owner->m_ctx ? m_owner->m_ctx->interactionState() : nullptr) {
    state->scroll().userScrollActive = false;
  }
}

void VirtualScrollEngine::recalculateContainerMetrics() {
  if (!m_owner->m_virtualContainer) {
    return;
  }
  calculateVirtualMetrics();
  positionVirtualContainer();
  updateVirtualView();
}

void VirtualScrollEngine::forceVirtualViewUpdate() {
  calculateVirtualMetrics();
  positionVirtualContainer();
  updateVirtualView();
}

void VirtualScrollEngine::preCalculateLayout() {
  calculateVirtualMetrics();
  positionVirtualContainer();
}

// Create the virtual container without showing it immediately
void VirtualScrollEngine::createVirtualContainer() {
  if (!m_owner->m_containerManager) {
    return;
  }

  m_owner->m_containerManager->createContainer();
  m_owner->m_virtualContainer = m_owner->m_containerManager->container();

  connectScrollEvents();
  positionVirtualContainer();

  // Create or update list header for list view mode
  m_owner->updateListHeader();
}

// Forwarder: list-header rendering lives on SelectionDisplayManager. Sync the
// virtual container pointer first since it changes across collection reloads.
void VirtualScrollEngine::primeLayoutFor(const CollectionConfig &config) {
  if ((!m_owner->m_gridContainer) || (!m_owner->m_mediaScrollArea)) {
    return;
  }
  m_owner->m_context.config = config;
  // Update factory context so new widgets get correct settings (corner radius,
  // etc.)
  if (m_owner->m_widgetFactory) {
    m_owner->m_widgetFactory->setCollectionContext(m_owner->m_context);
  }
  // settings save calls primeLayoutFor with the updated config.
  // Re-push the source data + context so the FilterManager's hideMissingArtwork
  // baseline reflects the new toggle, then either rebuild the artwork-only
  // baseline (when no other filter is active) or re-run the active search /
  // subcollection filter so the new predicate composes with it. The
  // FilterManager re-runs the filter of the kind that is active: re-applying
  // currentFilter() as a text search turned a subcollection filter into a
  // search on the subcollection's name (Kartend-3ve3n).
  if (m_owner->m_filterManager && m_owner->m_dataManager) {
    m_owner->m_filterManager->setSourceData(
        &m_owner->m_dataManager->filePaths(), &m_owner->m_dataManager->fileNames(),
        &m_owner->m_dataManager->filePathToDisplayName(), &m_owner->m_dataManager->subcollections(),
        &m_owner->m_dataManager->virtualFolders(),
        m_owner->m_dataManager->unifiedConcatToActualMap());
    m_owner->m_filterManager->setContext(m_owner->m_context);
    m_owner->m_filterManager->reapplyActiveFilter();
    // Unfiltered fallback is the store's full count — virtual folders included.
    m_owner->m_totalItems = m_owner->m_filterManager->isFiltered()
                                ? m_owner->m_filterManager->filteredCount()
                                : m_owner->m_dataManager->totalItemCount();
    // Kartend-l66sn: if that clearFilter established (or refreshed) the
    // artwork-only baseline, the pass may have run fail-open — over empty
    // pre-sized rows, or against a cold artwork cascade. Arm the debounced
    // refresh HERE, at the one place the baseline reliably comes into being:
    // the data-arrival triggers cannot cover a store served entirely from
    // the warm cache, and the refresh's own settled-retry loop takes it from
    // this arming to the authoritative prune.
    if (m_owner->m_filterManager->isFiltered() &&
        m_owner->m_filterManager->currentFilter().isEmpty() && m_owner->m_baselineRefilterTimer) {
      m_owner->m_baselineRefilterTimer->trigger();
    }
  }
  int savedTotal = m_owner->m_totalItems;
  m_owner->m_totalItems = 0;
  calculateVirtualMetrics();
  // Update factory metrics after calculation - critical for list mode where
  // itemWidth depends on viewport width calculated in calculateVirtualMetrics()
  if (m_owner->m_widgetFactory) {
    m_owner->m_widgetFactory->setMetrics(m_owner->m_metrics);
  }
  if (!m_owner->m_virtualContainer) {
    createVirtualContainer();
  }
  positionVirtualContainer();
  m_owner->m_totalItems = savedTotal;
}

// Positions virtual scrolling container with alignment and overflow handling
void VirtualScrollEngine::positionVirtualContainer() {
  if (!m_owner->m_containerManager || !m_owner->m_virtualContainer) {
    return;
  }

  bool isFiltered = m_owner->m_filterManager && m_owner->m_filterManager->isFiltered();

  ContainerPositionParams params;
  params.totalWidth = m_owner->m_metrics.totalWidth;
  params.totalHeight = m_owner->m_metrics.totalHeight;
  params.itemsPerRow = m_owner->m_metrics.itemsPerRow;
  params.totalItems = m_owner->m_totalItems;
  params.alignment = m_owner->getCurrentAlignment();
  params.isFiltered = isFiltered;
  params.isHorizontal = m_owner->m_metrics.isHorizontal;
  params.isList = (m_owner->m_context.config.viewType == ViewType::List);
  // The DB-backed search modes bypass FilterManager (isFiltered stays false)
  // and reload the view with only the matches — ask SearchManager directly.
  SearchManager *search = m_owner->m_ctx ? m_owner->m_ctx->searchManager() : nullptr;
  params.isSearch = (search != nullptr) && search->isSearchActive();
  // Dead width per side of the content block, taken from a REAL materialized
  // cell rather than recomputing the art-size formula here — that formula
  // depends on font metrics (itemwidgetpaint reserves three text lines), and
  // a second copy of it would drift the moment either side changed. Zero
  // before anything is materialized, which simply keeps the previous
  // cell-box alignment for that first pass.
  // Left at the struct's -1 ("not measured") when the pool is empty, which it
  // is for a beat during any relayout. Reporting 0 there told the container
  // manager the inset had genuinely changed and cost it the held position.
  for (ItemWidget *w : m_owner->m_activeWidgets) {
    if (!w || w->artworkSize() <= 0) continue;
    params.contentInset = qMax(0, (m_owner->m_metrics.itemWidth - w->artworkSize()) / 2);
    break;
  }

  m_owner->m_containerManager->positionContainer(params);

  // Update list header position after container is positioned to ensure
  // header x-position matches the container's final position
  m_owner->updateListHeader();
}

// Cleans up the virtual container and persistent selection overlay resources
void VirtualScrollEngine::cleanupVirtualContainer() {
  debugLog("cleanupVirtualContainer called!");
  if (m_owner->m_containerManager) {
    m_owner->m_containerManager->cleanupContainer();
  }
  m_owner->m_virtualContainer = nullptr;
  // Note: Don't delete the list header here - it persists across collection
  // reloads and is parented to the viewport (not the virtual container)
}

void VirtualScrollEngine::calculateVirtualMetrics() {
  // Before show, Qt supplies a placeholder viewport size. The resize
  // handler recalculates once the layout has assigned real space.
  const auto *area = m_owner->m_mediaScrollArea;
  const QSize viewport = area && area->isVisible() ? area->viewport()->size() : QSize{};
  m_owner->m_metrics =
      GridLayoutCalculator::calculateMetrics(m_owner->m_context.config, m_owner->m_totalItems,
                                             m_owner->m_sidebarShrinkingActive, viewport);

  if (m_owner->m_context.config.viewType == ViewType::List && m_owner->m_mediaScrollArea &&
      m_owner->m_containerManager) {
    // The viewport resize path recalculates these metrics when docked chrome
    // changes width. Use the same usable width as container positioning.
    const int width = m_owner->m_containerManager->getEffectiveViewportWidth();
    m_owner->m_metrics.totalWidth = width;
    m_owner->m_metrics.actualGridWidth = width;
    m_owner->m_metrics.itemWidth = width - 2 * m_owner->m_metrics.margins;
    if (m_owner->m_widgetFactory) {
      m_owner->m_widgetFactory->setMetrics(m_owner->m_metrics);
    }
  }

  // Shrink the virtual container width when the entire grid fits in a
  // single partial row. Without this, totalWidth always reflects a full
  // itemsPerRow-wide row, so a centered container ends up looking left-
  // aligned because the partial widgets occupy slots 0..N-1 of a wider
  // block. Applies to both naturally small collections (e.g. a parent
  // showing only 3 subcollections at gridWidth=7) and search-filtered
  // result sets.
  if (m_owner->m_totalItems > 0 && m_owner->m_totalItems < m_owner->m_metrics.itemsPerRow) {
    m_owner->m_metrics =
        GridLayoutCalculator::adjustForFilter(m_owner->m_metrics, m_owner->m_totalItems);
  }

  // Note: updateListHeader() is called separately AFTER
  // positionVirtualContainer() to ensure header x-position matches the
  // container's final position
}

// Connects scrollbars to update logic and sets user scroll activity properties
void VirtualScrollEngine::connectScrollEvents() {
  if (m_owner->m_scrollEventHandler) {
    m_owner->m_scrollEventHandler->connectEvents();
  }
}

void VirtualScrollEngine::disconnectScrollEvents() {
  if (m_owner->m_scrollEventHandler) {
    m_owner->m_scrollEventHandler->disconnectEvents();
  }
}

// Snapshots the visual config currently applied to materialized widgets. Must
// stay in lockstep with the setters in ensureWidgetForIndex's existing-widget
// branch so a real config change is detected as a signature change.
VirtualScrollEngine::WidgetVisualConfig VirtualScrollEngine::currentWidgetVisualConfig() const {
  WidgetVisualConfig cfg;
  if (!m_owner) {
    return cfg;
  }
  const bool isListMode = (m_owner->m_context.config.viewType == ViewType::List);
  // m_owner is null-guarded by the early return above, so these reads are safe;
  // clang's analyzer loses that non-null constraint across the ?: and reports a
  // false NullDereference here.
  // NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
  const int rawFont = isListMode ? m_owner->m_context.config.listView.listFontSize
                                 : m_owner->m_context.config.gridLayout.fontSize;
  cfg.hideTitles = m_owner->m_context.config.hideTitles;
  cfg.hideSubcollectionTitles = m_owner->m_context.config.hideSubcollectionTitles;
  cfg.fontSize = TextZoom::zoomedFontSize(rawFont);
  cfg.cornerRadius = m_owner->m_context.config.gridLayout.cornerRadius;
  cfg.itemWidth = m_owner->m_metrics.itemWidth;
  cfg.itemHeight = m_owner->m_metrics.itemHeight;
  return cfg;
}

// Ensures a widget exists for the visual index; orders click handling to emit
// first so InteractionManager controls selection and scrolling
// subcollections and media items
void VirtualScrollEngine::ensureWidgetForIndex(int visualIndex) {
  if (visualIndex < 0 || visualIndex >= m_owner->m_totalItems) {
    return;
  }
  if (!m_owner->m_virtualContainer) {
    return;
  }

  ItemWidget *existing = m_owner->m_activeWidgets.value(visualIndex, nullptr);
  if (existing) {
    if (!existing->isVisible()) {
      existing->show();
    }
    // On smooth-scroll frames the visual config is unchanged, so only the
    // geometry below needs updating; skip the (otherwise-redundant, though
    // individually early-out-guarded) title/font/corner/dimension setters
    // (Kartend-8ucd). m_widgetVisualConfigDirty is recomputed once per
    // updateVirtualView pass.
    if (m_widgetVisualConfigDirty) {
      bool isListMode = (m_owner->m_context.config.viewType == ViewType::List);
      int fontSize = isListMode ? m_owner->m_context.config.listView.listFontSize
                                : m_owner->m_context.config.gridLayout.fontSize;
      // same as the bulk-update branch above.
      fontSize = TextZoom::zoomedFontSize(fontSize);
      existing->setHideTitles(m_owner->m_context.config.hideTitles);
      existing->setHideSubcollectionTitles(m_owner->m_context.config.hideSubcollectionTitles);
      existing->setFontSize(fontSize);
      existing->setCornerRadius(m_owner->m_context.config.gridLayout.cornerRadius);
      existing->setItemDimensions(m_owner->m_metrics.itemWidth, m_owner->m_metrics.itemHeight);
      // Kartend-ari1x — see the sibling call in the reconfigure path above.
      existing->setGridPitch(m_owner->m_metrics.itemWidth + m_owner->m_metrics.horizontalSpacing,
                             m_owner->m_metrics.itemHeight + m_owner->m_metrics.verticalSpacing);
    }
    QPoint position = m_owner->getItemPosition(visualIndex);
    existing->setGeometry(position.x(), position.y(), m_owner->m_metrics.itemWidth,
                          m_owner->m_metrics.itemHeight);
    return;
  }

  int actualIndex = m_owner->getFilteredIndex(visualIndex);
  if (actualIndex < 0) {
    return;
  }

  ItemWidget *itemWidget = nullptr;

  if (m_owner->m_widgetFactory) {
    // Classify through the store's unified-aware helpers instead of raw band
    // arithmetic: when unified sort is active, actual indices are positions in
    // the permuted list, so `actualIndex < subCount` misclassifies items.
    ScrollDataStore *store = m_owner->m_dataManager;
    if (store->isSubcollectionIndex(actualIndex)) {
      int subcollectionIndex = store->subcollectionIndexFromActual(actualIndex);
      itemWidget = m_owner->m_widgetFactory->createSubcollectionWidget(subcollectionIndex);
    } else if (store->isVirtualFolderIndex(actualIndex)) {
      QString folderPath = store->virtualFolderFromActual(actualIndex);
      itemWidget = m_owner->m_widgetFactory->createVirtualFolderWidget(folderPath);
    } else {
      // Media item (including not-yet-loaded placeholder rows, whose
      // mediaIndex resolves the same way the old band arithmetic did).
      int mediaIndex = store->mediaIndexFromActual(actualIndex);
      int collectionIndex = m_owner->m_context.currentIndex;
      itemWidget = m_owner->m_widgetFactory->createMediaWidget(mediaIndex, collectionIndex);
    }
  }

  if (itemWidget) {
    QPoint position = m_owner->getItemPosition(visualIndex);
    itemWidget->setGeometry(position.x(), position.y(), m_owner->m_metrics.itemWidth,
                            m_owner->m_metrics.itemHeight);
    // Set row index for alternating background colors in list mode
    int rowIndex = GridUtils::computeItemRow(visualIndex, m_owner->m_metrics.itemsPerRow);
    itemWidget->setRowIndex(rowIndex);
    itemWidget->show();

    // Restore selection state if this widget corresponds to the currently
    // selected index
    if (visualIndex == m_owner->m_selectionState->committedSelectedIndex()) {
      itemWidget->setSelected(true);
    }

    // Connect artwork preview signal for list mode. Kartend-5o9bb: this is
    // intentionally NOT cleared in WidgetPoolManager::disconnectAll — unlike the
    // double-click signals, it's a persistent connection that relies on
    // Qt::UniqueConnection + the stable m_owner (ScrollManager) receiver to stay
    // exactly-once across widget reuse. If the receiver ever becomes per-acquire,
    // move this into disconnectAll for symmetry.
    connect(itemWidget, &ItemWidget::artworkPreviewRequested, m_owner,
            &ScrollManager::onArtworkPreviewRequested, Qt::UniqueConnection);

    m_owner->insertActiveWidget(visualIndex, itemWidget);
  }
}

void VirtualScrollEngine::reconfigureArtworkForActiveWidgets() {
  IArtworkManager *art = m_owner->m_ctx ? m_owner->m_ctx->artworkManager() : nullptr;
  if (!m_owner->m_widgetFactory || !art) {
    return;
  }

  // Re-configure artwork for active widgets that may not have gotten
  // artwork paths on initial creation (directories weren't cached yet).
  // Skip widgets that already have artwork to avoid redundant work.
  // Use forceDirectLookup=true since prewarm has warmed the OS dentry cache.
  int reconfigured = 0;
  int skipped = 0;
  for (auto it = m_owner->m_activeWidgets.begin(); it != m_owner->m_activeWidgets.end(); ++it) {
    ItemWidget *widget = it.value();
    if (!widget) {
      continue;
    }
    // Skip if widget already has artwork loaded or pending
    if (art->hasArtworkForWidget(widget)) {
      ++skipped;
      continue;
    }
    QString filePath = widget->getFilePath();
    if (filePath.isEmpty()) {
      continue;
    }
    // Force direct lookup - prewarm has warmed the OS filesystem cache
    m_owner->m_widgetFactory->configureArtworkForWidget(widget, filePath,
                                                        /*forceDirectLookup=*/true);
    ++reconfigured;
  }

  qCDebug(lcPerfTrace) << "reconfigureArtworkForActiveWidgets: reconfigured=" << reconfigured
                       << "skipped=" << skipped;
  // Trigger viewport update to load the newly-configured artwork
  art->scheduleViewportUpdate();
}

// Returns the virtual folder path for a visual index, or empty string if not a
// virtual folder
auto VirtualScrollEngine::virtualFolderPathForVisualIndex(int visualIndex) const -> QString {
  int actualIndex = m_owner->getFilteredIndex(visualIndex);
  return m_owner->m_dataManager->virtualFolderFromActual(actualIndex);
}

// Returns the underlying path for a visual index; delegates to DatabaseManager
// for path resolution
auto VirtualScrollEngine::filePathForVisualIndex(int visualIndex) const -> QString {
  int actualIndex = m_owner->getFilteredIndex(visualIndex);
  int mediaIndex = m_owner->m_dataManager->mediaIndexFromActual(actualIndex);
  if (mediaIndex < 0) {
    return {};
  }

  const QString rawEntry = m_owner->m_dataManager->rawFilePath(mediaIndex);
  if (rawEntry.isEmpty()) {
    return {};
  }

  IDatabaseManager *db = m_owner->m_ctx ? m_owner->m_ctx->databaseManager() : nullptr;
  if (!db) {
    return {};
  }
  return db->resolveFilePath(rawEntry, m_owner->m_context);
}
