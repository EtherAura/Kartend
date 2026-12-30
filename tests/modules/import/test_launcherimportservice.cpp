// LauncherImportService::syncEntries diff semantics against temp dirs: stub
// write/update/removal, the only-delete-what-we-own contract, deterministic
// collision numbering, fill-missing artwork, and the stub-name sanitizer.
// Lutris sync exercises discovery and import from a private SQLite profile.
// Qt can resolve the Windows profile independently of HOME and USERPROFILE.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QPair>
#include <QScopeGuard>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

#include "../../support/appinfofixture.h"
#include "../../support/migrateddb.h"
#include "../../support/scopeexit.h"
#include "itemmetadata.h"
#include <QImage>
#include <QImageReader>

#include "kartlink.h"
#include "launcherimportservice.h"
#include "lutrislibrary.h"

using LauncherImportService::GameEntry;
using LauncherImportService::SyncedStub;
using LauncherImportService::SyncResult;

class TestLauncherImportService : public QObject {
  Q_OBJECT

private slots:
  void watchPathsAreDirectoriesThatExist();
  void watchPathsIgnoreUnknownSources();
  void coverHostAllowlistAdmitsTheLaunchersOwnArtHosts();
  void coverHostAllowlistIsEmptyForSourcesWithoutRemoteCovers();
  void sanitizeStubBaseName_data();
  void sanitizeStubBaseName();
  void initialSyncWritesStubs();
  void resyncIsIdempotent();
  void removesOnlyOwnedStaleStubs();
  void paddedTargetIsStoredTrimmed_data();
  void paddedTargetIsStoredTrimmed();
  void paddedTargetKeepsExistingStubName_data();
  void paddedTargetKeepsExistingStubName();
  void targetsDifferingOnlyInPaddingBothStay();
  void blankTargetIsSkippedAndReported_data();
  void blankTargetIsSkippedAndReported();
  void blankTargetKeepsOwnershipRule();
  void lutrisSyncRequiresReadableLibrary_data();
  void lutrisSyncRequiresReadableLibrary();
  void mediaSurvivesVanishAndReturn();
  void mediaRequiresSuccessfulStub();
  void collisionNumberingIsStable();
  void collisionSurvivorKeepsPathAndCover();
  void keepsOnlyMatchingStubNames_data();
  void keepsOnlyMatchingStubNames();
  void collisionPreservesExistingStubs_data();
  void collisionPreservesExistingStubs();
  void lutrisSyncKeepsSameSlugInstallsSeparate();
  void lutrisSyncPreservesSlugOrder();
  void artworkFillMissingNeverOverwrites();
  void makeCollectionConfigShape();
  void multiCollectionSourceKeepsSlicesApart();
  void syncCarriesLaunchArgsOntoStubs();
  void bottlesSyncKeepsSameNamedBottlesApart();
  void bottlesSyncKeepsUniqueNameTitlesAndArgs();
  void bottlesSyncRecordsEachBottleFolder();
  void bottlesSyncHandlesPaddedAndBlankProgramNames();
#ifndef Q_OS_WIN
  void bottlesSyncLabelsLinkedSameNamedBottles();
#endif
  void scalableIconIsRasterizedIntoArtwork();
  void remoteCoverIsPendingOnlyWhenTheSlotIsEmpty();
  void importScopeRoundTrips();
  void importScopeUnknownNeverWidens();
  void makeCollectionConfigRecordsScope();
  void stubsMissingDescriptionSelectsUnenrichedOnly();
  void stubsMissingDescriptionFailsOpen();
  void steamMetadataPreservesScrapedDescription();
  void steamMetadataFillsEmptyRows();
  void steamMetadataNeverOverwritesExistingFields();
  void steamMetadataMissingAppInfoReportsError();

  // removeManagedImportDirs (Kartend-i366w)
  void cleanupDeletesManagedDirsAndEmptyBase();
  void cleanupRefusesUnmanagedAndTraversalDirs();
  void cleanupIsNoOpForNonImportCollections();
  void cleanupKeepsBaseWhenUserContentRemains();

private:
  void checkLutrisSync(bool migrate);
  QTemporaryDir m_dir;
  int m_caseCounter = 0;

  /// Fresh stub/artwork dir pair per case so slots can't see each other's
  /// files.
  void freshDirs(QString &stubDir, QString &artworkDir) {
    const QString base = m_dir.filePath(QStringLiteral("case%1").arg(m_caseCounter++));
    stubDir = base + QStringLiteral("/games");
    artworkDir = base + QStringLiteral("/artwork");
  }

  static GameEntry entry(const QString &title, const QString &target) {
    GameEntry e;
    e.title = title;
    e.target = target;
    return e;
  }

  /// Writes `<bottlesRoot>/<directory>/bottle.yml` in PyYAML's sorted-key
  /// layout: a bottle named `bottleName` with one external program per
  /// (name, executable) pair.
  static void stageBottle(const QString &bottlesRoot, const QString &directory,
                          const QString &bottleName,
                          const QList<QPair<QString, QString>> &programs) {
    QByteArray yaml("External_Programs:\n");
    int id = 0;
    for (const auto &[name, executable] : programs) {
      yaml += "    id-" + QByteArray::number(++id) + ":\n";
      yaml += "        executable: " + executable.toUtf8() + '\n';
      yaml += "        name: " + name.toUtf8() + '\n';
    }
    yaml += "Name: " + bottleName.toUtf8() + '\n';
    yaml += "Path: " + directory.toUtf8() + '\n';
    QVERIFY(QDir().mkpath(bottlesRoot + QLatin1Char('/') + directory));
    QFile file(bottlesRoot + QLatin1Char('/') + directory + QStringLiteral("/bottle.yml"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(yaml), qint64(yaml.size()));
  }

  /// Points Bottles discovery at `dataHome` (as $XDG_DATA_HOME, so its
  /// `bottles/bottles/` holds the bottles) until the guard goes out of scope.
  [[nodiscard]] static auto useBottlesDataHome(const QString &dataHome) {
    const bool wasSet = qEnvironmentVariableIsSet("XDG_DATA_HOME");
    const QByteArray value = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", QFile::encodeName(dataHome));
    return qScopeGuard([wasSet, value] {
      if (wasSet) {
        qputenv("XDG_DATA_HOME", value);
      } else {
        qunsetenv("XDG_DATA_HOME");
      }
    });
  }

  /// Every stub in `stubDir`, read back, keyed by file name.
  static QMap<QString, KartLink::LinkData> readStubs(const QString &stubDir) {
    QMap<QString, KartLink::LinkData> stubs;
    const QDir dir(stubDir);
    for (const QString &fileName :
         dir.entryList({QStringLiteral("*.kartlink")}, QDir::Files, QDir::Name)) {
      const auto parsed = KartLink::read(dir.filePath(fileName));
      if (!parsed.isError()) {
        stubs[fileName] = parsed.value();
      }
    }
    return stubs;
  }

  /// Writes a one-game (appid 620) V29 appinfo fixture and returns its path.
  QString stageAppInfo() {
    KartendTest::AppInfoFixture fixture(/*v29=*/true);
    fixture.addGame(620, QStringLiteral("Portal 2"), QStringLiteral("Valve"),
                    QStringLiteral("Valve Publishing"), 1303171200);
    const QString path = m_dir.filePath(QStringLiteral("appinfo%1.vdf").arg(m_caseCounter++));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
      return {};
    }
    file.write(fixture.build());
    return path;
  }
};

void TestLauncherImportService::sanitizeStubBaseName_data() {
  QTest::addColumn<QString>("title");
  QTest::addColumn<QString>("expected");
  QTest::newRow("plain") << "Half-Life 2" << "Half-Life 2";
  QTest::newRow("colon kept") << "Half-Life 2: Episode Two" << "Half-Life 2: Episode Two";
  QTest::newRow("path separators") << "A/B\\C" << "A B C";
  QTest::newRow("security chars") << "X;|`$<>\"*?Y" << "X Y";
  QTest::newRow("collapse whitespace") << "  Too   Many\tSpaces  " << "Too Many Spaces";
  QTest::newRow("trailing dots") << "S.T.A.L.K.E.R." << "S.T.A.L.K.E.R";
  QTest::newRow("leading dash") << "--force" << "force";
  QTest::newRow("empty") << "" << "Untitled";
  QTest::newRow("only forbidden") << "///" << "Untitled";

  // Kartend-ildfg: Windows reserved device names. PREFIXED, never rejected —
  // a title of "NUL" must stay recognisable as itself rather than collapsing
  // into the "Untitled" fallback and discarding what the user actually owns.
  QTest::newRow("reserved exact") << "NUL" << "t_NUL";
  QTest::newRow("reserved lowercase") << "con" << "t_con";
  QTest::newRow("reserved mixed case") << "Aux" << "t_Aux";
  QTest::newRow("reserved com digit") << "COM1" << "t_COM1";
  QTest::newRow("reserved lpt digit") << "lpt9" << "t_lpt9";
  // Windows resolves "NUL.txt" to the device as well, so the stem before the
  // first dot is what the rule looks at.
  QTest::newRow("reserved with suffix") << "NUL.txt" << "t_NUL.txt";
  // Near misses stay untouched: the reservation is the exact stem, not a prefix,
  // and COM/LPT reserve only digits 1-9.
  QTest::newRow("not reserved com0") << "COM0" << "COM0";
  QTest::newRow("not reserved com10") << "COM10" << "COM10";
  QTest::newRow("not reserved longer word") << "CONSOLE" << "CONSOLE";
  QTest::newRow("not reserved as suffix") << "ANNUL" << "ANNUL";

  // Trailing dots and spaces are chopped to a FIXED POINT. Chopping dots and
  // then trimming once left this as "Disc 1 ." — still ending in the dot
  // Windows drops, which is the collision the rule exists to prevent.
  QTest::newRow("trailing dot space alternating") << "Disc 1 . ." << "Disc 1";
}

void TestLauncherImportService::sanitizeStubBaseName() {
  QFETCH(QString, title);
  QFETCH(QString, expected);
  QCOMPARE(LauncherImportService::sanitizeStubBaseName(title), expected);
}

void TestLauncherImportService::initialSyncWritesStubs() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  const QList<GameEntry> entries = {
      entry(QStringLiteral("Half-Life 2"), QStringLiteral("steam://rungameid/220")),
      entry(QStringLiteral("Portal"), QStringLiteral("steam://rungameid/400")),
  };
  const SyncResult result =
      LauncherImportService::syncEntries(entries, QStringLiteral("steam"), stubDir, artworkDir);
  QCOMPARE(result.written, 2);
  QCOMPARE(result.removed, 0);
  QCOMPARE(result.unchanged, 0);
  QCOMPARE(result.totalPresent(), 2);
  QVERIFY(result.errors.isEmpty());

  const auto loaded = KartLink::read(stubDir + QStringLiteral("/Half-Life 2.kartlink"));
  QVERIFY(!loaded.isError());
  QCOMPARE(loaded.value().target, QStringLiteral("steam://rungameid/220"));
  QCOMPARE(loaded.value().source, QStringLiteral("steam"));
  QCOMPARE(loaded.value().title, QStringLiteral("Half-Life 2"));
}

void TestLauncherImportService::resyncIsIdempotent() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  const QList<GameEntry> entries = {
      entry(QStringLiteral("Celeste"), QStringLiteral("lutris:rungameid/12"))};
  SyncResult first =
      LauncherImportService::syncEntries(entries, QStringLiteral("lutris"), stubDir, artworkDir);
  QCOMPARE(first.written, 1);

  SyncResult second =
      LauncherImportService::syncEntries(entries, QStringLiteral("lutris"), stubDir, artworkDir);
  QCOMPARE(second.written, 0);
  QCOMPARE(second.unchanged, 1);
  QCOMPARE(second.removed, 0);
  QVERIFY(!second.changed());
  // The user-facing count: nothing was (re)written, yet the game IS there —
  // an import summary built from this result must say 1, not 0.
  QCOMPARE(second.totalPresent(), 1);
}

void TestLauncherImportService::removesOnlyOwnedStaleStubs() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  // Seed: one game that will disappear, one foreign-source stub, one
  // hand-made (unparseable) file with the stub extension.
  const QList<GameEntry> seed = {
      entry(QStringLiteral("Uninstalled Soon"), QStringLiteral("steam://rungameid/1"))};
  QVERIFY(LauncherImportService::syncEntries(seed, QStringLiteral("steam"), stubDir, artworkDir)
              .written == 1);
  KartLink::LinkData foreign;
  foreign.source = QStringLiteral("flatpak");
  foreign.target = QStringLiteral("org.example.Game");
  QVERIFY(KartLink::write(stubDir + QStringLiteral("/Foreign.kartlink"), foreign));
  {
    QFile handMade(stubDir + QStringLiteral("/handmade.kartlink"));
    QVERIFY(handMade.open(QIODevice::WriteOnly));
    handMade.write("not json");
  }

  // Next steam sync: the steam library is now empty.
  const SyncResult result =
      LauncherImportService::syncEntries({}, QStringLiteral("steam"), stubDir, artworkDir);
  QCOMPARE(result.removed, 1);
  QVERIFY(!QFileInfo::exists(stubDir + QStringLiteral("/Uninstalled Soon.kartlink")));
  // The ownership contract: foreign and unparseable files survive.
  QVERIFY(QFileInfo::exists(stubDir + QStringLiteral("/Foreign.kartlink")));
  QVERIFY(QFileInfo::exists(stubDir + QStringLiteral("/handmade.kartlink")));
}

void TestLauncherImportService::paddedTargetIsStoredTrimmed_data() {
  QTest::addColumn<QString>("target");
  QTest::addColumn<QString>("stored");
  QTest::newRow("trailing space") << QStringLiteral("Game ") << QStringLiteral("Game");
  QTest::newRow("leading space") << QStringLiteral(" Game") << QStringLiteral("Game");
  QTest::newRow("tab and newline") << QStringLiteral("\tGame\r\n") << QStringLiteral("Game");
  QTest::newRow("inner whitespace kept")
      << QStringLiteral(" My  Game\n2 ") << QStringLiteral("My  Game\n2");
}

// Kartend-c4oel: KartLink::read trims the target, so a stub holding a padded
// one never compared equal and was rewritten by every sync.
void TestLauncherImportService::paddedTargetIsStoredTrimmed() {
  QFETCH(QString, target);
  QFETCH(QString, stored);
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString source = QStringLiteral("bottles");
  GameEntry game = entry(QStringLiteral("Game"), target);
  game.launchArgs = {QStringLiteral("-b"), QStringLiteral("Gaming"), QStringLiteral("--")};
  const QStringList expectedNames = {QStringLiteral("Game.kartlink")};

  const auto first = LauncherImportService::syncEntries({game}, source, stubDir, artworkDir);
  QVERIFY(first.errors.isEmpty());
  QCOMPARE(first.written, 1);
  QCOMPARE(readStubs(stubDir).keys(), expectedNames);

  const auto second = LauncherImportService::syncEntries({game}, source, stubDir, artworkDir);
  QVERIFY(second.errors.isEmpty());
  QCOMPARE(second.written, 0);
  QCOMPARE(second.unchanged, 1);
  QCOMPARE(second.removed, 0);
  QVERIFY(!second.changed());

  const auto stubs = readStubs(stubDir);
  QCOMPARE(stubs.keys(), expectedNames);
  QCOMPARE(stubs.first().target, stored);
  QCOMPARE(stubs.first().args, game.launchArgs);
  for (const SyncResult &result : {first, second}) {
    QCOMPARE(result.syncedStubs.size(), 1);
    QCOMPARE(result.syncedStubs.front().target, stored);
  }
  // Read the file itself too, as KartLink::read would hide any padding.
  QFile raw(QDir(stubDir).filePath(expectedNames.first()));
  QVERIFY(raw.open(QIODevice::ReadOnly));
  const QJsonObject json = QJsonDocument::fromJson(raw.readAll()).object();
  QCOMPARE(json.value(QStringLiteral("target")).toString(), stored);
}

void TestLauncherImportService::paddedTargetKeepsExistingStubName_data() {
  QTest::addColumn<QString>("stubTarget");
  QTest::addColumn<QString>("target");
  QTest::addColumn<QString>("previousTarget");
  QTest::addColumn<int>("written");
  // A stub from an older version still holds the padded target. It reads back
  // trimmed, so it is up to date as it is.
  QTest::newRow("target") << QStringLiteral("Game ") << QStringLiteral("Game ") << QString() << 0;
  QTest::newRow("previous target")
      << QStringLiteral("lutris:rungame/game") << QStringLiteral("lutris:rungameid/4 ")
      << QStringLiteral(" lutris:rungame/game\n") << 1;
}

// A numbered stub name carries the game's artwork and metadata, so a padded
// target has to find it like any other.
void TestLauncherImportService::paddedTargetKeepsExistingStubName() {
  QFETCH(QString, stubTarget);
  QFETCH(QString, target);
  QFETCH(QString, previousTarget);
  QFETCH(int, written);
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  QVERIFY(QDir().mkpath(stubDir));
  KartLink::LinkData existing;
  existing.source = QStringLiteral("lutris");
  existing.target = stubTarget;
  existing.title = QStringLiteral("Game");
  const QString fileName = QStringLiteral("Game (3).kartlink");
  QVERIFY(KartLink::write(QDir(stubDir).filePath(fileName), existing));

  GameEntry game = entry(existing.title, target);
  game.previousTarget = previousTarget;
  const auto result =
      LauncherImportService::syncEntries({game}, existing.source, stubDir, artworkDir);
  QVERIFY(result.errors.isEmpty());
  const auto stubs = readStubs(stubDir);
  QCOMPARE(stubs.keys(), QStringList{fileName});
  QCOMPARE(stubs.first().target, target.trimmed());
  QCOMPARE(result.removed, 0);
  QCOMPARE(result.written, written);
  QCOMPARE(result.unchanged, 1 - written);
}

void TestLauncherImportService::targetsDifferingOnlyInPaddingBothStay() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString source = QStringLiteral("bottles");
  const QList<GameEntry> entries = {entry(QStringLiteral("Game"), QStringLiteral("Game")),
                                    entry(QStringLiteral("Game "), QStringLiteral("Game "))};
  const QStringList expectedNames = {QStringLiteral("Game (2).kartlink"),
                                     QStringLiteral("Game.kartlink")};

  const auto first = LauncherImportService::syncEntries(entries, source, stubDir, artworkDir);
  QCOMPARE(first.written, 2);
  QCOMPARE(readStubs(stubDir).keys(), expectedNames);
  // Both now share one target, so the second sync may still pair the two
  // titles with the two files the other way round. After that they settle.
  const auto second = LauncherImportService::syncEntries(entries, source, stubDir, artworkDir);
  QCOMPARE(second.removed, 0);
  QCOMPARE(second.totalPresent(), 2);
  const auto third = LauncherImportService::syncEntries(entries, source, stubDir, artworkDir);
  QCOMPARE(third.written, 0);
  QCOMPARE(third.unchanged, 2);
  QVERIFY(!third.changed());
  QCOMPARE(readStubs(stubDir).keys(), expectedNames);
}

void TestLauncherImportService::blankTargetIsSkippedAndReported_data() {
  QTest::addColumn<QString>("target");
  QTest::newRow("empty") << QString();
  QTest::newRow("whitespace only") << QStringLiteral(" \t\n");
}

void TestLauncherImportService::blankTargetIsSkippedAndReported() {
  QFETCH(QString, target);
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString cover = m_dir.filePath(QStringLiteral("blank-target-cover.jpg"));
  {
    QFile file(cover);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("cover"), 5);
  }
  const QString source = QStringLiteral("bottles");
  const GameEntry valid = entry(QStringLiteral("Game"), QStringLiteral("Game"));
  GameEntry blank = entry(QStringLiteral("Broken"), target);
  blank.coverPath = cover;
  // Shares the valid game's title and sorts before it, so it would take the
  // unnumbered name if it reserved one.
  GameEntry blankTwin = entry(valid.title, target);
  blankTwin.coverPath = cover;
  const QList<GameEntry> entries = {blank, valid, blankTwin};
  const QStringList expectedErrors = {
      QStringLiteral("Cannot import 'Broken': its launch target is empty"),
      QStringLiteral("Cannot import 'Game': its launch target is empty")};

  for (const bool resync : {false, true}) {
    const auto result = LauncherImportService::syncEntries(entries, source, stubDir, artworkDir);
    QCOMPARE(result.written, resync ? 0 : 1);
    QCOMPARE(result.unchanged, resync ? 1 : 0);
    QCOMPARE(result.removed, 0);
    QCOMPARE(result.errors, expectedErrors);
    QCOMPARE(QDir(stubDir).entryList(QDir::Files), QStringList{QStringLiteral("Game.kartlink")});
    QCOMPARE(result.syncedStubs.size(), 1);
    QCOMPARE(result.syncedStubs.front().target, valid.target);
    QCOMPARE(result.artworkCopied, 0);
    QVERIFY(!QFileInfo::exists(artworkDir + QStringLiteral("/front")));
  }
}

void TestLauncherImportService::blankTargetKeepsOwnershipRule() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString source = QStringLiteral("bottles");
  const QString title = QStringLiteral("Game");
  const auto seed = LauncherImportService::syncEntries({entry(title, QStringLiteral("Game"))},
                                                       source, stubDir, artworkDir);
  QCOMPARE(seed.written, 1);
  // What an older version left behind for a blank target: unreadable, so it is
  // not recognised as this source's own.
  KartLink::LinkData older;
  older.source = source;
  older.title = QStringLiteral("Older");
  const QString olderPath = QDir(stubDir).filePath(QStringLiteral("Older.kartlink"));
  QVERIFY(KartLink::write(olderPath, older));
  QVERIFY(KartLink::read(olderPath).isError());

  const auto result = LauncherImportService::syncEntries({entry(title, QStringLiteral(" "))},
                                                         source, stubDir, artworkDir);
  QCOMPARE(result.written, 0);
  QCOMPARE(result.errors.size(), 1);
  // The game's own stub is stale without a target; the unreadable one stays.
  QCOMPARE(result.removed, 1);
  QCOMPARE(QDir(stubDir).entryList(QDir::Files), QStringList{QStringLiteral("Older.kartlink")});
}

void TestLauncherImportService::lutrisSyncRequiresReadableLibrary_data() {
  QTest::addColumn<QString>("schema");
  QTest::addColumn<bool>("databaseIsDirectory");
  QTest::addColumn<bool>("scanSucceeds");
  QTest::newRow("missing-games-table")
      << QStringLiteral("CREATE TABLE old_games (name TEXT, slug TEXT)") << false << false;
  QTest::newRow("database-is-directory") << QString() << true << false;
  QTest::newRow("missing-database") << QString() << false << false;
  QTest::newRow("empty-games-table")
      << QStringLiteral("CREATE TABLE games (name TEXT, slug TEXT, runner TEXT, "
                        "installed INTEGER, hidden INTEGER)")
      << false << true;
}

void TestLauncherImportService::lutrisSyncRequiresReadableLibrary() {
  QFETCH(QString, schema);
  QFETCH(bool, databaseIsDirectory);
  QFETCH(bool, scanSucceeds);

  QTemporaryDir home;
  QVERIFY(home.isValid());
  const QString dataDir = home.filePath(QStringLiteral(".local/share/lutris"));
  const QString dbPath = QDir(dataDir).filePath(QStringLiteral("pga.db"));
  QVERIFY(QDir().mkpath(dataDir));
  if (databaseIsDirectory) {
    QVERIFY(QDir().mkdir(dbPath));
  } else if (!schema.isEmpty()) {
    const QString connection = QStringLiteral("launcher_import_test_lutris");
    const auto removeConnection =
        KartendTest::makeScopeExit([&] { QSqlDatabase::removeDatabase(connection); });
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    db.setDatabaseName(dbPath);
    QVERIFY2(db.open(), qPrintable(db.lastError().text()));
    QSqlQuery query(db);
    QVERIFY2(query.exec(schema), qPrintable(query.lastError().text()));
  }
  QCOMPARE(LutrisLibrary::defaultDataDir(home.path()),
           databaseIsDirectory || !schema.isEmpty() ? dataDir : QString());

  const QString source = QStringLiteral("lutris");
  const QString stubDir = home.filePath(QStringLiteral("games"));
  const QString artworkDir = home.filePath(QStringLiteral("artwork"));
  const QString coverSource = home.filePath(QStringLiteral("cover.jpg"));
  const QByteArray coverBytes = QByteArrayLiteral("existing cover");
  {
    QFile cover(coverSource);
    QVERIFY(cover.open(QIODevice::WriteOnly));
    QCOMPARE(cover.write(coverBytes), coverBytes.size());
    QVERIFY(cover.flush());
  }
  GameEntry game = entry(QStringLiteral("Celeste"), QStringLiteral("lutris:rungame/celeste"));
  game.coverPath = coverSource;
  const auto seed = LauncherImportService::syncEntries({game}, source, stubDir, artworkDir);
  QVERIFY(seed.errors.isEmpty());
  QCOMPARE(seed.written, 1);
  QCOMPARE(seed.artworkCopied, 1);
  QCOMPARE(seed.syncedStubs.size(), 1);
  const QString ownedPath = seed.syncedStubs.first().path;
  QByteArray ownedBytes;
  {
    QFile owned(ownedPath);
    QVERIFY(owned.open(QIODevice::ReadOnly));
    ownedBytes = owned.readAll();
    QVERIFY(!ownedBytes.isEmpty());
  }
  const QString foreignPath = QDir(stubDir).filePath(QStringLiteral("Foreign.kartlink"));
  const QByteArray foreignBytes = QByteArrayLiteral("{\"target\":\"lutris:rungame/manual\"}\n");
  {
    QFile foreign(foreignPath);
    QVERIFY(foreign.open(QIODevice::WriteOnly));
    QCOMPARE(foreign.write(foreignBytes), foreignBytes.size());
    QVERIFY(foreign.flush());
  }

  const auto result = LauncherImportService::syncSource(
      source, stubDir, artworkDir, LauncherImportService::ImportScope::Installed, {}, home.path());
  if (scanSucceeds) {
    QVERIFY(result.errors.isEmpty());
    QCOMPARE(result.removed, 1);
    QVERIFY(!QFileInfo::exists(ownedPath));
  } else {
    QVERIFY(!result.errors.isEmpty());
    QCOMPARE(result.removed, 0);
    QFile owned(ownedPath);
    QVERIFY(owned.open(QIODevice::ReadOnly));
    QCOMPARE(owned.readAll(), ownedBytes);
  }
  QFile foreign(foreignPath);
  QVERIFY(foreign.open(QIODevice::ReadOnly));
  QCOMPARE(foreign.readAll(), foreignBytes);
  QFile cover(QDir(artworkDir).filePath(QStringLiteral("front/Celeste.jpg")));
  QVERIFY(cover.open(QIODevice::ReadOnly));
  QCOMPARE(cover.readAll(), coverBytes);
}

void TestLauncherImportService::mediaSurvivesVanishAndReturn() {
  QVERIFY(m_dir.isValid());
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  const auto stage = [](const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
  };
  const auto read = [](const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
  };

  const QString source = QStringLiteral("esde");
  GameEntry game = entry(QStringLiteral("Returning Game"), QStringLiteral("/roms/returning.zip"));
  game.coverPath = m_dir.filePath(QStringLiteral("returning-cover.jpg"));
  game.videoPath = m_dir.filePath(QStringLiteral("returning-video.mp4"));
  const QByteArray launcherCover = QByteArrayLiteral("launcher-cover");
  const QByteArray customCover = QByteArrayLiteral("custom-cover");
  const QByteArray previewVideo = QByteArrayLiteral("preview-video");
  QVERIFY(stage(game.coverPath, launcherCover));
  QVERIFY(stage(game.videoPath, previewVideo));

  const QString stubPath = stubDir + QStringLiteral("/Returning Game.kartlink");
  const QString coverPath = artworkDir + QStringLiteral("/front/Returning Game.jpg");
  const QString videoPath = artworkDir + QStringLiteral("/video/Returning Game.mp4");
  const auto initial = LauncherImportService::syncEntries({game}, source, stubDir, artworkDir);
  QVERIFY(initial.errors.isEmpty());
  QCOMPARE(initial.written, 1);
  QVERIFY(QFileInfo::exists(stubPath));
  QCOMPARE(initial.artworkCopied, 2);
  QCOMPARE(read(coverPath), launcherCover);
  QCOMPARE(read(videoPath), previewVideo);
  QVERIFY(stage(coverPath, customCover));

  const auto vanished = LauncherImportService::syncEntries({}, source, stubDir, artworkDir);
  QVERIFY(vanished.errors.isEmpty());
  QCOMPARE(vanished.removed, 1);
  QVERIFY(!QFileInfo::exists(stubPath));
  QCOMPARE(vanished.artworkCopied, 0);
  QCOMPARE(read(coverPath), customCover);
  QCOMPARE(read(videoPath), previewVideo);

  // A recopy would now change the retained video bytes as well as the cover.
  QVERIFY(stage(game.videoPath, QByteArrayLiteral("updated-preview-video")));
  const auto returned = LauncherImportService::syncEntries({game}, source, stubDir, artworkDir);
  QVERIFY(returned.errors.isEmpty());
  QCOMPARE(returned.written, 1);
  QCOMPARE(returned.syncedStubs.size(), 1);
  QCOMPARE(returned.syncedStubs.front().path, stubPath);
  QVERIFY(QFileInfo::exists(stubPath));
  QCOMPARE(returned.artworkCopied, 0);
  QCOMPARE(read(coverPath), customCover);
  QCOMPARE(read(videoPath), previewVideo);
}

void TestLauncherImportService::mediaRequiresSuccessfulStub() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString stubDir = dir.filePath(QStringLiteral("games"));
  const QString artworkDir = dir.filePath(QStringLiteral("artwork"));
  const QString source = QStringLiteral("esde");
  const QString cover = dir.filePath(QStringLiteral("cover.jpg"));
  const QString video = dir.filePath(QStringLiteral("preview.mp4"));
  for (const QString &path : {cover, video}) {
    QFile fixture(path);
    QVERIFY(fixture.open(QIODevice::WriteOnly));
    QCOMPARE(fixture.write("media"), 5);
    QVERIFY(fixture.flush());
  }

  GameEntry good = entry(QStringLiteral("Good Game"), QStringLiteral("/roms/good.zip"));
  good.coverPath = cover;
  good.videoPath = video;
#ifdef Q_OS_LINUX
  // A directory reserves the unnumbered name. On a filesystem with a 255-byte
  // component limit, adding " (2)" makes the stub name too long, while the
  // shorter artwork extensions still fit.
  const QString base = QString(81, QChar(0x754c));
  const QString failedBase = base + QStringLiteral(" (2)");
#else
  // Exercise a failed update on filesystems with different filename limits.
  const QString base = QStringLiteral("Blocked Game");
  const QString failedBase = base;
#endif
  GameEntry blocked = entry(base, QStringLiteral("/roms/blocked.zip"));
  blocked.coverPath = cover;
  blocked.videoPath = video;
  const QString stubPath = stubDir + QLatin1Char('/') + base + QStringLiteral(".kartlink");
  const QString failedPath = stubDir + QLatin1Char('/') + failedBase + QStringLiteral(".kartlink");
#ifdef Q_OS_LINUX
  QVERIFY(QDir().mkpath(stubPath));
#else
  KartLink::LinkData oldStub;
  oldStub.source = source;
  oldStub.target = blocked.target;
  oldStub.title = QStringLiteral("Old Title");
  QVERIFY(KartLink::write(stubPath, oldStub));
  QVERIFY(QFile::setPermissions(stubPath, QFileDevice::ReadOwner));
#endif

  const QString goodPath = stubDir + QStringLiteral("/Good Game.kartlink");
  const QString front = artworkDir + QStringLiteral("/front/");
  const QString videos = artworkDir + QStringLiteral("/video/");
  const auto first =
      LauncherImportService::syncEntries({blocked, good}, source, stubDir, artworkDir);
  QCOMPARE(first.errors, QStringList{QStringLiteral("Cannot write stub %1").arg(failedPath)});
  QCOMPARE(first.written, 1);
  QCOMPARE(first.unchanged, 0);
  QCOMPARE(first.syncedStubs.size(), 1);
  QCOMPARE(first.syncedStubs.front().path, goodPath);
  QVERIFY(QFileInfo(goodPath).isFile());
  QVERIFY(QFileInfo::exists(front + QStringLiteral("Good Game.jpg")));
  QVERIFY(QFileInfo::exists(videos + QStringLiteral("Good Game.mp4")));
  QVERIFY(!QFileInfo::exists(front + failedBase + QStringLiteral(".jpg")));
  QVERIFY(!QFileInfo::exists(videos + failedBase + QStringLiteral(".mp4")));
  QCOMPARE(first.artworkCopied, 2);

#ifdef Q_OS_LINUX
  QVERIFY(QDir().rmdir(stubPath));
#else
  QVERIFY(QFile::setPermissions(stubPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
#endif
  QVERIFY(QFile::remove(videos + QStringLiteral("Good Game.mp4")));
  const auto retry =
      LauncherImportService::syncEntries({blocked, good}, source, stubDir, artworkDir);
  QVERIFY(retry.errors.isEmpty());
  QCOMPARE(retry.written, 1);
  QCOMPARE(retry.unchanged, 1);
  QCOMPARE(retry.syncedStubs.size(), 2);
  QSet<QString> paths;
  for (const auto &stub : retry.syncedStubs) {
    paths.insert(stub.path);
  }
  QCOMPARE(paths, (QSet<QString>{goodPath, stubPath}));
  const auto imported = KartLink::read(stubPath);
  QVERIFY(!imported.isError());
  QCOMPARE(imported.value().target, blocked.target);
  QCOMPARE(imported.value().title, blocked.title);
  QVERIFY(QFileInfo::exists(front + base + QStringLiteral(".jpg")));
  QVERIFY(QFileInfo::exists(videos + base + QStringLiteral(".mp4")));
  QVERIFY(QFileInfo::exists(videos + QStringLiteral("Good Game.mp4")));
  QCOMPARE(retry.artworkCopied, 3);
}

void TestLauncherImportService::collisionNumberingIsStable() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  // Two distinct games whose titles sanitize to the same basename. Input
  // order deliberately differs from the sorted (title, target) order the
  // numbering promises.
  const QList<GameEntry> entries = {
      entry(QStringLiteral("Same/Name"), QStringLiteral("steam://rungameid/2")),
      entry(QStringLiteral("Same Name"), QStringLiteral("steam://rungameid/1")),
  };
  const SyncResult first =
      LauncherImportService::syncEntries(entries, QStringLiteral("steam"), stubDir, artworkDir);
  QCOMPARE(first.written, 2);
  QVERIFY(QFileInfo::exists(stubDir + QStringLiteral("/Same Name.kartlink")));
  QVERIFY(QFileInfo::exists(stubDir + QStringLiteral("/Same Name (2).kartlink")));

  // Same input again (any order) — same assignment, nothing rewritten.
  const QList<GameEntry> reversed = {entries.at(1), entries.at(0)};
  const SyncResult second =
      LauncherImportService::syncEntries(reversed, QStringLiteral("steam"), stubDir, artworkDir);
  QCOMPARE(second.written, 0);
  QCOMPARE(second.unchanged, 2);
}

void TestLauncherImportService::collisionSurvivorKeepsPathAndCover() {
  QVERIFY(m_dir.isValid());
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString source = QStringLiteral("steam");
  GameEntry first = entry(QStringLiteral("Same Name"), QStringLiteral("steam://rungameid/1"));
  GameEntry survivor = entry(QStringLiteral("Same/Name"), QStringLiteral("steam://rungameid/2"));
  first.coverPath = m_dir.filePath(QStringLiteral("first.jpg"));
  survivor.coverPath = m_dir.filePath(QStringLiteral("survivor.jpg"));
  const QByteArray firstCover = QByteArrayLiteral("first-cover");
  const QByteArray survivorCover = QByteArrayLiteral("survivor-cover");
  const auto stage = [](const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
  };
  const auto read = [](const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
  };
  QVERIFY(stage(first.coverPath, firstCover));
  QVERIFY(stage(survivor.coverPath, survivorCover));

  const QString firstPath = stubDir + QStringLiteral("/Same Name.kartlink");
  const QString survivorPath = stubDir + QStringLiteral("/Same Name (2).kartlink");
  const QString firstCoverPath = artworkDir + QStringLiteral("/front/Same Name.jpg");
  const QString survivorCoverPath = artworkDir + QStringLiteral("/front/Same Name (2).jpg");
  const auto initial =
      LauncherImportService::syncEntries({first, survivor}, source, stubDir, artworkDir);
  QVERIFY(initial.errors.isEmpty());
  QCOMPARE(initial.written, 2);
  QCOMPARE(initial.artworkCopied, 2);
  const QByteArray firstBytes = read(firstPath);
  const QByteArray survivorBytes = read(survivorPath);
  QVERIFY(!firstBytes.isEmpty());
  QVERIFY(!survivorBytes.isEmpty());
  QCOMPARE(read(firstCoverPath), firstCover);
  QCOMPARE(read(survivorCoverPath), survivorCover);

  const auto removed = LauncherImportService::syncEntries({survivor}, source, stubDir, artworkDir);
  QVERIFY(removed.errors.isEmpty());
  QCOMPARE(removed.removed, 1);
  QCOMPARE(removed.written, 0);
  QCOMPARE(removed.unchanged, 1);
  QVERIFY(!QFileInfo::exists(firstPath));
  QCOMPARE(removed.syncedStubs.size(), 1);
  QCOMPARE(removed.syncedStubs.front().target, survivor.target);
  QCOMPARE(removed.syncedStubs.front().path, survivorPath);
  QCOMPARE(read(survivorPath), survivorBytes);
  QCOMPARE(read(survivorCoverPath), survivorCover);

  const auto restored =
      LauncherImportService::syncEntries({first, survivor}, source, stubDir, artworkDir);
  QVERIFY(restored.errors.isEmpty());
  QCOMPARE(restored.removed, 0);
  QCOMPARE(restored.written, 1);
  QCOMPARE(restored.unchanged, 1);
  QCOMPARE(read(firstPath), firstBytes);
  QCOMPARE(read(survivorPath), survivorBytes);

  const auto reversed =
      LauncherImportService::syncEntries({survivor, first}, source, stubDir, artworkDir);
  QVERIFY(reversed.errors.isEmpty());
  QCOMPARE(reversed.removed, 0);
  QCOMPARE(reversed.written, 0);
  QCOMPARE(reversed.unchanged, 2);
  QCOMPARE(read(firstPath), firstBytes);
  QCOMPARE(read(survivorPath), survivorBytes);
}

void TestLauncherImportService::keepsOnlyMatchingStubNames_data() {
  QTest::addColumn<QString>("existingBase");
  QTest::addColumn<bool>("keep");
  QTest::newRow("numbered") << QStringLiteral("Game (12)") << true;
  QTest::newRow("different base") << QStringLiteral("Other Game (12)") << false;
  QTest::newRow("longer name") << QStringLiteral("Game (12) Extra") << false;
  QTest::newRow("empty suffix") << QStringLiteral("Game ()") << false;
  QTest::newRow("first name is unnumbered") << QStringLiteral("Game (1)") << false;
#ifdef Q_OS_UNIX
  QTest::newRow("newline in suffix") << QStringLiteral("Game (12\n)") << false;
#endif
}

void TestLauncherImportService::keepsOnlyMatchingStubNames() {
  QFETCH(QString, existingBase);
  QFETCH(bool, keep);
  QVERIFY(m_dir.isValid());
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  QVERIFY(QDir().mkpath(stubDir));
  const GameEntry game = entry(QStringLiteral("Game"), QStringLiteral("steam://rungameid/7"));
  KartLink::LinkData data;
  data.source = QStringLiteral("steam");
  data.target = game.target;
  data.title = game.title;
  const QString existingPath = QDir(stubDir).filePath(existingBase + QStringLiteral(".kartlink"));
  QVERIFY(KartLink::write(existingPath, data));

  const auto result = LauncherImportService::syncEntries({game}, data.source, stubDir, artworkDir);
  QVERIFY(result.errors.isEmpty());
  QCOMPARE(result.unchanged, keep ? 1 : 0);
  QCOMPARE(result.written, keep ? 0 : 1);
  QCOMPARE(result.removed, keep ? 0 : 1);
  QCOMPARE(QFileInfo::exists(existingPath), keep);
  QCOMPARE(result.syncedStubs.size(), 1);
  QCOMPARE(result.syncedStubs.front().path,
           keep ? existingPath : QDir(stubDir).filePath(QStringLiteral("Game.kartlink")));
}

void TestLauncherImportService::collisionPreservesExistingStubs_data() {
  QTest::addColumn<QByteArray>("stubBytes");
  QTest::addColumn<bool>("extraBlockers");
  QTest::newRow("source absent") << QByteArrayLiteral(R"({"target":"/manual/game"})") << false;
  QTest::newRow("source empty") << QByteArrayLiteral(R"({"target":"/manual/game","source":""})")
                                << false;
  QTest::newRow("foreign launcher")
      << QByteArrayLiteral(R"({"target":"org.example.Game","source":"flatpak"})") << false;
  QTest::newRow("source substring")
      << QByteArrayLiteral(R"({"target":"/manual/game","source":"steam-other"})") << false;
  QTest::newRow("source with newline")
      << QByteArrayLiteral(R"({"target":"/manual/game","source":"steam\n"})") << false;
  QTest::newRow("missing target") << QByteArrayLiteral(R"({"source":"steam"})") << false;
  QTest::newRow("malformed JSON") << QByteArrayLiteral("{invalid") << true;
}

void TestLauncherImportService::collisionPreservesExistingStubs() {
  QFETCH(QByteArray, stubBytes);
  QFETCH(bool, extraBlockers);
  QVERIFY(m_dir.isValid());
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString frontDir = artworkDir + QStringLiteral("/front");
  QVERIFY(QDir().mkpath(stubDir));
  QVERIFY(QDir().mkpath(frontDir));

  const QString originalStub = stubDir + QStringLiteral("/Same Name.kartlink");
  const QString originalCover = frontDir + QStringLiteral("/Same Name.jpg");
  const QByteArray originalCoverBytes = QByteArrayLiteral("existing-cover");
  const QByteArray launcherCoverBytes = QByteArrayLiteral("launcher-cover");
  GameEntry game = entry(QStringLiteral("Same/Name"), QStringLiteral("steam://rungameid/7"));
  game.coverPath = stubDir + QStringLiteral("/launcher-cover.jpg");
  game.coverUrl = QStringLiteral("https://example.com/cover.jpg");
  const auto stage = [](const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
  };
  QVERIFY(stage(originalStub, stubBytes));
  QVERIFY(stage(originalCover, originalCoverBytes));
  QVERIFY(stage(game.coverPath, launcherCoverBytes));

  int suffix = 2;
  const QString directoryBlocker = stubDir + QStringLiteral("/Same Name (2).kartlink");
  const QString linkBlocker = stubDir + QStringLiteral("/Same Name (3).kartlink");
  const QString missingTarget = stubDir + QStringLiteral("/missing.kartlink");
  if (extraBlockers) {
    QVERIFY(QDir().mkdir(directoryBlocker));
    ++suffix;
#ifdef Q_OS_UNIX
    QVERIFY(QFile::link(missingTarget, linkBlocker));
    ++suffix;
#endif
  }
  const QString importedBase = QStringLiteral("Same Name (%1)").arg(suffix);
  const QString importedStub =
      stubDir + QLatin1Char('/') + importedBase + QStringLiteral(".kartlink");
  const QString importedCover = frontDir + QLatin1Char('/') + importedBase + QStringLiteral(".jpg");
  const QString source = QStringLiteral("steam");

  const auto first = LauncherImportService::syncEntries({game}, source, stubDir, artworkDir);
  QVERIFY(first.errors.isEmpty());
  QCOMPARE(first.written, 1);
  QCOMPARE(first.removed, 0);
  QCOMPARE(first.artworkCopied, 1);
  QCOMPARE(first.syncedStubs.size(), 1);
  QCOMPARE(first.syncedStubs.front().pendingCoverUrl, game.coverUrl);
  const auto parsed = KartLink::read(importedStub);
  QVERIFY(!parsed.isError());
  QCOMPARE(parsed.value().source, source);
  QCOMPARE(parsed.value().target, game.target);

  const auto second = LauncherImportService::syncEntries({game}, source, stubDir, artworkDir);
  QVERIFY(second.errors.isEmpty());
  QCOMPARE(second.written, 0);
  QCOMPARE(second.unchanged, 1);
  QCOMPARE(second.removed, 0);
  QCOMPARE(second.artworkCopied, 0);
  QCOMPARE(second.syncedStubs.size(), 1);
  QVERIFY(second.syncedStubs.front().pendingCoverUrl.isEmpty());

  QFile stub(originalStub);
  QVERIFY(stub.open(QIODevice::ReadOnly));
  QCOMPARE(stub.readAll(), stubBytes);
  QFile oldCover(originalCover);
  QVERIFY(oldCover.open(QIODevice::ReadOnly));
  QCOMPARE(oldCover.readAll(), originalCoverBytes);
  QFile newCover(importedCover);
  QVERIFY(newCover.open(QIODevice::ReadOnly));
  QCOMPARE(newCover.readAll(), launcherCoverBytes);
  if (extraBlockers) {
    QVERIFY(QFileInfo(directoryBlocker).isDir());
#ifdef Q_OS_UNIX
    QVERIFY(QFileInfo(linkBlocker).isSymLink());
    QVERIFY(!QFileInfo::exists(missingTarget));
#endif
  }
}

void TestLauncherImportService::lutrisSyncKeepsSameSlugInstallsSeparate() {
  checkLutrisSync(false);
}

void TestLauncherImportService::lutrisSyncPreservesSlugOrder() {
  checkLutrisSync(true);
}

void TestLauncherImportService::checkLutrisSync(bool migrate) {
  QTemporaryDir home;
  QVERIFY(home.isValid());
  const QString dataDir = home.filePath(QStringLiteral(".local/share/lutris"));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/coverart")));
  {
    const QString connection = QStringLiteral("lutris_same_slug");
    const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(connection); });
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    db.setDatabaseName(dataDir + QStringLiteral("/pga.db"));
    QVERIFY2(db.open(), qPrintable(db.lastError().text()));
    QSqlQuery query(db);
    QVERIFY2(query.exec(QStringLiteral("CREATE TABLE games (id INTEGER PRIMARY KEY, name TEXT, "
                                       "slug TEXT, runner TEXT, installed INTEGER)")),
             qPrintable(query.lastError().text()));
    QVERIFY2(
        query.exec(QStringLiteral("INSERT INTO games VALUES "
                                  "(4, 'Celeste', 'celeste', 'wine', 1),"
                                  "(42, 'Celeste', '%1', 'linux', 1),"
                                  "(43, 'Celeste', 'celeste', 'steam', 0)")
                       .arg(migrate ? QStringLiteral("alternate") : QStringLiteral("celeste"))),
        qPrintable(query.lastError().text()));
  }
  QCOMPARE(QDir(LutrisLibrary::defaultDataDir(home.path())).canonicalPath(),
           QDir(dataDir).canonicalPath());
  const auto makeCover = [&](const QString &slug) {
    QFile cover(dataDir + QStringLiteral("/coverart/") + slug + QStringLiteral(".jpg"));
    QVERIFY(cover.open(QIODevice::WriteOnly));
    QCOMPARE(cover.write(slug.toUtf8()), slug.size());
  };
  makeCover(QStringLiteral("celeste"));

  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  if (migrate) {
    // The old first game has been removed. ID order is the reverse of slug
    // order, and both survivors must keep their numbered paths and covers.
    makeCover(QStringLiteral("alternate"));
    const auto gone = entry(QStringLiteral("Celeste"), QStringLiteral("lutris:rungame/aa-gone"));
    auto wine = entry(QStringLiteral("Celeste"), QStringLiteral("lutris:rungame/celeste"));
    auto native = entry(QStringLiteral("Celeste"), QStringLiteral("lutris:rungame/alternate"));
    wine.coverPath = dataDir + QStringLiteral("/coverart/celeste.jpg");
    native.coverPath = dataDir + QStringLiteral("/coverart/alternate.jpg");
    const auto old = LauncherImportService::syncEntries(
        {wine, native, gone}, QStringLiteral("lutris"), stubDir, artworkDir);
    QCOMPARE(old.written, 3);
    QCOMPARE(old.artworkCopied, 2);
  }
  const auto sync = [&] {
    return LauncherImportService::syncSource(QStringLiteral("lutris"), stubDir, artworkDir,
                                             LauncherImportService::ImportScope::Installed, {},
                                             home.path());
  };
  const auto first = sync();
  QVERIFY(first.errors.isEmpty());
  QCOMPARE(first.written, 2);
  QCOMPARE(first.removed, migrate ? 1 : 0);
  QCOMPARE(first.artworkCopied, migrate ? 0 : 2);
  const auto checkStub = [&](const QString &base, const QString &target, const QByteArray &art) {
    const auto stub =
        KartLink::read(stubDir + QLatin1Char('/') + base + QStringLiteral(".kartlink"));
    QVERIFY(!stub.isError());
    QCOMPARE(stub.value().target, target);
    QFile cover(artworkDir + QStringLiteral("/front/") + base + QStringLiteral(".jpg"));
    QVERIFY(cover.open(QIODevice::ReadOnly));
    QCOMPARE(cover.readAll(), art);
  };
  const auto checkStubs = [&] {
    checkStub(migrate ? QStringLiteral("Celeste (3)") : QStringLiteral("Celeste"),
              QStringLiteral("lutris:rungameid/4"), "celeste");
    checkStub(QStringLiteral("Celeste (2)"), QStringLiteral("lutris:rungameid/42"),
              migrate ? "alternate" : "celeste");
  };
  checkStubs();

  const auto again = sync();
  QVERIFY(again.errors.isEmpty());
  QCOMPARE(again.unchanged, 2);
  QVERIFY(!again.changed());
  QCOMPARE(again.artworkCopied, 0);
  checkStubs();
}

void TestLauncherImportService::artworkFillMissingNeverOverwrites() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  // Launcher-side artwork files to copy.
  const QString sourceArt = m_dir.filePath(QStringLiteral("srcart"));
  QDir().mkpath(sourceArt);
  const auto stage = [](const QString &path, const QByteArray &content) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(content);
  };
  stage(sourceArt + QStringLiteral("/cover.jpg"), QByteArrayLiteral("launcher-cover"));
  stage(sourceArt + QStringLiteral("/logo.png"), QByteArrayLiteral("launcher-logo"));

  GameEntry game = entry(QStringLiteral("Covered"), QStringLiteral("steam://rungameid/7"));
  game.coverPath = sourceArt + QStringLiteral("/cover.jpg");
  game.logoPath = sourceArt + QStringLiteral("/logo.png");

  // Pre-existing scraped cover (different extension on purpose — any raster
  // file with the basename claims the slot).
  QDir().mkpath(artworkDir + QStringLiteral("/front"));
  stage(artworkDir + QStringLiteral("/front/Covered.png"), QByteArrayLiteral("scraped-cover"));

  const SyncResult result =
      LauncherImportService::syncEntries({game}, QStringLiteral("steam"), stubDir, artworkDir);
  // Only the logo slot was empty.
  QCOMPARE(result.artworkCopied, 1);
  QVERIFY(QFileInfo::exists(artworkDir + QStringLiteral("/logo/Covered.png")));
  QVERIFY(!QFileInfo::exists(artworkDir + QStringLiteral("/front/Covered.jpg")));
  QFile scraped(artworkDir + QStringLiteral("/front/Covered.png"));
  QVERIFY(scraped.open(QIODevice::ReadOnly));
  QCOMPARE(scraped.readAll(), QByteArrayLiteral("scraped-cover"));

  // A second sync copies nothing further.
  const SyncResult second =
      LauncherImportService::syncEntries({game}, QStringLiteral("steam"), stubDir, artworkDir);
  QCOMPARE(second.artworkCopied, 0);
}

void TestLauncherImportService::makeCollectionConfigShape() {
  const CollectionConfig steam =
      LauncherImportService::makeCollectionConfig(QStringLiteral("steam"));
  QCOMPARE(steam.name, QStringLiteral("Steam"));
  QCOMPARE(steam.importSource, QStringLiteral("steam"));
  // Steam collections pin the store scraper so a scrape resolves exact
  // appids instead of name-matching (Kartend-ksjx0).
  QCOMPARE(steam.scraperOverrides.scraperProviderId, QStringLiteral("steam"));
  QCOMPARE(steam.extensions, QStringList{QStringLiteral("kartlink")});
  QCOMPARE(steam.launcher.launcherPath, QStringLiteral("xdg-open"));
  QCOMPARE(steam.launcher.launchParameters, QStringLiteral("%1"));
  QVERIFY(steam.mediaDirectory.endsWith(QStringLiteral("launcher-imports/steam/games")));
  QVERIFY(steam.artworkDirectory.endsWith(QStringLiteral("launcher-imports/steam/artwork")));

  const CollectionConfig flatpak =
      LauncherImportService::makeCollectionConfig(QStringLiteral("flatpak"));
  QCOMPARE(flatpak.launcher.launcherPath, QStringLiteral("flatpak"));
  QCOMPARE(flatpak.launcher.launchParameters, QStringLiteral("run %1"));
  QCOMPARE(flatpak.importSource, QStringLiteral("flatpak"));

  // Kartend-4cff2 sources. Each template has to agree with the target shape
  // its reader produces, which is the one thing a wrong entry here would break
  // silently — the import would look perfect and nothing would launch.
  const CollectionConfig heroic =
      LauncherImportService::makeCollectionConfig(QStringLiteral("heroic"));
  QCOMPARE(heroic.name, QStringLiteral("Heroic"));
  QCOMPARE(heroic.launcher.launcherPath, QStringLiteral("xdg-open")); // heroic:// URI
  QCOMPARE(heroic.launcher.launchParameters, QStringLiteral("%1"));

  const CollectionConfig itch = LauncherImportService::makeCollectionConfig(QStringLiteral("itch"));
  QCOMPARE(itch.name, QStringLiteral("itch.io"));
  QCOMPARE(itch.launcher.launcherPath, QStringLiteral("xdg-open")); // itch:// URI

  const CollectionConfig bottles =
      LauncherImportService::makeCollectionConfig(QStringLiteral("bottles"));
  QCOMPARE(bottles.launcher.launcherPath, QStringLiteral("bottles-cli"));
  // The bottle itself rides on each stub's args; the template places only the
  // program name.
  QCOMPARE(bottles.launcher.launchParameters, QStringLiteral("run -p %1"));

  const CollectionConfig xdg = LauncherImportService::makeCollectionConfig(QStringLiteral("xdg"));
  QCOMPARE(xdg.launcher.launcherPath, QStringLiteral("gio"));
  QCOMPARE(xdg.launcher.launchParameters, QStringLiteral("launch %1"));
  QVERIFY(xdg.mediaDirectory.endsWith(QStringLiteral("launcher-imports/xdg/games")));
}

// Kartend-0tddh: SVG-only applications are the norm now, and an SVG cannot be
// copied into the artwork tree as-is — the artwork lookup is raster-only. The
// importer renders it instead, and the file it writes is a real PNG under a
// .png name (a name that lied about its content is the Kartend-aiws7 defect).
void TestLauncherImportService::scalableIconIsRasterizedIntoArtwork() {
  if (!QImageReader::supportedImageFormats().contains("svg")) {
    QSKIP("Qt has no SVG reader here (qsvg imageformats plugin absent) — the "
          "importer degrades to no cover by design, so there is nothing to assert");
  }
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  const QString svgPath = m_dir.filePath(QStringLiteral("icon.svg"));
  QFile svg(svgPath);
  QVERIFY(svg.open(QIODevice::WriteOnly));
  svg.write("<svg xmlns='http://www.w3.org/2000/svg' width='64' height='64'>"
            "<rect width='64' height='64' fill='#3366cc'/></svg>");
  svg.close();

  GameEntry game = entry(QStringLiteral("Vector Game"), QStringLiteral("/x/vector.desktop"));
  game.coverPath = svgPath;
  const auto result =
      LauncherImportService::syncEntries({game}, QStringLiteral("xdg"), stubDir, artworkDir);
  QCOMPARE(result.written, 1);
  QCOMPARE(result.artworkCopied, 1);

  // Written as .png regardless of the source suffix…
  const QString cover = artworkDir + QStringLiteral("/front/Vector Game.png");
  QVERIFY(QFileInfo::exists(cover));
  // …and it is genuinely a PNG that loads, not an SVG wearing the extension.
  QImage loaded(cover);
  QVERIFY(!loaded.isNull());
  QCOMPARE(QImageReader(cover).format(), QByteArray("png"));
  // Rendered from the vector rather than upscaled from its 64px intrinsic
  // size, so the cover is usable on a 4K grid.
  QVERIFY(loaded.width() > 64);
}

// Kartend-g1g30: the sync stays OFFLINE — it never fetches a remote cover, it
// only decides which ones are worth fetching. Getting that decision here (not
// in the controller) keeps the fill-missing rule in one place, so a scraped or
// hand-placed cover is never downloaded over.
void TestLauncherImportService::remoteCoverIsPendingOnlyWhenTheSlotIsEmpty() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);

  GameEntry remote = entry(QStringLiteral("Remote Art"), QStringLiteral("itch://caves/a/launch"));
  remote.coverUrl = QStringLiteral("https://img.itch.zone/abc/original/cover.png");
  GameEntry local = entry(QStringLiteral("Local Art"), QStringLiteral("itch://caves/b/launch"));
  local.coverUrl = QStringLiteral("https://img.itch.zone/def/original/cover.png");

  // Pre-place a cover for the second one, as a scrape or the user would.
  QVERIFY(QDir().mkpath(artworkDir + QStringLiteral("/front")));
  QFile existing(artworkDir + QStringLiteral("/front/Local Art.jpg"));
  QVERIFY(existing.open(QIODevice::WriteOnly));
  existing.write("x");
  existing.close();

  const auto result = LauncherImportService::syncEntries({remote, local}, QStringLiteral("itch"),
                                                         stubDir, artworkDir);
  QCOMPARE(result.syncedStubs.size(), 2);
  // Nothing was fetched — this call does no network at all.
  QCOMPARE(result.artworkCopied, 0);

  QString pendingFor;
  QString coveredFor;
  for (const SyncedStub &stub : result.syncedStubs) {
    const QString base = QFileInfo(stub.path).completeBaseName();
    if (!stub.pendingCoverUrl.isEmpty()) {
      pendingFor = base;
    } else {
      coveredFor = base;
    }
  }
  QCOMPARE(pendingFor, QStringLiteral("Remote Art"));
  QCOMPARE(coveredFor, QStringLiteral("Local Art"));

  // A source with no remote covers leaves every stub unflagged, so the
  // controller's pass is a no-op for Steam/Flatpak/Lutris/Bottles/XDG.
  QString otherStubs;
  QString otherArtwork;
  freshDirs(otherStubs, otherArtwork);
  const auto steam = LauncherImportService::syncEntries(
      {entry(QStringLiteral("Portal"), QStringLiteral("steam://rungameid/400"))},
      QStringLiteral("steam"), otherStubs, otherArtwork);
  QCOMPARE(steam.syncedStubs.size(), 1);
  QVERIFY(steam.syncedStubs.at(0).pendingCoverUrl.isEmpty());
}

// Kartend-ilkne: ES-DE yields one collection PER SYSTEM, so the pieces that
// were "one per source" have to become "one per slice". The stub directory is
// the one that bites hardest: a sync deletes the stubs whose source matches,
// so sharing a folder between systems would make each system's sync delete the
// others' games.
void TestLauncherImportService::multiCollectionSourceKeepsSlicesApart() {
  const CollectionConfig nes = LauncherImportService::makeCollectionConfig(
      QStringLiteral("esde"), LauncherImportService::ImportScope::Installed, QStringLiteral("nes"));
  const CollectionConfig snes = LauncherImportService::makeCollectionConfig(
      QStringLiteral("esde"), LauncherImportService::ImportScope::Installed,
      QStringLiteral("snes"));
  QCOMPARE(nes.importSource, QStringLiteral("esde"));
  QCOMPARE(nes.importSourceKey, QStringLiteral("nes"));
  QCOMPARE(nes.name, QStringLiteral("ES-DE: nes"));
  QCOMPARE(snes.importSourceKey, QStringLiteral("snes"));

  // Distinct managed folders — the whole point.
  QVERIFY(nes.mediaDirectory != snes.mediaDirectory);
  QVERIFY(nes.mediaDirectory.endsWith(QStringLiteral("launcher-imports/esde/_nes/games")));
  QVERIFY(snes.artworkDirectory.endsWith(QStringLiteral("launcher-imports/esde/_snes/artwork")));

  // No launcher is guessed: ES-DE's emulator command lives in files only ES-DE
  // can read, so a fabricated one would silently fail to launch.
  QVERIFY(nes.launcher.launcherPath.isEmpty());

  // A key comes from the user's ROM tree, so it must not be able to climb out
  // of the managed root. The property that matters is CONTAINMENT after
  // normalisation, not the absence of dots: the sanitizer strips path
  // separators, so "../../etc" becomes one oddly-named directory that cannot
  // traverse anywhere. cleanPath is what would collapse a real climb.
  const QString root =
      QDir::cleanPath(LauncherImportService::defaultBaseDir(QStringLiteral("esde")));
  const QString escaping = QDir::cleanPath(
      LauncherImportService::defaultBaseDir(QStringLiteral("esde"), QStringLiteral("../../etc")));
  QVERIFY(escaping.startsWith(root + QLatin1Char('/')));
  QVERIFY(!escaping.contains(QStringLiteral("/../")));

  // An empty key is the single-collection case every other source uses, and
  // must keep the pre-Kartend-ilkne layout exactly.
  const CollectionConfig steam =
      LauncherImportService::makeCollectionConfig(QStringLiteral("steam"));
  QVERIFY(steam.importSourceKey.isEmpty());
  QVERIFY(steam.mediaDirectory.endsWith(QStringLiteral("launcher-imports/steam/games")));

  // Sources that are one collection report no slices — "no slices" means "I am
  // one collection", not "I have nothing".
  QVERIFY(LauncherImportService::sourceSlices(QStringLiteral("steam")).isEmpty());
  QVERIFY(LauncherImportService::sourceSlices(QStringLiteral("xdg")).isEmpty());
}

void TestLauncherImportService::syncCarriesLaunchArgsOntoStubs() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  GameEntry game = entry(QStringLiteral("The Game"), QStringLiteral("The Game"));
  game.launchArgs = {QStringLiteral("-b"), QStringLiteral("My Bottle"), QStringLiteral("--")};

  const auto result =
      LauncherImportService::syncEntries({game}, QStringLiteral("bottles"), stubDir, artworkDir);
  QCOMPARE(result.written, 1);
  const auto stub = KartLink::read(stubDir + QStringLiteral("/The Game.kartlink"));
  QVERIFY(!stub.isError());
  QCOMPARE(stub.value().args, game.launchArgs);

  // A re-sync compares the parsed stub against what it would write, so the
  // args have to take part in that comparison — otherwise a bottle rename
  // would leave every stub pointing at the old one forever.
  const auto again =
      LauncherImportService::syncEntries({game}, QStringLiteral("bottles"), stubDir, artworkDir);
  QCOMPARE(again.written, 0);
  QCOMPARE(again.unchanged, 1);

  game.launchArgs = {QStringLiteral("-b"), QStringLiteral("Renamed Bottle"), QStringLiteral("--")};
  const auto renamed =
      LauncherImportService::syncEntries({game}, QStringLiteral("bottles"), stubDir, artworkDir);
  QCOMPARE(renamed.written, 1);
}

void TestLauncherImportService::bottlesSyncKeepsSameNamedBottlesApart() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString dataHome = QFileInfo(stubDir).absolutePath() + QStringLiteral("/share");
  const QString bottlesRoot = dataHome + QStringLiteral("/bottles/bottles");
  // Bottles keeps a second bottle with an existing name in its own directory:
  // same bottle name, same program name, a different program behind it.
  stageBottle(bottlesRoot, QStringLiteral("Gaming"), QStringLiteral("Gaming"),
              {{QStringLiteral("Game"), QStringLiteral("first.exe")}});
  stageBottle(bottlesRoot, QStringLiteral("Gaming-2"), QStringLiteral("Gaming"),
              {{QStringLiteral("Game"), QStringLiteral("second.exe")}});
  const auto restoreDataHome = useBottlesDataHome(dataHome);
  const QStringList expectedNames = {QStringLiteral("Game (Gaming, Gaming).kartlink"),
                                     QStringLiteral("Game (Gaming, Gaming-2).kartlink")};
  const QStringList bottleArgs = {QStringLiteral("-b"), QStringLiteral("Gaming"),
                                  QStringLiteral("--")};

  const auto first =
      LauncherImportService::syncSource(QStringLiteral("bottles"), stubDir, artworkDir);
  QVERIFY2(first.errors.isEmpty(), qPrintable(first.errors.join(QLatin1Char('\n'))));
  QCOMPARE(first.written, 2);
  QCOMPARE(first.removed, 0);
  const auto stubs = readStubs(stubDir);
  QCOMPARE(stubs.keys(), expectedNames);
  QCOMPARE(stubs.value(expectedNames.at(0)).title, QStringLiteral("Game (Gaming, Gaming)"));
  QCOMPARE(stubs.value(expectedNames.at(1)).title, QStringLiteral("Game (Gaming, Gaming-2)"));
  for (const KartLink::LinkData &stub : std::as_const(stubs)) {
    QCOMPARE(stub.source, QStringLiteral("bottles"));
    QCOMPARE(stub.target, QStringLiteral("Game"));
    // The launch-time bottle selector is unchanged: both still pass the name.
    QCOMPARE(stub.args, bottleArgs);
  }

  // A repeat import keeps both, untouched: no duplicate, no removal, no merge.
  const auto again =
      LauncherImportService::syncSource(QStringLiteral("bottles"), stubDir, artworkDir);
  QVERIFY2(again.errors.isEmpty(), qPrintable(again.errors.join(QLatin1Char('\n'))));
  QCOMPARE(again.written, 0);
  QCOMPARE(again.unchanged, 2);
  QCOMPARE(again.removed, 0);
  QCOMPARE(readStubs(stubDir).keys(), expectedNames);
  QCOMPARE(QDir(stubDir).entryList(QDir::Files | QDir::NoDotAndDotDot).size(), 2);
}

void TestLauncherImportService::bottlesSyncKeepsUniqueNameTitlesAndArgs() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString dataHome = QFileInfo(stubDir).absolutePath() + QStringLiteral("/share");
  const QString bottlesRoot = dataHome + QStringLiteral("/bottles/bottles");
  // One bottle, several programs: bare program names, as before.
  stageBottle(bottlesRoot, QStringLiteral("Gaming"), QStringLiteral("Gaming"),
              {{QStringLiteral("Game"), QStringLiteral("game.exe")},
               {QStringLiteral("Tool"), QStringLiteral("tool.exe")}});
  const auto restoreDataHome = useBottlesDataHome(dataHome);
  const QStringList gamingArgs = {QStringLiteral("-b"), QStringLiteral("Gaming"),
                                  QStringLiteral("--")};

  const auto single =
      LauncherImportService::syncSource(QStringLiteral("bottles"), stubDir, artworkDir);
  QVERIFY(single.errors.isEmpty());
  auto stubs = readStubs(stubDir);
  QCOMPARE(stubs.keys(),
           QStringList({QStringLiteral("Game.kartlink"), QStringLiteral("Tool.kartlink")}));
  QCOMPARE(stubs.value(QStringLiteral("Game.kartlink")).title, QStringLiteral("Game"));
  QCOMPARE(stubs.value(QStringLiteral("Game.kartlink")).args, gamingArgs);
  QCOMPARE(stubs.value(QStringLiteral("Tool.kartlink")).title, QStringLiteral("Tool"));
  QCOMPARE(stubs.value(QStringLiteral("Tool.kartlink")).target, QStringLiteral("Tool"));

  // Differently named bottles: 'Program (Bottle)', directory names unseen even
  // where one differs from its bottle's name.
  stageBottle(bottlesRoot, QStringLiteral("Testing-dir"), QStringLiteral("Testing"),
              {{QStringLiteral("Game"), QStringLiteral("game.exe")}});
  const auto several =
      LauncherImportService::syncSource(QStringLiteral("bottles"), stubDir, artworkDir);
  QVERIFY(several.errors.isEmpty());
  stubs = readStubs(stubDir);
  QCOMPARE(stubs.keys(), QStringList({QStringLiteral("Game (Gaming).kartlink"),
                                      QStringLiteral("Game (Testing).kartlink"),
                                      QStringLiteral("Tool (Gaming).kartlink")}));
  QCOMPARE(stubs.value(QStringLiteral("Game (Gaming).kartlink")).title,
           QStringLiteral("Game (Gaming)"));
  QCOMPARE(stubs.value(QStringLiteral("Game (Gaming).kartlink")).args, gamingArgs);
  QCOMPARE(stubs.value(QStringLiteral("Game (Testing).kartlink")).title,
           QStringLiteral("Game (Testing)"));
  QCOMPARE(stubs.value(QStringLiteral("Game (Testing).kartlink")).target, QStringLiteral("Game"));
  QCOMPARE(stubs.value(QStringLiteral("Game (Testing).kartlink")).args,
           QStringList({QStringLiteral("-b"), QStringLiteral("Testing"), QStringLiteral("--")}));
  QCOMPARE(stubs.value(QStringLiteral("Tool (Gaming).kartlink")).args, gamingArgs);
}

void TestLauncherImportService::bottlesSyncRecordsEachBottleFolder() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString dataHome = QFileInfo(stubDir).absolutePath() + QStringLiteral("/share");
  const QString bottlesRoot = dataHome + QStringLiteral("/bottles/bottles");
  stageBottle(bottlesRoot, QStringLiteral("Gaming"), QStringLiteral("Gaming"),
              {{QStringLiteral("Game"), QStringLiteral("first.exe")}});
  stageBottle(bottlesRoot, QStringLiteral("Gaming-2"), QStringLiteral("Gaming"),
              {{QStringLiteral("Game"), QStringLiteral("second.exe")}});
  stageBottle(bottlesRoot, QStringLiteral("Other-dir"), QStringLiteral("Other"),
              {{QStringLiteral("Game"), QStringLiteral("other.exe")}});
  const auto restoreDataHome = useBottlesDataHome(dataHome);
  const QString bottles = QStringLiteral("bottles");
  const QMap<QString, QString> expectedFolders = {
      {QStringLiteral("Game (Gaming, Gaming).kartlink"), QStringLiteral("/Gaming")},
      {QStringLiteral("Game (Gaming, Gaming-2).kartlink"), QStringLiteral("/Gaming-2")},
      {QStringLiteral("Game (Other).kartlink"), QStringLiteral("/Other-dir")},
  };

  const auto first = LauncherImportService::syncSource(bottles, stubDir, artworkDir);
  QVERIFY2(first.errors.isEmpty(), qPrintable(first.errors.join(QLatin1Char('\n'))));
  QCOMPARE(first.written, 3);
  const auto stubs = readStubs(stubDir);
  QCOMPARE(stubs.keys(), expectedFolders.keys());
  for (auto it = stubs.constBegin(); it != stubs.constEnd(); ++it) {
    const QString folder =
        QFileInfo(bottlesRoot + expectedFolders.value(it.key())).canonicalFilePath();
    QVERIFY(!folder.isEmpty());
    QCOMPARE(it->bottleDirectory, folder);
    // Recorded beside the launch arguments, never among them.
    QVERIFY(!it->args.contains(folder));
  }

  // Shortcuts written before the folder was recorded: the next import adds it
  // under the same file names, and the one after leaves them alone.
  for (auto it = stubs.constBegin(); it != stubs.constEnd(); ++it) {
    KartLink::LinkData older = *it;
    older.bottleDirectory.clear();
    QVERIFY(KartLink::write(stubDir + QLatin1Char('/') + it.key(), older));
  }
  const auto upgraded = LauncherImportService::syncSource(bottles, stubDir, artworkDir);
  QVERIFY2(upgraded.errors.isEmpty(), qPrintable(upgraded.errors.join(QLatin1Char('\n'))));
  QCOMPARE(upgraded.written, 3);
  QCOMPARE(upgraded.unchanged, 0);
  QCOMPARE(upgraded.removed, 0);
  QVERIFY(readStubs(stubDir) == stubs);
  const auto again = LauncherImportService::syncSource(bottles, stubDir, artworkDir);
  QCOMPARE(again.written, 0);
  QCOMPARE(again.unchanged, 3);
  QCOMPARE(again.removed, 0);
  QVERIFY(readStubs(stubDir) == stubs);

  // Another source's shortcut gains no such key.
  freshDirs(stubDir, artworkDir);
  const auto steam = LauncherImportService::syncEntries(
      {entry(QStringLiteral("Portal"), QStringLiteral("steam://rungameid/400"))},
      QStringLiteral("steam"), stubDir, artworkDir);
  QCOMPARE(steam.written, 1);
  QFile raw(stubDir + QStringLiteral("/Portal.kartlink"));
  QVERIFY(raw.open(QIODevice::ReadOnly));
  const QByteArray content = raw.readAll();
  QVERIFY(content.contains("rungameid/400"));
  QVERIFY2(!content.contains("bottleDirectory"), content.constData());
}

void TestLauncherImportService::bottlesSyncHandlesPaddedAndBlankProgramNames() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString dataHome = QFileInfo(stubDir).absolutePath() + QStringLiteral("/share");
  // PyYAML quotes a name with surrounding whitespace, and the reader keeps it.
  stageBottle(dataHome + QStringLiteral("/bottles/bottles"), QStringLiteral("Gaming"),
              QStringLiteral("Gaming"),
              {{QStringLiteral("'Game '"), QStringLiteral("game.exe")},
               {QStringLiteral("'  '"), QStringLiteral("blank.exe")}});
  const auto restoreDataHome = useBottlesDataHome(dataHome);
  const QString bottles = QStringLiteral("bottles");

  const auto first = LauncherImportService::syncSource(bottles, stubDir, artworkDir);
  QCOMPARE(first.written, 1);
  QCOMPARE(first.errors.size(), 1);
  const auto again = LauncherImportService::syncSource(bottles, stubDir, artworkDir);
  QCOMPARE(again.unchanged, 1);
  QVERIFY(!again.changed());
  QCOMPARE(QDir(stubDir).entryList(QDir::Files), QStringList{QStringLiteral("Game.kartlink")});
  const auto stub = readStubs(stubDir).value(QStringLiteral("Game.kartlink"));
  QCOMPARE(stub.target, QStringLiteral("Game"));
  // Only the target is normalised; the title stays as Bottles has it.
  QCOMPARE(stub.title, QStringLiteral("Game "));
}

#ifndef Q_OS_WIN
void TestLauncherImportService::bottlesSyncLabelsLinkedSameNamedBottles() {
  QString stubDir;
  QString artworkDir;
  freshDirs(stubDir, artworkDir);
  const QString caseDir = QFileInfo(stubDir).absolutePath();
  const QString dataHome = caseDir + QStringLiteral("/share");
  const QString bottlesRoot = dataHome + QStringLiteral("/bottles/bottles");
  stageBottle(bottlesRoot, QStringLiteral("Gaming"), QStringLiteral("Gaming"),
              {{QStringLiteral("Game"), QStringLiteral("first.exe")},
               {QStringLiteral("Tool"), QStringLiteral("tool.exe")}});
  stageBottle(bottlesRoot, QStringLiteral("Gaming-2"), QStringLiteral("Gaming"),
              {{QStringLiteral("Game"), QStringLiteral("second.exe")}});
  stageBottle(bottlesRoot, QStringLiteral("Other"), QStringLiteral("Other"),
              {{QStringLiteral("Game"), QStringLiteral("other.exe")}});
  // An alias of one bottle's directory is still that one bottle.
  QVERIFY(QFile::link(bottlesRoot + QStringLiteral("/Gaming"),
                      bottlesRoot + QStringLiteral("/A alias")));
  // Two more same-named bottles moved to other disks and linked back: their
  // real directories share a base name, so only the full path tells them apart.
  stageBottle(caseDir + QStringLiteral("/disk1"), QStringLiteral("Moved"), QStringLiteral("Moved"),
              {{QStringLiteral("Game"), QStringLiteral("one.exe")}});
  stageBottle(caseDir + QStringLiteral("/disk2"), QStringLiteral("Moved"), QStringLiteral("Moved"),
              {{QStringLiteral("Game"), QStringLiteral("two.exe")}});
  QVERIFY(QFile::link(caseDir + QStringLiteral("/disk1/Moved"),
                      bottlesRoot + QStringLiteral("/Moved")));
  QVERIFY(QFile::link(caseDir + QStringLiteral("/disk2/Moved"),
                      bottlesRoot + QStringLiteral("/Moved-2")));
  const QString disk1 = QFileInfo(caseDir + QStringLiteral("/disk1/Moved")).canonicalFilePath();
  const QString disk2 = QFileInfo(caseDir + QStringLiteral("/disk2/Moved")).canonicalFilePath();
  QVERIFY(!disk1.isEmpty() && !disk2.isEmpty());
  const auto restoreDataHome = useBottlesDataHome(dataHome);

  QStringList expectedTitles = {QStringLiteral("Game (Gaming, Gaming)"),
                                QStringLiteral("Game (Gaming, Gaming-2)"),
                                QStringLiteral("Game (Moved, %1)").arg(disk1),
                                QStringLiteral("Game (Moved, %1)").arg(disk2),
                                QStringLiteral("Game (Other)"),
                                QStringLiteral("Tool (Gaming, Gaming)")};
  expectedTitles.sort();
  const auto titlesOf = [](const QMap<QString, KartLink::LinkData> &stubs) {
    QStringList titles;
    for (const KartLink::LinkData &stub : stubs) {
      titles.append(stub.title);
    }
    titles.sort();
    return titles;
  };

  const auto first =
      LauncherImportService::syncSource(QStringLiteral("bottles"), stubDir, artworkDir);
  QVERIFY2(first.errors.isEmpty(), qPrintable(first.errors.join(QLatin1Char('\n'))));
  QCOMPARE(first.written, 6);
  const auto stubs = readStubs(stubDir);
  QCOMPARE(titlesOf(stubs), expectedTitles);
  for (const KartLink::LinkData &stub : stubs) {
    // Same-named bottles still pass the same name at launch (unchanged here).
    QString bottle = QStringLiteral("Gaming");
    if (stub.title == QStringLiteral("Game (Other)")) {
      bottle = QStringLiteral("Other");
    } else if (stub.title.startsWith(QStringLiteral("Game (Moved, "))) {
      bottle = QStringLiteral("Moved");
    }
    QCOMPARE(stub.target, stub.title.section(QLatin1Char(' '), 0, 0));
    QCOMPARE(stub.args, QStringList({QStringLiteral("-b"), bottle, QStringLiteral("--")}));
  }

  const auto again =
      LauncherImportService::syncSource(QStringLiteral("bottles"), stubDir, artworkDir);
  QVERIFY2(again.errors.isEmpty(), qPrintable(again.errors.join(QLatin1Char('\n'))));
  QCOMPARE(again.written, 0);
  QCOMPARE(again.unchanged, 6);
  QCOMPARE(again.removed, 0);
  QCOMPARE(readStubs(stubDir).keys(), stubs.keys());
}
#endif

void TestLauncherImportService::importScopeRoundTrips() {
  using LauncherImportService::ImportScope;
  for (const ImportScope scope :
       {ImportScope::Installed, ImportScope::Owned, ImportScope::AllRecognized}) {
    QCOMPARE(LauncherImportService::scopeFromString(LauncherImportService::scopeToString(scope)),
             scope);
  }
  // The persisted spelling is a file format — pin it so a rename can't
  // silently re-tier every existing collection on the next sync.
  QCOMPARE(LauncherImportService::scopeToString(ImportScope::Installed),
           QStringLiteral("installed"));
  QCOMPARE(LauncherImportService::scopeToString(ImportScope::Owned), QStringLiteral("owned"));
  QCOMPARE(LauncherImportService::scopeToString(ImportScope::AllRecognized),
           QStringLiteral("allRecognized"));
}

void TestLauncherImportService::importScopeUnknownNeverWidens() {
  using LauncherImportService::ImportScope;
  // Empty is what every collection imported before Kartend-el5st persists,
  // and a garbled value must not be treated as "wider" either: a sync at too
  // wide a tier silently adds games, and at too narrow a tier deletes them.
  QCOMPARE(LauncherImportService::scopeFromString(QString()), ImportScope::Installed);
  QCOMPARE(LauncherImportService::scopeFromString(QStringLiteral("   ")), ImportScope::Installed);
  QCOMPARE(LauncherImportService::scopeFromString(QStringLiteral("everything")),
           ImportScope::Installed);
  // Casing drift in a hand-edited INI still resolves to the intended tier.
  QCOMPARE(LauncherImportService::scopeFromString(QStringLiteral(" OWNED ")), ImportScope::Owned);
  QCOMPARE(LauncherImportService::scopeFromString(QStringLiteral("allrecognized")),
           ImportScope::AllRecognized);
}

void TestLauncherImportService::makeCollectionConfigRecordsScope() {
  // The scope has to land on the config, because the startup re-sync reads it
  // back from there; an unstamped collection would re-list at Installed and
  // prune every not-installed stub it holds.
  const CollectionConfig owned = LauncherImportService::makeCollectionConfig(
      QStringLiteral("steam"), LauncherImportService::ImportScope::Owned);
  QCOMPARE(owned.importScope, QStringLiteral("owned"));

  const CollectionConfig wide = LauncherImportService::makeCollectionConfig(
      QStringLiteral("steam"), LauncherImportService::ImportScope::AllRecognized);
  QCOMPARE(wide.importScope, QStringLiteral("allRecognized"));

  // Default argument keeps the pre-existing callers on the narrow tier.
  const CollectionConfig defaulted =
      LauncherImportService::makeCollectionConfig(QStringLiteral("steam"));
  QCOMPARE(defaulted.importScope, QStringLiteral("installed"));
}

// The store pass is a fire-and-forget network batch, so a sync has to be able
// to tell which games it never reached and resume just those.
void TestLauncherImportService::stubsMissingDescriptionSelectsUnenrichedOnly() {
  KartendTest::MigratedDb db;
  const QString dbPath = db.database().databaseName();
  const QString uuid = QStringLiteral("test-uuid-enrich");

  const QString enriched = QStringLiteral("/imports/steam/games/Enriched.kartlink");
  const QString blank = QStringLiteral("/imports/steam/games/Blank.kartlink");
  const QString whitespace = QStringLiteral("/imports/steam/games/Whitespace.kartlink");
  const QString absent = QStringLiteral("/imports/steam/games/NoRowYet.kartlink");

  QSqlDatabase handle = db.database();
  const auto writeRow = [&](const QString &path, const QString &description) {
    ItemMetadataStore::ItemMetadata row;
    row.collectionUuid = uuid;
    row.path = path;
    row.description = description;
    QVERIFY(!ItemMetadataStore::save(handle, row).isError());
  };
  writeRow(enriched, QStringLiteral("A real store description."));
  writeRow(blank, QString());
  // A description of only whitespace is as useless as none — the store pass
  // never landed for it either.
  writeRow(whitespace, QStringLiteral("   \n  "));

  const QList<SyncedStub> stubs = {
      {enriched, QStringLiteral("steam://rungameid/1"), QStringLiteral("Enriched")},
      {blank, QStringLiteral("steam://rungameid/2"), QStringLiteral("Blank")},
      {whitespace, QStringLiteral("steam://rungameid/3"), QStringLiteral("Whitespace")},
      // Never had a metadata row written at all.
      {absent, QStringLiteral("steam://rungameid/4"), QStringLiteral("NoRowYet")},
  };

  QStringList missing = LauncherImportService::stubsMissingDescription(dbPath, uuid, stubs);
  missing.sort();
  QStringList expected{blank, whitespace, absent};
  expected.sort();
  QCOMPARE(missing, expected);
  QVERIFY2(!missing.contains(enriched), "re-requested a page whose text was already stored");
}

void TestLauncherImportService::stubsMissingDescriptionFailsOpen() {
  const QList<SyncedStub> stubs = {{QStringLiteral("/imports/steam/games/A.kartlink"),
                                    QStringLiteral("steam://rungameid/1"), QStringLiteral("A")}};
  // Unusable inputs must return everything, not nothing: an extra request is
  // cheap, a permanently missing description is not.
  QCOMPARE(LauncherImportService::stubsMissingDescription(QString(), QStringLiteral("uuid"), stubs),
           QStringList{stubs.first().path});
  QCOMPARE(LauncherImportService::stubsMissingDescription(QStringLiteral("/nonexistent/x.db"),
                                                          QStringLiteral("uuid"), stubs),
           QStringList{stubs.first().path});
  QVERIFY(LauncherImportService::stubsMissingDescription(QStringLiteral("/tmp/x.db"),
                                                         QStringLiteral("uuid"), {})
              .isEmpty());
}

// The appinfo pass runs on every sync, long after the store pass has written
// descriptions. appinfo carries no descriptions at all, so a load/fill/save
// round-trip that dropped the field would silently wipe every one of them on
// the next launch — invisible until a user restarts. Pin it.
void TestLauncherImportService::steamMetadataPreservesScrapedDescription() {
  KartendTest::MigratedDb db;
  const QString dbPath = db.database().databaseName();
  const QString appInfo = stageAppInfo();
  QVERIFY(!appInfo.isEmpty());
  const QString uuid = QStringLiteral("test-uuid-preserve-desc");
  const QString stubPath = QStringLiteral("/imports/steam/games/Portal 2.kartlink");

  QSqlDatabase handle = db.database();
  ItemMetadataStore::ItemMetadata seeded;
  seeded.collectionUuid = uuid;
  seeded.path = stubPath;
  seeded.description = QStringLiteral("Store text the appinfo pass must not touch.");
  QVERIFY(!ItemMetadataStore::save(handle, seeded).isError());

  const QList<SyncedStub> stubs = {
      {stubPath, QStringLiteral("steam://rungameid/620"), QStringLiteral("Portal 2")}};
  const auto result = LauncherImportService::applySteamMetadata(dbPath, uuid, stubs, appInfo);
  QVERIFY(result.errors.isEmpty());

  const auto after = ItemMetadataStore::load(handle, uuid, stubPath);
  QVERIFY(!after.isError());
  QCOMPARE(after.value().description, seeded.description);
  // …and the pass still did its own job on the fields appinfo owns.
  QCOMPARE(after.value().developer, QStringLiteral("Valve"));
}

void TestLauncherImportService::steamMetadataFillsEmptyRows() {
  KartendTest::MigratedDb db;
  const QString dbPath = db.database().databaseName();
  const QString appInfo = stageAppInfo();
  QVERIFY(!appInfo.isEmpty());

  const QString uuid = QStringLiteral("test-uuid-fill");
  const QString stubPath = QStringLiteral("/imports/steam/games/Portal 2.kartlink");
  const QList<SyncedStub> stubs = {
      {stubPath, QStringLiteral("steam://rungameid/620"), QStringLiteral("Portal 2")},
      // Non-Steam target: ignored without error.
      {QStringLiteral("/imports/flatpak/games/Game.kartlink"), QStringLiteral("org.example.Game"),
       QStringLiteral("Game")},
  };
  const auto result = LauncherImportService::applySteamMetadata(dbPath, uuid, stubs, appInfo);
  QVERIFY(result.errors.isEmpty());
  QCOMPARE(result.rowsWritten, 1);
  QCOMPARE(result.writtenPaths, QStringList{stubPath});

  QSqlDatabase handle = db.database();
  auto loaded = ItemMetadataStore::load(handle, uuid, stubPath);
  QVERIFY(!loaded.isError());
  const ItemMetadataStore::ItemMetadata row = loaded.value();
  QCOMPARE(row.title, QStringLiteral("Portal 2"));
  QCOMPARE(row.developer, QStringLiteral("Valve"));
  QCOMPARE(row.publisher, QStringLiteral("Valve Publishing"));
  QCOMPARE(row.releaseDate, QStringLiteral("2011-04-19"));
  QCOMPARE(row.genre, QStringLiteral("Action, Adventure"));
  QCOMPARE(row.players, QStringLiteral("Single-player, Online Co-op"));
  QCOMPARE(row.source, QStringLiteral("steam"));
  const auto fields = ItemMetadataStore::parseCustomFields(row.customFields);
  bool sawMetacritic = false;
  for (const auto &field : fields) {
    if (field.first == QStringLiteral("Metacritic")) {
      sawMetacritic = true;
      QCOMPARE(field.second, QStringLiteral("95"));
    }
  }
  QVERIFY(sawMetacritic);

  // Idempotent: nothing left to fill on a second pass.
  const auto again = LauncherImportService::applySteamMetadata(dbPath, uuid, stubs, appInfo);
  QCOMPARE(again.rowsWritten, 0);
}

void TestLauncherImportService::steamMetadataNeverOverwritesExistingFields() {
  KartendTest::MigratedDb db;
  const QString dbPath = db.database().databaseName();
  const QString appInfo = stageAppInfo();
  QVERIFY(!appInfo.isEmpty());

  const QString uuid = QStringLiteral("test-uuid-merge");
  const QString stubPath = QStringLiteral("/imports/steam/games/Portal 2.kartlink");
  // Pre-existing user edits: custom title + developer + user attribution.
  ItemMetadataStore::ItemMetadata existing;
  existing.collectionUuid = uuid;
  existing.path = stubPath;
  existing.title = QStringLiteral("My Custom Title");
  existing.developer = QStringLiteral("Hand-edited Dev");
  existing.source = QStringLiteral("user");
  QSqlDatabase handle = db.database();
  QVERIFY(!ItemMetadataStore::save(handle, existing).isError());

  const QList<SyncedStub> stubs = {
      {stubPath, QStringLiteral("steam://rungameid/620"), QStringLiteral("Portal 2")}};
  const auto result = LauncherImportService::applySteamMetadata(dbPath, uuid, stubs, appInfo);
  QCOMPARE(result.rowsWritten, 1); // publisher/genre/... were still empty

  auto loaded = ItemMetadataStore::load(handle, uuid, stubPath);
  QVERIFY(!loaded.isError());
  const ItemMetadataStore::ItemMetadata row = loaded.value();
  // User values and attribution survive; only gaps were filled.
  QCOMPARE(row.title, QStringLiteral("My Custom Title"));
  QCOMPARE(row.developer, QStringLiteral("Hand-edited Dev"));
  QCOMPARE(row.source, QStringLiteral("user"));
  QCOMPARE(row.publisher, QStringLiteral("Valve Publishing"));
  QCOMPARE(row.genre, QStringLiteral("Action, Adventure"));
}

void TestLauncherImportService::steamMetadataMissingAppInfoReportsError() {
  KartendTest::MigratedDb db;
  const QList<SyncedStub> stubs = {{QStringLiteral("/x/Game.kartlink"),
                                    QStringLiteral("steam://rungameid/620"),
                                    QStringLiteral("Game")}};
  const auto result = LauncherImportService::applySteamMetadata(
      db.database().databaseName(), QStringLiteral("u"), stubs,
      m_dir.filePath(QStringLiteral("missing-appinfo.vdf")));
  QCOMPARE(result.rowsWritten, 0);
  QVERIFY(!result.errors.isEmpty());
}

// ─────────────────────────────────────────────────────────────────────────────
// removeManagedImportDirs (Kartend-i366w) — the containment rule IS the
// feature: only dirs provably inside the managed launcher-imports root may
// be deleted by the removal checkbox.
// ─────────────────────────────────────────────────────────────────────────────

namespace {

CollectionConfig importCollection(const QString &base, const QString &source = "steam") {
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Steam");
  cfg.importSource = source;
  cfg.mediaDirectory = base + QStringLiteral("/games");
  cfg.artworkDirectory = base + QStringLiteral("/artwork");
  return cfg;
}

void touch(const QString &path) {
  QDir().mkpath(QFileInfo(path).absolutePath());
  QFile f(path);
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write("x");
}

} // namespace

void TestLauncherImportService::cleanupDeletesManagedDirsAndEmptyBase() {
  const QString base = m_dir.filePath(QStringLiteral("cleanup%1").arg(m_caseCounter++));
  touch(base + QStringLiteral("/games/Portal 2.kartlink"));
  touch(base + QStringLiteral("/artwork/front/Portal 2.jpg"));

  const auto result = LauncherImportService::removeManagedImportDirs(importCollection(base), base);
  QCOMPARE(result.removedDirs.size(), 2);
  QVERIFY(result.errors.isEmpty());
  QVERIFY(result.skippedUnmanaged.isEmpty());
  // Both children gone, and the emptied base itself was dropped too.
  QVERIFY(!QDir(base).exists());
}

void TestLauncherImportService::cleanupRefusesUnmanagedAndTraversalDirs() {
  const QString base = m_dir.filePath(QStringLiteral("cleanup%1").arg(m_caseCounter++));
  const QString victim = m_dir.filePath(QStringLiteral("victim%1").arg(m_caseCounter++));
  touch(victim + QStringLiteral("/precious.jpg"));
  touch(base + QStringLiteral("/games/stub.kartlink"));

  // The artwork dir was re-pointed at the user's own folder; the media dir
  // dresses a traversal up in a managed prefix. Neither may be deleted.
  CollectionConfig cfg = importCollection(base);
  cfg.artworkDirectory = victim;
  cfg.mediaDirectory = base + QStringLiteral("/games/../../victim%1").arg(m_caseCounter - 1);

  const auto result = LauncherImportService::removeManagedImportDirs(cfg, base);
  QVERIFY(result.removedDirs.isEmpty());
  QCOMPARE(result.skippedUnmanaged.size(), 2);
  QVERIFY(QFileInfo::exists(victim + QStringLiteral("/precious.jpg")));
  QVERIFY(QFileInfo::exists(base + QStringLiteral("/games/stub.kartlink")));
}

void TestLauncherImportService::cleanupIsNoOpForNonImportCollections() {
  const QString base = m_dir.filePath(QStringLiteral("cleanup%1").arg(m_caseCounter++));
  touch(base + QStringLiteral("/games/file.mp4"));

  CollectionConfig cfg = importCollection(base, /*source=*/QString());
  const auto result = LauncherImportService::removeManagedImportDirs(cfg, base);
  QVERIFY(result.removedDirs.isEmpty());
  QVERIFY(result.skippedUnmanaged.isEmpty());
  QVERIFY(QFileInfo::exists(base + QStringLiteral("/games/file.mp4")));
}

void TestLauncherImportService::cleanupKeepsBaseWhenUserContentRemains() {
  const QString base = m_dir.filePath(QStringLiteral("cleanup%1").arg(m_caseCounter++));
  touch(base + QStringLiteral("/games/stub.kartlink"));
  touch(base + QStringLiteral("/artwork/front/a.jpg"));
  touch(base + QStringLiteral("/notes.txt")); // the user's own file

  const auto result = LauncherImportService::removeManagedImportDirs(importCollection(base), base);
  QCOMPARE(result.removedDirs.size(), 2);
  // The plain (non-recursive) base rmdir must fail closed: the user's file
  // — and with it the base dir — survives the cleanup.
  QVERIFY(QFileInfo::exists(base + QStringLiteral("/notes.txt")));
}

void TestLauncherImportService::watchPathsAreDirectoriesThatExist() {
  // Machine-independent invariants: this runs wherever the suite runs, and
  // which launchers are installed is none of its business. What it pins is
  // the contract that keeps the watch alive.
  const QStringList sources = {QStringLiteral("steam"),  QStringLiteral("flatpak"),
                               QStringLiteral("lutris"), QStringLiteral("heroic"),
                               QStringLiteral("itch"),   QStringLiteral("bottles"),
                               QStringLiteral("xdg"),    QStringLiteral("esde")};
  for (const QString &sourceId : sources) {
    const QStringList paths = LauncherImportService::watchPaths(sourceId);
    QSet<QString> seen;
    for (const QString &path : paths) {
      // DIRECTORIES ONLY. Steam replaces appmanifest_*.acf during a download
      // and QFileSystemWatcher drops a replaced file permanently, so a file
      // entry here would make the watch die exactly when it mattered.
      QVERIFY2(QFileInfo(path).isDir(),
               qPrintable(QStringLiteral("%1: %2 is not a directory").arg(sourceId, path)));
      QVERIFY2(!seen.contains(path),
               qPrintable(QStringLiteral("%1: %2 listed twice").arg(sourceId, path)));
      seen.insert(path);
    }
  }
}

void TestLauncherImportService::watchPathsIgnoreUnknownSources() {
  // Callers hand over whatever importSource a collection carries, including
  // one written by a newer build; an unknown id must be silent, not a crash
  // and not a stray watch.
  QVERIFY(LauncherImportService::watchPaths(QStringLiteral("not-a-launcher")).isEmpty());
  QVERIFY(LauncherImportService::watchPaths(QString()).isEmpty());
}

namespace {
// Mirrors HttpClient's hostMatchesAllowlist: a host is admitted when it IS a
// listed suffix or is a subdomain of one. The leading-dot boundary is the
// load-bearing part — a plain endsWith would also admit the look-alikes
// "evilitch.zone" and "itch.zone.attacker.test".
bool hostIsAdmitted(const QString &host, const QStringList &suffixes) {
  for (const QString &suffix : suffixes) {
    if (host.compare(suffix, Qt::CaseInsensitive) == 0 ||
        host.endsWith(QLatin1Char('.') + suffix, Qt::CaseInsensitive)) {
      return true;
    }
  }
  return false;
}
} // namespace

// Kartend-ob2um: the cover fetch reads its URL out of a third-party launcher
// database, so it must be pinned to that launcher's art hosts — passing an
// allowlist is also what makes HttpClient verify redirects instead of
// following a 3xx anywhere. The pin is worthless if it is too narrow to admit
// real covers, so the representative hosts here are the ones the provider
// fixtures in tests/utils/fs actually parse.
void TestLauncherImportService::coverHostAllowlistAdmitsTheLaunchersOwnArtHosts() {
  const QStringList itch =
      LauncherImportService::coverHostAllowlist(QLatin1String(LauncherImportService::kSourceItch));
  QVERIFY(!itch.isEmpty());
  QVERIFY2(hostIsAdmitted(QStringLiteral("img.itch.zone"), itch),
           "itch serves butler.db cover_url art from img.itch.zone");

  const QStringList heroic = LauncherImportService::coverHostAllowlist(
      QLatin1String(LauncherImportService::kSourceHeroic));
  QVERIFY(!heroic.isEmpty());
  QVERIFY2(hostIsAdmitted(QStringLiteral("cdn1.epicgames.com"), heroic),
           "Heroic art_square for an Epic entry");
  QVERIFY2(hostIsAdmitted(QStringLiteral("images.gog.com"), heroic),
           "Heroic art_cover for a GOG entry");
  QVERIFY2(hostIsAdmitted(QStringLiteral("images-4.gog-statics.com"), heroic),
           "GOG's sharded static hosts must not fall outside the pin");
  // Kartend-vqltk: the one host Heroic's SteamGridDB picker hands out, for
  // Heroic only, and not the rest of that site.
  QVERIFY2(hostIsAdmitted(QStringLiteral("cdn2.steamgriddb.com"), heroic),
           "a cover picked with Heroic's SteamGridDB picker");
  QVERIFY(!hostIsAdmitted(QStringLiteral("steamgriddb.com"), heroic));
  QVERIFY(!hostIsAdmitted(QStringLiteral("www.steamgriddb.com"), heroic));
  QVERIFY(!hostIsAdmitted(QStringLiteral("cdn.steamgriddb.com"), heroic));
  QVERIFY(!hostIsAdmitted(QStringLiteral("cdn2.steamgriddb.com"), itch));

  // The boundary the pin exists to hold: a look-alike registered by someone
  // else, and a redirect target that merely ends with the trusted name.
  QVERIFY(!hostIsAdmitted(QStringLiteral("evilitch.zone"), itch));
  QVERIFY(!hostIsAdmitted(QStringLiteral("itch.zone.attacker.test"), itch));
  QVERIFY(!hostIsAdmitted(QStringLiteral("127.0.0.1"), heroic));
}

// Empty means REFUSE for this table, which is the inverse of HttpClient's
// empty-means-unpinned convention — the controller has to stop the pass, not
// forward the empty list. Locking the sources down here keeps a future source
// that starts serving remote covers from silently inheriting "any host".
void TestLauncherImportService::coverHostAllowlistIsEmptyForSourcesWithoutRemoteCovers() {
  for (const char *sourceId :
       {LauncherImportService::kSourceSteam, LauncherImportService::kSourceFlatpak,
        LauncherImportService::kSourceLutris, LauncherImportService::kSourceBottles,
        LauncherImportService::kSourceXdg, LauncherImportService::kSourceEsde}) {
    QVERIFY2(LauncherImportService::coverHostAllowlist(QLatin1String(sourceId)).isEmpty(),
             qPrintable(QStringLiteral("%1 ships local artwork; it must not carry a cover-host pin")
                            .arg(QLatin1String(sourceId))));
  }
  QVERIFY(LauncherImportService::coverHostAllowlist(QStringLiteral("not-a-launcher")).isEmpty());
  QVERIFY(LauncherImportService::coverHostAllowlist(QString()).isEmpty());
}

QTEST_MAIN(TestLauncherImportService)
#include "test_launcherimportservice.moc"
