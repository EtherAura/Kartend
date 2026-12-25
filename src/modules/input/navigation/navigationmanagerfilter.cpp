// Filter and reload methods for NavigationManager.
// Extracted from navigationmanager.cpp during LOC-reduction refactor.
// These remain NavigationManager members; this is a translation-unit split.
#include "collection/collectioncontext.h"
#include "collection/typehelpers.h"
#include "iartworkmanager.h"
#include "idatabasemanager.h"
#include "interactionmanager.h"
#include "loggingcategories.h"
#include "navigationmanager.h"
#include "scrollmanager.h"
#include "settingsutils.h"
#include "timerutils.h"
#include "uiconstants/timing.h"

#include <algorithm>
#include <QLineEdit>
#include <QObject>
#include <QString>
#include <QtGlobal>
#include <QTimer>

#include <QLoggingCategory>

namespace {

CollectionContext reloadContext(int index, const CollectionConfig &config) {
  CollectionContext context;
  context.currentIndex = index;
  context.config = config;
  context.config.mediaDirectory =
      SettingsUtils::expandConfigVariables(config.mediaDirectory, config.name);
  context.config.artworkDirectory =
      SettingsUtils::expandConfigVariables(config.artworkDirectory, config.name);
  context.artworkDirectory = context.config.artworkDirectory;
  return context;
}

} // namespace

void NavigationManager::filterItems(const QString &searchText) {
  if (!m_currentCollectionIndex || !m_collections) {
    return;
  }

  const int idx = (*m_currentCollectionIndex);
  if (idx < 0 || idx >= (*m_collections).size()) {
    return;
  }

  CollectionContext context = getOrBuildExpandedContext(idx);

  qCDebug(lcSearchDiag) << QString(
                               "filterItems: idx=%1 query='%2' mediaDir='%3' includeSubfolders=%4 "
                               "showAllSubfolderItems=%5 currentSubfolder='%6'")
                               .arg(idx)
                               .arg(searchText)
                               .arg(context.config.mediaDirectory)
                               .arg(context.config.folderBrowsing.includeContentSubfolders)
                               .arg(context.config.folderBrowsing.showAllSubfolderItems)
                               .arg(context.config.folderBrowsing.currentSubfolder);
  requestItemCountForContext(context, searchText);
}

void NavigationManager::filterItemsCurrentAndSubcollections(const QString &searchText) {
  if (!m_currentCollectionIndex || !m_collections) {
    return;
  }

  const int idx = (*m_currentCollectionIndex);
  if (idx < 0 || idx >= (*m_collections).size()) {
    return;
  }

  CollectionContext context = getOrBuildExpandedContext(idx);
  context.queryIncludeDescendants = true;

  qCDebug(lcSearchDiag) << QString("filterItemsCurrentAndSubcollections: idx=%1 query='%2' "
                                   "includeDesc=%3")
                               .arg(idx)
                               .arg(searchText)
                               .arg(context.queryIncludeDescendants);
  requestItemCountForContext(context, searchText);
}

void NavigationManager::filterItemsAllCollections(const QString &searchText) {
  if (!m_currentCollectionIndex || !m_collections) {
    return;
  }

  const int idx = (*m_currentCollectionIndex);
  CollectionContext context;
  if (idx >= 0 && idx < (*m_collections).size()) {
    context = getOrBuildExpandedContext(idx);
  } else {
    // Root / Home view (no collection selected): build a context that has
    // no host collection but is still suitable for the cross-collection
    // query path. queryIncludeAllCollections = true tells the worker to
    // span every collection; isRootView keeps back-navigation honest so
    // clearing search returns to the Home tile view.
    context.currentIndex = -1;
    context.isRootView = true;
    if (m_generalSettings) {
      context.sortMode = m_generalSettings->view.sortMode;
      context.excludeSubfoldersFromSort = m_generalSettings->view.excludeSubfoldersFromSort;
    }
  }
  context.queryIncludeAllCollections = true;
  context.hasSubcollectionOverride = true;
  context.subcollectionOverride = {};
  context.suppressVirtualFolders = true;

  qCDebug(lcSearchDiag) << QString("filterItemsAllCollections: idx=%1 query='%2' includeAll=%3")
                               .arg(idx)
                               .arg(searchText)
                               .arg(context.queryIncludeAllCollections);
  requestItemCountForContext(context, searchText);
}

// Return true if any descendant of parentIndex has a non-empty mediaDirectory
auto NavigationManager::collectionHasDescendantWithMedia(int parentIndex) const -> bool {
  QList<int> childCollections = getAllDescendantCollections(parentIndex);
  return std::ranges::any_of(childCollections, [this](int childIndex) {
    if (childIndex < 0 || childIndex >= (*m_collections).size()) {
      return false;
    }
    const QString &mediaDir = (*m_collections)[childIndex].mediaDirectory;
    return !mediaDir.trimmed().isEmpty();
  });
}

// The query and scan workers have separate SQLite connections. Wait for
// this UUID's marker reply before dispatching its scan, even at Home.
void NavigationManager::forceRescanCollection(int collectionIndex) {
  auto *db = databaseMgr();
  if (!m_collections || !db || collectionIndex < 0 || collectionIndex >= m_collections->size()) {
    return;
  }

  const QString uuid = CollectionUtils::computeCollectionUuid(m_collections->at(collectionIndex));
  if (m_pendingRescans.contains(uuid)) {
    return;
  }
  m_pendingRescans[uuid] = collectionIndex;
  connect(db, &IDatabaseManager::cacheInvalidated, this,
          &NavigationManager::onRescanCacheInvalidated, Qt::UniqueConnection);
  connect(db, &IDatabaseManager::rescanSettled, this, &NavigationManager::onRescanSettled,
          Qt::UniqueConnection);
  // Only a real scanStarting owns an overlay. A missing mount may never emit one.
  db->invalidateCollectionCache(uuid);
}

int NavigationManager::resolveRescanIndex(const QString &uuid, int hint) const {
  if (hint >= 0 && hint < m_collections->size() &&
      CollectionUtils::computeCollectionUuid(m_collections->at(hint)) == uuid) {
    return hint;
  }
  return CollectionUtils::indexForUuid(*m_collections, uuid);
}

void NavigationManager::onRescanCacheInvalidated(const QString &uuid) {
  const auto pending = m_pendingRescans.find(uuid);
  if (pending == m_pendingRescans.end()) {
    return; // unrelated invalidation or duplicate reply
  }
  const int hint = pending.value();
  m_pendingRescans.erase(pending);
  if (!appNotShuttingDown() || !m_collections || !databaseMgr()) {
    return;
  }
  const int index = resolveRescanIndex(uuid, hint);
  if (index < 0) {
    return; // removed or renamed while the marker was in flight
  }
  auto context = reloadContext(index, m_collections->at(index));
  // Preserve a displayed parent's normal aggregate scan. An off-screen
  // request is for this root alone, not the scope of any visible query.
  if (!m_currentCollectionIndex || index != *m_currentCollectionIndex) {
    context.config.showAllSubcollectionItems = false;
  }
  ++m_dispatchedRescans[uuid];
  databaseMgr()->rescanCollection(uuid, context, *m_collections);
}

bool NavigationManager::viewIncludesCollection(int index) const {
  if (!m_currentCollectionIndex || index < 0) {
    return false;
  }
  const int current = *m_currentCollectionIndex;
  if (current == index) {
    return true;
  }
  const bool hasScope = m_hasItemsQueryContext && m_itemsQueryContext.currentIndex == current;
  if (hasScope && m_itemsQueryContext.queryIncludeAllCollections &&
      !m_itemsQueryContext.config.isPlaylist) {
    return current >= 0 || (m_inRootView && !m_itemsQueryFilter.isEmpty());
  }
  return current >= 0 && current < m_collections->size() &&
         (m_collections->at(current).showAllSubcollectionItems ||
          (hasScope && m_itemsQueryContext.queryIncludeDescendants)) &&
         getAllDescendantCollections(current).contains(index);
}

void NavigationManager::onRescanSettled(const QString &uuid) {
  const auto active = m_dispatchedRescans.find(uuid);
  if (active == m_dispatchedRescans.end() || --active.value() > 0) {
    return;
  }
  m_dispatchedRescans.erase(active);
  if (!appNotShuttingDown() || !m_collections || !databaseMgr()) {
    return;
  }
  databaseMgr()->updateCachedCounts(*m_collections);
  const int hint = m_hierarchyCache ? m_hierarchyCache->uuidToCollectionIndex(uuid) : -1;
  if (!viewIncludesCollection(resolveRescanIndex(uuid, hint))) {
    return;
  }
  if (*m_currentCollectionIndex == -1) {
    // Home search has a query, but no host collection to reload.
    filterItemsAllCollections(m_itemsQueryFilter);
  } else {
    scheduleReload(*m_currentCollectionIndex, CountPurpose::AfterScan);
  }
}

// Safely reloads the specified collection and recenters the horizontal
// scrollbar.
//
// This method is debounced because repeated invocations (e.g. multiple signals
// firing during search clear / settings apply) can cause repeated cleanup
// calls, leaving m_totalItems at 0 and the grid empty while reloads churn.
void NavigationManager::safeReloadCollection(int collectionIndex) {
  scheduleReload(collectionIndex, CountPurpose::Foreground);
}

void NavigationManager::scheduleReload(int collectionIndex, CountPurpose purpose) {
  if (!m_collections || collectionIndex < 0 || collectionIndex >= (*m_collections).size()) {
    return;
  }

  // A search can arrive during the debounce, after the folder or sort has changed.
  m_cachedExpandedContextIndex = -1;

  qCDebug(lcSearchDiag) << "safeReloadCollection requested idx=" << collectionIndex;
  qCWarning(lcScanFlow) << "safeReloadCollection requested idx=" << collectionIndex;

  if (!m_safeReloadTimerInited) {
    m_safeReloadTimer.setSingleShot(true);
    m_safeReloadTimerInited = true;

    QObject::connect(&m_safeReloadTimer, &QTimer::timeout, this, [this]() {
      const int pendingIndex = m_pendingSafeReloadCollectionIndex;
      m_pendingSafeReloadCollectionIndex = -1;
      const auto postScanHost = std::exchange(m_postScanReloadHost, std::nullopt);

      qCDebug(lcSearchDiag) << "safeReloadCollection firing idx=" << pendingIndex;
      qCWarning(lcScanFlow) << "safeReloadCollection timer FIRING idx=" << pendingIndex;

      if (!m_collections || !databaseMgr() || !m_currentCollectionIndex || pendingIndex < 0 ||
          pendingIndex >= (*m_collections).size()) {
        return;
      }
      // A scan refresh must never follow the user into another view during debounce.
      if (postScanHost) {
        const auto &host = m_collections->at(pendingIndex);
        if (pendingIndex != *m_currentCollectionIndex ||
            std::pair{host.name, host.mediaDirectory} != *postScanHost) {
          return;
        }
      }

      // LAST possible moment to capture where the user actually is. Persisting
      // when the reload is REQUESTED is not enough: the request is debounced,
      // so anything done between the final request and this handler running —
      // and the scroll animation settling is squarely inside that window — was
      // still being lost. The rebuild below clears the selection to -1, which
      // destroys the evidence, and the restore that follows then faithfully
      // re-applies whatever was last persisted. That is the revert: not the
      // restore misbehaving (its own trace shows it firing against current=-1,
      // exactly as intended) but the value it was handed being out of date.
      persistCurrentSelection();

      // Determine which collection to reload. If the pending index doesn't
      // match what the user is currently viewing, reload the current collection
      // instead. This handles the case where a subcollection reload is
      // requested but the user has navigated to a different collection.
      int reloadIndex = pendingIndex;
      if (pendingIndex != (*m_currentCollectionIndex)) {
        qCWarning(lcScanFlow) << "safeReloadCollection: pendingIndex" << pendingIndex
                              << "!= currentIndex" << (*m_currentCollectionIndex)
                              << "- reloading current instead";
        reloadIndex = (*m_currentCollectionIndex);

        // Validate the current collection index
        if (reloadIndex < 0 || reloadIndex >= (*m_collections).size()) {
          return;
        }
      }

      auto context = reloadContext(reloadIndex, m_collections->at(reloadIndex));
      if (m_generalSettings) {
        context.sortMode = m_generalSettings->view.sortMode;
        context.excludeSubfoldersFromSort = m_generalSettings->view.excludeSubfoldersFromSort;
        // mirror toolbar filters so subcollection tile visibility
        // honors the active type filter / hide-subs toggle.
        context.collectionTypeFilter = m_generalSettings->view.collectionTypeFilter;
        context.hideSubcollectionTiles = m_generalSettings->view.hideSubcollectionTiles;
      }

      // Preserve any active search across the reload. Without this, a reload
      // triggered mid-search (e.g. post-scrape artwork refresh from the
      // context menu) drops the filter and re-renders the full collection
      // while the search bar still shows the query — the visible symptom is
      // a scroll area sized for the unfiltered set with mostly empty cells.
      // Carry over the prior scope flags so a search that was scoped to
      // descendants / all collections keeps that scope after the reload.
      const bool afterScan = postScanHost.has_value();
      const bool keepScope =
          m_hasItemsQueryContext && m_itemsQueryContext.currentIndex == reloadIndex;
      QString activeFilter = m_searchBar ? m_searchBar->text().trimmed() : QString();
      if (afterScan && keepScope && activeFilter.isEmpty()) {
        activeFilter = m_itemsQueryFilter;
      }
      if ((!activeFilter.isEmpty() || afterScan) && keepScope) {
        context.queryIncludeDescendants = m_itemsQueryContext.queryIncludeDescendants;
        context.queryIncludeAllCollections = m_itemsQueryContext.queryIncludeAllCollections;
        if (m_itemsQueryContext.hasSubcollectionOverride) {
          context.hasSubcollectionOverride = true;
          context.subcollectionOverride = m_itemsQueryContext.subcollectionOverride;
        }
        context.suppressVirtualFolders =
            context.suppressVirtualFolders || m_itemsQueryContext.suppressVirtualFolders;
      }

      // Reload after cleanup has settled to avoid use-after-free and
      // re-entrancy issues when UI events fire during widget destruction.
      requestItemCountForContext(context, activeFilter,
                                 afterScan ? CountPurpose::AfterScan : CountPurpose::Foreground);

      // Update toolbar title to reflect subfolder if navigated into one.
      updateItemsPageTitle(reloadIndex);

      // Delay centering until items are loaded and layout is calculated.
      QTimer::singleShot(UIConstants::Timing::VIEWPORT_DELAY_MS, this, [this]() {
        if (scrollMgr() && m_currentCollectionIndex && m_collections) {
          scrollMgr()->centerHorizontalScrollbar((*m_currentCollectionIndex), (*m_collections));
        }
      });
    });
  }

  m_pendingSafeReloadCollectionIndex = collectionIndex;
  if (purpose == CountPurpose::AfterScan) {
    const auto &host = m_collections->at(collectionIndex);
    m_postScanReloadHost.emplace(host.name, host.mediaDirectory);
  } else {
    m_postScanReloadHost.reset();
  }

  const bool alreadyScheduled = m_safeReloadTimer.isActive();

  // Persist on EVERY request, not just the first of a burst. The reload is
  // debounced — each request restarts the timer — so with the persist inside
  // the !alreadyScheduled arm the saved index was whatever the selection
  // happened to be when the burst STARTED. Anything the user did during the
  // debounce window was then thrown away by the restore that follows the
  // reload, which is the selection jumping backwards to an older item
  // (field report 2026-08-20, reproduced as "scroll, click an item, then
  // scroll": the click opens the burst and persists, the scrolling that
  // follows is coalesced into it and never re-persists).
  //
  // This is not a behaviour change: the same restore still runs, to the same
  // collection, at the same moment. It simply carries the user's CURRENT
  // selection instead of a stale snapshot of it.
  persistCurrentSelection();

  if (!alreadyScheduled) {
    // We're about to rebuild the items view. Clear any stale selection-restore
    // suppression so automatic restore can re-apply the selection rectangle.
    if (interactionMgr()) {
      interactionMgr()->resetSelectionRestoreState();
    }

    if (artworkMgr()) {
      if (auto *coord = artworkMgr()->getTimerCoordinator()) {
        coord->stopAllTimers();
      }
    }

    if (scrollMgr()) {
      scrollMgr()->cleanup();
    }

    if (artworkMgr()) {
      artworkMgr()->cancelAllArtworkLoading();
    }
  }

  qCDebug(lcSearchDiag) << "safeReloadCollection scheduled (debounced) idx="
                        << m_pendingSafeReloadCollectionIndex;

  // Wait for cleanup to complete and coalesce repeated reload requests.
  m_safeReloadTimer.start(UIConstants::Timing::MEDIUM_DELAY_MS);
}
