#ifndef SCRAPEWRITEWORKER_H
#define SCRAPEWRITEWORKER_H

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QPair>
#include <QSqlDatabase>
#include <QString>

#include "scrapepersistence.h"
#include "scrapertypes.h"

namespace Scraper {

/// Worker-thread DB writer for BatchScrapeRunner.
///
/// Owns its own QSqlDatabase connection (separate from the main-thread
/// DatabaseManager connection) so that per-item metadata writes during a
/// batch scrape do not run on the main thread. SQLite WAL mode lets one
/// writer + UI-thread readers coexist without blocking, so the user can
/// keep navigating the library while a 50K-item batch grinds through.
///
/// Threading contract:
///   - Constructed on the main thread.
///   - moveToThread(workerThread) BEFORE workerThread->start().
///   - First main-thread caller queues `openConnection` (queued
///     connection) so the QSqlDatabase is created on the worker thread —
///     Qt's SQL module pins a connection to the thread that opened it.
///   - `performWrite` and `recordNoEntry` run on the worker thread; the
///     runner posts to them via QMetaObject::invokeMethod with
///     Qt::QueuedConnection. All their DB work (the metadata save, the
///     not-found stamp record, and its removal after a successful save)
///     uses the worker's own connection.
///   - `writeCompleted` is emitted on the worker thread; the runner
///     receives it on the main thread via Qt::AutoConnection (queued
///     across thread boundaries).
///   - On shutdown the runner queues `closeConnection`, then
///     workerThread->quit() + wait().
///
/// The connection name is unique per worker instance — a process can host
/// many concurrent runners (e.g. when a previous Scraper dialog was left
/// open and the user starts another) and Qt requires distinct connection
/// names per QSqlDatabase.
class ScrapeWriteWorker : public QObject {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(ScrapeWriteWorker)
public:
  explicit ScrapeWriteWorker(QString connectionName, QObject *parent = nullptr);
  ~ScrapeWriteWorker() override;

public slots:
  /// Open the SQLite connection on the current (worker) thread. Idempotent —
  /// repeated calls are no-ops while the connection stays valid. Failure to
  /// open is logged and leaves `m_db` invalid; subsequent `performWrite`
  /// calls will then fail-fast and emit `writeCompleted(..., false)` so
  /// the runner can record the per-item error like any other save failure.
  void openConnection();

  /// Close + remove the worker connection. Call before quitting the
  /// worker thread so the connection isn't leaked into Qt's global
  /// driver registry (QSqlDatabase::removeDatabase warns when called
  /// from a thread that doesn't own the connection).
  void closeConnection();

  /// Perform a per-item merged save on the worker thread. Emits
  /// `writeCompleted(requestId, ok)` on completion. `requestId` is an
  /// opaque token chosen by the runner so it can correlate the reply
  /// back to the right pending item (with itemConcurrency > 1 several
  /// requests are in flight).
  ///
  /// When the save succeeds and @p provider is non-empty, also removes
  /// @p provider's not-found stamp for (collectionUuid, sourcePath) via
  /// ScrapeNotFoundStore::remove on the same worker connection
  /// (Kartend-bb8df): the provider recognised the item, so it is no longer a
  /// known miss. Stamps of other providers and other items are untouched; a
  /// failed save removes nothing. A remove error is logged at warning and
  /// does not change `ok`. An empty @p provider (the default) skips the
  /// removal.
  void performWrite(quint64 requestId, const QString &collectionUuid, const QString &sourcePath,
                    const Scraper::ScrapedItem &scraped,
                    const Scraper::NonStandardArtworkList &nonStandardArtwork,
                    const QString &provider = QString());

  /// Record (insert or refresh) @p provider's not-found stamp for
  /// (collectionUuid, sourcePath) via ScrapeNotFoundStore::record on the
  /// worker connection (Kartend-bb8df). Writes nothing else — no
  /// item_metadata row, no sidecar. Emits `noEntryRecorded(requestId, ok)`
  /// once the statement has run (or failed).
  void recordNoEntry(quint64 requestId, const QString &collectionUuid, const QString &sourcePath,
                     const QString &provider, const QString &lookupKey, const QDateTime &missedAt);

signals:
  /// Emitted on the worker thread after `performWrite` finishes. Crosses
  /// the thread boundary as a queued signal so the runner observes it on
  /// its own (main) thread.
  void writeCompleted(quint64 requestId, bool ok);

  /// Emitted on the worker thread after `recordNoEntry` finishes; queued to
  /// the runner like `writeCompleted`.
  void noEntryRecorded(quint64 requestId, bool ok);

private:
  QString m_connectionName;
  QSqlDatabase m_db;
};

} // namespace Scraper

#endif // SCRAPEWRITEWORKER_H
