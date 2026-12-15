// DesktopEntryFile — the .desktop parsing shared by the Flatpak exports scan
// and the XDG menu scan (Kartend-4cff2): exact-key parsing, the game-vs-tool
// category rule, Exec program extraction, and icon lookup.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include "desktopentry.h"

class TestDesktopEntry : public QObject {
  Q_OBJECT

private slots:
  void parsesKnownKeysOnly();
  void decodesNameEscapes_data();
  void decodesNameEscapes();
  void ignoresOtherSectionsAndLocalisedNames();
  void parsesGroupBoundariesAndCrlf();
  void gameCategoryExcludesTools();
  void execProgramHandlesQuotingAndFieldCodes();
  void execProgramHandlesQuotedEscapes();
  void iconLookupPrefersLargestRaster();
  void iconLookupFallsBackToScalable();
  void shareRootsFollowXdgEnvironment();
  void shareRootsIgnoreRelativeXdgPaths();
  void refusesImplausiblyLargeFile();

private:
  QTemporaryDir m_dir;

  static void writeFile(const QString &filePath, const QByteArray &content) {
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(content), qint64(content.size()));
  }
};

void TestDesktopEntry::parsesKnownKeysOnly() {
  const QString path = m_dir.filePath(QStringLiteral("full.desktop"));
  writeFile(path, QByteArrayLiteral("[Desktop Entry]\n"
                                    "# a comment\n"
                                    "Type=Application\n"
                                    "Name=Super Game\n"
                                    "Icon=super-game\n"
                                    "Exec=super-game --fullscreen %U\n"
                                    "TryExec=/usr/bin/super-game\n"
                                    "Categories=Game;ArcadeGame;\n"
                                    "Hidden=false\n"));
  const DesktopEntryFile::Entry entry = DesktopEntryFile::parse(path);
  QCOMPARE(entry.type, QStringLiteral("Application"));
  QCOMPARE(entry.name, QStringLiteral("Super Game"));
  QCOMPARE(entry.icon, QStringLiteral("super-game"));
  QCOMPARE(entry.exec, QStringLiteral("super-game --fullscreen %U"));
  QCOMPARE(entry.tryExec, QStringLiteral("/usr/bin/super-game"));
  QCOMPARE(entry.categories.size(), 2);
  QVERIFY(!entry.hidden);
  QVERIFY(!entry.noDisplay);
}

void TestDesktopEntry::decodesNameEscapes_data() {
  QTest::addColumn<QByteArray>("nameLine");
  QTest::addColumn<QString>("expectedName");

  QTest::newRow("space") << QByteArrayLiteral("Name=Space\\sQuest\n")
                         << QStringLiteral("Space Quest");
  QTest::newRow("edge-spaces") << QByteArrayLiteral("Name=  \\sSpace Quest\\s  \n")
                               << QStringLiteral(" Space Quest ");
  QTest::newRow("escaped-backslash")
      << QByteArrayLiteral("Name=Space\\\\sQuest\n") << QStringLiteral("Space\\sQuest");
  QTest::newRow("newline") << QByteArrayLiteral("Name=Space\\nQuest\n")
                           << QStringLiteral("Space\nQuest");
  QTest::newRow("tab-and-carriage-return")
      << QByteArrayLiteral("Name=Space\\tQuest\\rII\n") << QStringLiteral("Space\tQuest\rII");
  QTest::newRow("utf8") << QByteArrayLiteral("Name=Étoile 星\n") << QStringLiteral("Étoile 星");
  QTest::newRow("unknown-escape") << QByteArrayLiteral("Name=Space\\qQuest\n")
                                  << QStringLiteral("Space\\qQuest");
  QTest::newRow("trailing-backslash")
      << QByteArrayLiteral("Name=Space Quest\\\n") << QStringLiteral("Space Quest\\");
  QTest::newRow("empty-name") << QByteArrayLiteral("Name=\n") << QString{};
  QTest::newRow("missing-name") << QByteArrayLiteral("DisplayName=Space\\sQuest\n") << QString{};
}

void TestDesktopEntry::decodesNameEscapes() {
  QFETCH(QByteArray, nameLine);
  QFETCH(QString, expectedName);
  QVERIFY(m_dir.isValid());
  const QString path = m_dir.filePath(QStringLiteral("escapes.desktop"));
  writeFile(path, QByteArrayLiteral("[Desktop Entry]\n") + nameLine +
                      QByteArrayLiteral("Exec=\"/opt/Space\\sQuest/run\" %U\n"
                                        "TryExec=/opt/Space\\sQuest/run\n"
                                        "Icon=space\\squest\n"));
  const DesktopEntryFile::Entry entry = DesktopEntryFile::parse(path);
  QCOMPARE(entry.name, expectedName);
  QCOMPARE(entry.exec, QStringLiteral("\"/opt/Space\\sQuest/run\" %U"));
  QCOMPARE(entry.tryExec, QStringLiteral("/opt/Space\\sQuest/run"));
  QCOMPARE(entry.icon, QStringLiteral("space\\squest"));
}

void TestDesktopEntry::ignoresOtherSectionsAndLocalisedNames() {
  const QString path = m_dir.filePath(QStringLiteral("sections.desktop"));
  writeFile(path, QByteArrayLiteral("[Desktop Entry]\n"
                                    "Name=Game Name\n"
                                    "Name[de]=Spielname\n"
                                    "NoDisplay=TRUE\n"
                                    "[Desktop Action new]\n"
                                    "Name=Action Name\n"
                                    "Exec=should-not-win\n"));
  const DesktopEntryFile::Entry entry = DesktopEntryFile::parse(path);
  QCOMPARE(entry.name, QStringLiteral("Game Name"));
  QVERIFY(entry.exec.isEmpty());
  // NoDisplay is compared case-insensitively, as the spec's booleans are
  // written both ways in the wild.
  QVERIFY(entry.noDisplay);
}

void TestDesktopEntry::parsesGroupBoundariesAndCrlf() {
  QVERIFY(m_dir.isValid());
  const QString preamblePath = m_dir.filePath(QStringLiteral("preamble.desktop"));
  writeFile(preamblePath, QByteArrayLiteral("Name=Outside\n"
                                            "Exec=outside\n"
                                            "[Desktop Entry]\n"
                                            "Name=Inside\n"));
  const DesktopEntryFile::Entry preamble = DesktopEntryFile::parse(preamblePath);
  QCOMPARE(preamble.name, QStringLiteral("Inside"));
  QVERIFY(preamble.exec.isEmpty());

  const QString otherGroupPath = m_dir.filePath(QStringLiteral("other-group.desktop"));
  writeFile(otherGroupPath, QByteArrayLiteral("[Other Group]\n"
                                              "Name=Other\n"
                                              "Exec=other\n"
                                              "Categories=Game;\n"));
  const DesktopEntryFile::Entry otherGroup = DesktopEntryFile::parse(otherGroupPath);
  QVERIFY(otherGroup.name.isEmpty());
  QVERIFY(otherGroup.exec.isEmpty());
  QVERIFY(otherGroup.categories.isEmpty());

  const QString crlfPath = m_dir.filePath(QStringLiteral("crlf.desktop"));
  writeFile(crlfPath, QByteArrayLiteral("[Desktop Entry]\r\n"
                                        "Name=Crlf Game\r\n"
                                        "Categories=Game;Arcade;\r\n"
                                        "NoDisplay=true\r\n"));
  const DesktopEntryFile::Entry crlf = DesktopEntryFile::parse(crlfPath);
  QCOMPARE(crlf.name, QStringLiteral("Crlf Game"));
  const QStringList expectedCategories{QStringLiteral("Game"), QStringLiteral("Arcade")};
  QCOMPARE(crlf.categories, expectedCategories);
  QVERIFY(crlf.noDisplay);

  // Qt can normalize CRLF before parsing, but the header's tab still needs trimming.
  const QString tabPath = m_dir.filePath(QStringLiteral("tabbed-header.desktop"));
  writeFile(tabPath, QByteArrayLiteral("[Desktop Entry]\t\nName=Tabbed Game\n"));
  QCOMPARE(DesktopEntryFile::parse(tabPath).name, QStringLiteral("Tabbed Game"));
}

void TestDesktopEntry::gameCategoryExcludesTools() {
  QVERIFY(DesktopEntryFile::isGame({QStringLiteral("Game")}));
  QVERIFY(DesktopEntryFile::isGame({QStringLiteral("Qt"), QStringLiteral("Game")}));
  QVERIFY(!DesktopEntryFile::isGame({QStringLiteral("Utility")}));
  // The ProtonUp-Qt shape: a gaming tool declares Game beside a tool category.
  QVERIFY(!DesktopEntryFile::isGame({QStringLiteral("Game"), QStringLiteral("Utility")}));
  QVERIFY(!DesktopEntryFile::isGame({QStringLiteral("Game"), QStringLiteral("Settings")}));
  QVERIFY(!DesktopEntryFile::isGame({QStringLiteral("Game"), QStringLiteral("System")}));
  QVERIFY(!DesktopEntryFile::isGame({QStringLiteral("Game"), QStringLiteral("Development")}));
  QVERIFY(!DesktopEntryFile::isGame({}));
  // Emulator frontends (RetroArch ships exactly "Game;Emulator;") DO count.
  // Launching another frontend from Kartend is a supported workflow, so this
  // is a product decision pinned by a test, not an oversight in the tool list.
  QVERIFY(DesktopEntryFile::isGame({QStringLiteral("Game"), QStringLiteral("Emulator")}));
}

void TestDesktopEntry::execProgramHandlesQuotingAndFieldCodes() {
  QCOMPARE(DesktopEntryFile::execProgram(QStringLiteral("steam steam://rungameid/620")),
           QStringLiteral("steam"));
  QCOMPARE(DesktopEntryFile::execProgram(QStringLiteral("/usr/bin/game -f %U")),
           QStringLiteral("/usr/bin/game"));
  // A quoted program with a space is the spec's escape for such paths.
  QCOMPARE(DesktopEntryFile::execProgram(QStringLiteral("\"/opt/My Game/run\" %f")),
           QStringLiteral("/opt/My Game/run"));
  QVERIFY(DesktopEntryFile::execProgram(QString()).isEmpty());
  QVERIFY(DesktopEntryFile::execProgram(QStringLiteral("%U")).isEmpty());
}

void TestDesktopEntry::execProgramHandlesQuotedEscapes() {
  QCOMPARE(DesktopEntryFile::execProgram(QStringLiteral("\"/opt/A \\\"B\\\"/run\" %f")),
           QStringLiteral("/opt/A \"B\"/run"));
  QCOMPARE(DesktopEntryFile::execProgram(QStringLiteral("\"/opt/back\\\\slash/run\"")),
           QStringLiteral("/opt/back\\slash/run"));
  QCOMPARE(DesktopEntryFile::execProgram(QStringLiteral("\"/opt/game")),
           QStringLiteral("/opt/game"));
}

void TestDesktopEntry::iconLookupPrefersLargestRaster() {
  const QString root = m_dir.filePath(QStringLiteral("share"));
  writeFile(root + QStringLiteral("/icons/hicolor/64x64/apps/thegame.png"), "x");
  writeFile(root + QStringLiteral("/icons/hicolor/256x256/apps/thegame.png"), "x");
  writeFile(root + QStringLiteral("/pixmaps/oldgame.png"), "x");
  // findIcon() reports the SVG-only icon only after checking every raster location.
  writeFile(root + QStringLiteral("/icons/hicolor/scalable/apps/vector.svg"), "x");

  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("thegame"), {root})
              .contains(QStringLiteral("256x256")));
  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("oldgame"), {root})
              .endsWith(QStringLiteral("pixmaps/oldgame.png")));
  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("missing"), {root}).isEmpty());

  // Kartend-0tddh: scalable is reported, but only after every raster is
  // exhausted — a PNG is a straight copy for the importer while an SVG has to
  // be rasterised, so a real raster always wins when the theme has one.
  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("vector"), {root})
              .endsWith(QStringLiteral("scalable/apps/vector.svg")));
  writeFile(root + QStringLiteral("/icons/hicolor/scalable/apps/thegame.svg"), "x");
  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("thegame"), {root})
              .endsWith(QStringLiteral("256x256/apps/thegame.png")));

  // Small rasters are poor covers but beat no cover; plenty of older packages
  // ship nothing bigger.
  writeFile(root + QStringLiteral("/icons/hicolor/48x48/apps/smallonly.png"), "x");
  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("smallonly"), {root})
              .endsWith(QStringLiteral("48x48/apps/smallonly.png")));

  // An absolute Icon= value is taken as-is, but only when it exists.
  const QString absolute = root + QStringLiteral("/pixmaps/oldgame.png");
  QCOMPARE(DesktopEntryFile::findIcon(absolute, {}), absolute);
  QVERIFY(DesktopEntryFile::findIcon(m_dir.filePath(QStringLiteral("none.png")), {}).isEmpty());
}

void TestDesktopEntry::iconLookupFallsBackToScalable() {
  const QTemporaryDir share;
  QVERIFY(share.isValid());
  const QString root = share.path();
  writeFile(share.filePath(QStringLiteral("icons/hicolor/scalable/apps/zipped.svgz")), "x");
  writeFile(share.filePath(QStringLiteral("pixmaps/flat.svg")), "x");
  writeFile(share.filePath(QStringLiteral("pixmaps/both.png")), "x");
  writeFile(share.filePath(QStringLiteral("pixmaps/both.svg")), "x");

  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("zipped"), {root})
              .endsWith(QStringLiteral("scalable/apps/zipped.svgz")));
  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("flat"), {root})
              .endsWith(QStringLiteral("pixmaps/flat.svg")));
  QVERIFY(DesktopEntryFile::findIcon(QStringLiteral("both"), {root})
              .endsWith(QStringLiteral("pixmaps/both.png")));
}

void TestDesktopEntry::shareRootsFollowXdgEnvironment() {
#ifdef Q_OS_WIN
  // XDG_DATA_DIRS is colon-separated, which cannot express a Windows path —
  // "C:/x:C:/y" is ambiguous at the drive letter. defaultShareRoots() reports
  // no roots there by design, so there is nothing to assert. The parsing
  // cases above stay live on every platform; only this one is Unix-shaped.
  QSKIP("XDG data roots are a Unix concept; defaultShareRoots() returns {} on Windows");
#else
  const QString home = m_dir.filePath(QStringLiteral("datahome"));
  const QString system = m_dir.filePath(QStringLiteral("datasystem"));
  QDir().mkpath(home);
  QDir().mkpath(system);
  const QByteArray previousHome = qgetenv("XDG_DATA_HOME");
  const QByteArray previousDirs = qgetenv("XDG_DATA_DIRS");
  qputenv("XDG_DATA_HOME", home.toUtf8());
  // The duplicate and the non-existent entry are both dropped; order is kept.
  qputenv("XDG_DATA_DIRS", (system + QStringLiteral(":") + m_dir.filePath(QStringLiteral("gone")) +
                            QStringLiteral(":") + system)
                               .toUtf8());

  const QStringList roots = DesktopEntryFile::defaultShareRoots();
  QCOMPARE(roots.size(), 2);
  QCOMPARE(roots.at(0), home);
  QCOMPARE(roots.at(1), system);

  qputenv("XDG_DATA_HOME", previousHome);
  qputenv("XDG_DATA_DIRS", previousDirs);
#endif
}

void TestDesktopEntry::shareRootsIgnoreRelativeXdgPaths() {
#ifdef Q_OS_WIN
  QSKIP("XDG data roots are a Unix concept; defaultShareRoots() returns {} on Windows");
#else
  const QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const QString homeShare = temp.filePath(QStringLiteral(".local/share"));
  const QString first = temp.filePath(QStringLiteral("first\nshare"));
  const QString second = temp.filePath(QStringLiteral("second-share"));
  const QString file = temp.filePath(QStringLiteral("regular-file"));
  const QString link = temp.filePath(QStringLiteral("linked-share"));
  QVERIFY(QDir().mkpath(homeShare));
  QVERIFY(QDir().mkpath(first));
  QVERIFY(QDir().mkpath(second));
  writeFile(file, QByteArrayLiteral("file"));
  QVERIFY(QFile::link(second, link));

  const auto saveEnvironment = [](const char *name) {
    const bool wasSet = qEnvironmentVariableIsSet(name);
    const QByteArray value = qgetenv(name);
    return qScopeGuard([name, wasSet, value] {
      if (wasSet) {
        qputenv(name, value);
      } else {
        qunsetenv(name);
      }
    });
  };
  const auto restoreHome = saveEnvironment("HOME");
  const auto restoreDataHome = saveEnvironment("XDG_DATA_HOME");
  const auto restoreDataDirs = saveEnvironment("XDG_DATA_DIRS");
  QVERIFY(qputenv("HOME", temp.path().toUtf8()));
  QVERIFY(qputenv("XDG_DATA_HOME", "."));
  const QStringList dataDirs{QStringLiteral("."),
                             QString{},
                             first + QStringLiteral("/."),
                             file,
                             second,
                             first,
                             link,
                             QString{}};
  QVERIFY(qputenv("XDG_DATA_DIRS", dataDirs.join(QLatin1Char(':')).toUtf8()));
  const QStringList expected{homeShare, first, second, link};
  QCOMPARE(DesktopEntryFile::defaultShareRoots(), expected);

  QVERIFY(qputenv("XDG_DATA_HOME", ""));
  QCOMPARE(DesktopEntryFile::defaultShareRoots(), expected);
  QVERIFY(qunsetenv("XDG_DATA_HOME"));
  QCOMPARE(DesktopEntryFile::defaultShareRoots(), expected);

  QStringList defaults{homeShare};
  for (const QString &path : {QStringLiteral("/usr/local/share"), QStringLiteral("/usr/share")}) {
    if (QDir(path).exists()) {
      defaults.append(path);
    }
  }
  QVERIFY(qputenv("XDG_DATA_DIRS", ""));
  QCOMPARE(DesktopEntryFile::defaultShareRoots(), defaults);
  QVERIFY(qunsetenv("XDG_DATA_DIRS"));
  QCOMPARE(DesktopEntryFile::defaultShareRoots(), defaults);
#endif
}

// Kartend-v3u04: the reader walks whatever carries the .desktop extension in a
// scanned directory, and readLine() on a file with no newlines pins the whole
// thing in one QString. A real entry is a couple of KB. parse() reports
// "nothing usable here" by returning a blank Entry, so that is what an
// over-ceiling file must produce — the caller already handles it.
void TestDesktopEntry::refusesImplausiblyLargeFile() {
  const QString path = m_dir.filePath(QStringLiteral("huge.desktop"));
  QByteArray content = QByteArrayLiteral("[Desktop Entry]\nType=Application\nName=Huge\nExec=x\n");
  // One line, no newlines, past the 1 MiB ceiling — the shape that makes
  // readLine() no better than readAll().
  content.append(QByteArray(1024 * 1024 + 1, 'x'));
  writeFile(path, content);

  const DesktopEntryFile::Entry entry = DesktopEntryFile::parse(path);
  QVERIFY2(entry.name.isEmpty(), "an over-ceiling .desktop must not be parsed");
  QVERIFY(entry.exec.isEmpty());
  QVERIFY(entry.type.isEmpty());

  // The same content under the ceiling still parses, so the guard is a size
  // rule and not an accidental rejection of the fixture's shape.
  const QString small = m_dir.filePath(QStringLiteral("small.desktop"));
  writeFile(small, QByteArrayLiteral("[Desktop Entry]\nType=Application\nName=Huge\nExec=x\n"));
  QCOMPARE(DesktopEntryFile::parse(small).name, QStringLiteral("Huge"));
}

QTEST_MAIN(TestDesktopEntry)
#include "test_desktopentry.moc"
