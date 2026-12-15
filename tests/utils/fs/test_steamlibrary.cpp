// SteamLibrary discovery against a staged fake Steam install tree: VDF
// parsing, libraryfolders traversal (secondary drives), appmanifest reading,
// runtime-tool filtering, and both librarycache artwork layouts.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QTemporaryDir>
#include <QTest>

#include "steamlibrary.h"

class TestSteamLibrary : public QObject {
  Q_OBJECT

private slots:
  void vdfParsesStringsAndNesting();
  void vdfHandlesEscapesCommentsConditionals();
  void vdfDistinguishesQuotedDataFromBareConditionals();
  void vdfResumesAfterOverDepthSection_data();
  void vdfResumesAfterOverDepthSection();
  void vdfParsesAtDepthLimit();
  void vdfPreservesEarlierFieldsAtOverDepthEof();
  void installedGameWithBracketedName();
  void runtimeToolFilter();
  void libraryFoldersIncludesSecondaryDrives();
  void libraryFoldersKeepsFirstLegacyRootSpelling();
  void installedGamesAcrossLibraries();
  void artworkBothLayouts();
  void artworkRequiresRegularFiles();
  void traversingAppIdYieldsNoArtwork();
  void playedAppIdsReadsPlayRecords();
  void playedAppIdsMergesAccountsAndToleratesCasing();
  void playedAppIdsEmptyWithoutUserdata();

private:
  QTemporaryDir m_dir;

  [[nodiscard]] QString steamRoot() const { return m_dir.filePath(QStringLiteral("steam")); }
  [[nodiscard]] QString secondLibrary() const { return m_dir.filePath(QStringLiteral("drive2")); }

  static void writeFile(const QString &filePath, const QByteArray &content) {
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(content), qint64(content.size()));
  }

  static QByteArray appManifest(const char *appid, const char *name, const char *installdir) {
    return QByteArrayLiteral("\"AppState\"\n{\n\t\"appid\"\t\"") + appid +
           QByteArrayLiteral("\"\n\t\"name\"\t\"") + name +
           QByteArrayLiteral("\"\n\t\"installdir\"\t\"") + installdir +
           QByteArrayLiteral("\"\n\t\"StateFlags\"\t\"4\"\n}\n");
  }

  /// A localconfig.vdf whose apps map is `body`, wrapped in the real
  /// UserLocalConfigStore/Software/Valve/Steam nesting. `store` lets a slot
  /// vary the root key's spelling.
  static QByteArray localConfig(const QByteArray &body,
                                const char *store = "UserLocalConfigStore") {
    return QByteArrayLiteral("\"") + store +
           QByteArrayLiteral("\"\n{\n\t\"Software\"\n\t{\n\t\t\"Valve\"\n\t\t{\n"
                             "\t\t\t\"Steam\"\n\t\t\t{\n\t\t\t\t\"apps\"\n\t\t\t\t{\n") +
           body + QByteArrayLiteral("\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n");
  }

  static QByteArray appEntry(const char *appid, const QByteArray &inner) {
    return QByteArrayLiteral("\t\t\t\t\t\"") + appid + QByteArrayLiteral("\"\n\t\t\t\t\t{\n") +
           inner + QByteArrayLiteral("\t\t\t\t\t}\n");
  }

  /// Stages the full two-library fixture used by several slots. Idempotent.
  void stageFixture() {
    writeFile(steamRoot() + QStringLiteral("/steamapps/appmanifest_220.acf"),
              appManifest("220", "Half-Life 2", "Half-Life 2"));
    writeFile(steamRoot() + QStringLiteral("/steamapps/appmanifest_1628350.acf"),
              appManifest("1628350", "Steam Linux Runtime 3.0 (sniper)", "SteamLinuxRuntime"));
    writeFile(steamRoot() + QStringLiteral("/steamapps/appmanifest_228980.acf"),
              appManifest("228980", "Steamworks Common Redistributables", "Steamworks Shared"));
    writeFile(secondLibrary() + QStringLiteral("/steamapps/appmanifest_400.acf"),
              appManifest("400", "Portal", "Portal"));
    const QByteArray folders = QByteArrayLiteral("\"libraryfolders\"\n{\n"
                                                 "\t\"0\"\n\t{\n\t\t\"path\"\t\"") +
                               steamRoot().toUtf8() +
                               QByteArrayLiteral("\"\n\t}\n"
                                                 "\t\"1\"\n\t{\n\t\t\"path\"\t\"") +
                               secondLibrary().toUtf8() +
                               QByteArrayLiteral("\"\n\t}\n"
                                                 "\t\"contentstatsid\"\t\"-42\"\n}\n");
    writeFile(steamRoot() + QStringLiteral("/steamapps/libraryfolders.vdf"), folders);
  }
};

void TestSteamLibrary::vdfParsesStringsAndNesting() {
  const QVariantMap doc = SteamLibrary::parseVdf(QStringLiteral(
      "\"root\"\n{\n\t\"key\"\t\"value\"\n\t\"nested\"\n\t{\n\t\t\"a\"\t\"1\"\n\t}\n}\n"));
  const QVariantMap root = doc.value("root").toMap();
  QCOMPARE(root.value("key").toString(), QStringLiteral("value"));
  QCOMPARE(root.value("nested").toMap().value("a").toString(), QStringLiteral("1"));
}

void TestSteamLibrary::vdfHandlesEscapesCommentsConditionals() {
  const QVariantMap doc = SteamLibrary::parseVdf(
      QStringLiteral("// leading comment\n"
                     "\"root\"\n{\n"
                     "\t\"quoted\"\t\"say \\\"hi\\\"\"\t// trailing comment\n"
                     "\t\"path\"\t\"C:\\\\Games\"\n"
                     "\t\"cond\"\t\"win-only\" [$WIN32]\n"
                     "\tbareKey\tbareValue\n"
                     "}\n"));
  const QVariantMap root = doc.value("root").toMap();
  QCOMPARE(root.value("quoted").toString(), QStringLiteral("say \"hi\""));
  QCOMPARE(root.value("path").toString(), QStringLiteral("C:\\Games"));
  QCOMPARE(root.value("cond").toString(), QStringLiteral("win-only"));
  QCOMPARE(root.value("bareKey").toString(), QStringLiteral("bareValue"));
}

void TestSteamLibrary::vdfDistinguishesQuotedDataFromBareConditionals() {
  const QVariantMap doc =
      SteamLibrary::parseVdf(QStringLiteral("\"[$WIN32]\" \"[$WIN32]\" [$WIN32]\n"
                                            "\"multiline\" \"[first\nsecond]\"\n"
                                            "\"longer\" \"[$WIN32] edition\"\n"
                                            "\"empty\" \"\"\n"
                                            "\"missing\""));
  QCOMPARE(doc.size(), 4);
  QCOMPARE(doc.value("[$WIN32]").toString(), QStringLiteral("[$WIN32]"));
  QCOMPARE(doc.value("multiline").toString(), QStringLiteral("[first\nsecond]"));
  QCOMPARE(doc.value("longer").toString(), QStringLiteral("[$WIN32] edition"));
  QVERIFY(doc.contains("empty"));
  QVERIFY(doc.value("empty").toString().isEmpty());
  QVERIFY(!doc.contains("missing"));
}

void TestSteamLibrary::vdfResumesAfterOverDepthSection_data() {
  QTest::addColumn<QString>("skippedFields");
  QTest::newRow("balanced") << QStringLiteral("skipped ignored\n");
  QTest::newRow("quoted-and-comment-braces")
      << QStringLiteral("skipped \"contains { and }}\"\n// comment containing { and }}\n");
}

void TestSteamLibrary::vdfResumesAfterOverDepthSection() {
  QFETCH(QString, skippedFields);
  // The libraryfolders and 0 maps already account for two levels.
  constexpr int kNestedLevels = 30;
  constexpr int kSkippedLevels = 2048;
  QString vdf = QStringLiteral(R"("libraryfolders" { "0" { )");
  vdf += QStringLiteral("nested { ").repeated(kNestedLevels);
  vdf += QStringLiteral("rejected { ") + skippedFields;
  vdf += QStringLiteral("deeper { ").repeated(kSkippedLevels);
  vdf += QStringLiteral("hidden value ");
  vdf += QString(kSkippedLevels, QLatin1Char('}'));
  vdf += QStringLiteral(" alsoSkipped value } retained yes ");
  vdf += QString(kNestedLevels, QLatin1Char('}'));
  vdf += QStringLiteral(R"(} "1" { "path" "/mnt/drive2/SteamLibrary" } })");

  const QVariantMap doc = SteamLibrary::parseVdf(vdf);
  const QVariantMap folders = doc.value("libraryfolders").toMap();
  const QVariantMap secondary = folders.value("1").toMap();
  QCOMPARE(secondary.value("path").toString(), QStringLiteral("/mnt/drive2/SteamLibrary"));

  QVariantMap primary{{"rejected", QVariantMap{}}, {"retained", QStringLiteral("yes")}};
  for (int i = 0; i < kNestedLevels; ++i) {
    primary = QVariantMap{{"nested", primary}};
  }
  const QVariantMap expectedSecondary{{"path", QStringLiteral("/mnt/drive2/SteamLibrary")}};
  const QVariantMap expectedFolders{{"0", primary}, {"1", expectedSecondary}};
  const QVariantMap expectedDoc{{"libraryfolders", expectedFolders}};
  QCOMPARE(doc, expectedDoc);
}

void TestSteamLibrary::vdfParsesAtDepthLimit() {
  constexpr int kDepthLimit = 32;
  const QString vdf = QStringLiteral("nested { ").repeated(kDepthLimit) +
                      QStringLiteral("key value") + QString(kDepthLimit, QLatin1Char('}'));
  QVariantMap node = SteamLibrary::parseVdf(vdf);
  for (int i = 0; i < kDepthLimit; ++i) {
    node = node.value("nested").toMap();
  }
  QCOMPARE(node.value("key").toString(), QStringLiteral("value"));
}

void TestSteamLibrary::vdfPreservesEarlierFieldsAtOverDepthEof() {
  constexpr int kDepthLimit = 32;
  const QString vdf = QStringLiteral("nested { ").repeated(kDepthLimit) +
                      QStringLiteral("retained \"before\nEOF\" rejected { child { hidden \"");
  QVariantMap node = SteamLibrary::parseVdf(vdf);
  for (int i = 0; i < kDepthLimit; ++i) {
    node = node.value("nested").toMap();
  }
  const QVariantMap expected{{"retained", QStringLiteral("before\nEOF")},
                             {"rejected", QVariantMap{}}};
  QCOMPARE(node, expected);
}

void TestSteamLibrary::installedGameWithBracketedName() {
  const QString root = m_dir.filePath(QStringLiteral("bracketed-title"));
  writeFile(root + QStringLiteral("/steamapps/appmanifest_220.acf"),
            appManifest("220", "[Prototype]", "Prototype"));

  const QList<SteamLibrary::Game> games = SteamLibrary::installedGames(root);
  QCOMPARE(games.size(), 1);
  QCOMPARE(games.first().appId, QStringLiteral("220"));
  QCOMPARE(games.first().name, QStringLiteral("[Prototype]"));
}

void TestSteamLibrary::runtimeToolFilter() {
  QVERIFY(SteamLibrary::isRuntimeTool(QStringLiteral("Proton 9.0 (Beta)")));
  QVERIFY(SteamLibrary::isRuntimeTool(QStringLiteral("Steam Linux Runtime 3.0 (sniper)")));
  QVERIFY(SteamLibrary::isRuntimeTool(QStringLiteral("Steamworks Common Redistributables")));
  QVERIFY(!SteamLibrary::isRuntimeTool(QStringLiteral("Half-Life 2")));
  // "Proton" mid-name is a legitimate game title, not a tool.
  QVERIFY(!SteamLibrary::isRuntimeTool(QStringLiteral("The Proton Conspiracy")));
}

void TestSteamLibrary::libraryFoldersIncludesSecondaryDrives() {
  stageFixture();
  const QStringList roots = SteamLibrary::libraryFolders(steamRoot());
  QCOMPARE(roots.size(), 2);
  QVERIFY(roots.contains(steamRoot()));
  QVERIFY(roots.contains(secondLibrary()));
}

void TestSteamLibrary::libraryFoldersKeepsFirstLegacyRootSpelling() {
  QTemporaryDir fixture;
  QVERIFY(fixture.isValid());
  const QString root = fixture.filePath(QStringLiteral("steam"));
  const QString library = fixture.filePath(QStringLiteral("Steam Library A"));
  const QString legacyPath = fixture.filePath(QStringLiteral("./Steam Library A"));
  const QString fileRoot = fixture.filePath(QStringLiteral("file-root"));
  const QString fileSteamapps = fileRoot + QStringLiteral("/steamapps");
  QVERIFY(QDir().mkpath(root + QStringLiteral("/steamapps")));
  QVERIFY(QDir().mkpath(library + QStringLiteral("/steamapps")));
  writeFile(fileSteamapps, "x");
  QVERIFY(QFileInfo(fileSteamapps).isFile());

  QString entries = QStringLiteral("\"LibraryFolders\"\n{\n"
                                   "  \"1\" \"%1\"\n"
                                   "  \"3\" { \"label\" \"Missing path\" }\n"
                                   "  \"4\" { \"path\" \"%2\" }\n")
                        .arg(legacyPath, fileRoot);
#ifdef Q_OS_UNIX
  // QFile::link creates Windows shortcuts instead of filesystem symlinks there.
  const QString alias = fixture.filePath(QStringLiteral("library-alias"));
  QVERIFY(QFile::link(library, alias));
  QVERIFY(QDir(alias + QStringLiteral("/steamapps")).exists());

  const QString danglingRoot = fixture.filePath(QStringLiteral("dangling-root"));
  const QString danglingSteamapps = danglingRoot + QStringLiteral("/steamapps");
  QVERIFY(QDir().mkpath(danglingRoot));
  QVERIFY(QFile::link(fixture.filePath(QStringLiteral("missing")), danglingSteamapps));
  QVERIFY(QFileInfo(danglingSteamapps).isSymLink());
  QVERIFY(!QFileInfo::exists(danglingSteamapps));
  entries += QStringLiteral("  \"2\" { \"path\" \"%1\" }\n"
                            "  \"5\" { \"path\" \"%2\" }\n")
                 .arg(alias, danglingRoot);
#endif
  writeFile(root + QStringLiteral("/steamapps/libraryfolders.vdf"),
            (entries + QStringLiteral("}\n")).toUtf8());
  const QStringList expected{root, legacyPath};
  QCOMPARE(SteamLibrary::libraryFolders(root), expected);
}

void TestSteamLibrary::installedGamesAcrossLibraries() {
  stageFixture();
  const QList<SteamLibrary::Game> games = SteamLibrary::installedGames(steamRoot());
  // Runtime tooling filtered; the second drive's game found; sorted by name.
  QCOMPARE(games.size(), 2);
  QCOMPARE(games.at(0).name, QStringLiteral("Half-Life 2"));
  QCOMPARE(games.at(0).appId, QStringLiteral("220"));
  QCOMPARE(games.at(1).name, QStringLiteral("Portal"));
  QCOMPARE(games.at(1).libraryRoot, secondLibrary());
}

void TestSteamLibrary::artworkBothLayouts() {
  // Post-2023 per-app subdirectory layout.
  writeFile(steamRoot() + QStringLiteral("/appcache/librarycache/220/library_600x900.jpg"), "x");
  writeFile(steamRoot() + QStringLiteral("/appcache/librarycache/220/logo.png"), "x");
  const SteamLibrary::Artwork newLayout = SteamLibrary::artworkFor(steamRoot(), "220");
  QVERIFY(newLayout.cover.endsWith(QStringLiteral("220/library_600x900.jpg")));
  QVERIFY(newLayout.logo.endsWith(QStringLiteral("220/logo.png")));
  QVERIFY(newLayout.hero.isEmpty());

  // Older flat naming, with only a header — used as the cover fallback.
  writeFile(steamRoot() + QStringLiteral("/appcache/librarycache/400_header.jpg"), "x");
  writeFile(steamRoot() + QStringLiteral("/appcache/librarycache/400_library_hero.jpg"), "x");
  const SteamLibrary::Artwork flatLayout = SteamLibrary::artworkFor(steamRoot(), "400");
  QVERIFY(flatLayout.cover.endsWith(QStringLiteral("400_header.jpg")));
  QVERIFY(flatLayout.hero.endsWith(QStringLiteral("400_library_hero.jpg")));

  const SteamLibrary::Artwork none = SteamLibrary::artworkFor(steamRoot(), "999");
  QVERIFY(none.cover.isEmpty());
}

void TestSteamLibrary::artworkRequiresRegularFiles() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString appId = QStringLiteral("220");
  const QString cache = root.filePath(QStringLiteral("appcache/librarycache/"));
  const QString appCache = cache + appId + QLatin1Char('/');
  const QString portrait = appCache + QStringLiteral("library_600x900.jpg");
  const QString fallback = appCache + QStringLiteral("library_600x900.png");
  const QString hero = appCache + QStringLiteral("library_hero.jpg");

  QVERIFY(QDir().mkpath(portrait));
  QVERIFY(QDir().mkpath(hero));
  writeFile(fallback, "x");
  const auto artwork = SteamLibrary::artworkFor(root.path(), appId);
  QCOMPARE(artwork.cover, fallback);
  QVERIFY(artwork.hero.isEmpty());

#ifdef Q_OS_UNIX
  // QFile::link creates Windows shortcuts instead of filesystem symlinks there.
  QVERIFY(QDir().rmdir(portrait));
  QVERIFY(QFile::link(hero, portrait));
  QCOMPARE(SteamLibrary::artworkFor(root.path(), appId).cover, fallback);

  QVERIFY(QFile::remove(portrait));
  QVERIFY(QFile::link(fallback, portrait));
  QCOMPARE(SteamLibrary::artworkFor(root.path(), appId).cover, portrait);

  QVERIFY(QFile::remove(fallback));
  QVERIFY(QFileInfo(portrait).isSymLink());
  QVERIFY(SteamLibrary::artworkFor(root.path(), appId).cover.isEmpty());
#endif
}

// Kartend-9guwj: appId is read from the .acf VDF and interpolated BOTH as a
// directory component and as a filename prefix, so a traversing value reached
// outside appcache/librarycache/ entirely and surfaced an arbitrary image as a
// game's cover.
void TestSteamLibrary::traversingAppIdYieldsNoArtwork() {
  // A real .jpg one level above the cache dir, matching the flat-layout naming
  // the hostile id aims at.
  writeFile(steamRoot() + QStringLiteral("/appcache/private_library_600x900.jpg"), "secret");
  // Premise: the traversal genuinely names it, so passing would be a real read.
  QVERIFY(QFileInfo::exists(steamRoot() + QStringLiteral("/appcache/librarycache/") +
                            QStringLiteral("../private") + QStringLiteral("_library_600x900.jpg")));

  for (const QString &hostile :
       {QStringLiteral("../private"), QStringLiteral("../../etc/hostname"),
        QStringLiteral("/etc/hostname"), QStringLiteral(".."), QString()}) {
    const SteamLibrary::Artwork art = SteamLibrary::artworkFor(steamRoot(), hostile);
    QVERIFY2(art.cover.isEmpty(),
             qPrintable(QStringLiteral("appId '%1' produced cover '%2'").arg(hostile, art.cover)));
    QVERIFY(art.logo.isEmpty());
    QVERIFY(art.hero.isEmpty());
  }
}

// Playtime is the local proof of ownership the wide import tiers key off, so
// what counts as a play record — and what deliberately does not — is the
// contract worth pinning (Kartend-el5st).
void TestSteamLibrary::playedAppIdsReadsPlayRecords() {
  const QByteArray apps =
      appEntry("70",
               "\t\t\t\t\t\t\"LastPlayed\"\t\"1672090422\"\n\t\t\t\t\t\t\"Playtime\"\t\"74\"\n") +
      appEntry("400", "\t\t\t\t\t\t\"Playtime\"\t\"460\"\n") +          // playtime alone counts
      appEntry("620", "\t\t\t\t\t\t\"LastPlayed\"\t\"1774406017\"\n") + // lastplayed alone counts
      // Cloud-sync bookkeeping for something never launched here: Steam writes
      // this for apps the user does not necessarily own, so it must NOT count.
      appEntry("7", "\t\t\t\t\t\t\"cloud\"\n\t\t\t\t\t\t{\n\t\t\t\t\t\t\t\"last_sync_state\"\t"
                    "\"synchronized\"\n\t\t\t\t\t\t}\n");
  writeFile(steamRoot() + QStringLiteral("/userdata/276250294/config/localconfig.vdf"),
            localConfig(apps));

  const QSet<QString> ids = SteamLibrary::playedAppIds(steamRoot());
  QCOMPARE(ids.size(), 3);
  QVERIFY(ids.contains(QStringLiteral("70")));
  QVERIFY(ids.contains(QStringLiteral("400")));
  QVERIFY(ids.contains(QStringLiteral("620")));
  QVERIFY(!ids.contains(QStringLiteral("7")));
}

void TestSteamLibrary::playedAppIdsMergesAccountsAndToleratesCasing() {
  // Two accounts on one machine: the union is what the importer wants, since
  // either account's playtime proves the games are reachable from this install.
  writeFile(steamRoot() + QStringLiteral("/userdata/111/config/localconfig.vdf"),
            localConfig(appEntry("220", "\t\t\t\t\t\t\"Playtime\"\t\"10\"\n")));
  // Second account also exercises the case drift the parser tolerates: a
  // lowercased store root and "playtime" rather than "Playtime".
  writeFile(
      steamRoot() + QStringLiteral("/userdata/222/config/localconfig.vdf"),
      localConfig(appEntry("300", "\t\t\t\t\t\t\"playtime\"\t\"5\"\n"), "userlocalconfigstore"));

  const QSet<QString> ids = SteamLibrary::playedAppIds(steamRoot());
  QVERIFY(ids.contains(QStringLiteral("220")));
  QVERIFY(ids.contains(QStringLiteral("300")));
}

void TestSteamLibrary::playedAppIdsEmptyWithoutUserdata() {
  // No userdata at all (fresh install, or a root that isn't Steam's): empty,
  // not a crash — the Owned tier then degrades to the installed set.
  const QString bare = m_dir.filePath(QStringLiteral("no-userdata"));
  QDir().mkpath(bare);
  QVERIFY(SteamLibrary::playedAppIds(bare).isEmpty());
}

QTEST_MAIN(TestSteamLibrary)
#include "test_steamlibrary.moc"
