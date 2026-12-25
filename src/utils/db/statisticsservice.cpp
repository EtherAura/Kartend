// Off-thread aggregation of library-wide usage statistics. See the header for
// the contract; the body mirrors what the Statistics dialog used to run inline,
// moved here so the logic is reusable and testable without the dialog.
#include "statisticsservice.h"

#include <algorithm>
#include <atomic>
#include <utility>

#include <QSqlDatabase>
#include <QSqlQuery>

#include "historystore.h"
#include "usagestatsstore.h"

namespace StatisticsService {

namespace {
constexpr int TOP_LIST_LIMIT = 50;
constexpr int RECENT_LIST_LIMIT = 50;
constexpr int NEVER_LIST_LIMIT = 50;
constexpr int HISTORY_LIST_LIMIT = 1000;
} // namespace

StatsSnapshot gather(const QString &dbPath, const QString &cutoffIso) {
  StatsSnapshot s;
  if (dbPath.isEmpty()) {
    return s;
  }
  // Unique connection name per call so concurrent / sequential gathers never
  // collide in QSqlDatabase's global registry.
  static std::atomic<quint64> connSeq{0};
  const QString conn =
      QStringLiteral("kartend_stats_%1").arg(connSeq.fetch_add(1, std::memory_order_relaxed));
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    db.setDatabaseName(dbPath);
    db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
    // Wait briefly for a concurrent writer rather than failing the read.
    if (db.open() && QSqlQuery(db).exec(QStringLiteral("PRAGMA busy_timeout = 3000"))) {
      const auto readInto = [](auto &field, auto result) {
        if (result.isError()) {
          return false;
        }
        field = std::move(result.value());
        return true;
      };
      s.ok =
          readInto(s.agg, UsageStatsStore::loadAggregate(db)) &&
          readInto(s.played7Days, UsageStatsStore::countPlayedSince(db, cutoffIso)) &&
          readInto(s.topPlayed, UsageStatsStore::loadTopPlayed(db, TOP_LIST_LIMIT)) &&
          readInto(s.recentlyPlayed, UsageStatsStore::loadRecentlyPlayed(db, RECENT_LIST_LIMIT)) &&
          readInto(s.neverPlayed, UsageStatsStore::loadNeverPlayed(db, NEVER_LIST_LIMIT)) &&
          readInto(s.byCollection, UsageStatsStore::loadCollectionBreakdown(db)) &&
          readInto(s.history, HistoryStore::loadRecent(db, HISTORY_LIST_LIMIT)) &&
          readInto(s.historyCount, HistoryStore::count(db));
    }
  }
  // db is out of scope (and the store helpers destroyed their queries) before
  // removeDatabase, so Qt doesn't warn about a connection still in use.
  QSqlDatabase::removeDatabase(conn);
  if (!s.ok) {
    return {}; // Discard any partial results.
  }
  s.totalNever = std::max<qint64>(0, s.agg.totalItems - s.agg.itemsLaunchedAtLeastOnce);
  return s;
}

} // namespace StatisticsService
