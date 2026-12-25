#ifndef IDATABASEMANAGER_H
#define IDATABASEMANAGER_H

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>

#include "collection/collectioncontext.h"
#include "entitymetadata.h"
#include "errorutils.h"
#include "historystore.h"
#include "ifilecollectionlookup.h"
#include "itemartwork.h"
#include "itemdetaildata.h"
#include "itemmetadata.h"
#include "usagestatsstore.h"

/**
 * @brief Abstract interface to the database layer.
 *
 * Exposes the full main-thread API plus the externally-observable signal
 * contract of DatabaseManager so that callers can be wired against either the
 * real (SQLite-backed) implementation or a test double.
 *
 * Thread-safe accessors (resolveFilePath, resolveRelativeFilePath,
 * getCollectionIndexForFile, findArtworkDirectoryForFile) keep the same
 * any-thread guarantee as the concrete class — implementers must preserve it.
 * getCollectionIndexForFile lives on the IFileCollectionLookup role this
 * interface unions (Kartend-dl0uz.2) — consumers needing only that lookup
 * take ctx->fileCollectionLookup().
 */
class IDatabaseManager : public QObject, public IFileCollectionLookup {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(IDatabaseManager)
public:
  using QObject::QObject;
  ~IDatabaseManager() override = default;

  virtual void initDatabase() = 0;

  [[nodiscard]] virtual QString connectionName() const = 0;

  virtual void loadAllCollections(const QList<CollectionConfig> &allCollections) = 0;
  virtual void loadItems(const CollectionContext &context,
                         const QList<CollectionConfig> &allCollections) = 0;
  virtual void loadItemsWithSubcollections(const CollectionContext &context,
                                           const QList<CollectionConfig> &allCollections) = 0;
  virtual void updateCachedCounts(const QList<CollectionConfig> &allCollections) = 0;

  // Explicit rescans are independent of the active view's count and filter.
  // rescanSettled is delivered even when the worker had nothing to scan.
  virtual void rescanCollection(const QString &uuid, const CollectionContext &context,
                                const QList<CollectionConfig> &allCollections) = 0;

  enum class ScanPolicy { EnsureScanned, CountOnly };
  virtual void fetchItemCount(const CollectionContext &context,
                              const QList<CollectionConfig> &allCollections,
                              const QString &filter = QString(), int requestToken = 0,
                              ScanPolicy policy = ScanPolicy::EnsureScanned) = 0;
  virtual void fetchItemsRange(const CollectionContext &context,
                               const QList<CollectionConfig> &allCollections, int offset, int limit,
                               const QString &filter = QString()) = 0;

  virtual void fetchVisualIndexForPath(const CollectionContext &context,
                                       const QList<CollectionConfig> &allCollections,
                                       const QString &filePath) = 0;

  virtual void invalidateCollectionCache(const QString &collectionUuid) = 0;

  [[nodiscard]] virtual QString findArtworkDirectoryForFile(const QString &filePath) const = 0;

  [[nodiscard]] virtual QString resolveFilePath(const QString &rawEntry,
                                                const CollectionContext &context) const = 0;
  [[nodiscard]] virtual QString
  resolveRelativeFilePath(const QString &rawFileName,
                          const QHash<QString, QString> &fileNames) const = 0;
  [[nodiscard]] virtual qint64
  countCollectionRecursive(int collectionIndex,
                           const QList<CollectionConfig> &allCollections) const = 0;
  /// Kartend-6i10t: total bytes of the collection's items (recursive over
  /// subcollections, same traversal as countCollectionRecursive). Defaulted
  /// to -1 (= unknown) so widget-only test fakes need not stub it; the
  /// sidebar hides its Size row on -1.
  [[nodiscard]] virtual qint64
  sumCollectionFileSizesRecursive(int collectionIndex,
                                  const QList<CollectionConfig> &allCollections) const {
    (void)collectionIndex;
    (void)allCollections;
    return -1;
  }

  [[nodiscard]] virtual QDateTime
  loadCollectionLastScanned(const QString &collectionUuid) const = 0;

  [[nodiscard]] virtual ItemMetadataStore::ItemMetadata
  loadItemMetadata(const QString &collectionUuid, const QString &path) const = 0;
  /// Kartend-445su: entity-level (platform/collection/category) scrape
  /// metadata. Defaulted rather than pure so the many existing test doubles
  /// that mock this interface for unrelated flows keep compiling; the
  /// production DatabaseManager overrides both.
  virtual bool saveEntityMetadata(const EntityMetadataStore::EntityMetadata &metadata) {
    (void)metadata;
    return false;
  }
  /// The row for the exact (entityType, entityIdentity, collectionUuid) key —
  /// an empty-but-keyed value when none exists, an error only on a real
  /// database failure. A sparse entity scrape (Kartend-5b5r1) reads it to
  /// keep what that same row already holds. Defaulted like the pair above
  /// (no row) so unrelated test doubles keep compiling.
  [[nodiscard]] virtual ErrorUtils::Result<EntityMetadataStore::EntityMetadata>
  loadEntityMetadata(const QString &entityType, const QString &entityIdentity,
                     const QString &collectionUuid) const {
    EntityMetadataStore::EntityMetadata empty;
    empty.entityType = entityType;
    empty.entityIdentity = entityIdentity;
    empty.collectionUuid = collectionUuid;
    return empty;
  }
  /// Newest entity row describing @p collectionUuid (collection-typed rows
  /// preferred) — an empty-but-keyed value when none exists.
  [[nodiscard]] virtual EntityMetadataStore::EntityMetadata
  loadEntityMetadataForCollection(const QString &collectionUuid) const {
    EntityMetadataStore::EntityMetadata empty;
    empty.collectionUuid = collectionUuid;
    return empty;
  }
  /// Newest collection-typed entity row for @p collectionUuid (a CPU-only row
  /// included) — an empty-but-keyed value when none exists. The collection
  /// summary reads spec fields the chosen row lacks from it (Kartend-5b5r1).
  /// Defaulted like the ones above so unrelated test doubles keep compiling.
  [[nodiscard]] virtual EntityMetadataStore::EntityMetadata
  loadCollectionEntityMetadata(const QString &collectionUuid) const {
    EntityMetadataStore::EntityMetadata empty;
    empty.collectionUuid = collectionUuid;
    return empty;
  }
  /// Batch counterpart to loadItemMetadata. Returns a (path -> metadata)
  /// hash covering exactly @p paths. Paths without a row in item_metadata
  /// map to an empty-but-keyed ItemMetadata (mirrors single-load behaviour).
  /// Implementations may chunk internally to respect SQLite's
  /// SQLITE_LIMIT_VARIABLE_NUMBER. The default implementation loops over
  /// loadItemMetadata for correctness on mocks; the production override
  /// in DatabaseManager issues batched WHERE-path-IN queries.
  [[nodiscard]] virtual QHash<QString, ItemMetadataStore::ItemMetadata>
  loadItemMetadataBatch(const QString &collectionUuid, const QStringList &paths) const {
    QHash<QString, ItemMetadataStore::ItemMetadata> out;
    out.reserve(paths.size());
    for (const QString &path : paths) {
      out.insert(path, loadItemMetadata(collectionUuid, path));
    }
    return out;
  }
  virtual bool saveItemMetadata(const ItemMetadataStore::ItemMetadata &metadata) = 0;

  /// Drop the per-item metadata-cache entry for (collectionUuid, path).
  /// Invoked by external writers (e.g. BatchScrapeRunner's worker thread)
  /// that wrote to the SQLite file via their own connection and so
  /// bypassed the cache invalidation that saveItemMetadata /
  /// saveItemArtwork normally do. Main-thread only — the cache itself
  /// is not thread-safe (see ItemMetadataCache header). Implementations
  /// without a cache may no-op.
  virtual void invalidateMetadataCacheItem(const QString &collectionUuid, const QString &path) = 0;

  /// Notify the query layer that per-item usage or playlist-membership rows
  /// changed WITHOUT the item set changing (favorite toggled, playlist
  /// edited). Drops the played:/favorite:-sensitive query caches so a
  /// filtered grid refreshes immediately instead of on the next rescan.
  /// Usage-stat writes recorded through this manager invalidate internally;
  /// this hook exists for mutations that happen outside it (PlaylistManager
  /// owns its own connection). Implementations without query caches may no-op.
  virtual void invalidateUsageSensitiveCaches() = 0;

  [[nodiscard]] virtual QList<ItemArtworkStore::ItemArtwork>
  loadItemArtwork(const QString &collectionUuid, const QString &path) const = 0;
  virtual bool saveItemArtwork(const ItemArtworkStore::ItemArtwork &artwork) = 0;
  virtual bool removeItemArtwork(const QString &collectionUuid, const QString &path,
                                 const QString &artworkType) = 0;

  /// Absolute item path -> the cover that item's MANUAL `item_artwork` links
  /// resolve to, for every hand-linked item in the database (Kartend-1js9j).
  ///
  /// The render surfaces — grid tile, cover-flow card, the hide-missing-artwork
  /// filter — consult this map BEFORE their name-based artwork lookup, which is
  /// how a hand-picked cover comes to outrank auto-discovery on the tile the
  /// same way it already does in the sidebar gallery. It is a map rather than a
  /// per-item call precisely because those surfaces run per widget while the
  /// grid recycles widgets during a scroll: a per-tile query would put database
  /// work on the GUI thread in the virtual-scroll hot path.
  ///
  /// One read plus one stat per LINK (see ItemArtworkStore::loadManualCoverPaths
  /// for the existence rule); callers rebuild on itemArtworkLinksChanged rather
  /// than polling. Default returns an empty map so mocks need no override —
  /// every consumer treats "empty" as "no item is hand-linked", which is the
  /// correct answer for a double with no `item_artwork` table.
  [[nodiscard]] virtual QHash<QString, QString> loadManualCoverPaths() const { return {}; }

  [[nodiscard]] virtual UsageStatsStore::ItemUsageStats
  loadItemUsageStats(const QString &collectionUuid, const QString &path) const = 0;

  /// Asynchronously load everything the item detail page shows — metadata,
  /// usage, resolved artwork/video/manual paths, file info — off the UI thread
  /// (Kartend-4p8o). Runs the reads on the query-worker connection plus the
  /// filesystem probes, then emits itemDetailLoaded with the same
  /// @p requestToken so a stale result (selection moved on) can be dropped.
  virtual void loadItemDetailAsync(int requestToken, const QString &collectionUuid,
                                   const QString &filePath, const QString &artworkDir,
                                   const QString &videoDir, const QString &manualDir) = 0;

  virtual void recordItemLaunch(const QString &collectionUuid, const QString &path) = 0;
  virtual void recordItemPlaySession(const QString &collectionUuid, const QString &path,
                                     qint64 seconds) = 0;
  /// Absolute path to the SQLite database file backing this manager. Exposed so
  /// read-only consumers (e.g. the Statistics dialog) can open their own
  /// worker-thread connection to the same file and run heavy aggregate queries
  /// off the UI thread — WAL mode makes concurrent reads safe (Kartend-umwix).
  /// Main-thread only; returns empty before the connection is open.
  [[nodiscard]] virtual QString databaseFilePath() const = 0;
  [[nodiscard]] virtual UsageStatsStore::AggregateStats loadAggregateUsageStats() const = 0;
  [[nodiscard]] virtual QList<UsageStatsStore::ItemUsageRow>
  loadTopPlayedItems(int limit) const = 0;
  [[nodiscard]] virtual QList<UsageStatsStore::ItemUsageRow>
  loadRecentlyPlayedItems(int limit) const = 0;
  [[nodiscard]] virtual QList<UsageStatsStore::ItemUsageRow>
  loadNeverPlayedItems(int limit) const = 0;
  [[nodiscard]] virtual qint64 countItemsPlayedSince(const QString &isoCutoffUtc) const = 0;
  [[nodiscard]] virtual QHash<QString, UsageStatsStore::CollectionUsage>
  loadUsageByCollection() const = 0;
  virtual bool resetAllUsageStats() = 0;

  /// Move every `items` / `collections` row from `oldUuid` to
  /// `newUuid` — used when a collection rename (or media-dir change)
  /// recomputes its uuid, so play history survives the rename instead
  /// of being orphaned under the old uuid.
  virtual void migrateCollectionUuid(const QString &oldUuid, const QString &newUuid) = 0;

  /// Returns every item path stored for the given collection uuid plus
  /// its artwork_path (empty when no artwork was matched on the last
  /// scan). Used by the collection-health dashboard for whole-library
  /// audits where the paginated fetchItemsRange path is too slow. Default
  /// implementation returns an empty list so mocks aren't forced to grow
  /// a new override; production DatabaseManager fulfills it via direct SQL.
  struct ItemPathRow {
    QString path;
    QString artworkPath;
  };
  [[nodiscard]] virtual QList<ItemPathRow>
  loadAllItemPathsForCollection(const QString & /*collectionUuid*/) const {
    return {};
  }

  /// Asynchronously collect the per-item boolean state flags (Kartend-elte /
  /// Kartend-t4n0) for every row in the collection that has at least one
  /// flag set — the query runs on the query-worker connection so the
  /// collection-switch path never blocks on it (Kartend-h7xnr.6) — then
  /// emits itemStateFlagsLoaded with the echoed @p collectionUuid so a
  /// reply for a collection the user has already left can be dropped.
  /// Default no-op so headless mocks don't need to override (they simply
  /// never emit the result signal). Used by the items grid to render
  /// pinned/hidden/continue-later badges without a per-tile DB roundtrip —
  /// MainWindow dispatches this once per itemsLoaded and pushes the result
  /// through ItemWidget's static registry.
  virtual void fetchItemStateFlagsForCollection(const QString & /*collectionUuid*/) {}

  /// Delete `items` / `collections` rows that belong to no collection
  /// in `liveCollections` — purges orphans left by past renames /
  /// removals so whole-library counts match the live collections.
  /// The implementation derives each collection's uuid (both the raw
  /// and the path-variable-expanded media-dir forms) so a collection
  /// scanned under either form is never mistaken for an orphan.
  virtual void purgeOrphanCollectionData(const QList<CollectionConfig> &liveCollections) = 0;

  virtual void recordHistoryEntry(const QString &collectionUuid, const QString &path,
                                  const QString &name, int maxEntries) = 0;
  [[nodiscard]] virtual QList<HistoryStore::HistoryEntry> loadRecentHistory(int limit) const = 0;
  [[nodiscard]] virtual qint64 historyEntryCount() const = 0;
  virtual bool clearHistory() = 0;

signals:
  void itemsLoaded(const QStringList &filePaths, const QHash<QString, QString> &fileNames);
  void itemCountLoaded(int count);
  void itemCountLoadedWithToken(int count, int requestToken);
  /// Result of loadItemDetailAsync (Kartend-4p8o); @p requestToken echoes the
  /// call so DetailPageManager can ignore a result for a superseded selection.
  void itemDetailLoaded(const ItemDetailData &data, int requestToken);
  /// `requestedCollectionIndex` echoes the CollectionContext::currentIndex
  /// the fetch was issued for. itemsRangeLoaded is a shared signal, so a
  /// consumer with several fetches in flight at once (e.g. the Scraper
  /// dialog, which fires one fetchItemsRange per collection when a parent
  /// is cascade-checked) must use it to route each result to the request
  /// that asked for it — otherwise the first result is consumed by every
  /// waiting handler.
  void itemsRangeLoaded(int offset, const QStringList &filePaths,
                        const QHash<QString, QString> &fileNames,
                        const QHash<QString, QString> &fileToArtworkDir,
                        const QHash<QString, QString> &fileToMediaDir,
                        const QHash<QString, int> &fileToCollectionIndex,
                        int requestedCollectionIndex);
  void visualIndexForPathLoaded(int visualIndex, const QString &filePath);
  /// Result of fetchItemStateFlagsForCollection. @p collectionUuid echoes the
  /// call so a stale reply (the user switched collections again while the
  /// worker query was in flight) can be dropped; each list holds the item
  /// paths with that flag set. Plain Qt list payloads so the queued
  /// worker→main hop needs no custom meta-type registration.
  void itemStateFlagsLoaded(const QString &collectionUuid, const QStringList &pinnedPaths,
                            const QStringList &hiddenPaths, const QStringList &continueLaterPaths);
  /// A manual `item_artwork` link was written or cleared for
  /// (@p collectionUuid, @p path). Emitted by saveItemArtwork /
  /// removeItemArtwork so the render surfaces can refresh the map they got
  /// from loadManualCoverPaths() — without it a cover linked mid-session would
  /// keep painting a placeholder until the next collection switch, since the
  /// name-based directory cache has nothing to re-probe for it (Kartend-1js9j).
  void itemArtworkLinksChanged(const QString &collectionUuid, const QString &path);
  // A background scan failure is not a failure to load the displayed grid.
  void errorOccurred(const ErrorUtils::ErrorContext &error, bool fromScanWorker = false);
  void cachedCountsUpdated();
  void scanProgress(int current, int total, const QString &collectionName);
  void scanStarting(const QString &collectionName, int estimatedItems);
  void scanItemsProgress(int itemsProcessed, int totalItems);
  void collectionScanCompleted(const QString &collectionUuid);
  void collectionScanSummary(const QString &collectionUuid, int itemsScanned, int itemsApplied,
                             bool success);
  void cacheInvalidated(const QString &collectionUuid);
  void rescanSettled(const QString &collectionUuid);

public slots:
  virtual void cancelScan() = 0;
};

#endif
