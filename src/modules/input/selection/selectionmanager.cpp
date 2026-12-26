// Owns selection state and coordinates selection operations with visual
// feedback.
#include "selectionmanager.h"

#include <QApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QLineEdit>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QWidget>

#include "applicationcontext.h"
#include "collection/collectionconfig.h"
#include "collection/collectionhierarchycache.h"
#include "collection/hierarchyhelpers.h"
#include "collection/validationhelpers.h"
#include "ianimationmanager.h"
#include "iartworkmanager.h"
#include "idetailspane.h"
#include "idetailspanemanager.h"
#include "imousemanager.h"
#include "inavigationmanager.h"
#include "interactionstateholder.h"
#include "isessionmanager.h"
#include "isettingsmanager.h"
#include "itemwidget.h"
#include "iviewportmanager.h"
#include "scrollmanager.h"
#include "selectionhelpers.h"
#include "uiconstants/timing.h"

#include <QLoggingCategory>
// Default to warning — persistSelection fires per grid move, which
// generates a stderr write per navigation step when logging rules
// are enabled. Opt in via
// `KARTEND_LOG_RULES=kartend.selectionmanager.debug=true`.
Q_LOGGING_CATEGORY(lcSelectionManager, "kartend.selectionmanager", QtWarningMsg)
#define debugLog(msg)                                                                              \
  do {                                                                                             \
    if (lcSelectionManager().isDebugEnabled()) {                                                   \
      qCDebug(lcSelectionManager) << msg;                                                          \
    }                                                                                              \
  } while (0)

// SelectionManagerSetup getter definitions (non-manager fields only).
SETUP_GETTER_DEF_UI_SAME(SelectionManagerSetup, IDetailsPane *, Sidebar, sidebar)
SETUP_GETTER_DEF_UI_SAME(SelectionManagerSetup, QWidget *, ItemsPage, itemsPage)
SETUP_GETTER_DEF_UI_SAME(SelectionManagerSetup, QWidget *, GridContainer, gridContainer)
SETUP_GETTER_DEF_UI_SAME(SelectionManagerSetup, QScrollArea *, ItemScrollArea, itemScrollArea)
SETUP_GETTER_DEF_COL_SAME(SelectionManagerSetup, QList<CollectionConfig> *, Collections,
                          collections)
SETUP_GETTER_DEF_COL_SAME(SelectionManagerSetup, const int *, CurrentCollectionIndex,
                          currentCollectionIndex)
SETUP_GETTER_DEF_COL_SAME(SelectionManagerSetup, const CollectionHierarchyCache *, HierarchyCache,
                          hierarchyCache)
SETUP_GETTER_DEF_UI_SAME(SelectionManagerSetup, QLineEdit *, SearchBar, searchBar)

SelectionManager::SelectionManager(QObject *parent) : QObject(parent) {}

SelectionManager::~SelectionManager() = default;

void SelectionManager::setupReferences(const SelectionManagerSetup &setup) {
  m_ctx = setup.ctx;
  // SelectionManager proxies all selection-restore state through ctx, so the
  // InteractionStateHolder must be wired before setup. Failing fast here is
  // far easier to diagnose than a null deref deep in a click handler.
  Q_ASSERT(state());

  // UI elements - use getters with ctx fallback
  m_MetadataSidebar = setup.getSidebar();
  m_itemsPage = setup.getItemsPage();
  m_gridContainer = setup.getGridContainer();
  m_itemScrollArea = setup.getItemScrollArea();
  m_collections = setup.getCollections();
  m_currentCollectionIndex = setup.getCurrentCollectionIndex();
  m_hierarchyCache = setup.getHierarchyCache();
  m_searchBar = setup.getSearchBar();
}

bool SelectionManager::isRestoringSelection() const {
  assertMainThread();
  return state()->selectionRestore().restoring;
}

int SelectionManager::targetRestoreIndex() const {
  assertMainThread();
  return state()->selectionRestore().targetIndex;
}

void SelectionManager::setRestoringSelection(bool restoring) {
  assertMainThread();
  state()->selectionRestore().restoring = restoring;
}

void SelectionManager::setTargetRestoreIndex(int index) {
  assertMainThread();
  state()->selectionRestore().targetIndex = index;
}

void SelectionManager::setForceImmediateCenter(bool force) {
  assertMainThread();
  state()->selectionRestore().forceImmediateCenter = force;
}

bool SelectionManager::forceImmediateCenter() const {
  assertMainThread();
  return state()->selectionRestore().forceImmediateCenter;
}

void SelectionManager::setSelectedIndex(int index) {
  m_selectedItemIndex = index;
}

void SelectionManager::notifySelectionChanged() {
  emit selectionChanged(m_selectedItemIndex);
}

void SelectionManager::setSelectedFilePath(const QString &path) {
  m_selectedFilePath = path;
}

void SelectionManager::clearWidgetSelectionStates() {
  if (!scrollData()) {
    return;
  }
  const auto &activeWidgets = scrollData()->getActiveWidgets();
  for (auto it = activeWidgets.begin(); it != activeWidgets.end(); ++it) {
    if ((it.value()) && it.value()->isSelected()) {
      it.value()->setSelected(false);
    }
  }
}

void SelectionManager::clearMetadataSidebar() {
  if (m_MetadataSidebar) {
    m_MetadataSidebar->clearMetadata();
  }
}

void SelectionManager::notifyScrollManagerOfSelection(int index) {
  if (scrollOverlay()) {
    scrollOverlay()->updateSelectionForIndex(index);
  }
}

void SelectionManager::clearSelection(bool isShuttingDown) {
  if (isShuttingDown) {
    m_selectedFilePath.clear();
    m_selectedItemIndex = -1;
    return;
  }

  if (state()) {
    state()->setHorizAnimActive(false);
    state()->nextHorizAnimGen();
    // A key or stick release can arrive after the view is replaced. Its
    // deferred index belongs to the old collection, even if it still fits.
    state()->endSelectionSuppression();
  }

  clearWidgetSelectionStates();

  m_selectedFilePath.clear();
  m_selectedItemIndex = -1;

  clearMetadataSidebar();
  notifyScrollManagerOfSelection(-1);

  emit selectionCleared();
}

void SelectionManager::clearSelectionAndFocus() {
  clearSelection();
  emit requestFocusItemsPage();
}

QList<int> SelectionManager::getSubcollections(int parentIndex) const {
  // Use cache for O(1) lookup if available
  if (m_hierarchyCache && m_hierarchyCache->isValid()) {
    return m_hierarchyCache->directChildren(parentIndex);
  }
  // Fallback to O(n) scan
  if (!m_collections) {
    return {};
  }
  return CollectionUtils::directChildrenOf(parentIndex, *m_collections);
}

void SelectionManager::updateFilePathForSelection(int index,
                                                  const QList<int> & /*subcollections*/) {
  // Use the *rendered* subcollection count, not the hierarchy-cache list:
  // during search the visible sub list is filtered (often to zero) but the
  // hierarchy-cache size still reflects the full parent. Misclassifying a
  // filtered media item as a subcollection here would clear the cached file
  // path and break subsequent launch / sidebar metadata.
  const int actualIndex = scrollSearch() ? scrollSearch()->getFilteredIndex(index) : index;
  const int renderedSubCount = scrollData() ? scrollData()->getSubcollectionCount() : 0;
  int selectedSubIdx = -1;
  if (actualIndex >= 0 && actualIndex < renderedSubCount) {
    m_selectedFilePath.clear();
    selectedSubIdx = scrollData() ? scrollData()->subcollectionIndexFromActual(actualIndex) : -1;
  } else {
    if (scrollData()) {
      QString path = scrollData()->filePathForVisualIndex(index);
      m_selectedFilePath = path;
    }
  }

  if (detailsPaneMgr()) {
    if (selectedSubIdx >= 0) {
      // A subcollection tile carries the selection — describe the child
      // collection in the pane's Item area instead of leaving the previous
      // item (or nothing) on display (Kartend-um69l).
      detailsPaneMgr()->showSubcollectionSummary(selectedSubIdx);
      return;
    }
    ItemWidget *safeWidget = nullptr;
    if (scrollData()) {
      const auto &activeWidgets = scrollData()->getActiveWidgets();
      safeWidget = activeWidgets.value(index, nullptr);
    }
    if (safeWidget) {
      if (detailsPaneMgr()->isSidebarVisible()) {
        detailsPaneMgr()->updateSidebarMetadata(safeWidget);
      }
    } else if (!m_selectedFilePath.isEmpty()) {
      // No materialized ItemWidget (Cover Flow renders its own cards) — keep
      // m_currentItemContext fresh so the info-page overlay still works.
      detailsPaneMgr()->updateSidebarMetadata(m_selectedFilePath,
                                              QFileInfo(m_selectedFilePath).completeBaseName());
    }
  }
}

void SelectionManager::persistSelection(int collectionIndex, int itemIndex, const QString &title) {
  if (!m_collections || collectionIndex < 0 || collectionIndex >= m_collections->size()) {
    return;
  }

  if (settingsMgr()) {
    settingsMgr()->setLastSelectedItem(collectionIndex, itemIndex);
  }

  // Use a stable session key that also scopes by virtual subfolder (if active).
  QString sessionKey =
      CollectionUtils::selectionSessionKeyFor((*m_collections)[collectionIndex], *m_collections);
  debugLog("[SelectionRestore] persistSelection: sessionKey=" << sessionKey << "itemIndex="
                                                              << itemIndex << "title=" << title);
  if (sessionMgr()) {
    sessionMgr()->setLastSelected(sessionKey, itemIndex, title);
  }
}

QString SelectionManager::titleForIndex(int index, const QList<int> & /*subcollections*/) const {
  const int actualIndex = scrollSearch() ? scrollSearch()->getFilteredIndex(index) : index;
  const int renderedSubCount = scrollData() ? scrollData()->getSubcollectionCount() : 0;
  if (actualIndex >= 0 && actualIndex < renderedSubCount) {
    int subIdx = scrollData() ? scrollData()->subcollectionIndexFromActual(actualIndex) : -1;
    if (m_collections && subIdx >= 0 && subIdx < m_collections->size()) {
      return (*m_collections)[subIdx].name;
    }
    return {};
  }

  QString path = m_selectedFilePath;
  if (path.isEmpty() && scrollData()) {
    path = scrollData()->filePathForVisualIndex(index);
  }
  if (!path.isEmpty()) {
    return QFileInfo(path).completeBaseName().replace('_', ' ').simplified();
  }
  return {};
}

void SelectionManager::applyWidgetSelection(ItemWidget *widget) {
  if (widget) {
    widget->setSelected(true);
  }
}

void SelectionManager::clearWidgetSelection(ItemWidget *widget) {
  if (widget) {
    widget->setSelected(false);
  }
}

ItemWidget *SelectionManager::widgetForIndex(int index) const {
  if (!scrollData()) {
    return nullptr;
  }
  const auto &activeWidgets = scrollData()->getActiveWidgets();
  return activeWidgets.value(index, nullptr);
}

bool SelectionManager::shouldTreatAsNewRow(int targetIndex, int gridWidth) const {
  if (!CollectionUtils::isInteractiveViewIndex(m_currentCollectionIndex, m_collections)) {
    return false;
  }
  return SelectionHelpers::shouldTreatAsNewRow(targetIndex, m_lastSelectedRow, gridWidth);
}

bool SelectionManager::shouldAnimateHorizontalHop(int fromIndex, int toIndex, int gridWidth) {
  return SelectionHelpers::shouldAnimateHorizontalHop(fromIndex, toIndex, gridWidth);
}

bool SelectionManager::isNewRow(int currentSelection, int newSelection, int gridWidth) {
  return SelectionHelpers::isNewRow(currentSelection, newSelection, gridWidth);
}

int SelectionManager::getCurrentGridWidth() const {
  // Prefer ScrollManager's value for filtered/nested views
  if (scrollGrid()) {
    int width = scrollGrid()->getCurrentGridWidth();
    if (width > 0) {
      return width;
    }
  }
  return CollectionUtils::getGridWidth(m_currentCollectionIndex, m_collections);
}

void SelectionManager::selectItemByIndex(int index, bool allowHorizontalScroll) {
  Q_UNUSED(allowHorizontalScroll);
  if (!scrollData() || !m_itemScrollArea ||
      !CollectionUtils::isInteractiveViewIndex(m_currentCollectionIndex, m_collections)) {
    return;
  }

  QList<int> subcollections = getSubcollections(*m_currentCollectionIndex);
  // Bound against the rendered total (as selectItemByHover does) — recomputing
  // from subs + virtual folders + file paths diverges from what is actually
  // shown under search, type filter, or a subcollection-count override.
  const int totalItems = scrollData()->getTotalItems();
  if (index < 0 || index >= totalItems) {
    return;
  }

  bool selectionChangedLocal = (index != m_selectedItemIndex);
  m_selectedItemIndex = index;

  // Always update m_lastSelectedRow when selection changes to keep state in
  // sync This was previously only updated in handleSuccessfulSelection, causing
  // stale row tracking when selection was suppressed for new-row click
  // sequences
  int gridWidth = getCurrentGridWidth();
  if (gridWidth > 0) {
    m_lastSelectedRow = index / gridWidth;
  }

  if (selectionChangedLocal && state()) {
    state()->scroll().userFreeScroll = false;
  }

  ItemWidget *widget = widgetForIndex(index);
  bool suppressed = state() && state()->click().selectionSuppressed &&
                    state()->click().pendingSelectionIndex == index;
  bool skipCenter = state() && state()->click().suppressInitialClickCenter;

  if (widget) {
    updateFilePathForSelection(index, subcollections);
    if (!suppressed) {
      handleSuccessfulSelection(index);
    }
  } else {
    trySelectWidget(index, subcollections, 0);
  }

  if (scrollOverlay()) {
    scrollOverlay()->updateSelectionForIndex(m_selectedItemIndex);
    if (state() && state()->scroll().clickHoldAdvancing) {
      scrollOverlay()->refreshSelectionOverlayState();
    }
  }
  emit selectionChanged(m_selectedItemIndex);

  if (suppressed) {
    persistSuppressedSelectionAndMaybeCenter(index, subcollections, skipCenter);
  }

  if (skipCenter && state()) {
    state()->click().suppressInitialClickCenter = false;
  }
}

void SelectionManager::selectItemByHover(int index) {
  if (!scrollData() ||
      !CollectionUtils::isInteractiveViewIndex(m_currentCollectionIndex, m_collections)) {
    return;
  }

  const int totalItems = scrollData()->getTotalItems();
  if (index < 0 || index >= totalItems || index == m_selectedItemIndex) {
    return;
  }

  m_selectedItemIndex = index;
  const int gridWidth = getCurrentGridWidth();
  if (gridWidth > 0) {
    m_lastSelectedRow = index / gridWidth;
  }
  if (state()) {
    state()->scroll().userFreeScroll = false;
  }

  const QList<int> subcollections = getSubcollections(*m_currentCollectionIndex);
  updateFilePathForSelection(index, subcollections);
  persistSelectionForIndex(*m_currentCollectionIndex, index);

  scrollOverlay()->updateSelectionForIndex(index);
  emit selectionChanged(index);
}

void SelectionManager::persistSuppressedSelectionAndMaybeCenter(int index,
                                                                const QList<int> &subcollections,
                                                                bool skipCenter) {
  bool deferCenter = state() && state()->click().deferCenterOnClick &&
                     state()->click().deferredCenterIndex == index;
  if (!deferCenter && !skipCenter) {
    emit requestCenterVertically(index, false);
  }
  int curColl = ((m_currentCollectionIndex) ? *m_currentCollectionIndex : -1);
  if ((m_collections) && curColl >= 0 && curColl < m_collections->size()) {
    QString title = titleForIndex(index, subcollections);
    persistSelection(curColl, index, title);
  }
  // Defer artwork update to allow selection animation to start smoothly
  // before triggering potentially expensive artwork loading operations
  QTimer::singleShot(UIConstants::Timing::SHORT_DELAY_MS, this, [this]() {
    if (!QApplication::closingDown() && artworkMgr()) {
      artworkMgr()->updateViewportArtwork();
    }
  });
}

void SelectionManager::handleSuccessfulSelection(int index) {
  int gridWidth = getCurrentGridWidth();
  if (gridWidth > 0) {
    m_lastSelectedRow = index / gridWidth;
  }

  const auto &restoreState = state()->selectionRestore();
  bool restoringMatch = restoreState.restoring && (index == restoreState.targetIndex);

  int currentColl = ((m_currentCollectionIndex) ? *m_currentCollectionIndex : -1);
  if ((m_collections) && currentColl >= 0 && index >= 0) {
    persistSelectionForIndex(currentColl, index);
  }
  if (QApplication::closingDown()) {
    return;
  }

  bool immediate = restoreState.forceImmediateCenter || restoringMatch;
  emit requestCenterVertically(index, immediate);
  if (scrollGrid()) {
    scrollGrid()->updateVirtualView();
  }
}

QString SelectionManager::titleForIndexInColl(int coll, int idx) const {
  if (!CollectionUtils::isValidIndex(coll, m_collections)) {
    return {};
  }

  // For the *current* collection, consult the rendered scroll data so the
  // discriminator agrees with what the user sees (sub vs media). For other
  // collections, fall back to the hierarchy-cache list since their data is
  // not currently rendered.
  const bool isCurrent = m_currentCollectionIndex && coll == *m_currentCollectionIndex;
  if (isCurrent && scrollData() && scrollSearch()) {
    const int actualIdx = scrollSearch()->getFilteredIndex(idx);
    const int renderedSubCount = scrollData()->getSubcollectionCount();
    if (actualIdx >= 0 && actualIdx < renderedSubCount) {
      int subIdx = scrollData()->subcollectionIndexFromActual(actualIdx);
      if (subIdx >= 0 && subIdx < m_collections->size()) {
        return (*m_collections)[subIdx].name;
      }
      return {};
    }
  } else {
    QList<int> subs = getSubcollections(coll);
    if (idx >= 0 && idx < subs.size()) {
      int subIdx = subs[idx];
      if (subIdx >= 0 && subIdx < m_collections->size()) {
        return (*m_collections)[subIdx].name;
      }
      return {};
    }
  }

  if (m_selectedFilePath.isEmpty()) {
    return {};
  }
  return QFileInfo(m_selectedFilePath).completeBaseName().replace('_', ' ').simplified();
}

void SelectionManager::persistSelectionForIndex(int coll, int idx) {
  if (!m_collections || coll < 0 || coll >= m_collections->size()) {
    return;
  }
  QString title = titleForIndexInColl(coll, idx);
  persistSelection(coll, idx, title);
}

void SelectionManager::trySelectWidget(int index, const QList<int> &subcollections, int attempt) {
  if (!scrollData()) {
    return;
  }
  constexpr int kMaxAttempts = 5;
  if (attempt >= kMaxAttempts) {
    return;
  }

  const auto &activeWidgets = scrollData()->getActiveWidgets();
  ItemWidget *widget = activeWidgets.value(index, nullptr);
  if (widget) {
    updateFilePathForSelection(index, subcollections);
    handleSuccessfulSelection(index);
    return;
  }

  constexpr int kSelectRetryBaseMs = 30;
  constexpr int kSelectRetryStepMs = 30;
  int delay = kSelectRetryBaseMs + (attempt * kSelectRetryStepMs);
  const int collSnapshot = m_currentCollectionIndex ? *m_currentCollectionIndex : -1;
  // Retry widget selection with increasing delays - widget may not be
  // materialized yet during virtual scroll population. Bail if the selection
  // or collection moved on while the timer was pending — a stale retry would
  // otherwise persist and re-center an outdated index (mirrors the guard in
  // InteractionManager::trySelectWidget).
  QTimer::singleShot(delay, this, [this, index, subcollections, attempt, collSnapshot]() {
    if (QApplication::closingDown() || index != m_selectedItemIndex ||
        collSnapshot != (m_currentCollectionIndex ? *m_currentCollectionIndex : -1)) {
      return;
    }
    trySelectWidget(index, subcollections, attempt + 1);
  });
}
