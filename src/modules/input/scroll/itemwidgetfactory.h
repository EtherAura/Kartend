#ifndef ITEMWIDGETFACTORY_H
#define ITEMWIDGETFACTORY_H

#include "collection/collectioncontext.h"
#include <functional>
#include <QObject>
#include <QSet>
#include <QString>

class ItemWidget;
class QWidget;
class IArtworkManager;
class IDatabaseManager;
class WidgetPoolManager;
struct GridMetrics;
#include "applicationcontext_fwd.h"

namespace ItemWidgetFactoryHelpers {

// Pure placeholder-artwork resolution policy extracted from
// ItemWidgetFactory::resolvePlaceholderArtworkForCollection so the
// precedence rules are unit-testable without a factory/widget graph
// (same shape as the ScrollHelpers extractions):
//
//   1. The collection's own placeholderArtwork (inherited up the parent
//      chain via CollectionUtils::resolvePlaceholderArtwork) wins.
//   2. Otherwise the active context's configured placeholder is the
//      fallback.
//   3. A non-empty result is expanded through
//      PathUtils::validateAndExpandFilePath using the collection's name
//      when @p collectionIndex is valid, else @p contextCollectionName —
//      the expansion validates existence AS A FILE, so a dangling path
//      resolves to an empty string. (It was expandConfigVariables until
//      Kartend-80h8o: that gate is QDir::exists, true only for
//      directories, so a placeholder configured as a real image FILE
//      silently resolved to empty in every layout.)
//
// The per-index memo lives in ItemWidgetFactory (cleared by the
// setCollections / setCollectionContext setters); this function is the
// memoized computation.
[[nodiscard]] QString resolvePlaceholderArtwork(const QList<CollectionConfig> *collections,
                                                int collectionIndex,
                                                const QString &contextPlaceholder,
                                                const QString &contextCollectionName);

// Pure precedence policy for a SUBCOLLECTION TILE's artwork (Kartend-kb2vx),
// extracted for the same reason as the placeholder policy above — it is a
// decision, not a widget operation, and deserves testing without a widget
// graph. Two sources, in order:
//
//   1. The CHILD's own `collectionIcon`, resolved through
//      CollectionUtils::resolvedCollectionIcon (trim + `~` / `%collection%`
//      expansion). An explicit per-collection choice, so it always wins.
//   2. Otherwise an image named after the child in the PARENT's artwork
//      directory (@p parentArtworkDirectory) — the convention that predates
//      the collectionIcon key, resolved with the same name matching per-item
//      artwork uses.
//
// Empty when neither resolves; the caller then falls back to placeholder
// artwork. Grid and List were doing (2) only, which is why setting
// collectionIcon on a subcollection appeared to do nothing there.
//
// All three consumers of the key (this, CoverFlowController::buildCard,
// MarqueeController) resolve through the same shared seam, so an icon written
// as `~/icons/films.png` renders in every layout or none (Kartend-dkh90).
//
// @p subcollectionName is the child's display name; empty input yields an
// empty result rather than probing the directory for "".
[[nodiscard]] QString resolveSubcollectionTileArtwork(const QList<CollectionConfig> *collections,
                                                      int subcollectionIndex,
                                                      const QString &subcollectionName,
                                                      const QString &parentArtworkDirectory);

// Does the view being built contain items that may belong to a collection
// OTHER than the one whose config is in @p context? If so, the current
// collection's artworkDirectory is not authoritative and each item's own
// artwork directory has to be looked up (a DB hit per widget); if not, that
// lookup is pure cost and is skipped.
//
// Three things widen the view: showAllSubcollectionItems, a config that
// aggregates children into the parent's grid, and the two widened SEARCH
// scopes — queryIncludeDescendants (current + subcollections) and
// queryIncludeAllCollections (whole library). Only the first was consulted
// until Kartend-12kzb, so a root-scope search resolved children's covers
// against the PARENT's artwork directory and rendered items as hatched
// placeholders that showed their posters perfectly one level down. The two
// query flags are described in CollectionContext as not changing UI behavior,
// which holds for layout — but artwork resolution follows the data, and these
// flags are precisely what changes which data is on screen.
[[nodiscard]] bool viewMaySpanCollections(const CollectionContext &context);

} // namespace ItemWidgetFactoryHelpers

/**
 * @brief Factory for creating and configuring ItemWidget instances.
 *
 * Handles widget acquisition from pool, configuration based on collection
 * settings, and artwork loading setup. Separates widget lifecycle management
 * from scrolling logic.
 */
class ItemWidgetFactory : public QObject {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(ItemWidgetFactory)
public:
  explicit ItemWidgetFactory(QObject *parent = nullptr);
  ~ItemWidgetFactory() override = default;

  // Dependencies
  void setWidgetPool(WidgetPoolManager *pool) { m_widgetPool = pool; }
  // Kartend-davi: instead of caching IArtworkManager / IDatabaseManager
  // pointers as fields, the factory now reads them through the app
  // context. Caller wires the context once; ApplicationContext::managers
  // stays authoritative.
  void setApplicationContext(const ApplicationContext *ctx) { m_ctx = ctx; }
  void setParentWidget(QWidget *parent) { m_parentWidget = parent; }

  // Context for widget creation
  void setCollectionContext(const CollectionContext &context) {
    m_context = context;
    // Placeholder resolution reads the context (config fallback + collection
    // name for variable expansion) — drop the memo when the context changes.
    m_placeholderArtworkCache.clear();
  }
  /// Cell size AND tile pitch for the widgets this factory hands out.
  ///
  /// Takes the whole GridMetrics rather than a width/height pair on purpose
  /// (Kartend-rrv5z). The pitch clamp that stops artwork growing
  /// into the neighbouring tile under NEGATIVE spacing was armed only by the
  /// scroll engine's two reconfigure paths, so every tile the factory built —
  /// which is every tile realised by scrolling one into view — was created
  /// with pitch 0 and therefore unclamped. Passing the metrics as one value
  /// means a caller cannot supply the cell size and forget the spacing.
  void setMetrics(const GridMetrics &metrics);

  // Collections list for looking up collection names
  void setCollections(const QList<CollectionConfig> *collections) {
    m_collections = collections;
    m_placeholderArtworkCache.clear();
  }

  // Collection column width for list mode (synced from header drag-resize)
  void setCollectionColumnWidth(int width) { m_collectionColumnWidth = width; }

  // Artwork column width for list mode (synced from header drag-resize)
  void setArtworkColumnWidth(int width) { m_artworkColumnWidth = width; }

  // Subcollection name resolver callback
  using SubcollectionNameResolver = std::function<QString(int)>;
  void setSubcollectionNameResolver(SubcollectionNameResolver resolver) {
    m_subcollectionNameResolver = std::move(resolver);
  }

  // File data accessors (set by ScrollManager before creating widgets)
  void setFileData(const QStringList *filePaths, const QHash<QString, QString> *fileNames);

  // Total item count for adaptive chunk sizing
  void setTotalItemCount(int count) { m_totalItemCount = count; }
  [[nodiscard]] int computeChunkSize() const;

  // Cached artwork paths for instant startup (bypasses artwork directory
  // lookup)
  void setCachedArtworkPaths(const QHash<QString, QString> &artworkPaths);
  void clearCachedArtworkPaths() { m_cachedArtworkPaths.clear(); }

  /// Absolute item path -> hand-linked cover, from
  /// IDatabaseManager::loadManualCoverPaths() (Kartend-1js9j). Consulted ahead
  /// of every other source in configureArtworkForWidget, because a manual link
  /// beats auto-discovery everywhere else in Kartend and the tile is the
  /// surface that used to disagree. ScrollManager owns the map and re-pushes it
  /// when links change; the factory only reads it, so tile construction stays
  /// free of per-item database work.
  void setManualCoverPaths(const QHash<QString, QString> &manualCovers) {
    m_manualCoverPaths = manualCovers;
  }

  /**
   * @brief Creates a subcollection widget.
   * @param subcollectionIndex The index of the subcollection.
   * @return Configured ItemWidget for the subcollection.
   */
  [[nodiscard]] ItemWidget *createSubcollectionWidget(int subcollectionIndex);

  /**
   * @brief Creates a media item widget.
   * @param mediaIndex Index into the file paths list (after subcollections).
   * @param collectionIndex Output: detected collection index for the item.
   * @return Configured ItemWidget for the media item, or nullptr if invalid.
   */
  [[nodiscard]] ItemWidget *createMediaWidget(int mediaIndex, int &collectionIndex);

  /**
   * @brief Creates a virtual folder widget for navigating subfolders.
   * @param folderPath The relative path of the folder.
   * @return Configured ItemWidget for the virtual folder.
   */
  [[nodiscard]] ItemWidget *createVirtualFolderWidget(const QString &folderPath);

  /**
   * @brief Creates a placeholder widget for items still loading.
   * @return ItemWidget showing "Loading..." state.
   */
  [[nodiscard]] ItemWidget *createPlaceholderWidget();

  /**
   * @brief Releases a widget back to the pool.
   * @param widget The widget to release.
   * @param visibleRows Current visible row count for pool sizing.
   * @param itemsPerRow Items per row for pool sizing.
   */
  void releaseWidget(ItemWidget *widget, int visibleRows, int itemsPerRow);

  /**
   * @brief Clears pending range requests, allowing new requests after data
   * arrives.
   */
  void clearPendingRangeRequests() {
    m_pendingRangeRequests.clear();
    m_emptyRangeAttempts.clear();
  }

  /**
   * @brief Clears a single pending range request.
   * @param startIndex The chunk start index that was requested.
   *
   * Called when the chunk fills with rows — also resets its empty-response
   * retry budget so a later transient emptiness gets the full allowance again.
   */
  void clearPendingRangeRequest(int startIndex) {
    m_pendingRangeRequests.remove(startIndex);
    m_emptyRangeAttempts.remove(startIndex);
  }

  /**
   * @brief Record that the chunk at @p startIndex came back with zero rows.
   * @param hasActivePlaceholder Retry immediately if a widget is waiting for this chunk.
   *
   * A legitimately-empty chunk previously stayed pending forever, so prefetch /
   * createMediaWidget never re-requested it and its slots showed "Loading..."
   * until a collection switch (Kartend-ejsf). Allow a few re-requests — a
   * transient count/filter over-report resolves quickly — then stop (leave it
   * pending) so a persistently-empty chunk can't spin a tight request loop.
   */
  void onEmptyRangeResponse(int startIndex, bool hasActivePlaceholder = false) {
    if (!m_pendingRangeRequests.contains(startIndex) ||
        ++m_emptyRangeAttempts[startIndex] >= kMaxEmptyRangeAttempts) {
      return;
    }
    if (hasActivePlaceholder) {
      // Keep the chunk pending across the retry. A direct reply can clear it
      // before emit returns, so don't touch the marker afterwards.
      emit requestItemsRange(startIndex, computeChunkSize());
    } else {
      m_pendingRangeRequests.remove(startIndex); // request when it comes into view
    }
  }

  /**
   * @brief Prefetch data for a specific range (used during scrollbar drag).
   * @param startIndex Start of the range to prefetch.
   * @param count Number of items to prefetch.
   */
  void prefetchRangeAt(int startIndex, int count);

  /**
   * @brief Re-configure artwork for a widget that may have missed initial
   * config.
   *
   * Called when directories weren't cached during initial widget creation
   * but are now available. Will find and add artwork path to pending queue.
   *
   * @param widget The widget to configure artwork for.
   * @param fullPath Full path to the media file.
   * @param forceDirectLookup If true, bypass cache and do direct filesystem
   * lookup.
   */
  void configureArtworkForWidget(ItemWidget *widget, const QString &fullPath,
                                 bool forceDirectLookup = false);

signals:
  /**
   * @brief Emitted when a subcollection widget is double-clicked.
   * @param subcollectionIndex The index of the subcollection.
   */
  void subcollectionDoubleClicked(int subcollectionIndex);

  /**
   * @brief Emitted when a virtual folder widget is double-clicked.
   * @param folderPath The relative path of the folder.
   */
  void virtualFolderDoubleClicked(const QString &folderPath);

  /**
   * @brief Emitted when items need to be loaded from the database.
   * @param startIndex Start of the range to load.
   * @param count Number of items to load.
   */
  void requestItemsRange(int startIndex, int count);

  /**
   * @brief Emitted when a tile's cover was skipped because @p artworkDir's
   * listing is not in the directory cache yet: a queued-but-unscanned entry
   * (Kartend-eyfik), or a cold cascade in a large aggregated view, whose
   * lookup never touches the disk (Kartend-birii).
   *
   * configureArtworkForWidget deliberately does not pay a synchronous stat
   * sweep while a prewarm is "in flight", on the promise that a post-prewarm
   * reconfigure will fill the miss. Nothing guaranteed that promise:
   * findArtworkForFileCached QUEUES a directory on a miss, but the only drain
   * was the prewarm worker in ScrollManager::receiveItemsRange — which needs a
   * DB chunk to arrive AND showAllSubcollectionItems to be on. A layout switch
   * fetches no chunks, so after a List round-trip every cover-bearing
   * directory stayed queued forever and the whole grid rendered placeholders;
   * a directory cache cleared after the chunks had landed did the same to
   * every tile built afterwards. Emitting this makes the deferral's promise
   * true on every path.
   */
  void requestArtworkPrewarm(const QString &artworkDir);

private:
  [[nodiscard]] ItemWidget *acquireWidget();
  void configureBaseWidget(ItemWidget *widget);
  void resolveMediaItemPaths(const QString &rawFileName, QString &fullPath, QString &displayName,
                             int &collectionIndex);
  void updateCollectionIndexFromDatabase(const QString &fullPath, int &collectionIndex);
  [[nodiscard]] QString resolvePlaceholderArtworkForCollection(int collectionIndex) const;
  void applyPlaceholderArtwork(ItemWidget *widget, const QString &placeholderArtwork) const;

  [[nodiscard]] IArtworkManager *artworkMgr() const;
  [[nodiscard]] IDatabaseManager *dbMgr() const;

  WidgetPoolManager *m_widgetPool = nullptr;
  const ApplicationContext *m_ctx = nullptr;
  QWidget *m_parentWidget = nullptr;

  CollectionContext m_context;
  int m_itemWidth = 0;
  int m_itemHeight = 0;
  int m_gridPitchWidth = 0;  ///< cell + spacing; see ItemWidget::setGridPitch
  int m_gridPitchHeight = 0; ///< cell + spacing; see ItemWidget::setGridPitch

  SubcollectionNameResolver m_subcollectionNameResolver;
  const QStringList *m_filePaths = nullptr;
  const QHash<QString, QString> *m_fileNames = nullptr;
  QHash<QString, QString> m_cachedArtworkPaths; // fullPath -> artworkPath from session cache
  /// Kartend-eyfik: true when EVERY directory the cover cascade would consult
  /// for @p artworkDir is warm, so a cached miss can be trusted as "artless"
  /// rather than "not scanned yet". Memoized because the cascade is ~10 path
  /// builds and this sits on the virtual-scroll widget-materialization path,
  /// where nearly every item shares one artwork directory. Keyed on the
  /// cache's contentsGeneration so the memo self-invalidates the moment any
  /// listing changes — a stale "settled" is precisely the false negative this
  /// exists to prevent.
  [[nodiscard]] bool artworkLookupSettled(const QString &artworkDir) const;
  mutable QHash<QString, bool> m_artworkCascadeSettled;
  mutable quint64 m_artworkCascadeGeneration = 0;
  // fullPath -> hand-linked cover (see setManualCoverPaths). Empty for every
  // library where nobody has linked a cover, which is the case the lookup in
  // configureArtworkForWidget short-circuits on.
  QHash<QString, QString> m_manualCoverPaths;
  // Memoized resolvePlaceholderArtworkForCollection results keyed by
  // collection index. The resolution walks the parent chain and expands
  // config variables, and ran once per widget materialization for a value
  // that only changes with the collections list or the active context —
  // both of which clear this cache (see the setters above).
  mutable QHash<int, QString> m_placeholderArtworkCache;
  QSet<int> m_pendingRangeRequests; // Tracks chunk start indices with pending
                                    // requests
  // Per-chunk count of consecutive empty (zero-row) responses. Bounds the
  // re-requests of a chunk that keeps coming back empty so it can't spin a
  // tight request loop; reset when the chunk fills or on a bulk clear
  // (Kartend-ejsf).
  QHash<int, int> m_emptyRangeAttempts;
  static constexpr int kMaxEmptyRangeAttempts = 3;
  int m_totalItemCount = 0;                               // Total items for adaptive chunk sizing
  const QList<CollectionConfig> *m_collections = nullptr; // Collection list for name lookup
  int m_collectionColumnWidth = 150;                      // Collection column width for list mode
  int m_artworkColumnWidth = 32;                          // Artwork column width for list mode

  void prefetchAdjacentChunks(int currentMediaIndex, int chunkSize);
};

#endif // ITEMWIDGETFACTORY_H
