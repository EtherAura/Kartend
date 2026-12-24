// BottlesLibrary against staged bottle.yml files in the shape PyYAML's
// SafeDumper writes them (Kartend-4cff2). The parser is a deliberate subset,
// so what it REFUSES matters as much as what it reads: an unrecognised shape
// must drop that entry rather than half-read it.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include "bottleslibrary.h"

class TestBottlesLibrary : public QObject {
  Q_OBJECT

private slots:
  void parsesProgramsFromDumpedConfig();
  void handlesQuotedValuesAndEmptyProgramMap();
  void onlyUsesRegularFilesAsIcons_data();
  void onlyUsesRegularFilesAsIcons();
  void decodesUnicodeLaunchNames();
  void decodesSimpleEscapes();
  void rejectsMalformedEscapes_data();
  void rejectsMalformedEscapes();
  void refusesShapesItDoesNotUnderstand();
  void listsProgramsAcrossBottles();
  void keepsSameNamedBottlesApart();
  void reportsAmbiguousBottleNames();
  void reportsTakenOverBottleNames();
#ifndef Q_OS_WIN
  void comparesCanonicalFoldersForTakenOverNames();
  void countsLinkedBottlesOnceForAmbiguity();
  void readsEachBottleDirectoryOnce();
#endif
  void discoversDefaultDataDir_data();
  void discoversDefaultDataDir();
  void launchArgumentsMirrorBottlesOwnInvocation();

private:
  QTemporaryDir m_dir;
  int m_counter = 0;

  static void writeFile(const QString &filePath, const QByteArray &content) {
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(content), qint64(content.size()));
  }

  /// Writes `<dataDir>/bottles/<name>/bottle.yml` and returns the data dir.
  QString stageBottle(const QString &dataDir, const QString &name, const QByteArray &yaml) {
    writeFile(dataDir + QStringLiteral("/bottles/") + name + QStringLiteral("/bottle.yml"), yaml);
    return dataDir;
  }

  QString newDataDir() { return m_dir.filePath(QStringLiteral("data%1").arg(m_counter++)); }
};

void TestBottlesLibrary::parsesProgramsFromDumpedConfig() {
  // Keys sorted, four-space indent, plain scalars — SafeDumper's block style.
  // The Windows path keeps its backslashes and its drive colon unquoted, which
  // is exactly why the key/value split looks for ": " and not ":".
  const QByteArray yaml = QByteArrayLiteral(
      "Arch: win64\n"
      "Environment: Gaming\n"
      "External_Programs:\n"
      "    0a1b2c3d-0000-4000-8000-000000000001:\n"
      "        arguments: ''\n"
      "        auto_discovered: false\n"
      "        executable: TheGame.exe\n"
      "        folder: /home/u/.local/share/bottles/bottles/Gaming/drive_c/Games/TheGame\n"
      "        icon: com.usebottles.bottles-program\n"
      "        id: 0a1b2c3d-0000-4000-8000-000000000001\n"
      "        name: The Game\n"
      "        path: C:\\Games\\TheGame\\TheGame.exe\n"
      "    0a1b2c3d-0000-4000-8000-000000000002:\n"
      "        executable: Other.exe\n"
      "        name: Another Game\n"
      "        path: C:\\Games\\Other.exe\n"
      "Name: Gaming\n"
      "Parameters:\n"
      "    dxvk: true\n"
      "    sync: wine\n"
      "Runner: sys-wine\n");
  const QString dataDir = stageBottle(newDataDir(), QStringLiteral("Gaming"), yaml);

  const BottlesLibrary::Bottle bottle =
      BottlesLibrary::parseConfig(dataDir + QStringLiteral("/bottles/Gaming/bottle.yml"));
  QCOMPARE(bottle.name, QStringLiteral("Gaming"));
  QCOMPARE(bottle.programs.size(), 2);
  // Sorted by program name.
  QCOMPARE(bottle.programs.at(0).name, QStringLiteral("Another Game"));
  QCOMPARE(bottle.programs.at(1).name, QStringLiteral("The Game"));
  QCOMPARE(bottle.programs.at(1).executable, QStringLiteral("TheGame.exe"));
  QCOMPARE(bottle.programs.at(1).bottle, QStringLiteral("Gaming"));
  // A themed icon name is not a file, so it must not become an artwork path.
  QVERIFY(bottle.programs.at(1).iconPath.isEmpty());
}

void TestBottlesLibrary::handlesQuotedValuesAndEmptyProgramMap() {
  const QString iconFile = m_dir.filePath(QStringLiteral("icons/game.png"));
  writeFile(iconFile, "x");
  const QByteArray yaml = QByteArrayLiteral("External_Programs:\n"
                                            "    id-1:\n"
                                            "        executable: Quoted.exe\n"
                                            "        icon: ") +
                          iconFile.toUtf8() +
                          QByteArrayLiteral("\n"
                                            "        name: 'Tom''s Game: Remastered'\n"
                                            "    id-2:\n"
                                            "        name: \"Double \\\"Quoted\\\"\"\n"
                                            "Name: 'A Bottle: Named Oddly'\n");
  const QString dataDir = stageBottle(newDataDir(), QStringLiteral("Odd"), yaml);

  const BottlesLibrary::Bottle bottle =
      BottlesLibrary::parseConfig(dataDir + QStringLiteral("/bottles/Odd/bottle.yml"));
  QCOMPARE(bottle.name, QStringLiteral("A Bottle: Named Oddly"));
  QCOMPARE(bottle.programs.size(), 2);
  QCOMPARE(bottle.programs.at(0).name, QStringLiteral("Double \"Quoted\""));
  QCOMPARE(bottle.programs.at(1).name, QStringLiteral("Tom's Game: Remastered"));
  // An icon that IS a real file on disk is usable artwork.
  QCOMPARE(bottle.programs.at(1).iconPath, iconFile);

  // A bottle with no programs at all: `{}` is how the dumper writes it.
  const QString emptyDir = stageBottle(newDataDir(), QStringLiteral("Empty"),
                                       QByteArrayLiteral("External_Programs: {}\nName: Empty\n"));
  const BottlesLibrary::Bottle empty =
      BottlesLibrary::parseConfig(emptyDir + QStringLiteral("/bottles/Empty/bottle.yml"));
  QCOMPARE(empty.name, QStringLiteral("Empty"));
  QVERIFY(empty.programs.isEmpty());
}

void TestBottlesLibrary::onlyUsesRegularFilesAsIcons_data() {
  QTest::addColumn<QString>("iconName");
  QTest::addColumn<QString>("linkTarget");
  QTest::addColumn<bool>("usable");

  QTest::newRow("file-with-spaces") << QStringLiteral("game icon.png") << QString() << true;
  QTest::newRow("directory") << QStringLiteral("folder.png") << QString() << false;
  QTest::newRow("missing-file") << QStringLiteral("missing.png") << QString() << false;
#ifndef Q_OS_WIN
  // On Windows QFile::link creates shortcuts rather than filesystem symlinks.
  QTest::newRow("symlink-to-file")
      << QStringLiteral("file-link.png") << QStringLiteral("game icon.png") << true;
  QTest::newRow("symlink-to-directory")
      << QStringLiteral("folder-link.png") << QStringLiteral("folder.png") << false;
  QTest::newRow("dangling-symlink")
      << QStringLiteral("broken-link.png") << QStringLiteral("missing.png") << false;
#endif
}

void TestBottlesLibrary::onlyUsesRegularFilesAsIcons() {
  QFETCH(QString, iconName);
  QFETCH(QString, linkTarget);
  QFETCH(bool, usable);

  const QString dataDir = newDataDir();
  const QDir fixture(dataDir);
  QVERIFY(fixture.mkpath(QStringLiteral("folder.png")));
  const QString iconFile = fixture.absoluteFilePath(QStringLiteral("game icon.png"));
  writeFile(iconFile, "x");
  QVERIFY(QFileInfo(iconFile).isFile());
  const QString iconPath = fixture.absoluteFilePath(iconName);
  QVERIFY(QDir::isAbsolutePath(iconPath));
  if (!linkTarget.isEmpty()) {
    QVERIFY(QFile::link(fixture.absoluteFilePath(linkTarget), iconPath));
    QVERIFY(QFileInfo(iconPath).isSymbolicLink());
  }

  stageBottle(dataDir, QStringLiteral("Gaming"),
              QByteArrayLiteral("External_Programs:\n"
                                "    id-1:\n"
                                "        name: Game\n"
                                "        executable: Game.exe\n"
                                "        icon: ") +
                  iconPath.toUtf8() + QByteArrayLiteral("\nName: Gaming\n"));
  const auto programs = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(programs.size(), 1);
  QCOMPARE(programs.first().name, QStringLiteral("Game"));
  QCOMPARE(programs.first().iconPath, usable ? iconPath : QString());
}

void TestBottlesLibrary::decodesUnicodeLaunchNames() {
  const QByteArray yaml = QByteArrayLiteral(R"(External_Programs:
    0a1b2c3d-0000-4000-8000-000000000001:
        executable: Game.exe
        name: "Caf\xE9 \u96EA \U0001F3AE"
Name: "Bottle \xE9 \u96EA \U0001F3AE"
)");
  const QString dataDir = stageBottle(newDataDir(), QStringLiteral("Unicode"), yaml);
  const QString bottleName = QStringLiteral("Bottle \u00E9 \u96EA \U0001F3AE");
  const auto bottles = BottlesLibrary::bottles(dataDir);
  QCOMPARE(bottles.size(), 1);
  QCOMPARE(bottles.first().name, bottleName);
  const auto programs = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(programs.size(), 1);
  QCOMPARE(programs.first().name, QStringLiteral("Caf\u00E9 \u96EA \U0001F3AE"));
  QCOMPARE(programs.first().bottle, bottleName);
  const QStringList arguments = {QStringLiteral("-b"), bottleName, QStringLiteral("--")};
  QCOMPARE(BottlesLibrary::stubLaunchArguments(programs.first()), arguments);
}

void TestBottlesLibrary::decodesSimpleEscapes() {
  const QByteArray yaml = QByteArrayLiteral(R"(External_Programs:
    id-1:
        name: "Game\0\a\b\t\n\v\f\r\e\ \"\/\\\N\_\L\P"
Name: Gaming
)");
  const QString dataDir = stageBottle(newDataDir(), QStringLiteral("Gaming"), yaml);
  const auto programs = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(programs.size(), 1);
  QCOMPARE(programs.first().name,
           QStringLiteral("Game\0\a\b\t\n\v\f\r\x1B \"/\\\u0085\u00A0\u2028\u2029"));
}

void TestBottlesLibrary::rejectsMalformedEscapes_data() {
  QTest::addColumn<QByteArray>("escape");
  QTest::newRow("short-byte") << QByteArrayLiteral(R"(\xE)");
  QTest::newRow("non-hex") << QByteArrayLiteral(R"(\u96G0)");
  QTest::newRow("signed-hex") << QByteArrayLiteral(R"(\x+1)");
  QTest::newRow("above-unicode-range") << QByteArrayLiteral(R"(\U00110000)");
  QTest::newRow("high-surrogate") << QByteArrayLiteral(R"(\uD800)");
  QTest::newRow("low-surrogate") << QByteArrayLiteral(R"(\U0000DFFF)");
  QTest::newRow("unknown-escape") << QByteArrayLiteral(R"(\q)");
}

void TestBottlesLibrary::rejectsMalformedEscapes() {
  QFETCH(QByteArray, escape);
  const QByteArray yaml = QByteArrayLiteral("External_Programs:\n"
                                            "    id-1:\n"
                                            "        name: \"Broken ") +
                          escape +
                          QByteArrayLiteral("\"\n"
                                            "    id-2:\n"
                                            "        name: \"Valid \\xe9 sibling\"\n");
  const QString dataDir = stageBottle(newDataDir(), QStringLiteral("Gaming"),
                                      yaml + QByteArrayLiteral("Name: Gaming\n"));
  const auto programs = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(programs.size(), 1);
  QCOMPARE(programs.first().name, QStringLiteral("Valid \u00E9 sibling"));

  const QString badBottleDir =
      stageBottle(newDataDir(), QStringLiteral("Bad"),
                  yaml + QByteArrayLiteral("Name: \"Broken ") + escape + QByteArrayLiteral("\"\n"));
  QVERIFY(BottlesLibrary::bottles(badBottleDir).isEmpty());
}

void TestBottlesLibrary::refusesShapesItDoesNotUnderstand() {
  // A tab means this file did not come from the dumper — refuse it whole
  // rather than guess at the nesting.
  const QString tabbed = stageBottle(newDataDir(), QStringLiteral("Tabbed"),
                                     QByteArrayLiteral("Name: Tabbed\nExternal_Programs:\n"
                                                       "\tid-1:\n\t\tname: Nope\n"));
  QVERIFY(BottlesLibrary::parseConfig(tabbed + QStringLiteral("/bottles/Tabbed/bottle.yml"))
              .name.isEmpty());

  // A block scalar in a field is a shape the reader does not handle: that
  // ENTRY is dropped, and the rest of the bottle still reads.
  const QString block = stageBottle(newDataDir(), QStringLiteral("Block"),
                                    QByteArrayLiteral("External_Programs:\n"
                                                      "    id-1:\n"
                                                      "        name: |\n"
                                                      "            Multi\n"
                                                      "            Line\n"
                                                      "    id-2:\n"
                                                      "        name: Fine\n"
                                                      "Name: Block\n"));
  const BottlesLibrary::Bottle bottle =
      BottlesLibrary::parseConfig(block + QStringLiteral("/bottles/Block/bottle.yml"));
  QCOMPARE(bottle.programs.size(), 1);
  QCOMPARE(bottle.programs.at(0).name, QStringLiteral("Fine"));

  // A field that is itself a map (a program's per-launch environment) must not
  // leak its keys into the program: `environment` sorts before `name`, so a
  // nested "name" would otherwise be read first and win on any entry whose own
  // name is missing.
  const QString nested = stageBottle(newDataDir(), QStringLiteral("Nested"),
                                     QByteArrayLiteral("External_Programs:\n"
                                                       "    id-1:\n"
                                                       "        environment:\n"
                                                       "            name: NOT_A_PROGRAM\n"
                                                       "            executable: nope.exe\n"
                                                       "        executable: Real.exe\n"
                                                       "        name: Real Name\n"
                                                       "    id-2:\n"
                                                       "        environment:\n"
                                                       "            name: ALSO_NOT_A_PROGRAM\n"
                                                       "Name: Nested\n"));
  const BottlesLibrary::Bottle nestedBottle =
      BottlesLibrary::parseConfig(nested + QStringLiteral("/bottles/Nested/bottle.yml"));
  QCOMPARE(nestedBottle.programs.size(), 1);
  QCOMPARE(nestedBottle.programs.at(0).name, QStringLiteral("Real Name"));
  QCOMPARE(nestedBottle.programs.at(0).executable, QStringLiteral("Real.exe"));

  // No Name key: there is nothing to pass to `bottles-cli -b`, so the config
  // is unusable however many programs it lists.
  const QString unnamed = stageBottle(newDataDir(), QStringLiteral("Unnamed"),
                                      QByteArrayLiteral("External_Programs:\n"
                                                        "    id-1:\n"
                                                        "        name: Orphan\n"));
  QVERIFY(BottlesLibrary::parseConfig(unnamed + QStringLiteral("/bottles/Unnamed/bottle.yml"))
              .name.isEmpty());

  QVERIFY(
      BottlesLibrary::parseConfig(m_dir.filePath(QStringLiteral("no/such.yml"))).name.isEmpty());
}

void TestBottlesLibrary::listsProgramsAcrossBottles() {
  const QString dataDir = newDataDir();
  stageBottle(dataDir, QStringLiteral("Gaming"),
              QByteArrayLiteral("External_Programs:\n"
                                "    id-1:\n"
                                "        name: Zed Game\n"
                                "Name: Gaming\n"));
  stageBottle(dataDir, QStringLiteral("Testing"),
              QByteArrayLiteral("External_Programs:\n"
                                "    id-2:\n"
                                "        name: Alpha Game\n"
                                "Name: Testing\n"));
  // A bottle with no programs contributes nothing.
  stageBottle(dataDir, QStringLiteral("Bare"),
              QByteArrayLiteral("External_Programs: {}\nName: Bare\n"));

  QCOMPARE(BottlesLibrary::bottles(dataDir).size(), 2);
  const QList<BottlesLibrary::Program> programs = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(programs.size(), 2);
  QCOMPARE(programs.at(0).name, QStringLiteral("Alpha Game"));
  QCOMPARE(programs.at(0).bottle, QStringLiteral("Testing"));
  QCOMPARE(programs.at(1).name, QStringLiteral("Zed Game"));

  QVERIFY(BottlesLibrary::installedPrograms(QString()).isEmpty());
}

void TestBottlesLibrary::keepsSameNamedBottlesApart() {
  // Bottles keeps two bottles with the same Name in two directories; each
  // has a program of the same name, but a different executable behind it.
  const QString dataDir = newDataDir();
  stageBottle(dataDir, QStringLiteral("Gaming"),
              QByteArrayLiteral("External_Programs:\n"
                                "    id-1:\n"
                                "        executable: first.exe\n"
                                "        name: Game\n"
                                "Name: Gaming\n"
                                "Path: Gaming\n"));
  stageBottle(dataDir, QStringLiteral("Gaming-2"),
              QByteArrayLiteral("External_Programs:\n"
                                "    id-1:\n"
                                "        executable: second.exe\n"
                                "        name: Game\n"
                                "    id-2:\n"
                                "        executable: tool.exe\n"
                                "        name: Tool\n"
                                "Name: Gaming\n"
                                "Path: Gaming-2\n"));
  const QString first = QFileInfo(dataDir + QStringLiteral("/bottles/Gaming")).canonicalFilePath();
  const QString second =
      QFileInfo(dataDir + QStringLiteral("/bottles/Gaming-2")).canonicalFilePath();
  QVERIFY(!first.isEmpty());
  QVERIFY(!second.isEmpty());
  QVERIFY(first != second);

  const auto bottles = BottlesLibrary::bottles(dataDir);
  QCOMPARE(bottles.size(), 2);
  QCOMPARE(bottles.at(0).name, QStringLiteral("Gaming"));
  QCOMPARE(bottles.at(1).name, QStringLiteral("Gaming"));

  // Both programs survive, each tied to its own directory, in a fixed order.
  const QList<BottlesLibrary::Program> programs = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(programs.size(), 3);
  QCOMPARE(programs.at(0).name, QStringLiteral("Game"));
  QCOMPARE(programs.at(0).bottle, QStringLiteral("Gaming"));
  QCOMPARE(programs.at(0).executable, QStringLiteral("first.exe"));
  QCOMPARE(programs.at(0).bottleDirectory, first);
  QCOMPARE(programs.at(1).name, QStringLiteral("Game"));
  QCOMPARE(programs.at(1).bottle, QStringLiteral("Gaming"));
  QCOMPARE(programs.at(1).executable, QStringLiteral("second.exe"));
  QCOMPARE(programs.at(1).bottleDirectory, second);
  QCOMPARE(programs.at(2).name, QStringLiteral("Tool"));
  QCOMPARE(programs.at(2).bottleDirectory, second);

  // Launch arguments are unchanged: both still pass the shared name.
  const QStringList args = {QStringLiteral("-b"), QStringLiteral("Gaming"), QStringLiteral("--")};
  QCOMPARE(BottlesLibrary::stubLaunchArguments(programs.at(0)), args);
  QCOMPARE(BottlesLibrary::stubLaunchArguments(programs.at(1)), args);

  // parseConfig() reads one file and knows no directory of its own.
  const BottlesLibrary::Bottle parsed =
      BottlesLibrary::parseConfig(first + QStringLiteral("/bottle.yml"));
  QCOMPARE(parsed.programs.size(), 1);
  QVERIFY(parsed.programs.first().bottleDirectory.isEmpty());
}

void TestBottlesLibrary::reportsAmbiguousBottleNames() {
  const auto config = [](const QByteArray &name) -> QByteArray {
    return QByteArrayLiteral("External_Programs:\n"
                             "    id-1:\n"
                             "        name: Game\n"
                             "Name: ") +
           name + '\n';
  };
  const QString gaming = QStringLiteral("Gaming");

  // Nothing to look in, or nothing there.
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(QString(), gaming));
  const QString dataDir = newDataDir();
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, gaming));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/bottles")));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, gaming));

  // A unique name, beside a longer one that contains it, a folder that only
  // looks like it, and entries that are no readable bottle at all.
  stageBottle(dataDir, QStringLiteral("Gaming"), config("Gaming"));
  stageBottle(dataDir, QStringLiteral("Gaming-2"), config("Gaming Extra"));
  stageBottle(dataDir, QStringLiteral("Tabbed"), "Name: Gaming\nExternal_Programs:\n\tid-1:\n");
  stageBottle(dataDir, QStringLiteral("Unnamed"), "External_Programs: {}\n");
  stageBottle(dataDir, QStringLiteral("Unnamed-2"), "External_Programs: {}\n");
  writeFile(dataDir + QStringLiteral("/bottles/File"), "Name: Gaming\n");
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/bottles/No config")));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/bottles/Folder config/bottle.yml")));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, gaming));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, QStringLiteral("Gaming Extra")));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, QStringLiteral("Unknown")));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, QString()));

  // Two directories sharing a name, however the dumper quoted it.
  stageBottle(dataDir, QStringLiteral("Gaming-3"), config("'Gaming'"));
  QVERIFY(BottlesLibrary::isBottleNameAmbiguous(dataDir, gaming));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, QStringLiteral("Gaming Extra")));

  // A bottle without programs is left out of bottles(), yet still has the name.
  const QString bareDir = newDataDir();
  stageBottle(bareDir, QStringLiteral("Gaming"), config("Gaming"));
  stageBottle(bareDir, QStringLiteral("Gaming-2"), "External_Programs: {}\nName: Gaming\n");
  QCOMPARE(BottlesLibrary::bottles(bareDir).size(), 1);
  QVERIFY(BottlesLibrary::isBottleNameAmbiguous(bareDir, gaming));
}

void TestBottlesLibrary::reportsTakenOverBottleNames() {
  const auto config = [](const QByteArray &name) -> QByteArray {
    return QByteArrayLiteral("External_Programs: {}\nName: ") + name + '\n';
  };
  const QString gaming = QStringLiteral("Gaming");
  const QString dataDir = newDataDir();
  stageBottle(dataDir, QStringLiteral("Gaming"), config("Gaming"));
  stageBottle(dataDir, QStringLiteral("Gaming-2"), config("Gaming"));
  const QString first = QFileInfo(dataDir + QStringLiteral("/bottles/Gaming")).canonicalFilePath();
  const QString second =
      QFileInfo(dataDir + QStringLiteral("/bottles/Gaming-2")).canonicalFilePath();
  QVERIFY(!first.isEmpty() && !second.isEmpty());

  // A shared name is ambiguous, but neither bottle has lost it.
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, first, gaming));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, second, gaming));

  // Renamed, to a longer name that contains the old one: the name is unique
  // again, and it now means the first bottle only.
  stageBottle(dataDir, QStringLiteral("Gaming-2"), config("Gaming Extra"));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, gaming));
  QVERIFY(BottlesLibrary::isBottleNameTakenOver(dataDir, second, gaming));
  QVERIFY(BottlesLibrary::isBottleNameTakenOver(dataDir, second + QLatin1Char('/'), gaming));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, first, gaming));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, second, QStringLiteral("Gaming Extra")));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, second, QStringLiteral("Unknown")));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, second, QString()));

  // Nothing to look in, or no folder that can be judged: none recorded, a
  // relative one, a missing one, a file, and folders without a readable config.
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(QString(), second, gaming));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(newDataDir(), second, gaming));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, QString(), gaming));
  const QString relative = QDir::current().relativeFilePath(second);
  if (QDir::isRelativePath(relative)) { // not across Windows drives
    QVERIFY(QFileInfo(relative).isDir());
    QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, relative, gaming));
  }
  QVERIFY(
      !BottlesLibrary::isBottleNameTakenOver(dataDir, second + QStringLiteral("-gone"), gaming));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, second + QStringLiteral("/bottle.yml"),
                                                 gaming));
  QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/bottles/No config")));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(
      dataDir, QFileInfo(dataDir + QStringLiteral("/bottles/No config")).canonicalFilePath(),
      gaming));
  stageBottle(dataDir, QStringLiteral("Tabbed"), "Name: Other\nExternal_Programs:\n\tid-1:\n");
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(
      dataDir, QFileInfo(dataDir + QStringLiteral("/bottles/Tabbed")).canonicalFilePath(), gaming));

  // Renamed, but no other bottle has the old name.
  stageBottle(dataDir, QStringLiteral("Gaming"), config("Another"));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, second, gaming));
}

#ifndef Q_OS_WIN
void TestBottlesLibrary::comparesCanonicalFoldersForTakenOverNames() {
  const QString gaming = QStringLiteral("Gaming");
  const QByteArray gamingConfig = QByteArrayLiteral("External_Programs: {}\nName: Gaming\n");
  const QByteArray renamedConfig = QByteArrayLiteral("External_Programs: {}\nName: Other\n");
  const QString dataDir = stageBottle(newDataDir(), QStringLiteral("Gaming"), gamingConfig);
  const QDir root(dataDir + QStringLiteral("/bottles"));

  // A renamed bottle on another disk, linked into Bottles, is judged alike
  // through its real folder and through the link.
  const QString elsewhere = newDataDir();
  writeFile(elsewhere + QStringLiteral("/bottle.yml"), renamedConfig);
  const QString moved = QFileInfo(elsewhere).canonicalFilePath();
  const QString link = root.absoluteFilePath(QStringLiteral("Moved\nbottle"));
  QVERIFY(QFile::link(moved, link));
  QVERIFY(BottlesLibrary::isBottleNameTakenOver(dataDir, moved, gaming));
  QVERIFY(BottlesLibrary::isBottleNameTakenOver(dataDir, link, gaming));

  // A link to the bottle that has the name is that bottle, not a renamed one.
  const QString alias = root.absoluteFilePath(QStringLiteral("Alias"));
  QVERIFY(QFile::link(root.absoluteFilePath(gaming), alias));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, alias, gaming));
  const QString dangling = root.absoluteFilePath(QStringLiteral("Dangling"));
  QVERIFY(QFile::link(root.absoluteFilePath(QStringLiteral("Missing")), dangling));
  QVERIFY(!BottlesLibrary::isBottleNameTakenOver(dataDir, dangling, gaming));
}

void TestBottlesLibrary::countsLinkedBottlesOnceForAmbiguity() {
  const QByteArray yaml = QByteArrayLiteral("External_Programs: {}\nName: Gaming\n");
  const QString gaming = QStringLiteral("Gaming");
  const QString dataDir = stageBottle(newDataDir(), QStringLiteral("Gaming"), yaml);
  const QDir root(dataDir + QStringLiteral("/bottles"));
  QVERIFY(QFile::link(root.filePath(gaming), root.filePath(QStringLiteral("A\nalias"))));
  QVERIFY(QFile::link(root.filePath(gaming), root.filePath(QStringLiteral("Z alias"))));
  QVERIFY(QFile::link(root.filePath(QStringLiteral("Missing")),
                      root.filePath(QStringLiteral("Dangling alias"))));
  QVERIFY(!BottlesLibrary::isBottleNameAmbiguous(dataDir, gaming));

  // A bottle moved to another disk and linked back is a second directory.
  const QString elsewhere = newDataDir();
  writeFile(elsewhere + QStringLiteral("/bottle.yml"), yaml);
  QVERIFY(
      QFile::link(QFileInfo(elsewhere).absoluteFilePath(), root.filePath(QStringLiteral("Moved"))));
  QVERIFY(BottlesLibrary::isBottleNameAmbiguous(dataDir, gaming));
}

void TestBottlesLibrary::readsEachBottleDirectoryOnce() {
  QVERIFY(m_dir.isValid());
  const QString firstDir = QStringLiteral("Z bottle with spaces");
  const QString dataDir = stageBottle(newDataDir(), firstDir,
                                      QByteArrayLiteral("External_Programs:\n"
                                                        "    id-1:\n"
                                                        "        name: Shared Game\n"
                                                        "    id-2:\n"
                                                        "        name: Solo Game\n"
                                                        "Name: Gaming\n"));
  const QDir root(dataDir + QStringLiteral("/bottles"));
  // The alias sorts before both real directories, so it must count as the first encounter.
  QVERIFY(QFile::link(root.filePath(firstDir), root.filePath(QStringLiteral("A\nalias"))));

  const auto aliasedBottles = BottlesLibrary::bottles(dataDir);
  QCOMPARE(aliasedBottles.size(), 1);
  QCOMPARE(aliasedBottles.first().name, QStringLiteral("Gaming"));
  QCOMPARE(aliasedBottles.first().programs.size(), 2);
  const auto aliasedPrograms = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(aliasedPrograms.size(), 2);
  QCOMPARE(aliasedPrograms.at(0).name, QStringLiteral("Shared Game"));
  QCOMPARE(aliasedPrograms.at(1).name, QStringLiteral("Solo Game"));
  // The alias is the first name seen, but the program names the real directory.
  const QString realDir = QFileInfo(root.filePath(firstDir)).canonicalFilePath();
  QVERIFY(!realDir.isEmpty());
  QCOMPARE(aliasedPrograms.at(0).bottleDirectory, realDir);
  QCOMPARE(aliasedPrograms.at(1).bottleDirectory, realDir);
  const QStringList firstArgs = {QStringLiteral("-b"), QStringLiteral("Gaming"),
                                 QStringLiteral("--")};
  QCOMPARE(BottlesLibrary::stubLaunchArguments(aliasedPrograms.at(0)), firstArgs);
  QCOMPARE(BottlesLibrary::stubLaunchArguments(aliasedPrograms.at(1)), firstArgs);

  const QString missing = root.filePath(QStringLiteral("Missing"));
  QVERIFY(QFile::link(missing, root.filePath(QStringLiteral("Dangling alias"))));
  QVERIFY(root.mkdir(QStringLiteral("No config")));
  const QString file = root.filePath(QStringLiteral("Regular file"));
  writeFile(file, "not a directory");
  QVERIFY(QFile::link(file, root.filePath(QStringLiteral("File alias"))));
  stageBottle(dataDir, QStringLiteral("B second bottle"),
              QByteArrayLiteral("External_Programs:\n"
                                "    id-1:\n"
                                "        name: Shared Game\n"
                                "Name: Gaming Extra\n"));

  const auto bottles = BottlesLibrary::bottles(dataDir);
  QCOMPARE(bottles.size(), 2);
  QCOMPARE(bottles.at(0).name, QStringLiteral("Gaming"));
  QCOMPARE(bottles.at(1).name, QStringLiteral("Gaming Extra"));
  const auto programs = BottlesLibrary::installedPrograms(dataDir);
  QCOMPARE(programs.size(), 3);
  QCOMPARE(programs.at(0).name, QStringLiteral("Shared Game"));
  QCOMPARE(programs.at(1).name, QStringLiteral("Shared Game"));
  QCOMPARE(programs.at(2).name, QStringLiteral("Solo Game"));
  const QStringList secondArgs = {QStringLiteral("-b"), QStringLiteral("Gaming Extra"),
                                  QStringLiteral("--")};
  QCOMPARE(BottlesLibrary::stubLaunchArguments(programs.at(0)), firstArgs);
  QCOMPARE(BottlesLibrary::stubLaunchArguments(programs.at(1)), secondArgs);
  QCOMPARE(BottlesLibrary::stubLaunchArguments(programs.at(2)), firstArgs);
}
#endif

void TestBottlesLibrary::discoversDefaultDataDir_data() {
  QTest::addColumn<QString>("xdgDataHome");
  QTest::addColumn<bool>("absolute");
  QTest::addColumn<QString>("expectedBottle");

  const QString native = QStringLiteral("Native");
  const QString flatpak = QStringLiteral("Flatpak");
  QTest::newRow("relative") << QStringLiteral("share") << false << native;
  QTest::newRow("empty") << QStringLiteral("") << false << native;
  QTest::newRow("unset") << QString() << false << native;
  QTest::newRow("absolute-with-spaces")
      << QStringLiteral("custom share") << true << QStringLiteral("Custom");
  QTest::newRow("absolute-with-file") << QStringLiteral("blocked") << true << flatpak;
  QTest::newRow("absolute-with-missing-directory")
      << QStringLiteral("custom share extra") << true << flatpak;
#ifndef Q_OS_WIN
  QTest::newRow("absolute-with-newline")
      << QStringLiteral("custom\nshare") << true << QStringLiteral("Newline");
  QTest::newRow("absolute-with-link-to-file") << QStringLiteral("linked") << true << flatpak;
#endif
}

void TestBottlesLibrary::discoversDefaultDataDir() {
  QFETCH(QString, xdgDataHome);
  QFETCH(bool, absolute);
  QFETCH(QString, expectedBottle);

  const QTemporaryDir home;
  const QTemporaryDir workingDir;
  QVERIFY(home.isValid());
  QVERIFY(workingDir.isValid());

  const auto saveEnvironment = [](const char *name) {
    const bool wasSet = qEnvironmentVariableIsSet(name);
    const QByteArray value = qgetenv(name);
    return qScopeGuard([name, wasSet, value] {
      const bool restored = wasSet ? qputenv(name, value) : qunsetenv(name);
      QVERIFY(restored);
    });
  };
  const auto restoreHome = saveEnvironment("HOME");
  const auto restoreDataHome = saveEnvironment("XDG_DATA_HOME");
#ifdef Q_OS_WIN
  const auto restoreUserProfile = saveEnvironment("USERPROFILE");
  QVERIFY(qputenv("USERPROFILE", QFile::encodeName(QDir::toNativeSeparators(home.path()))));
#endif
  const auto restoreWorkingDir =
      qScopeGuard([original = QDir::currentPath()] { QVERIFY(QDir::setCurrent(original)); });
  QVERIFY(qputenv("HOME", QFile::encodeName(home.path())));
  QVERIFY(QDir::setCurrent(workingDir.path()));

  const auto stage = [this](const QString &dataDir, const QString &name) {
    return stageBottle(dataDir, name,
                       QByteArrayLiteral("External_Programs:\n"
                                         "    id-1:\n"
                                         "        name: Game\n"
                                         "Name: ") +
                           name.toUtf8() + '\n');
  };
  const QString native =
      stage(home.filePath(QStringLiteral(".local/share/bottles")), QStringLiteral("Native"));
  const QString flatpak =
      stage(home.filePath(QStringLiteral(".var/app/com.usebottles.bottles/data/bottles")),
            QStringLiteral("Flatpak"));
  stage(workingDir.filePath(QStringLiteral("share/bottles")), QStringLiteral("WorkingDir"));
  stage(home.filePath(QStringLiteral("custom share/bottles")), QStringLiteral("Custom"));
  const QString file = home.filePath(QStringLiteral("blocked/bottles/bottles"));
  writeFile(file, "not a directory");
  QVERIFY(QFileInfo(file).isFile());
#ifndef Q_OS_WIN
  stage(home.filePath(QStringLiteral("custom\nshare/bottles")), QStringLiteral("Newline"));
  QVERIFY(QDir(home.path()).mkpath(QStringLiteral("linked/bottles")));
  QVERIFY(QFile::link(file, home.filePath(QStringLiteral("linked/bottles/bottles"))));
#endif

  if (xdgDataHome.isNull()) {
    QVERIFY(qunsetenv("XDG_DATA_HOME"));
  } else {
    const QString value = absolute ? home.filePath(xdgDataHome) : xdgDataHome;
    QVERIFY(qputenv("XDG_DATA_HOME", QFile::encodeName(value)));
  }

  QString expectedDir = native;
  if (expectedBottle == QStringLiteral("Flatpak")) {
    expectedDir = flatpak;
  } else if (absolute) {
    expectedDir = home.filePath(xdgDataHome + QStringLiteral("/bottles"));
  }
  const QString selectedDir = BottlesLibrary::defaultDataDir();
  QCOMPARE(selectedDir, expectedDir);
  const auto bottles = BottlesLibrary::bottles(selectedDir);
  QCOMPARE(bottles.size(), 1);
  QCOMPARE(bottles.first().name, expectedBottle);
}

void TestBottlesLibrary::launchArgumentsMirrorBottlesOwnInvocation() {
  BottlesLibrary::Program program;
  program.name = QStringLiteral("The Game");
  program.bottle = QStringLiteral("Gaming");
  // The template contributes `run -p <program>`; the stub carries the rest,
  // one argv slot per entry. The quoting in Bottles' own desktop entry is the
  // shell's problem, not ours — these go straight to QProcess.
  const QStringList expected = {QStringLiteral("-b"), QStringLiteral("Gaming"),
                                QStringLiteral("--")};
  QCOMPARE(BottlesLibrary::stubLaunchArguments(program), expected);
}

QTEST_MAIN(TestBottlesLibrary)
#include "test_bottleslibrary.moc"
