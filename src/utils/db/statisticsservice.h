#ifndef KARTEND_UTILS_DB_STATISTICSSERVICE_H
#define KARTEND_UTILS_DB_STATISTICSSERVICE_H

#include <QHash>
#include <QList>
#include <QString>

#include "historystore.h"
#include "usagestatsstore.h"

// Aggregates library-wide usage statistics without using the GUI or sharing
// the main SQLite connection, so StatisticsDialog can run it off the UI thread.

namespace StatisticsService {

/// Figures for the Statistics dialog. `ok` is true only if the database opened
/// and every required usage and history query succeeded. An empty library is
/// a successful result with zero counts.
struct StatsSnapshot {
  UsageStatsStore::AggregateStats agg;
  qint64 played7Days = 0;
  qint64 totalNever = 0;
  QList<UsageStatsStore::ItemUsageRow> topPlayed;
  QList<UsageStatsStore::ItemUsageRow> recentlyPlayed;
  QList<UsageStatsStore::ItemUsageRow> neverPlayed;
  QHash<QString, UsageStatsStore::CollectionUsage> byCollection;
  QList<HistoryStore::HistoryEntry> history;
  qint64 historyCount = 0;
  bool ok = false;
};

/// Opens and removes a private read-only SQLite connection on the calling thread.
/// WAL mode lets each query read committed data while the main connection writes.
/// @p cutoffIso is the ISO-8601 UTC start of the "played recently" window.
/// Returns a default snapshot (`ok == false`) if @p dbPath is empty or missing,
/// the open fails, or any store query fails. Never creates a missing database.
[[nodiscard]] StatsSnapshot gather(const QString &dbPath, const QString &cutoffIso);

} // namespace StatisticsService

#endif // KARTEND_UTILS_DB_STATISTICSSERVICE_H
