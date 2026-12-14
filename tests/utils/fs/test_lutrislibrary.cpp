// LutrisLibrary reads against a real on-disk SQLite pga.db staged per test
// (no DB mocking, per CONTRIBUTING) plus banner/coverart file lookups.
#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

#include "lutrislibrary.h"

class TestLutrisLibrary : public QObject {
  Q_OBJECT

private slots:
  void missingDatabaseIsAnError();
  void readsInstalledNonHiddenGames();
  void toleratesMissingHiddenColumn();
  void artworkPrefersCoverart();
  void traversingSlugYieldsNoArtwork();
  void readsLutris0522Profile();
  void readsGamesFromNewLutrisSources();
  void sameSlugRowsGetTheirOwnLaunchTargets();
  void launchTargetFallsBackToSlugWithoutId();

private:
  /// Creates `<m_dir>/<subdir>/pga.db` (real SQLite on disk), runs each
  /// statement in order, and returns the data dir, or an empty string when
  /// any step failed (the caller QVERIFYs).
  QString stageRawDatabase(const QString &subdir, const QStringList &statements) {
    const QString dataDir = m_dir.filePath(subdir);
    QDir().mkpath(dataDir);
    const QString connection = QStringLiteral("test_pga_raw_") + subdir;
    bool ok = true;
    {
      QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
      db.setDatabaseName(dataDir + QStringLiteral("/pga.db"));
      ok = db.open();
      if (ok) {
        QSqlQuery query(db);
        for (const QString &statement : statements) {
          ok = ok && query.exec(statement);
        }
        db.close();
      }
    }
    QSqlDatabase::removeDatabase(connection);
    return ok ? dataDir : QString();
  }

  /// The games table of a fresh Lutris 0.5.22 profile (no `hidden` column).
  static QString lutris0522GamesSchema() {
    return QStringLiteral(
        "CREATE TABLE games (id INTEGER PRIMARY KEY, name TEXT, sortname TEXT, slug TEXT, "
        "installer_slug TEXT, parent_slug TEXT, platform TEXT, runner TEXT, executable TEXT, "
        "directory TEXT, updated DATETIME, lastplayed INTEGER, installed INTEGER, "
        "installed_at INTEGER, year INTEGER, configpath TEXT, has_custom_banner INTEGER, "
        "has_custom_icon INTEGER, has_custom_coverart_big INTEGER, playtime REAL, "
        "service TEXT, service_id TEXT, discord_id TEXT)");
  }

  QTemporaryDir m_dir;
  int m_dbCounter = 0;

  /// Creates `<dataDir>/pga.db` with a `games` table (real SQLite on disk)
  /// and returns the data dir, or an empty string when staging failed (the
  /// caller QVERIFYs — QVERIFY itself can't be used here because this
  /// helper doesn't return void). `withHiddenColumn` mimics the pre-0.5.x
  /// schema when false.
  QString stageDatabase(bool withHiddenColumn) {
    const QString dataDir = m_dir.filePath(QStringLiteral("lutris%1").arg(m_dbCounter++));
    QDir().mkpath(dataDir);
    const QString connection = QStringLiteral("test_pga_%1").arg(m_dbCounter);
    bool ok = true;
    {
      QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
      db.setDatabaseName(dataDir + QStringLiteral("/pga.db"));
      ok = db.open();
      if (ok) {
        QSqlQuery query(db);
        const QString hiddenCol = withHiddenColumn ? QStringLiteral(", hidden INTEGER") : QString();
        ok = query.exec(QStringLiteral("CREATE TABLE games (id INTEGER PRIMARY KEY, name TEXT, "
                                       "slug TEXT, runner TEXT, installed INTEGER%1)")
                            .arg(hiddenCol));
        const auto insert = [&query, &ok,
                             withHiddenColumn](const QString &name, const QString &slug,
                                               const QString &runner, int installed, int hidden) {
          if (withHiddenColumn) {
            query.prepare(QStringLiteral("INSERT INTO games (name, slug, runner, installed, "
                                         "hidden) VALUES (?, ?, ?, ?, ?)"));
          } else {
            query.prepare(QStringLiteral(
                "INSERT INTO games (name, slug, runner, installed) VALUES (?, ?, ?, ?)"));
          }
          query.addBindValue(name);
          query.addBindValue(slug);
          query.addBindValue(runner);
          query.addBindValue(installed);
          if (withHiddenColumn) {
            query.addBindValue(hidden);
          }
          ok = ok && query.exec();
        };
        insert(QStringLiteral("Celeste"), QStringLiteral("celeste"), QStringLiteral("linux"), 1, 0);
        insert(QStringLiteral("Not Installed"), QStringLiteral("not-installed"),
               QStringLiteral("wine"), 0, 0);
        if (withHiddenColumn) {
          insert(QStringLiteral("Hidden Game"), QStringLiteral("hidden-game"),
                 QStringLiteral("wine"), 1, 1);
        }
        insert(QStringLiteral("A Wine Game"), QStringLiteral("a-wine-game"), QStringLiteral("wine"),
               1, 0);
        db.close();
      }
    }
    QSqlDatabase::removeDatabase(connection);
    return ok ? dataDir : QString();
  }
};

void TestLutrisLibrary::missingDatabaseIsAnError() {
  const auto result = LutrisLibrary::installedGames(m_dir.filePath(QStringLiteral("nowhere")));
  QVERIFY(result.isError());
  QCOMPARE(result.error().code, ErrorUtils::ErrorCode::FileNotFound);
}

void TestLutrisLibrary::readsInstalledNonHiddenGames() {
  const QString dataDir = stageDatabase(/*withHiddenColumn=*/true);
  QVERIFY(!dataDir.isEmpty());
  const auto result = LutrisLibrary::installedGames(dataDir);
  QVERIFY(!result.isError());
  QCOMPARE(result.value().size(), 2);
  // Sorted by name; uninstalled + hidden rows filtered.
  QCOMPARE(result.value().at(0).name, QStringLiteral("A Wine Game"));
  QCOMPARE(result.value().at(1).slug, QStringLiteral("celeste"));
  QCOMPARE(result.value().at(1).runner, QStringLiteral("linux"));
}

void TestLutrisLibrary::toleratesMissingHiddenColumn() {
  const QString dataDir = stageDatabase(/*withHiddenColumn=*/false);
  QVERIFY(!dataDir.isEmpty());
  const auto result = LutrisLibrary::installedGames(dataDir);
  QVERIFY(!result.isError());
  QCOMPARE(result.value().size(), 2);
}

void TestLutrisLibrary::artworkPrefersCoverart() {
  const QString dataDir = m_dir.filePath(QStringLiteral("art"));
  QDir().mkpath(dataDir + QStringLiteral("/coverart"));
  QDir().mkpath(dataDir + QStringLiteral("/banners"));
  const auto touch = [](const QString &path) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
  };
  touch(dataDir + QStringLiteral("/coverart/celeste.jpg"));
  touch(dataDir + QStringLiteral("/banners/celeste.jpg"));
  touch(dataDir + QStringLiteral("/banners/banner-only.jpg"));

  const LutrisLibrary::Artwork both = LutrisLibrary::artworkFor(dataDir, QStringLiteral("celeste"));
  QVERIFY(both.cover.endsWith(QStringLiteral("coverart/celeste.jpg")));
  QVERIFY(both.banner.endsWith(QStringLiteral("banners/celeste.jpg")));

  const LutrisLibrary::Artwork bannerOnly =
      LutrisLibrary::artworkFor(dataDir, QStringLiteral("banner-only"));
  QVERIFY(bannerOnly.cover.isEmpty());
  QVERIFY(!bannerOnly.banner.isEmpty());
}

// Kartend-9guwj: slug is third-party input (a pga.db row) interpolated as a
// single path component. Before the isSafePathComponent guard, a traversing
// slug made this resolve to a real file OUTSIDE the Lutris data dir, which the
// importer then copied in as the game's cover — an information-disclosure
// primitive that surfaces a file the user never chose to share.
void TestLutrisLibrary::traversingSlugYieldsNoArtwork() {
  const QString dataDir = m_dir.filePath(QStringLiteral("escape"));
  QDir().mkpath(dataDir + QStringLiteral("/coverart"));
  // The "private" file the hostile slug aims at, one level above dataDir —
  // deliberately named .jpg because the caller appends the extension.
  const QString outsideDir = m_dir.filePath(QStringLiteral("outside"));
  QDir().mkpath(outsideDir);
  {
    QFile f(outsideDir + QStringLiteral("/private.jpg"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("secret");
  }
  // Premise: the traversal really does name that file, so a pass here would be
  // a genuine read of it rather than a miss.
  QVERIFY(QFileInfo::exists(dataDir + QStringLiteral("/coverart/") +
                            QStringLiteral("../../outside/private") + QStringLiteral(".jpg")));

  for (const QString &hostile :
       {QStringLiteral("../../outside/private"), QStringLiteral("../outside/private"),
        QStringLiteral("/etc/hostname"), QStringLiteral(".."), QStringLiteral("."), QString()}) {
    const LutrisLibrary::Artwork art = LutrisLibrary::artworkFor(dataDir, hostile);
    QVERIFY2(art.cover.isEmpty(),
             qPrintable(QStringLiteral("slug '%1' produced cover '%2'").arg(hostile, art.cover)));
    QVERIFY2(art.banner.isEmpty(),
             qPrintable(QStringLiteral("slug '%1' produced banner '%2'").arg(hostile, art.banner)));
  }
}

// Kartend-8n6id: a fresh Lutris 0.5.22 profile. The games table below follows
// the column list of that release's schema (no `hidden` column in a newly
// created database), and the media sits in the default DATA_DIR layout:
// pga.db, coverart/<slug>.{jpg,png}, banners/<slug>.{jpg,png}. A cover picked
// by URL in Lutris' game-info dialog is downloaded and saved by Lutris itself
// through the same custom-media path, so to Kartend it is just a local file
// under coverart/ with has_custom_coverart_big=1 on the row.
void TestLutrisLibrary::readsLutris0522Profile() {
  const QString dataDir = m_dir.filePath(QStringLiteral("lutris-0.5.22"));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/coverart")));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/banners")));

  const QString connection = QStringLiteral("test_pga_0522");
  bool ok = true;
  bool hasHiddenColumn = true;
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    db.setDatabaseName(dataDir + QStringLiteral("/pga.db"));
    ok = db.open();
    if (ok) {
      QSqlQuery query(db);
      ok = query.exec(lutris0522GamesSchema());
      const auto insert = [&query, &ok](const QString &name, const QString &slug,
                                        const QString &runner, int installed, int customBanner,
                                        int customCover) {
        query.prepare(QStringLiteral(
            "INSERT INTO games (name, sortname, slug, installer_slug, platform, runner, "
            "directory, updated, lastplayed, installed, installed_at, year, configpath, "
            "has_custom_banner, has_custom_icon, has_custom_coverart_big, playtime) "
            "VALUES (?, '', ?, ?, 'Linux', ?, ?, '2025-01-01 00:00:00', 0, ?, 1735689600, "
            "2020, ?, ?, 0, ?, 1.5)"));
        query.addBindValue(name);
        query.addBindValue(slug);
        query.addBindValue(slug + QStringLiteral("-installer"));
        query.addBindValue(runner);
        query.addBindValue(QStringLiteral("/games/") + slug);
        query.addBindValue(installed);
        query.addBindValue(slug + QStringLiteral("-1735689600"));
        query.addBindValue(customBanner);
        query.addBindValue(customCover);
        ok = ok && query.exec();
      };
      // Standard media, as fetched by Lutris from its own service.
      insert(QStringLiteral("Synthetic Standard"), QStringLiteral("synthetic-standard"),
             QStringLiteral("linux"), 1, 0, 0);
      // Custom cover and banner the user chose (e.g. by URL), saved as PNG.
      insert(QStringLiteral("Custom Cover Game"), QStringLiteral("custom-cover-game"),
             QStringLiteral("wine"), 1, 1, 1);
      // Uninstalled, but with media on disk: must still be omitted.
      insert(QStringLiteral("Uninstalled Game"), QStringLiteral("uninstalled-game"),
             QStringLiteral("wine"), 0, 0, 0);

      QSqlQuery columns(db);
      ok = ok && columns.exec(QStringLiteral("PRAGMA table_info(games)"));
      hasHiddenColumn = false;
      while (ok && columns.next()) {
        if (columns.value(1).toString() == QStringLiteral("hidden")) {
          hasHiddenColumn = true;
        }
      }
      db.close();
    }
  }
  QSqlDatabase::removeDatabase(connection);
  QVERIFY(ok);
  // Premise: this is the fresh-profile shape, not an upgraded one.
  QVERIFY(!hasHiddenColumn);

  const auto touch = [](const QString &path) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("img");
  };
  touch(dataDir + QStringLiteral("/coverart/synthetic-standard.jpg"));
  touch(dataDir + QStringLiteral("/banners/synthetic-standard.jpg"));
  touch(dataDir + QStringLiteral("/coverart/custom-cover-game.png"));
  touch(dataDir + QStringLiteral("/banners/custom-cover-game.png"));
  touch(dataDir + QStringLiteral("/coverart/uninstalled-game.jpg"));

  const auto result = LutrisLibrary::installedGames(dataDir);
  QVERIFY(!result.isError());
  const QList<LutrisLibrary::Game> games = result.value();
  QCOMPARE(games.size(), 2);
  QCOMPARE(games.at(0).name, QStringLiteral("Custom Cover Game"));
  QCOMPARE(games.at(0).slug, QStringLiteral("custom-cover-game"));
  QCOMPARE(games.at(0).runner, QStringLiteral("wine"));
  QCOMPARE(games.at(1).name, QStringLiteral("Synthetic Standard"));
  QCOMPARE(games.at(1).slug, QStringLiteral("synthetic-standard"));
  QCOMPARE(games.at(1).runner, QStringLiteral("linux"));
  for (const LutrisLibrary::Game &game : games) {
    QVERIFY(game.slug != QStringLiteral("uninstalled-game"));
  }

  const LutrisLibrary::Artwork standard = LutrisLibrary::artworkFor(dataDir, games.at(1).slug);
  QCOMPARE(
      QFileInfo(standard.cover).canonicalFilePath(),
      QFileInfo(dataDir + QStringLiteral("/coverart/synthetic-standard.jpg")).canonicalFilePath());
  QCOMPARE(
      QFileInfo(standard.banner).canonicalFilePath(),
      QFileInfo(dataDir + QStringLiteral("/banners/synthetic-standard.jpg")).canonicalFilePath());

  const LutrisLibrary::Artwork custom = LutrisLibrary::artworkFor(dataDir, games.at(0).slug);
  QCOMPARE(
      QFileInfo(custom.cover).canonicalFilePath(),
      QFileInfo(dataDir + QStringLiteral("/coverart/custom-cover-game.png")).canonicalFilePath());
  QCOMPARE(
      QFileInfo(custom.banner).canonicalFilePath(),
      QFileInfo(dataDir + QStringLiteral("/banners/custom-cover-game.png")).canonicalFilePath());
  QVERIFY(!custom.cover.isEmpty());
  QVERIFY(!custom.banner.isEmpty());
}

// Kartend-8n6id follow-up: a newer Lutris may add game sources (GameJolt,
// DLsite, Playtron) and GOG depot installs with DLC, so pga.db rows can carry
// service and runner values Kartend has never seen. This pins Kartend's
// behaviour on the 0.5.22 schema with such rows: the service column must not
// matter, the runner string is passed through verbatim, and media is still
// found by slug. Nothing here is a claim about a specific Lutris release.
void TestLutrisLibrary::readsGamesFromNewLutrisSources() {
  const QString dataDir = m_dir.filePath(QStringLiteral("lutris-new-sources"));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/coverart")));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/banners")));

  struct Row {
    QString name;
    QString slug;
    QString runner;
    QString service;
    QString serviceId;
    int installed;
    int customMedia;
  };
  const QList<Row> rows = {
      {QStringLiteral("GameJolt Platformer"), QStringLiteral("gamejolt-platformer"),
       QStringLiteral("linux"), QStringLiteral("gamejolt"), QStringLiteral("123456"), 1, 0},
      // Custom cover and banner saved as PNG.
      {QStringLiteral("DLsite Visual Novel"), QStringLiteral("dlsite-visual-novel"),
       QStringLiteral("wine"), QStringLiteral("dlsite"), QStringLiteral("RJ01234567"), 1, 1},
      // A runner string Kartend has never seen.
      {QStringLiteral("Playtron Racer"), QStringLiteral("playtron-racer"),
       QStringLiteral("ge-proton (umu) 10-25"), QStringLiteral("playtron"),
       QStringLiteral("pt-7f3c"), 1, 0},
      // Stands for a GOG depot install with DLC.
      {QStringLiteral("GOG Depot Game"), QStringLiteral("gog-depot-game"), QStringLiteral("wine"),
       QStringLiteral("gog"), QStringLiteral("1207658924"), 1, 0},
      // Uninstalled row from a new source, with media on disk, whose slug
      // contains an installed game's slug: must be omitted.
      {QStringLiteral("GameJolt Platformer Demo"), QStringLiteral("gamejolt-platformer-demo"),
       QStringLiteral("linux"), QStringLiteral("gamejolt"), QStringLiteral("654321"), 0, 0},
  };

  const QString connection = QStringLiteral("test_pga_new_sources");
  bool ok = true;
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    db.setDatabaseName(dataDir + QStringLiteral("/pga.db"));
    ok = db.open();
    if (ok) {
      QSqlQuery query(db);
      ok = query.exec(lutris0522GamesSchema());
      for (const Row &row : rows) {
        query.prepare(QStringLiteral(
            "INSERT INTO games (name, sortname, slug, installer_slug, platform, runner, "
            "directory, updated, lastplayed, installed, installed_at, year, configpath, "
            "has_custom_banner, has_custom_icon, has_custom_coverart_big, playtime, service, "
            "service_id) VALUES (?, '', ?, ?, 'Linux', ?, ?, '2026-12-01 00:00:00', 0, ?, "
            "1764547200, 2024, ?, ?, 0, ?, 2.0, ?, ?)"));
        query.addBindValue(row.name);
        query.addBindValue(row.slug);
        query.addBindValue(row.slug + QStringLiteral("-") + row.service);
        query.addBindValue(row.runner);
        query.addBindValue(QStringLiteral("/games/") + row.slug);
        query.addBindValue(row.installed);
        query.addBindValue(row.slug + QStringLiteral("-1764547200"));
        query.addBindValue(row.customMedia);
        query.addBindValue(row.customMedia);
        query.addBindValue(row.service);
        query.addBindValue(row.serviceId);
        ok = ok && query.exec();
      }
      db.close();
    }
  }
  QSqlDatabase::removeDatabase(connection);
  QVERIFY(ok);

  const auto touch = [](const QString &path) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("img");
  };
  for (const Row &row : rows) {
    const QString ext = row.customMedia == 1 ? QStringLiteral(".png") : QStringLiteral(".jpg");
    touch(dataDir + QStringLiteral("/coverart/") + row.slug + ext);
    touch(dataDir + QStringLiteral("/banners/") + row.slug + ext);
  }

  const auto result = LutrisLibrary::installedGames(dataDir);
  QVERIFY(!result.isError());
  const QList<LutrisLibrary::Game> games = result.value();
  QCOMPARE(games.size(), 4);

  for (const Row &row : rows) {
    const auto found = std::find_if(games.cbegin(), games.cend(),
                                    [&row](const auto &game) { return game.slug == row.slug; });
    if (row.installed != 1) {
      QVERIFY2(found == games.cend(), qPrintable(row.slug));
      continue;
    }
    QVERIFY2(found != games.cend(), qPrintable(row.slug));
    QCOMPARE(found->name, row.name);
    QCOMPARE(found->runner, row.runner);

    const QString ext = row.customMedia == 1 ? QStringLiteral(".png") : QStringLiteral(".jpg");
    const LutrisLibrary::Artwork art = LutrisLibrary::artworkFor(dataDir, found->slug);
    QVERIFY2(!art.cover.isEmpty(), qPrintable(row.slug));
    QVERIFY2(!art.banner.isEmpty(), qPrintable(row.slug));
    QCOMPARE(
        QFileInfo(art.cover).canonicalFilePath(),
        QFileInfo(dataDir + QStringLiteral("/coverart/") + row.slug + ext).canonicalFilePath());
    QCOMPARE(QFileInfo(art.banner).canonicalFilePath(),
             QFileInfo(dataDir + QStringLiteral("/banners/") + row.slug + ext).canonicalFilePath());
  }
}

// Kartend-zm2fa: pga.db's games table is keyed by the integer `id`; `slug` is
// not unique. One game installed twice (here with two runners) gives two rows
// sharing slug and name, and a slug-based target launched the wrong one. Each
// row must come back with its own id and launch target. The ids 4 and 42 also
// pin that one target is not a prefix match of the other.
void TestLutrisLibrary::sameSlugRowsGetTheirOwnLaunchTargets() {
  const QString dataDir =
      stageRawDatabase(QStringLiteral("lutris-same-slug"),
                       {lutris0522GamesSchema(),
                        QStringLiteral("INSERT INTO games (id, name, slug, runner, installed) "
                                       "VALUES (4, 'Celeste', 'celeste', 'wine', 1)"),
                        QStringLiteral("INSERT INTO games (id, name, slug, runner, installed) "
                                       "VALUES (42, 'Celeste', 'celeste', 'linux', 1)"),
                        // Uninstalled third copy: must not appear.
                        QStringLiteral("INSERT INTO games (id, name, slug, runner, installed) "
                                       "VALUES (43, 'Celeste', 'celeste', 'steam', 0)")});
  QVERIFY(!dataDir.isEmpty());

  const auto result = LutrisLibrary::installedGames(dataDir);
  QVERIFY(!result.isError());
  QList<LutrisLibrary::Game> games = result.value();
  QCOMPARE(games.size(), 2);
  std::sort(games.begin(), games.end(),
            [](const LutrisLibrary::Game &a, const LutrisLibrary::Game &b) { return a.id < b.id; });

  QCOMPARE(games.at(0).id, qint64(4));
  QCOMPARE(games.at(0).slug, QStringLiteral("celeste"));
  QCOMPARE(games.at(0).runner, QStringLiteral("wine"));
  QCOMPARE(LutrisLibrary::launchTarget(games.at(0)), QStringLiteral("lutris:rungameid/4"));

  QCOMPARE(games.at(1).id, qint64(42));
  QCOMPARE(games.at(1).slug, QStringLiteral("celeste"));
  QCOMPARE(games.at(1).runner, QStringLiteral("linux"));
  QCOMPARE(LutrisLibrary::launchTarget(games.at(1)), QStringLiteral("lutris:rungameid/42"));

  QVERIFY(LutrisLibrary::launchTarget(games.at(0)) != LutrisLibrary::launchTarget(games.at(1)));
}

// Without a usable row id (a database lacking the `id` column, or a NULL or
// non-numeric id in a hand-made one) the old slug URI is still a working
// launch target, so the game is imported rather than dropped.
void TestLutrisLibrary::launchTargetFallsBackToSlugWithoutId() {
  LutrisLibrary::Game bare;
  bare.name = QStringLiteral("Celeste");
  bare.slug = QStringLiteral("celeste");
  QCOMPARE(bare.id, qint64(0));
  QCOMPARE(LutrisLibrary::launchTarget(bare), QStringLiteral("lutris:rungame/celeste"));

  const QString noIdDir = stageRawDatabase(
      QStringLiteral("lutris-no-id"),
      {QStringLiteral("CREATE TABLE games (name TEXT, slug TEXT, runner TEXT, installed INTEGER)"),
       QStringLiteral("INSERT INTO games VALUES ('Celeste', 'celeste', 'linux', 1)")});
  QVERIFY(!noIdDir.isEmpty());
  const auto noId = LutrisLibrary::installedGames(noIdDir);
  QVERIFY(!noId.isError());
  QCOMPARE(noId.value().size(), 1);
  QCOMPARE(noId.value().at(0).id, qint64(0));
  QCOMPARE(LutrisLibrary::launchTarget(noId.value().at(0)),
           QStringLiteral("lutris:rungame/celeste"));

  const QString oddIdDir = stageRawDatabase(
      QStringLiteral("lutris-odd-id"),
      {QStringLiteral(
           "CREATE TABLE games (id TEXT, name TEXT, slug TEXT, runner TEXT, installed INTEGER)"),
       QStringLiteral("INSERT INTO games VALUES (NULL, 'A Null Id', 'a-null-id', 'wine', 1)"),
       QStringLiteral("INSERT INTO games VALUES ('7x', 'B Text Id', 'b-text-id', 'wine', 1)"),
       QStringLiteral("INSERT INTO games VALUES ('-3', 'C Negative Id', 'c-negative-id', "
                      "'wine', 1)")});
  QVERIFY(!oddIdDir.isEmpty());
  const auto oddId = LutrisLibrary::installedGames(oddIdDir);
  QVERIFY(!oddId.isError());
  QCOMPARE(oddId.value().size(), 3);
  for (const LutrisLibrary::Game &game : oddId.value()) {
    QCOMPARE(game.id, qint64(0));
    QCOMPARE(LutrisLibrary::launchTarget(game), QStringLiteral("lutris:rungame/") + game.slug);
  }
}

QTEST_MAIN(TestLutrisLibrary)
#include "test_lutrislibrary.moc"
