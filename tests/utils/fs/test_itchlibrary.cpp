// ItchLibrary reads against a real on-disk butler.db staged per test (no DB
// mocking, per CONTRIBUTING): the caves→games join, the classification filter,
// schema tolerance, and the launch URI (Kartend-4cff2).
#include <algorithm>

#include <QDir>
#include <QFile>
#include <QObject>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

#include "itchlibrary.h"

class TestItchLibrary : public QObject {
  Q_OBJECT

private slots:
  void defaultConfigDir_data();
  void defaultConfigDir();
  void missingDatabaseIsAnError();
  void cavesSchema_data();
  void cavesSchema();
  void readsInstalledCavesWithTitles();
  void skipsMalformedCavesAndKeepsSeparateInstalls();
  void toleratesMissingGamesTable();
  void launchUriUsesCaveId();
  void launchUriPercentEncodesCaveId();
  void coverUrlPrefersTheStill();

private:
  enum class DatabasePath { Missing, File, Directory, FileLink, DirectoryLink, DanglingLink };

  QTemporaryDir m_dir;
  int m_dbCounter = 0;

  /// Creates `<configDir>/db/butler.db` and returns the config dir on success.
  template <typename Populate> QString createDatabase(Populate populate) {
    const QString configDir = m_dir.filePath(QStringLiteral("itch%1").arg(m_dbCounter++));
    if (!m_dir.isValid() || !QDir().mkpath(configDir + QStringLiteral("/db"))) {
      return {};
    }
    const QString connection = QStringLiteral("test_butler_%1").arg(m_dbCounter);
    bool ok = false;
    {
      QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
      db.setDatabaseName(configDir + QStringLiteral("/db/butler.db"));
      if (db.open()) {
        QSqlQuery query(db);
        ok = populate(query);
      }
    }
    QSqlDatabase::removeDatabase(connection);
    return ok ? configDir : QString();
  }

  /// `withGames` controls whether the optional games table is present.
  QString stageDatabase(bool withGames) {
    return createDatabase([withGames](QSqlQuery &query) {
      bool ok = query.exec(QStringLiteral(
          "CREATE TABLE caves (id TEXT PRIMARY KEY, game_id INTEGER, upload_id INTEGER, "
          "install_folder_name TEXT, installed_size INTEGER, verdict TEXT)"));
      const auto cave = [&query, &ok](const QString &id, int gameId, const QString &folder) {
        query.prepare(QStringLiteral(
            "INSERT INTO caves (id, game_id, install_folder_name) VALUES (?, ?, ?)"));
        query.addBindValue(id);
        query.addBindValue(gameId);
        query.addBindValue(folder);
        ok = ok && query.exec();
      };
      cave(QStringLiteral("cave-celeste"), 1, QStringLiteral("celeste"));
      cave(QStringLiteral("cave-tool"), 2, QStringLiteral("some-tool"));
      cave(QStringLiteral("cave-orphan"), 3, QStringLiteral("orphaned-folder"));
      if (withGames) {
        ok = ok && query.exec(QStringLiteral(
                       "CREATE TABLE games (id INTEGER PRIMARY KEY, title TEXT, url TEXT, "
                       "classification TEXT, cover_url TEXT, still_cover_url TEXT)"));
        const auto game = [&query, &ok](int id, const QString &title, const QString &classification,
                                        const QString &coverUrl = {},
                                        const QString &stillUrl = {}) {
          query.prepare(QStringLiteral("INSERT INTO games (id, title, classification, "
                                       "cover_url, still_cover_url) VALUES (?, ?, ?, ?, ?)"));
          query.addBindValue(id);
          query.addBindValue(title);
          query.addBindValue(classification);
          query.addBindValue(coverUrl);
          query.addBindValue(stillUrl);
          ok = ok && query.exec();
        };
        // An animated cover carries BOTH; the still is the one to use.
        game(1, QStringLiteral("A Free Game"), QStringLiteral("game"),
             QStringLiteral("https://img.itch.zone/1/animated.gif"),
             QStringLiteral("https://img.itch.zone/1/still.png"));
        // Installed, but not a game — itch hosts tools and asset packs too.
        game(2, QStringLiteral("A Pixel Art Tool"), QStringLiteral("tool"));
      }
      return ok;
    });
  }
};

void TestItchLibrary::defaultConfigDir_data() {
  using enum DatabasePath;
  QTest::addColumn<DatabasePath>("nativePath");
  QTest::addColumn<DatabasePath>("flatpakPath");
  QTest::addColumn<QString>("expectedRelativeDir");

  const QString native = QStringLiteral(".config/itch");
  const QString flatpak = QStringLiteral(".var/app/io.itch.itch/config/itch");
  QTest::newRow("fallback-native-missing") << Missing << File << flatpak;
  QTest::newRow("fallback-native-directory") << Directory << File << flatpak;
  QTest::newRow("native-regular-file-priority") << File << File << native;
  QTest::newRow("empty-both-missing") << Missing << Missing << QString();
  QTest::newRow("empty-both-directories") << Directory << Directory << QString();
#ifndef Q_OS_WIN
  QTest::newRow("fallback-native-directory-link") << DirectoryLink << File << flatpak;
  QTest::newRow("fallback-native-dangling-link") << DanglingLink << File << flatpak;
  QTest::newRow("native-file-link-priority") << FileLink << File << native;
  QTest::newRow("empty-flatpak-directory-link") << Directory << DirectoryLink << QString();
  QTest::newRow("empty-flatpak-dangling-link") << Missing << DanglingLink << QString();
#endif
}

void TestItchLibrary::defaultConfigDir() {
  QFETCH(DatabasePath, nativePath);
  QFETCH(DatabasePath, flatpakPath);
  QFETCH(QString, expectedRelativeDir);

#ifdef Q_OS_WIN
  const QTemporaryDir home(m_dir.filePath(QStringLiteral("itch home XXXXXX")));
#else
  const QTemporaryDir home(m_dir.filePath(QStringLiteral("itch home\nXXXXXX")));
#endif
  QVERIFY(home.isValid());
  const auto saveEnvironment = [](const char *name) {
    const bool wasSet = qEnvironmentVariableIsSet(name);
    const QByteArray value = qgetenv(name);
    return qScopeGuard([name, wasSet, value] {
      const bool restored = wasSet ? qputenv(name, value) : qunsetenv(name);
      QVERIFY(restored);
    });
  };
  const auto restoreHome = saveEnvironment("HOME");
  QVERIFY(qputenv("HOME", QFile::encodeName(home.path())));
#ifdef Q_OS_WIN
  const auto restoreUserProfile = saveEnvironment("USERPROFILE");
  QVERIFY(qputenv("USERPROFILE", QFile::encodeName(QDir::toNativeSeparators(home.path()))));
#endif
  QCOMPARE(QDir::homePath(), home.path());

  const QString fixture = stageDatabase(/*withGames=*/true);
  QVERIFY(!fixture.isEmpty());
  const auto stage = [&](const QString &relativeDir, DatabasePath kind) {
    using enum DatabasePath;
    const QString dir = home.filePath(relativeDir + QStringLiteral("/db"));
    const QString database = dir + QStringLiteral("/butler.db");
    if (!QDir().mkpath(dir)) {
      return false;
    }
    switch (kind) {
    case Missing:
      return true;
    case File:
      return QFile::copy(fixture + QStringLiteral("/db/butler.db"), database);
    case Directory:
      return QDir().mkpath(database);
    case FileLink:
      return QFile::link(fixture + QStringLiteral("/db/butler.db"), database);
    case DirectoryLink:
      return QFile::link(fixture, database);
    case DanglingLink:
      return QFile::link(home.filePath(QStringLiteral("missing-target")), database);
    }
    return false;
  };
  QVERIFY(stage(QStringLiteral(".config/itch"), nativePath));
  QVERIFY(stage(QStringLiteral(".var/app/io.itch.itch/config/itch"), flatpakPath));
  QCOMPARE(ItchLibrary::defaultConfigDir(),
           expectedRelativeDir.isEmpty() ? QString() : home.filePath(expectedRelativeDir));
}

void TestItchLibrary::missingDatabaseIsAnError() {
  const auto result = ItchLibrary::installedGames(m_dir.filePath(QStringLiteral("nowhere")));
  QVERIFY(result.isError());
  QCOMPARE(result.error().code, ErrorUtils::ErrorCode::FileNotFound);
}

void TestItchLibrary::cavesSchema_data() {
  using ErrorUtils::ErrorCode;
  QTest::addColumn<QString>("schema");
  QTest::addColumn<ErrorCode>("expectedCode");

  QTest::newRow("missing caves table")
      << QStringLiteral("CREATE TABLE games (id INTEGER PRIMARY KEY)")
      << ErrorCode::DatabaseQueryFailed;
  QTest::newRow("caves without id column")
      << QStringLiteral("CREATE TABLE caves (game_id INTEGER)") << ErrorCode::DatabaseQueryFailed;
  QTest::newRow("empty caves with id column")
      << QStringLiteral("CREATE TABLE caves (id TEXT PRIMARY KEY)") << ErrorCode::Success;
}

void TestItchLibrary::cavesSchema() {
  using ErrorUtils::ErrorCode;
  QFETCH(QString, schema);
  QFETCH(ErrorCode, expectedCode);

  const QString configDir =
      createDatabase([&schema](QSqlQuery &query) { return query.exec(schema); });
  QVERIFY(!configDir.isEmpty());
  const auto result = ItchLibrary::installedGames(configDir);
  if (expectedCode == ErrorCode::Success) {
    QVERIFY(!result.isError());
    QVERIFY(result.value().isEmpty());
  } else {
    QVERIFY(result.isError());
    QCOMPARE(result.error().code, expectedCode);
  }
}

void TestItchLibrary::readsInstalledCavesWithTitles() {
  const QString configDir = stageDatabase(/*withGames=*/true);
  QVERIFY(!configDir.isEmpty());
  const auto result = ItchLibrary::installedGames(configDir);
  QVERIFY(!result.isError());
  QCOMPARE(result.value().size(), 2);
  // Sorted by title. The tool is filtered out; the cave whose metadata row is
  // missing keeps its install folder as a title rather than vanishing.
  QCOMPARE(result.value().at(0).title, QStringLiteral("A Free Game"));
  QCOMPARE(result.value().at(0).caveId, QStringLiteral("cave-celeste"));
  QCOMPARE(result.value().at(1).title, QStringLiteral("orphaned-folder"));
}

void TestItchLibrary::skipsMalformedCavesAndKeepsSeparateInstalls() {
  const QString configDir = createDatabase([](QSqlQuery &query) {
    return query.exec(QStringLiteral("CREATE TABLE games (id INTEGER PRIMARY KEY, title TEXT, "
                                     "classification TEXT)")) &&
           query.exec(QStringLiteral("INSERT INTO games VALUES (1, 'Shared Game', 'game'), "
                                     "(2, NULL, 'game'), (3, '', 'game')")) &&
           query.exec(QStringLiteral("CREATE TABLE caves (id TEXT PRIMARY KEY, game_id INTEGER, "
                                     "install_folder_name TEXT)")) &&
           query.exec(QStringLiteral(
               "INSERT INTO caves VALUES ('cave-shared', 1, 'first-install'), "
               "(NULL, 1, 'null-id'), ('', 1, 'empty-id'), "
               "('cave-null-title-and-folder', 2, NULL), ('cave-empty-title-and-folder', 3, ''), "
               "('cave-fallback', 2, 'fallback\nfolder'), "
               "('cave-shared-second', 1, 'second-install')"));
  });
  QVERIFY(!configDir.isEmpty());
  const auto result = ItchLibrary::installedGames(configDir);
  QVERIFY(!result.isError());

  auto games = result.value();
  QCOMPARE(games.size(), 3);
  // Both installs have the same title, so their relative order is unspecified.
  std::sort(games.begin(), games.end(),
            [](const auto &a, const auto &b) { return a.caveId < b.caveId; });
  QCOMPARE(games.at(0).caveId, QStringLiteral("cave-fallback"));
  QCOMPARE(games.at(0).title, QStringLiteral("fallback\nfolder"));
  QCOMPARE(ItchLibrary::launchUri(games.at(0)),
           QStringLiteral("itch://caves/cave-fallback/launch"));
  QCOMPARE(games.at(1).caveId, QStringLiteral("cave-shared"));
  QCOMPARE(games.at(1).title, QStringLiteral("Shared Game"));
  QCOMPARE(ItchLibrary::launchUri(games.at(1)), QStringLiteral("itch://caves/cave-shared/launch"));
  QCOMPARE(games.at(2).caveId, QStringLiteral("cave-shared-second"));
  QCOMPARE(games.at(2).title, QStringLiteral("Shared Game"));
  QCOMPARE(ItchLibrary::launchUri(games.at(2)),
           QStringLiteral("itch://caves/cave-shared-second/launch"));
}

void TestItchLibrary::toleratesMissingGamesTable() {
  const QString configDir = stageDatabase(/*withGames=*/false);
  QVERIFY(!configDir.isEmpty());
  const auto result = ItchLibrary::installedGames(configDir);
  // Every cave survives on its install folder name: no metadata is not
  // evidence that the user did not install something.
  QVERIFY(!result.isError());
  QCOMPARE(result.value().size(), 3);
  QCOMPARE(result.value().at(0).title, QStringLiteral("celeste"));
}

void TestItchLibrary::launchUriUsesCaveId() {
  ItchLibrary::Game game;
  game.caveId = QStringLiteral("6ad5f0ff-4b53-4b9c-9fca-d1a5bd0e6d0c");
  QCOMPARE(ItchLibrary::launchUri(game),
           QStringLiteral("itch://caves/6ad5f0ff-4b53-4b9c-9fca-d1a5bd0e6d0c/launch"));
}

// Kartend-9guwj: caveId comes raw from butler.db. Unencoded, a value carrying
// '?', '#' or '/' reshapes the URI — the trailing "/launch" ends up in a query
// string or fragment, or the cave path gains segments. HeroicLibrary::launchUri
// already encoded its interpolated values; these two adjacent functions
// disagreed.
void TestItchLibrary::launchUriPercentEncodesCaveId() {
  const auto uriFor = [](const QString &caveId) {
    ItchLibrary::Game game;
    game.caveId = caveId;
    return ItchLibrary::launchUri(game);
  };

  // '?' would otherwise start a query and swallow "/launch" out of the path.
  QCOMPARE(uriFor(QStringLiteral("abc?x=1")), QStringLiteral("itch://caves/abc%3Fx%3D1/launch"));
  // '#' would otherwise start a fragment, same effect.
  QCOMPARE(uriFor(QStringLiteral("abc#frag")), QStringLiteral("itch://caves/abc%23frag/launch"));
  // '/' would otherwise add a path segment.
  QCOMPARE(uriFor(QStringLiteral("a/b")), QStringLiteral("itch://caves/a%2Fb/launch"));

  // An ordinary uuid must survive byte-for-byte — encoding must not change the
  // normal case, which is what launchUriUsesCaveId pins above.
  const QString uuid = QStringLiteral("6ad5f0ff-4b53-4b9c-9fca-d1a5bd0e6d0c");
  QCOMPARE(uriFor(uuid), QStringLiteral("itch://caves/%1/launch").arg(uuid));
}

// Kartend-g1g30: itch keeps covers as URLs only. still_cover_url is populated
// only when the cover is animated, and is what itch itself shows in listings,
// so it wins — a GIF would otherwise land in the grid as a static first frame.
void TestItchLibrary::coverUrlPrefersTheStill() {
  const QString configDir = stageDatabase(/*withGames=*/true);
  QVERIFY(!configDir.isEmpty());
  const auto result = ItchLibrary::installedGames(configDir);
  QVERIFY(!result.isError());
  QCOMPARE(result.value().at(0).title, QStringLiteral("A Free Game"));
  QCOMPARE(result.value().at(0).coverUrl, QStringLiteral("https://img.itch.zone/1/still.png"));
  // The cave whose metadata row is missing has no cover to offer, and says so
  // rather than inventing one.
  QVERIFY(result.value().at(1).coverUrl.isEmpty());
}

QTEST_MAIN(TestItchLibrary)
#include "test_itchlibrary.moc"
