// Paginated item queries on the QueryManager worker.
#include "querymanager.h"

#include "sqllike.h"

#include "loggingcategories.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "collection/collectioncontext.h"
#include "errorutils.h"
#include "pathutils.h"
#include "queryhelpers.h"
#include "querymanagerhelpers.h"
#include "querymanagersql.h"
#include "searchqueryparser.h"
#include "uiconstants/database.h"

using ErrorUtils::ErrorCode;
using ErrorUtils::ErrorContext;
using QueryManagerInternal::buildFtsPrefixQuery;
using QueryManagerInternal::canonicalKeyPath;
using QueryManagerInternal::displayNameForBase;

Q_DECLARE_LOGGING_CATEGORY(lcQueryManager)

void QueryManager::fetchItemsRange(const CollectionContext &context,
                                   const QList<CollectionConfig> &allCollections, int offset,
                                   int limit, const QString &filter) {
  assertOwnerThread();
  if (!ensureDatabaseAvailable("QueryManager::fetchItemsRange")) {
    emit itemsRangeLoaded(offset, QStringList(), QHash<QString, QString>(),
                          QHash<QString, QString>(), QHash<QString, QString>(),
                          QHash<QString, int>(), context.currentIndex);
    return;
  }

  // Ensure we see the latest data committed by the scan worker.
  // This is critical after a rescan - without it, the range query may return
  // stale/empty results from a cached WAL snapshot.
  refreshWalView();

  if (!context.isValid()) {
    auto err = ErrorContext::error(ErrorCode::InvalidCollectionContext,
                                   "Invalid collection context", "QueryManager::fetchItemsRange");
    ErrorUtils::logError(err);
    emit errorOccurred(err);
    return;
  }

  // Note: We assume ensureCollectionScanned was called during fetchItemCount.
  // For performance, we don't re-scan here.

  CollectionContext ctx = context;
  ctx.config.mediaDirectory =
      PathUtils::validateAndExpandPath(ctx.config.mediaDirectory, ctx.config.name);
  ctx.config.artworkDirectory =
      PathUtils::validateAndExpandPath(ctx.config.artworkDirectory, ctx.config.name);

  QStringList uuids = collectCollectionUuids(ctx, allCollections);
  CollectionDirMaps dirMaps = buildDirectoryMaps(ctx, allCollections);

  // empty playlist short-circuits — no UUIDs means no items to
  // fetch. Emit an empty result so the navigation overlay clears instead of
  // hanging on an "in flight" count.
  if (ctx.config.isPlaylist && uuids.isEmpty()) {
    emit itemsRangeLoaded(offset, QStringList(), QHash<QString, QString>(),
                          QHash<QString, QString>(), QHash<QString, QString>(),
                          QHash<QString, int>(), context.currentIndex);
    return;
  }
  if (ctx.config.isPlaylist && !ensurePlaylistScopePopulated(ctx.config.playlistId)) {
    auto err = ErrorContext::warning(ErrorCode::DatabaseQueryFailed,
                                     "Failed to populate playlist scope for range query",
                                     "QueryManager::fetchItemsRange");
    ErrorUtils::logError(err);
    emit errorOccurred(err);
    emit itemsRangeLoaded(offset, QStringList(), QHash<QString, QString>(),
                          QHash<QString, QString>(), QHash<QString, QString>(),
                          QHash<QString, int>(), context.currentIndex);
    return;
  }

  const QString trimmedFilter = filter.trimmed();
  // Parse structured tokens out of the search bar input. The free-text
  // portion drives the existing FTS/LIKE path; the token clauses get
  // appended to the WHERE chain below. Mirrors the symmetric
  // fetchItemCountImpl call so totals + ranges stay in sync.
  const SearchQueryParser::SearchQuery parsedQuery = SearchQueryParser::parse(trimmedFilter);
  const QString freeText = parsedQuery.freeText.trimmed();
  const QueryHelpers::SearchTokenClauses tokenClauses =
      QueryHelpers::buildSearchTokenClauses(parsedQuery, QStringLiteral("items"));
  if (!parsedQuery.unknownTokens.isEmpty()) {
    qCDebug(lcSearchDiag) << "[QueryManager] fetchItemsRange: unknown search tokens (ignored):"
                          << parsedQuery.unknownTokens;
  }

  qCDebug(lcSearchDiag) << "[QueryManager] fetchItemsRange: collIndex=" << context.currentIndex
                        << "offset=" << offset << "limit=" << limit << "filter='" << trimmedFilter
                        << "' includeSubfolders="
                        << context.config.folderBrowsing.includeContentSubfolders
                        << " showAllSubfolderItems="
                        << context.config.folderBrowsing.showAllSubfolderItems
                        << " currentSubfolder='" << context.config.folderBrowsing.currentSubfolder
                        << "'";
  // Snapshot the diag toggle once per process: the env var cannot change
  // mid-run and this slot otherwise re-reads it a dozen times per page on
  // the scroll paging hot path.
  static const bool rangeDiag = qEnvironmentVariableIsSet("KARTEND_RANGE_DIAG");
  QElapsedTimer rangeTimer;
  if (rangeDiag) {
    rangeTimer.start();
  }

  // Per-uuid QDir memo for row materialization: the row loops below
  // otherwise construct a fresh QDir (path normalization) per row for the
  // same handful of media directories.
  QHash<QString, QDir> mediaDirByUuid;
  const auto mediaDirFor = [&dirMaps, &mediaDirByUuid](const QString &uuid) -> QDir {
    const auto it = mediaDirByUuid.constFind(uuid);
    if (it != mediaDirByUuid.constEnd()) {
      return it.value();
    }
    QDir dir(dirMaps.uuidToMediaDir.value(uuid));
    mediaDirByUuid.insert(uuid, dir);
    return dir;
  };
  // QFileInfo(keyPath).completeBaseName() equivalent via string ops — the
  // key paths here are '/'-separated (canonicalKeyPath with dedup=false is a
  // passthrough of QDir-built paths), so the file name is the segment after
  // the last '/' and the complete base name strips from the LAST '.' inside
  // that segment. Saves a QFileInfo construction per row.
  const auto completeBaseNameOf = [](const QString &keyPath) {
    const qsizetype start = keyPath.lastIndexOf(u'/') + 1;
    const qsizetype dot = keyPath.lastIndexOf(u'.');
    return (dot >= start) ? keyPath.mid(start, dot - start) : keyPath.mid(start);
  };

  // ═══════════════════════════════════════════════════════════════════════════
  // FAST PATH: Use precomputed sorted cache for O(1) range lookups
  // ═══════════════════════════════════════════════════════════════════════════
  const auto folder =
      QueryHelpers::folderScope(ctx.config.folderBrowsing, freeText, tokenClauses.sql);
  // Playlist membership is outside the cache key. Always query it directly.
  const bool isPlaylist = ctx.config.isPlaylist;
  if (!isPlaylist) {
    const SortCacheRequest request{uuids, trimmedFilter, ctx.sortMode, folder};
    bool useCache = hasSortedItemsCache(request);
    if (ctx.sortMode == SortMode::Random) {
      // A stale order is a miss even on the first page after navigation.
      // Cancel any queued build so it cannot replace this shuffle between pages.
      m_pendingCacheBuild.reset();
      if (!useCache) {
        if (rangeDiag) {
          qCDebug(lcSearchDiag)
              << "[RangeDiag] fetchItemsRange: building Random cache synchronously";
        }
        useCache = populateSortedItemsCache(request);
      }
    } else if (!useCache) {
      if (m_sortedItemsCacheValid) clearSortedItemsCache();
      // A cached viewport can request a deep page without a preceding count.
      if (uuids.size() >= 10 && offset >= UIConstants::Database::PRECOMPUTE_SORT_THRESHOLD) {
        if (rangeDiag) {
          qCDebug(lcSearchDiag)
              << "[RangeDiag] fetchItemsRange: scheduling deferred cache build, offset=" << offset;
        }
        scheduleDeferredCacheBuild(request);
      }
    }

    if (useCache) {
      if (rangeDiag) {
        qCDebug(lcSearchDiag) << "[RangeDiag] fetchItemsRange: using sorted cache, offset="
                              << offset << "limit=" << limit;
      }

      QStringList filePaths;
      QHash<QString, QString> fileNames;
      QHash<QString, QString> fileToArtworkDir;
      QHash<QString, QString> fileToMediaDir;
      QHash<QString, int> fileToCollectionIndex;

      // Simple position-based range query - O(1) regardless of offset.
      // Cached prepared statement (Kartend-de4ft): this fires once per
      // scroll page, so the per-call prepare() was pure overhead.
      QSqlQuery &cacheQuery = getPreparedStatement(QuerySQL::SELECT_SORTED_CACHE_RANGE);
      cacheQuery.bindValue(0, offset);
      cacheQuery.bindValue(1, offset + limit);

      if (cacheQuery.exec()) {
        while (cacheQuery.next()) {
          QString relPath = cacheQuery.value(0).toString();
          QString uuid = cacheQuery.value(1).toString();
          QString mediaDir = dirMaps.uuidToMediaDir.value(uuid);
          QString artworkDir = dirMaps.uuidToArtworkDir.value(uuid);
          int collectionIndex = dirMaps.uuidToCollectionIndex.value(uuid, -1);

          QString fullPath;
          if (QDir::isAbsolutePath(relPath)) {
            fullPath = relPath;
          } else {
            fullPath = mediaDirFor(uuid).absoluteFilePath(relPath);
          }

          QString keyPath = canonicalKeyPath(fullPath, false, nullptr);
          filePaths.append(keyPath);
          fileNames[keyPath] = displayNameForBase(completeBaseNameOf(keyPath));
          if (!artworkDir.isEmpty()) {
            fileToArtworkDir[keyPath] = artworkDir;
          }
          if (!mediaDir.isEmpty()) {
            fileToMediaDir[keyPath] = mediaDir;
          }
          if (collectionIndex >= 0) {
            fileToCollectionIndex[keyPath] = collectionIndex;
          }
        }

        if (rangeDiag) {
          qCDebug(lcSearchDiag) << "[RangeDiag] fetchItemsRange (cached): totalMs="
                                << rangeTimer.elapsed() << "resultCount=" << filePaths.size();
        }

        // Release the cursor before returning: the statement is cached now,
        // and an unfinished cursor would hold this connection's read
        // transaction (and its WAL snapshot) open until the next fetch.
        cacheQuery.finish();
        emit itemsRangeLoaded(offset, filePaths, fileNames, fileToArtworkDir, fileToMediaDir,
                              fileToCollectionIndex, context.currentIndex);
        return;
      } else {
        // Cache query failed - fall through to standard path
        if (rangeDiag) {
          qCDebug(lcSearchDiag) << "[RangeDiag] fetchItemsRange: cache query failed, "
                                   "falling back:"
                                << cacheQuery.lastError().text();
        }
        cacheQuery.finish(); // after the lastError() read above
      }
    }
  }

  // ═══════════════════════════════════════════════════════════════════════════
  // SLOW PATH: Standard ORDER BY + OFFSET (fallback for small collections)
  // ═══════════════════════════════════════════════════════════════════════════

  if (m_itemsFtsAvailable && !m_itemsFtsReady) {
    m_itemsFtsReady = isItemsFtsReadyFromDb();
  }
  const QString ftsQuery = (m_itemsFtsAvailable && m_itemsFtsReady && !freeText.isEmpty())
                               ? buildFtsPrefixQuery(freeText)
                               : QString();
  const bool useFts = !ftsQuery.isEmpty();

  // Check if we need to use temp table for large UUID lists
  // SQLite has a default limit of 999 bind variables
  bool useTempTable = false;
  const QString uuidClause = buildUuidFilterClause(uuids, useTempTable);

  if (useTempTable) {
    if (!ensureQueryUuidsPopulated(uuids)) {
      auto err = ErrorContext::warning(ErrorCode::DatabaseQueryFailed,
                                       "Failed to populate UUID temp table for range query",
                                       "QueryManager::fetchItemsRange");
      ErrorUtils::logError(err);
      emit errorOccurred(err);
      emit itemsRangeLoaded(offset, QStringList(), QHash<QString, QString>(),
                            QHash<QString, QString>(), QHash<QString, QString>(),
                            QHash<QString, int>(), context.currentIndex);
      return;
    }
  }

  QString sql;
  if (useFts) {
    // (collection_uuid, path) is the item identity — keep both columns and
    // emit one row per matching item so same-named files across
    // subcollections render as distinct tiles. The downstream pipeline
    // re-keys by absolute path (mediaDir/path) which stays unique.
    if (useTempTable) {
      sql = "SELECT path, collection_uuid, name as sort_name, "
            "last_modified as sort_last_modified, file_size as sort_file_size FROM items "
            "WHERE id IN (SELECT rowid FROM items_fts WHERE items_fts MATCH ?) AND EXISTS " +
            uuidClause;
    } else {
      sql = "SELECT path, collection_uuid, name as sort_name, "
            "last_modified as sort_last_modified, file_size as sort_file_size FROM items "
            "WHERE id IN (SELECT rowid FROM items_fts WHERE items_fts MATCH ?) AND "
            "collection_uuid IN " +
            uuidClause;
    }
  } else {
    if (useTempTable) {
      sql = "SELECT path, collection_uuid, name as sort_name, "
            "last_modified as sort_last_modified, file_size as sort_file_size FROM items "
            "WHERE EXISTS " +
            uuidClause;
    } else {
      sql = "SELECT path, collection_uuid, name as sort_name, "
            "last_modified as sort_last_modified, file_size as sort_file_size FROM items "
            "WHERE collection_uuid IN " +
            uuidClause;
    }
  }

  sql += folder.clause();

  if (!freeText.isEmpty()) {
    if (!useFts) {
      sql += QStringLiteral(" AND name LIKE ?") + KartendDb::kLikeEscape;
    }
  }

  // Append parsed structured-token clauses — same helper as fetchItemCount
  // so totals stay in sync with the rendered tile range.
  sql += tokenClauses.sql;

  // same playlist EXISTS clause as fetchItemCountImpl.
  if (isPlaylist) {
    sql += " AND EXISTS (SELECT 1 FROM query_playlist_scope p "
           "WHERE p.uuid = items.collection_uuid AND p.path = items.path)";
  }

  // Playlists and failed cache builds use alphabetical order for Random.
  if (ctx.sortMode == SortMode::Random) {
    qCWarning(lcQueryManager)
        << "[QueryManager] fetchItemsRange: Random sort reached slow path unexpectedly";
  }
  sql +=
      QStringLiteral(" ") + QueryHelpers::orderByForSortMode(ctx.sortMode, /*useSortPrefix=*/true,
                                                             /*withLimitOffset=*/true);

  if (rangeDiag) {
    qCDebug(lcSearchDiag) << "[RangeDiag] fetchItemsRange (slow path): offset=" << offset
                          << "limit=" << limit << "uuids=" << uuids.size()
                          << "useTempTable=" << useTempTable;
  }

  // Use cached prepared statement - dynamic SQL is cached by query string
  QSqlQuery &query = getPreparedStatement(sql);
  int bindPos = 0;

  // Bind FTS MATCH first (it appears first in the FTS SQL)
  if (useFts) {
    query.bindValue(bindPos++, ftsQuery);
  }
  // Then bind collection UUIDs (only when not using temp table)
  if (!useTempTable) {
    for (const QString &uuid : uuids) {
      query.bindValue(bindPos++, uuid);
    }
  }
  if (!folder.subfolder.isEmpty()) {
    query.bindValue(bindPos++, folder.likePattern());
  }
  if (!freeText.isEmpty() && !useFts) {
    query.bindValue(bindPos++, "%" + KartendDb::escapeLike(freeText) + "%");
  }
  for (const QVariant &v : tokenClauses.binds) {
    query.bindValue(bindPos++, v);
  }
  query.bindValue(bindPos++, limit);
  query.bindValue(bindPos++, offset);

  QStringList filePaths;
  QHash<QString, QString> fileNames;
  QHash<QString, QString> fileToArtworkDir;
  QHash<QString, QString> fileToMediaDir;
  QHash<QString, int> fileToCollectionIndex;

  qint64 execMs = 0;
  if (query.exec()) {
    if (rangeDiag) {
      execMs = rangeTimer.elapsed();
    }
    while (query.next()) {
      QString relPath = query.value(0).toString();
      QString uuid = query.value(1).toString();
      QString mediaDir = dirMaps.uuidToMediaDir.value(uuid);
      QString artworkDir = dirMaps.uuidToArtworkDir.value(uuid);
      int collectionIndex = dirMaps.uuidToCollectionIndex.value(uuid, -1);

      QString fullPath;
      if (QDir::isAbsolutePath(relPath)) {
        fullPath = relPath;
      } else {
        fullPath = mediaDirFor(uuid).absoluteFilePath(relPath);
      }

      QString keyPath = canonicalKeyPath(fullPath, false, nullptr);
      filePaths.append(keyPath);
      fileNames[keyPath] = displayNameForBase(completeBaseNameOf(keyPath));
      if (!artworkDir.isEmpty()) {
        fileToArtworkDir[keyPath] = artworkDir;
      }
      if (!mediaDir.isEmpty()) {
        fileToMediaDir[keyPath] = mediaDir;
      }
      if (collectionIndex >= 0) {
        fileToCollectionIndex[keyPath] = collectionIndex;
      }
    }

    if (rangeDiag) {
      qCDebug(lcSearchDiag) << "[RangeDiag] fetchItemsRange: execMs=" << execMs
                            << "totalMs=" << rangeTimer.elapsed()
                            << "resultCount=" << filePaths.size();
    }

    if (qEnvironmentVariableIsSet("KARTEND_SEARCH_DIAG")) {
      qCDebug(lcSearchDiag) << "[QueryManager] fetchItemsRange: returned paths="
                            << filePaths.size();
      if (!filePaths.isEmpty()) {
        qCDebug(lcSearchDiag) << "[QueryManager] fetchItemsRange: firstPath=" << filePaths.first();
      }
    }
  } else {
    if (rangeDiag) {
      qCDebug(lcSearchDiag) << "[RangeDiag] fetchItemsRange: QUERY FAILED after"
                            << rangeTimer.elapsed() << "ms:" << query.lastError().text();
    }
    auto err = ErrorContext::error(ErrorCode::DatabaseQueryFailed, "Fetch items range failed",
                                   "QueryManager::fetchItemsRange")
                   .withDetails(query.lastError().text());
    ErrorUtils::logError(err);
    emit errorOccurred(err);
  }

  emit itemsRangeLoaded(offset, filePaths, fileNames, fileToArtworkDir, fileToMediaDir,
                        fileToCollectionIndex, context.currentIndex);
}
