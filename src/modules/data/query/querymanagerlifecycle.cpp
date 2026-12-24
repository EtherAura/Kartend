// Collection lifecycle persistence methods extracted from querymanager.cpp:
//   - loadItemsFromDatabaseByUuid (~30 LOC)
//   - invalidateCollectionCache
// All remain QueryManager members and access existing class state.
//
// saveItemsToDatabase moved into ScanService (scanservice.{h,cpp}).
#include "querymanager.h"

#include <QDateTime>
#include <QDir>
#include <QLoggingCategory>
#include <QSet>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include "dbtxn.h"
#include "errorutils.h"
#include "querymanagersql.h"

Q_DECLARE_LOGGING_CATEGORY(lcQueryManager)

using ErrorUtils::ErrorCode;
using ErrorUtils::ErrorContext;

QStringList QueryManager::loadItemsFromDatabaseByUuid(const QString &collectionUuid,
                                                      QHash<QString, QDateTime> *timestamps,
                                                      QHash<QString, qint64> *sizes,
                                                      QHash<QString, QString> *storedAbsByKey,
                                                      const QString &mediaDirForOverrides) {
  QStringList filePaths;

  if (!m_db.isOpen()) {
    auto err =
        ErrorContext::error(ErrorCode::DatabaseNotOpen, "Database is not open, cannot load items",
                            "QueryManager::loadItemsFromDatabaseByUuid");
    ErrorUtils::logError(err);
    return filePaths;
  }

  // Use cached prepared statement for loading items
  QSqlQuery &query = getPreparedStatement(QuerySQL::LOAD_ITEMS_BY_UUID);
  query.bindValue(0, collectionUuid);

  if (!query.exec()) {
    auto err =
        ErrorContext::error(ErrorCode::DatabaseQueryFailed, "Failed to load items from database",
                            "QueryManager::loadItemsFromDatabaseByUuid")
            .withDetails(query.lastError().text());
    ErrorUtils::logError(err);
    return filePaths;
  }

  // The SQL used to be SELECT DISTINCT over the path column alone; with
  // last_modified/file_size now in the projection (Kartend-m9r1s) the dedup
  // moved here so rows sharing a path can't reappear as duplicates.
  QSet<QString> seenPaths;
  while (query.next()) {
    const QString path = query.value(0).toString();
    if (seenPaths.contains(path)) {
      continue;
    }
    seenPaths.insert(path);
    filePaths.append(path);

    // Hand back the stored absolute path for rows the media-dir join cannot
    // reconstruct (Kartend-yxahw). The key stays relative because the
    // subfolder filtering in loadItems depends on it being relative; only the
    // ABSOLUTE resolution downstream needs correcting, and only for rows where
    // the two genuinely disagree.
    if (storedAbsByKey) {
      const QString storedAbs = query.value(1).toString();
      // Record ONLY genuine divergences. For an ordinary row the key is
      // relative and the stored path absolute, so a bare inequality test would
      // record an override for every item in the library; what matters is
      // whether the join RECONSTRUCTS the stored path.
      const QString rejoined =
          mediaDirForOverrides.isEmpty() ? path : QDir(mediaDirForOverrides).absoluteFilePath(path);
      if (!storedAbs.isEmpty() && storedAbs != rejoined) {
        storedAbsByKey->insert(path, storedAbs);
      }
    }

    // Hand back the persisted sort metadata so Date/Size sorts don't have to
    // re-stat every file (Kartend-m9r1s). Invalid timestamps and non-positive
    // sizes are intentionally NOT inserted: sortFiles falls back to a stat for
    // missing keys, which keeps rows the streaming scan pipeline persisted
    // without a file_size (DEFAULT 0) sorting by their real on-disk size.
    if (timestamps) {
      const QDateTime mtime = QDateTime::fromString(query.value(2).toString(), Qt::ISODate);
      if (mtime.isValid()) {
        timestamps->insert(path, mtime);
      }
    }
    if (sizes) {
      const qint64 size = query.value(3).toLongLong();
      if (size > 0) {
        sizes->insert(path, size);
      }
    }
  }

  return filePaths;
}

void QueryManager::invalidateQueryCaches() {
  assertOwnerThread();
  // Drop the in-memory + temp-table query caches without touching item rows.
  // The sorted-items cache validity hash keys on (collection uuids, filter,
  // sortMode) — NOT item contents — so adding/removing items in an existing
  // collection (e.g. a background rescan) leaves the hash matching and the
  // cache serving stale ranges/counts. The scan worker that commits those
  // changes is a different QueryManager instance, so it can't clear this
  // (query) worker's caches itself; DatabaseManager wires scan completion to
  // this slot (Kartend-6r4g2 / Kartend-fkvs).
  m_cachedQueryUuidsHash.clear();
  clearSortedItemsCache();
  m_cachedPlaylistScopeKey.clear();
  // Kartend-4fmu1: also drop the cross-load canonical-path cache. Its mtime
  // stamps catch touched/replaced files, but a rescan can retarget a symlink
  // at a different file with an unchanged mtime — re-resolving after
  // invalidation keeps the flattened-view dedup honest. Also prunes entries
  // for files deleted since they were cached.
  m_persistentCanonicalPaths.clear();
}

void QueryManager::invalidateCollectionCache(const QString &collectionUuid) {
  assertOwnerThread();
  // Release cached readers before writing, as in runWrite. A pinned WAL snapshot
  // cannot be upgraded after another connection has committed.
  m_statementCache.finishAll();
  invalidateQueryCaches();

  // The scan worker reads this marker on a separate connection. One atomic
  // UPDATE keeps the items for the scan to reconcile. A missing row already
  // triggers a scan.
  if (ensureDatabaseAvailable("QueryManager::invalidateCollectionCache")) {
    constexpr int MAX_ATTEMPTS = 5;
    constexpr int BASE_DELAY_MS = 100;
    for (int attempt = 1; attempt <= MAX_ATTEMPTS; ++attempt) {
      QSqlQuery &mark = getPreparedStatement(QuerySQL::MARK_COLLECTION_FOR_RESCAN);
      mark.bindValue(0, collectionUuid);
      if (mark.exec()) {
        break;
      }
      const auto err = ErrorContext::error(ErrorCode::DatabaseQueryFailed,
                                           "Failed to mark collection for rescan",
                                           "QueryManager::invalidateCollectionCache")
                           .withDetails(mark.lastError().text());
      if (!KartendDb::isLockContentionError(err) || attempt == MAX_ATTEMPTS ||
          teardownRequested()) {
        ErrorUtils::logError(err);
        break;
      }
      QThread::msleep(BASE_DELAY_MS << (attempt - 1));
    }
  }
  // Navigation waits for this UUID even if the write failed.
  emit cacheInvalidated(collectionUuid);
}

void QueryManager::invalidateUsageSensitiveCaches() {
  assertOwnerThread();
  // A launch / usage reset / favorite toggle mutates per-item usage or
  // playlist-membership rows without changing the item set. The sorted-items
  // cache baked the played:/favorite:/tag: token clauses into its result set
  // at build time, so a filtered grid (and its counts) would otherwise stay
  // stale for the whole session. Launches and toggles are rare; the rebuild
  // is cheap.
  clearSortedItemsCache();
  // Scope key: the next ensurePlaylistScopePopulated sees a key mismatch and
  // re-evaluates the filter against current item data.
  m_cachedPlaylistScopeKey.clear();
}

void QueryManager::runWrite(std::function<bool(QSqlDatabase &)> op, const QString &context,
                            std::function<void()> onSettled) {
  assertOwnerThread();
  if (!op) {
    return;
  }
  runWriteRung(std::move(op), context, std::move(onSettled), /*deferral=*/0);
}

void QueryManager::runWriteRung(std::function<bool(QSqlDatabase &)> op, const QString &context,
                                std::function<void()> onSettled, int deferral) {
  assertOwnerThread();
  // Kartend-dbqt5: the worker connection opens lazily on the first query
  // slot. A queued write dispatched before any read (launch-on-startup
  // stats, the startup orphan purge) used to be SILENTLY dropped here when
  // no query had opened the connection yet — ensure it like the query
  // slots do (ensureDatabaseAvailable falls back to full init on a
  // never-registered cold-start connection; ensureDatabaseConnection alone
  // refuses those). Re-checked on every rung: a requeued attempt resumes on
  // whatever connection state the deferral window left behind.
  if (!m_db.isOpen() && !ensureDatabaseAvailable("QueryManager::runWrite")) {
    if (onSettled) {
      onSettled();
    }
    return;
  }
  // Kartend-cbtml: the scan worker is a SEPARATE connection that holds long
  // batched write transactions; this connection's busy_timeout is
  // deliberately short (WORKER_BUSY_TIMEOUT_MS — fail-fast for the UI query
  // slots), so a launch / history write landing inside a scan-commit window
  // used to fail with SQLITE_BUSY and be dropped silently. Retry the op with
  // bounded backoff — each attempt additionally waits busy_timeout inside
  // SQLite before reporting busy. The op returns true when settled (success,
  // or a permanent failure it already logged) and false only on transient
  // lock contention.
  //
  // Kartend-rctcv: this inline ladder runs ONCE, on the first rung, and every
  // later rung is a SINGLE attempt — the waiting happens off-thread in the
  // requeue timer below, where the event loop stays free to serve reads (and
  // to let the lock holder finish). The inline rung used to run 5 attempts
  // with 100/200/400/800ms sleeps (~4s worst case counting the 500ms
  // busy_timeout each attempt pays); those sleeps block the worker thread,
  // so queued UI reads stalled behind a single contended write. It is now 2
  // attempts — one immediate, one after the first 100ms backoff, ~1.1s worst
  // case — and the removed attempts moved onto the deferral schedule below,
  // which keeps the total attempt count and the write-loss bound unchanged.
  constexpr int MAX_INLINE_ATTEMPTS = 2;
  constexpr int BASE_DELAY_MS = 100;
  const int attempts = (deferral == 0) ? MAX_INLINE_ATTEMPTS : 1;
  // Kartend-5esj1: release this connection's cached cursors before writing.
  // A cached SELECT read with a single next() (fetchItemCountImpl's COUNT(*),
  // ScanService::needsRescan's lookups) stays active after its slot returns
  // and pins the connection's implicit WAL read transaction. Once another
  // connection commits, every write on the pinned snapshot fails with
  // SQLITE_BUSY_SNAPSHOT — which no busy_timeout, backoff or deferral can
  // outwait, because only this thread can release it. Every rung re-checks:
  // reads served during the deferral window can pin it again. finish() keeps
  // the compiled statements (same as refreshWalView).
  m_statementCache.finishAll();
  for (int attempt = 1; attempt <= attempts; ++attempt) {
    if (op(m_db)) {
      if (attempt > 1 || deferral > 0) {
        qCWarning(lcQueryManager).nospace()
            << context << ": worker write landed on attempt " << attempt << " of deferral "
            << deferral << " after database-is-locked contention";
      }
      if (onSettled) {
        onSettled();
      }
      return;
    }
    if (attempt == attempts) {
      break;
    }
    // Mirror the Kartend-kfnv7 teardown bail: sleeping through the remaining
    // backoff could exceed the destructor's wait budget.
    if (teardownRequested()) {
      qCWarning(lcQueryManager).nospace()
          << context << ": worker write abandoned during teardown (attempt " << attempt << "/"
          << attempts << ", database locked)";
      if (onSettled) {
        onSettled();
      }
      return;
    }
    qCWarning(lcQueryManager).nospace()
        << context << ": worker write hit database-is-locked (attempt " << attempt << "/"
        << attempts << "), backing off " << (BASE_DELAY_MS * (1 << (attempt - 1))) << "ms";
    QThread::msleep(BASE_DELAY_MS * (1 << (attempt - 1)));
  }

  // Kartend-rctcv: the inline budget is spent and the database is still locked.
  // Requeue rather than drop — losing the write here is what silently cost a
  // launch its play_count increment and its history row. The attempts the old
  // inline ladder ran on-thread live here now: the 125/250/500ms rungs cover
  // the ground its removed 200/400/800ms sleeps did (off-thread, so reads keep
  // flowing), then the original 1/2/4/8/16s tail. Bounded: 8 deferrals, ~32s
  // of deferral on top of the inline ~1.1s — the total attempt count (10) and
  // the ~35s write-loss bound match the previous 5-inline + 5-deferred
  // schedule, after which a lock this durable is a stuck holder rather than a
  // scan we can outwait.
  constexpr int MAX_WRITE_DEFERRALS = 8;
  constexpr int DEFERRAL_BASE_DELAY_MS = 125;
  if (deferral >= MAX_WRITE_DEFERRALS) {
    qCWarning(lcQueryManager).nospace()
        << context << ": worker write LOST after " << MAX_WRITE_DEFERRALS
        << " deferrals — database stayed locked (long-running scan transaction?)";
    if (onSettled) {
      onSettled();
    }
    return;
  }
  if (teardownRequested()) {
    qCWarning(lcQueryManager).nospace()
        << context << ": worker write abandoned during teardown (deferral " << deferral
        << ", database locked)";
    if (onSettled) {
      onSettled();
    }
    return;
  }
  const int delayMs = DEFERRAL_BASE_DELAY_MS * (1 << deferral);
  qCWarning(lcQueryManager).nospace()
      << context << ": worker write still locked after the inline ladder; requeueing (deferral "
      << (deferral + 1) << "/" << MAX_WRITE_DEFERRALS << ") in " << delayMs << "ms";
  // `this` as the timer's context object: the callback is delivered on the
  // worker thread (where this object lives, so assertOwnerThread holds on the
  // next rung) and is silently dropped if the QueryManager dies first — the
  // deferral must never outlive the connection it writes to.
  QTimer::singleShot(
      delayMs, this,
      [this, op = std::move(op), context, onSettled = std::move(onSettled), deferral]() mutable {
        runWriteRung(std::move(op), context, std::move(onSettled), deferral + 1);
      });
}
