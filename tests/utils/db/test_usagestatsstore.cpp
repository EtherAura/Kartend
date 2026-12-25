// Tests for UsageStatsStore.
//
// Uses an in-memory SQLite database with the full migration chain applied so
// the schema mirrors what the live app sees. The Most Launched tie-break,
// two-collection and caller-stamp cases use the shared on-disk MigratedDb
// fixture (production bootstrap).
#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QLocale>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QTest>
#include <QTime>
#include <QTimeZone>

#include "../../support/migrateddb.h"
#include "dbmigrations.h"
#include "usagestatsstore.h"

namespace {

auto openMemoryDb(const QString &connName) -> QSqlDatabase {
  auto db = QSqlDatabase::addDatabase("QSQLITE", connName);
  db.setDatabaseName(":memory:");
  if (!db.open()) {
    qWarning("Failed to open in-memory db: %s", qPrintable(db.lastError().text()));
  }
  return db;
}

auto closeAndRemove(QSqlDatabase &db, const QString &connName) -> void {
  db.close();
  db = QSqlDatabase();
  QSqlDatabase::removeDatabase(connName);
}

auto seedDatabase(QSqlDatabase &db) -> void {
  QSqlQuery q(db);
  QVERIFY(q.exec("CREATE TABLE collections (id INTEGER PRIMARY KEY, name TEXT NOT NULL)"));
  QVERIFY(q.exec("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                 "path TEXT NOT NULL, last_modified TEXT)"));
  DbMigrations::applySchemaMigrations(db, "test");
}

auto insertItem(QSqlDatabase &db, const QString &uuid, const QString &path, const QString &name)
    -> void {
  QSqlQuery q(db);
  q.prepare("INSERT INTO items (collection_uuid, path, name, last_modified) "
            "VALUES (?, ?, ?, '2026-01-01')");
  q.addBindValue(uuid);
  q.addBindValue(path);
  q.addBindValue(name);
  QVERIFY(q.exec());
}

} // namespace

class TestUsageStatsStore : public QObject {
  Q_OBJECT
private slots:
  void loadForItem_returnsZeroForUnseenItem();
  void recordLaunch_incrementsCountAndStampsTimestamp();
  void recordLaunch_samePathInTwoCollectionsKeepsCountsSeparate();
  void recordPlaySession_accumulatesSeconds();
  void recordPlaySession_rejectsNonPositiveDuration();
  void loadAggregate_summarizesAcrossLibrary();
  void loadTopPlayed_filtersUnplayedAndSortsDescending();
  void loadTopPlayed_equalCountsOrderByLastPlayedDesc();
  void loadRecentlyPlayed_filtersUnplayedAndSortsByLastPlayed();
  void recordLaunch_explicitStampDrivesRecentOrder();
  void recordLaunch_outOfOrderWritesKeepLatestStamp();
  void loadNeverPlayed_returnsItemsWithZeroOrNullPlayCount();
  void countPlayedSince_filtersByCutoff();
  void loadCollectionBreakdown_groupsByUuid();
  void resetAll_clearsAllTrackingColumns();
  void formatDuration_handlesAllRanges();
  void formatTimestamp_returnsInputForUnparseable();
};

void TestUsageStatsStore::loadForItem_returnsZeroForUnseenItem() {
  const QString conn = "usage_zero";
  auto db = openMemoryDb(conn);
  seedDatabase(db);

  auto result = UsageStatsStore::loadForItem(db, "u1", "/missing");
  QVERIFY(result.isOk());
  const auto stats = result.value();
  QCOMPARE(stats.playCount, qint64(0));
  QVERIFY(stats.lastPlayed.isEmpty());
  QCOMPARE(stats.totalPlaySeconds, qint64(0));
  QVERIFY(stats.isEmpty());

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::recordLaunch_incrementsCountAndStampsTimestamp() {
  const QString conn = "usage_launch";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");

  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());

  auto stats = UsageStatsStore::loadForItem(db, "u1", "/g/1").value();
  QCOMPARE(stats.playCount, qint64(3));
  QVERIFY(!stats.lastPlayed.isEmpty());
  // ISO-8601 round-trip parses successfully.
  QVERIFY(QDateTime::fromString(stats.lastPlayed, Qt::ISODate).isValid());

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::recordLaunch_samePathInTwoCollectionsKeepsCountsSeparate() {
  // Kartend-kr9dm: items are keyed on (collection_uuid, path) and
  // uniq_items_uuid_path allows one path in two collections. Launching it in
  // one collection must not raise the other's count. Real on-disk SQLite
  // through the production bootstrap; the path is only a fixture value.
  KartendTest::MigratedDb fixture(KartendTest::MigratedDb::OnDisk);
  QVERIFY(fixture.isOpen());
  QVERIFY(!fixture.databasePath().isEmpty());
  auto db = fixture.database();
  QVERIFY(db.isOpen());
  QCOMPARE(db.databaseName(), fixture.databasePath());
  QVERIFY(QFileInfo::exists(fixture.databasePath()));

  QSqlQuery q(db);
  QVERIFY2(q.exec("INSERT INTO collections (id, name, last_scanned, uuid) "
                  "VALUES (1, 'A', '2026-01-01', 'ua')"),
           qPrintable(q.lastError().text()));
  QVERIFY2(q.exec("INSERT INTO collections (id, name, last_scanned, uuid) "
                  "VALUES (2, 'B', '2026-01-01', 'ub')"),
           qPrintable(q.lastError().text()));

  const QString sharedPath = QStringLiteral("/shared/game.bin");
  struct Seed {
    int collectionId;
    const char *uuid;
    const char *name;
  };
  const Seed seeds[] = {{1, "ua", "Game A"}, {2, "ub", "Game B"}};
  for (const auto &seed : seeds) {
    QVERIFY(q.prepare("INSERT INTO items (collection_id, collection_uuid, path, name, "
                      "last_modified) VALUES (?, ?, ?, ?, '2026-01-01')"));
    q.addBindValue(seed.collectionId);
    q.addBindValue(QString::fromUtf8(seed.uuid));
    q.addBindValue(sharedPath);
    q.addBindValue(QString::fromUtf8(seed.name));
    QVERIFY2(q.exec(), qPrintable(q.lastError().text()));
    QCOMPARE(q.numRowsAffected(), 1);
  }
  QVERIFY2(q.exec("SELECT COUNT(*) FROM items WHERE path = '/shared/game.bin'"),
           qPrintable(q.lastError().text()));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toInt(), 2);

  const QDateTime stamp(QDate(2026, 5, 1), QTime(0, 0), QTimeZone::utc());
  QVERIFY(stamp.isValid());

  QVERIFY(UsageStatsStore::recordLaunch(db, "ua", sharedPath, stamp).isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "ua", sharedPath, stamp).isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "ua", sharedPath, stamp).isOk());

  // The three A launches landed on A and left B untouched.
  auto aAfterA = UsageStatsStore::loadForItem(db, "ua", sharedPath);
  QVERIFY(aAfterA.isOk());
  QCOMPARE(aAfterA.value().playCount, qint64(3));
  auto bBeforeB = UsageStatsStore::loadForItem(db, "ub", sharedPath);
  QVERIFY(bBeforeB.isOk());
  QCOMPARE(bBeforeB.value().playCount, qint64(0));
  QVERIFY(bBeforeB.value().lastPlayed.isEmpty());

  QVERIFY(UsageStatsStore::recordLaunch(db, "ub", sharedPath, stamp).isOk());

  auto aStats = UsageStatsStore::loadForItem(db, "ua", sharedPath);
  QVERIFY(aStats.isOk());
  QCOMPARE(aStats.value().playCount, qint64(3));
  QCOMPARE(aStats.value().lastPlayed, stamp.toString(Qt::ISODate));
  auto bStats = UsageStatsStore::loadForItem(db, "ub", sharedPath);
  QVERIFY(bStats.isOk());
  QCOMPARE(bStats.value().playCount, qint64(1));
  QCOMPARE(bStats.value().lastPlayed, stamp.toString(Qt::ISODate));

  auto breakdown = UsageStatsStore::loadCollectionBreakdown(db);
  QVERIFY(breakdown.isOk());
  const auto byUuid = breakdown.value();
  QCOMPARE(byUuid.size(), 2);
  QVERIFY(byUuid.contains("ua"));
  QVERIFY(byUuid.contains("ub"));
  QCOMPARE(byUuid.value("ua").itemCount, qint64(1));
  QCOMPARE(byUuid.value("ua").totalLaunches, qint64(3));
  QCOMPARE(byUuid.value("ub").itemCount, qint64(1));
  QCOMPARE(byUuid.value("ub").totalLaunches, qint64(1));
}

void TestUsageStatsStore::recordPlaySession_accumulatesSeconds() {
  const QString conn = "usage_session";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");

  QVERIFY(UsageStatsStore::recordPlaySession(db, "u1", "/g/1", 60).isOk());
  QVERIFY(UsageStatsStore::recordPlaySession(db, "u1", "/g/1", 30).isOk());
  QVERIFY(UsageStatsStore::recordPlaySession(db, "u1", "/g/1", 10).isOk());

  auto stats = UsageStatsStore::loadForItem(db, "u1", "/g/1").value();
  QCOMPARE(stats.totalPlaySeconds, qint64(100));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::recordPlaySession_rejectsNonPositiveDuration() {
  const QString conn = "usage_session_negative";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");

  // Zero or negative durations are noisy noise from racy QProcess teardown;
  // the store rejects them rather than writing 0/negative SUMs into the column.
  auto zeroResult = UsageStatsStore::recordPlaySession(db, "u1", "/g/1", 0);
  QVERIFY(zeroResult.isError());
  auto negativeResult = UsageStatsStore::recordPlaySession(db, "u1", "/g/1", -5);
  QVERIFY(negativeResult.isError());

  auto stats = UsageStatsStore::loadForItem(db, "u1", "/g/1").value();
  QCOMPARE(stats.totalPlaySeconds, qint64(0));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::loadAggregate_summarizesAcrossLibrary() {
  const QString conn = "usage_aggregate";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");
  insertItem(db, "u1", "/g/2", "Game 2");
  insertItem(db, "u2", "/m/1", "Movie 1");

  // /g/1 launched 3x with 100s; /g/2 launched 1x; /m/1 never launched.
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordPlaySession(db, "u1", "/g/1", 100).isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/2").isOk());

  auto agg = UsageStatsStore::loadAggregate(db).value();
  QCOMPARE(agg.totalItems, qint64(3));
  QCOMPARE(agg.totalLaunches, qint64(4));
  QCOMPARE(agg.totalPlaySeconds, qint64(100));
  QCOMPARE(agg.itemsLaunchedAtLeastOnce, qint64(2));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::loadTopPlayed_filtersUnplayedAndSortsDescending() {
  const QString conn = "usage_top";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");
  insertItem(db, "u1", "/g/2", "Game 2");
  insertItem(db, "u1", "/g/3", "Game 3"); // never launched

  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/2").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/2").isOk());

  auto rows = UsageStatsStore::loadTopPlayed(db, 10).value();
  QCOMPARE(rows.size(), 2);
  QCOMPARE(rows[0].path, QStringLiteral("/g/2"));
  QCOMPARE(rows[0].playCount, qint64(2));
  QCOMPARE(rows[1].path, QStringLiteral("/g/1"));
  QCOMPARE(rows[1].playCount, qint64(1));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::loadTopPlayed_equalCountsOrderByLastPlayedDesc() {
  // Kartend-zcexs: File > Most Launched breaks play_count ties on
  // last_played DESC. Real on-disk SQLite through the production bootstrap.
  KartendTest::MigratedDb fixture(KartendTest::MigratedDb::OnDisk);
  QVERIFY(fixture.isOpen());
  QVERIFY(!fixture.databasePath().isEmpty());
  auto db = fixture.database();
  QVERIFY(db.isOpen());
  QCOMPARE(db.databaseName(), fixture.databasePath());
  QVERIFY(QFileInfo::exists(fixture.databasePath()));

  QSqlQuery q(db);
  QVERIFY(q.exec("INSERT INTO collections (id, name, last_scanned, uuid) "
                 "VALUES (1, 'Games', '2026-01-01', 'u1')"));

  // The older tied item sorts first by path and name. Without the
  // last_played key, SQLite's LIMIT sorter emits the later-inserted of two
  // tied rows first, so the newer tied item is inserted BEFORE the older one;
  // only the last_played key then puts it first. The higher-count item is
  // inserted last and played longest ago.
  struct Seed {
    const char *path;
    const char *name;
    int playCount;
    const char *lastPlayed;
  };
  const Seed seeds[] = {
      {"/g/b-tied-newer", "B Tied Newer", 2, "2026-05-01T00:00:00Z"},
      {"/g/a-tied-older", "A Tied Older", 2, "2026-04-01T00:00:00Z"},
      {"/g/c-most", "C Most", 5, "2026-03-01T00:00:00Z"},
  };
  for (const auto &seed : seeds) {
    q.prepare("INSERT INTO items (collection_id, collection_uuid, path, name, last_modified, "
              "play_count, last_played) VALUES (1, 'u1', ?, ?, '2026-01-01', ?, ?)");
    q.addBindValue(QString::fromUtf8(seed.path));
    q.addBindValue(QString::fromUtf8(seed.name));
    q.addBindValue(seed.playCount);
    q.addBindValue(QString::fromUtf8(seed.lastPlayed));
    QVERIFY2(q.exec(), qPrintable(q.lastError().text()));
  }

  auto result = UsageStatsStore::loadTopPlayed(db, 10);
  QVERIFY(result.isOk());
  const auto rows = result.value();
  QCOMPARE(rows.size(), 3);
  QCOMPARE(rows[0].path, QStringLiteral("/g/c-most"));
  QCOMPARE(rows[0].playCount, qint64(5));
  QCOMPARE(rows[1].path, QStringLiteral("/g/b-tied-newer"));
  QCOMPARE(rows[1].lastPlayed, QStringLiteral("2026-05-01T00:00:00Z"));
  QCOMPARE(rows[2].path, QStringLiteral("/g/a-tied-older"));
  QCOMPARE(rows[2].lastPlayed, QStringLiteral("2026-04-01T00:00:00Z"));
}

void TestUsageStatsStore::loadRecentlyPlayed_filtersUnplayedAndSortsByLastPlayed() {
  const QString conn = "usage_recent";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");
  insertItem(db, "u1", "/g/2", "Game 2");

  // Direct timestamp writes so the test order is deterministic — recordLaunch
  // would stamp both with the same wall-clock second on a fast machine.
  QSqlQuery q(db);
  q.prepare("UPDATE items SET play_count = 1, last_played = ? WHERE path = ?");
  q.addBindValue("2026-04-18T12:00:00Z");
  q.addBindValue("/g/1");
  QVERIFY(q.exec());
  q.prepare("UPDATE items SET play_count = 1, last_played = ? WHERE path = ?");
  q.addBindValue("2026-04-19T08:30:00Z");
  q.addBindValue("/g/2");
  QVERIFY(q.exec());

  auto rows = UsageStatsStore::loadRecentlyPlayed(db, 10).value();
  QCOMPARE(rows.size(), 2);
  QCOMPARE(rows[0].path, QStringLiteral("/g/2"));
  QCOMPARE(rows[1].path, QStringLiteral("/g/1"));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::recordLaunch_explicitStampDrivesRecentOrder() {
  // Kartend-xl8eq: recordLaunch must store the caller's stamp, not the wall
  // clock, and Recent must rank by it. The later stamp is written FIRST so
  // insertion or write order cannot produce the expected Recent order. Real
  // on-disk SQLite through the production bootstrap; no sleeps, no clock.
  KartendTest::MigratedDb fixture(KartendTest::MigratedDb::OnDisk);
  QVERIFY(fixture.isOpen());
  QVERIFY(!fixture.databasePath().isEmpty());
  QVERIFY(QFileInfo(fixture.databasePath()).isFile());
  {
    // Handles and queries live in this scope so they are destroyed before the
    // fixture removes its connection, even when an assertion returns early.
    auto db = fixture.database();
    QVERIFY(db.isOpen());
    QCOMPARE(db.databaseName(), fixture.databasePath());

    QSqlQuery q(db);
    QVERIFY2(q.exec("PRAGMA user_version"), qPrintable(q.lastError().text()));
    QVERIFY(q.next());
    // Must equal CURRENT_SCHEMA_VERSION in dbmigrations.cpp.
    QCOMPARE(q.value(0).toInt(), 30);
    q.finish();

    QVERIFY2(q.exec("INSERT INTO collections (id, name, last_scanned, uuid) "
                    "VALUES (1, 'Games', '2026-01-01', 'u1')"),
             qPrintable(q.lastError().text()));
    const char *const paths[] = {"/g/late", "/g/early"};
    for (const char *path : paths) {
      QVERIFY(q.prepare("INSERT INTO items (collection_id, collection_uuid, path, name, "
                        "last_modified) VALUES (1, 'u1', ?, ?, '2026-01-01')"));
      q.addBindValue(QString::fromUtf8(path));
      q.addBindValue(QString::fromUtf8(path));
      QVERIFY2(q.exec(), qPrintable(q.lastError().text()));
      QCOMPARE(q.numRowsAffected(), 1);
    }

    const QDateTime base(QDate(2026, 5, 1), QTime(12, 0), QTimeZone::utc());
    QVERIFY(base.isValid());
    const QDateTime later = base.addSecs(60);

    QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/late", later).isOk());
    QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/early", base).isOk());

    auto lateStats = UsageStatsStore::loadForItem(db, "u1", "/g/late");
    QVERIFY(lateStats.isOk());
    QCOMPARE(lateStats.value().playCount, qint64(1));
    QCOMPARE(lateStats.value().lastPlayed, later.toString(Qt::ISODate));

    auto recent = UsageStatsStore::loadRecentlyPlayed(db, 10);
    QVERIFY(recent.isOk());
    const auto rows = recent.value();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows[0].path, QStringLiteral("/g/late"));
    QCOMPARE(rows[1].path, QStringLiteral("/g/early"));
  }
}

void TestUsageStatsStore::recordLaunch_outOfOrderWritesKeepLatestStamp() {
  KartendTest::MigratedDb fixture(KartendTest::MigratedDb::OnDisk);
  QVERIFY(fixture.isOpen());
  auto db = fixture.database();
  QVERIFY(db.isOpen());
  QCOMPARE(db.databaseName(), fixture.databasePath());
  QVERIFY(QFileInfo(fixture.databasePath()).isFile());

  QSqlQuery q(db);
  QVERIFY2(q.exec("INSERT INTO collections (id, name, last_scanned, uuid) "
                  "VALUES (1, 'Games', '2026-01-01', 'u1')"),
           qPrintable(q.lastError().text()));
  QVERIFY2(q.exec("INSERT INTO items (collection_id, collection_uuid, path, name, last_modified, "
                  "last_played) VALUES (1, 'u1', '/g/a', 'A', '2026-01-01', NULL), "
                  "(1, 'u1', '/g/b', 'B', '2026-01-01', '')"),
           qPrintable(q.lastError().text()));
  QVERIFY(q.exec("SELECT last_played FROM items WHERE path = '/g/a'"));
  QVERIFY(q.next());
  QVERIFY(q.value(0).isNull());
  q.finish();

  const QDateTime noon(QDate(2026, 5, 1), QTime(12, 0), QTimeZone::utc());
  QVERIFY(noon.isValid());
  const QDateTime at1201 = noon.addSecs(60);
  const QDateTime at1202 = noon.addSecs(120);
  const QDateTime at1203 = noon.addSecs(180);

  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/a", at1202).isOk());
  auto first = UsageStatsStore::loadForItem(db, "u1", "/g/a");
  QVERIFY(first.isOk());
  QCOMPARE(first.value().playCount, qint64(1));
  QCOMPARE(first.value().lastPlayed, at1202.toString(Qt::ISODate));

  // A's noon launch was deferred and settles after both newer launches.
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/b", at1201).isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/a", noon).isOk());
  auto afterRetry = UsageStatsStore::loadForItem(db, "u1", "/g/a");
  QVERIFY(afterRetry.isOk());
  QCOMPARE(afterRetry.value().playCount, qint64(2));
  QCOMPARE(afterRetry.value().lastPlayed, at1202.toString(Qt::ISODate));

  auto recent = UsageStatsStore::loadRecentlyPlayed(db, 2);
  QVERIFY(recent.isOk());
  const auto rows = recent.value();
  QCOMPARE(rows.size(), 2);
  QCOMPARE(rows[0].path, QStringLiteral("/g/a"));
  QCOMPARE(rows[1].path, QStringLiteral("/g/b"));
  QCOMPARE(rows[1].lastPlayed, at1201.toString(Qt::ISODate));

  auto since = UsageStatsStore::countPlayedSince(db, at1202.toString(Qt::ISODate));
  QVERIFY(since.isOk());
  QCOMPARE(since.value(), qint64(1));

  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/a", at1203).isOk());
  auto later = UsageStatsStore::loadForItem(db, "u1", "/g/a");
  QVERIFY(later.isOk());
  QCOMPARE(later.value().playCount, qint64(3));
  QCOMPARE(later.value().lastPlayed, at1203.toString(Qt::ISODate));
}

void TestUsageStatsStore::loadNeverPlayed_returnsItemsWithZeroOrNullPlayCount() {
  const QString conn = "usage_never";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1"); // launched -> excluded
  insertItem(db, "u1", "/g/2", "Game 2"); // never -> included (play_count default 0)
  insertItem(db, "u1", "/g/3", "Game 3"); // null override -> included
  insertItem(db, "u1", "/g/4", "Game 4"); // never -> included

  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());

  // Force one row to NULL so the IS NULL branch of the query is exercised
  // (legacy rows from before the v1 migration could land here).
  QSqlQuery q(db);
  QVERIFY(q.exec("UPDATE items SET play_count = NULL WHERE path = '/g/3'"));

  auto rows = UsageStatsStore::loadNeverPlayed(db, 10).value();
  QCOMPARE(rows.size(), 3);
  // Alphabetical by name.
  QCOMPARE(rows[0].name, QStringLiteral("Game 2"));
  QCOMPARE(rows[1].name, QStringLiteral("Game 3"));
  QCOMPARE(rows[2].name, QStringLiteral("Game 4"));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::countPlayedSince_filtersByCutoff() {
  const QString conn = "usage_played_since";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/old", "Old");
  insertItem(db, "u1", "/g/recent", "Recent");
  insertItem(db, "u1", "/g/never", "Never");

  // Direct timestamp writes so cutoff comparisons are deterministic.
  QSqlQuery q(db);
  q.prepare("UPDATE items SET play_count = 1, last_played = ? WHERE path = ?");
  q.addBindValue("2026-01-01T00:00:00Z");
  q.addBindValue("/g/old");
  QVERIFY(q.exec());
  q.prepare("UPDATE items SET play_count = 1, last_played = ? WHERE path = ?");
  q.addBindValue("2026-05-10T12:00:00Z");
  q.addBindValue("/g/recent");
  QVERIFY(q.exec());

  // Cutoff that captures only the recent row.
  QCOMPARE(UsageStatsStore::countPlayedSince(db, "2026-05-01T00:00:00Z").value(), qint64(1));
  // Cutoff before everything captures both played rows but never the unplayed one.
  QCOMPARE(UsageStatsStore::countPlayedSince(db, "2025-01-01T00:00:00Z").value(), qint64(2));
  // Cutoff after everything captures nothing.
  QCOMPARE(UsageStatsStore::countPlayedSince(db, "2027-01-01T00:00:00Z").value(), qint64(0));
  // Empty cutoff short-circuits to zero without hitting the DB.
  QCOMPARE(UsageStatsStore::countPlayedSince(db, QString()).value(), qint64(0));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::loadCollectionBreakdown_groupsByUuid() {
  const QString conn = "usage_breakdown";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");
  insertItem(db, "u1", "/g/2", "Game 2");
  insertItem(db, "u2", "/m/1", "Movie 1");

  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/2").isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/2").isOk());
  QVERIFY(UsageStatsStore::recordPlaySession(db, "u1", "/g/1", 90).isOk());
  QVERIFY(UsageStatsStore::recordLaunch(db, "u2", "/m/1").isOk());

  auto byUuid = UsageStatsStore::loadCollectionBreakdown(db).value();
  QCOMPARE(byUuid.size(), 2);

  const auto u1 = byUuid.value("u1");
  QCOMPARE(u1.itemCount, qint64(2));
  QCOMPARE(u1.totalLaunches, qint64(3));
  QCOMPARE(u1.totalPlaySeconds, qint64(90));

  const auto u2 = byUuid.value("u2");
  QCOMPARE(u2.itemCount, qint64(1));
  QCOMPARE(u2.totalLaunches, qint64(1));
  QCOMPARE(u2.totalPlaySeconds, qint64(0));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::resetAll_clearsAllTrackingColumns() {
  const QString conn = "usage_reset";
  auto db = openMemoryDb(conn);
  seedDatabase(db);
  insertItem(db, "u1", "/g/1", "Game 1");

  QVERIFY(UsageStatsStore::recordLaunch(db, "u1", "/g/1").isOk());
  QVERIFY(UsageStatsStore::recordPlaySession(db, "u1", "/g/1", 200).isOk());

  QVERIFY(UsageStatsStore::resetAll(db).isOk());

  auto stats = UsageStatsStore::loadForItem(db, "u1", "/g/1").value();
  QCOMPARE(stats.playCount, qint64(0));
  QVERIFY(stats.lastPlayed.isEmpty());
  QCOMPARE(stats.totalPlaySeconds, qint64(0));

  closeAndRemove(db, conn);
}

void TestUsageStatsStore::formatDuration_handlesAllRanges() {
  const QLocale previousLocale;
  const auto restoreLocale = qScopeGuard([previousLocale] { QLocale::setDefault(previousLocale); });
  QLocale::setDefault(QLocale::c());

  QCOMPARE(UsageStatsStore::formatDuration(0), QString());
  QCOMPARE(UsageStatsStore::formatDuration(-5), QString());
  QCOMPARE(UsageStatsStore::formatDuration(45), QStringLiteral("45s"));
  QCOMPARE(UsageStatsStore::formatDuration(75), QStringLiteral("1m 15s"));
  QCOMPARE(UsageStatsStore::formatDuration(3661), QStringLiteral("1h 01m"));
  QCOMPARE(UsageStatsStore::formatDuration(86399), QStringLiteral("23h 59m"));
  QCOMPARE(UsageStatsStore::formatDuration(86400), QStringLiteral("24h 00m"));
}

void TestUsageStatsStore::formatTimestamp_returnsInputForUnparseable() {
  // Empty -> empty.
  QCOMPARE(UsageStatsStore::formatTimestamp(QString()), QString());
  // Garbage -> input verbatim (defensive fallback).
  QCOMPARE(UsageStatsStore::formatTimestamp("not a date"), QStringLiteral("not a date"));
  // Valid ISO -> non-empty (locale-dependent, so just check non-empty).
  QVERIFY(!UsageStatsStore::formatTimestamp("2026-04-18T12:00:00Z").isEmpty());
}

QTEST_MAIN(TestUsageStatsStore)
#include "test_usagestatsstore.moc"
