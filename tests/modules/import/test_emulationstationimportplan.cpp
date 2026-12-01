// LauncherImportService::planFolderGamelist (Kartend-1bwzs): one system folder
// of an EmulationStation-style layout, its gamelist.xml inside the folder,
// planned into the GameEntry + per-system slice shape. Fixture trees are
// QTemporaryDir with inert one-byte files standing in for ROMs and media.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QTemporaryDir>
#include <QTest>

#include "launcherimportservice.h"

using LauncherImportService::FolderGamelistEntry;
using LauncherImportService::FolderGamelistPlan;
using LauncherImportService::planFolderGamelist;

namespace {

bool writeFile(const QString &path, const QByteArray &content) {
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    return false;
  }
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    return false;
  }
  return file.write(content) == content.size();
}

QString canonical(const QString &path) {
  return QFileInfo(path).canonicalFilePath();
}

// Batocera / classic EmulationStation: media under ./images, named by
// <thumbnail>, <marquee> and <image>.
const QByteArray kBatoceraSnes = R"(<?xml version="1.0"?>
<gameList>
  <game>
    <path>./Super Quest (USA).sfc</path>
    <name>Super Quest</name>
    <desc>A quest, but super.</desc>
    <developer>Dev One</developer>
    <publisher>Pub One</publisher>
    <genre>RPG</genre>
    <players>1</players>
    <releasedate>19940312T000000</releasedate>
    <thumbnail>./images/Super Quest (USA)-thumb.png</thumbnail>
    <marquee>./images/Super Quest (USA)-marquee.png</marquee>
    <image>./images/Super Quest (USA)-image.png</image>
  </game>
  <game>
    <path>./Hidden Thing.sfc</path>
    <name>Hidden Thing</name>
    <hidden>true</hidden>
  </game>
</gameList>
)";

// RetroPie / Recalbox via Skraper: media under ./media/<kind>, named by
// <boxart>, <wheel> and <fanart>.
const QByteArray kRetroPieMegadrive = R"(<?xml version="1.0"?>
<gameList>
  <game>
    <path>./sonic.md</path>
    <name>Speedy Hedge</name>
    <desc>Fast.</desc>
    <developer>Dev Two</developer>
    <publisher>Pub Two</publisher>
    <genre>Platform</genre>
    <players>1-2</players>
    <releasedate>19910623T000000</releasedate>
    <boxart>./media/box2dfront/sonic.png</boxart>
    <wheel>./media/wheel/sonic.png</wheel>
    <fanart>./media/fanart/sonic.png</fanart>
  </game>
  <game>
    <path>./secret.md</path>
    <name>Secret</name>
    <hidden>true</hidden>
  </game>
</gameList>
)";

} // namespace

class TestEmulationStationImportPlan : public QObject {
  Q_OBJECT

private slots:
  void eachSystemFolderPlansItsOwnSlice();
  void trailingSeparatorAndSymlinkKeepTheShortName();
  void duplicateListingPlansOnce();
  void finalHiddenRecordHidesTheGame();
  void symlinkThenParentUsesOneSelectedDirectory();
  void unnamedListingFallsBackToFileBaseName();
  void missingOrEmptyGamelistPlansNoGames();
  void unnamedOrFileRootPlansNothing();
  void explicitGamelistPathIsUsed();
};

void TestEmulationStationImportPlan::eachSystemFolderPlansItsOwnSlice() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("roms/snes"));
  const QString md = tmp.filePath(QStringLiteral("roms/megadrive"));

  QVERIFY(writeFile(snes + QStringLiteral("/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(snes + QStringLiteral("/Super Quest (USA).sfc"), "x"));
  QVERIFY(writeFile(snes + QStringLiteral("/Hidden Thing.sfc"), "x"));
  QVERIFY(writeFile(snes + QStringLiteral("/Unlisted.sfc"), "x"));
  QVERIFY(writeFile(snes + QStringLiteral("/images/Super Quest (USA)-thumb.png"), "x"));
  QVERIFY(writeFile(snes + QStringLiteral("/images/Super Quest (USA)-marquee.png"), "x"));
  QVERIFY(writeFile(snes + QStringLiteral("/images/Super Quest (USA)-image.png"), "x"));

  QVERIFY(writeFile(md + QStringLiteral("/gamelist.xml"), kRetroPieMegadrive));
  QVERIFY(writeFile(md + QStringLiteral("/sonic.md"), "x"));
  QVERIFY(writeFile(md + QStringLiteral("/secret.md"), "x"));
  QVERIFY(writeFile(md + QStringLiteral("/extra.md"), "x"));
  QVERIFY(writeFile(md + QStringLiteral("/media/box2dfront/sonic.png"), "x"));
  QVERIFY(writeFile(md + QStringLiteral("/media/wheel/sonic.png"), "x"));
  QVERIFY(writeFile(md + QStringLiteral("/media/fanart/sonic.png"), "x"));

  const FolderGamelistPlan snesPlan = planFolderGamelist(snes);
  QCOMPARE(snesPlan.slice.key, QStringLiteral("snes"));
  QCOMPARE(snesPlan.slice.displayName, QStringLiteral("snes"));
  QCOMPARE(snesPlan.slice.gameCount, 1);
  QCOMPARE(snesPlan.games.size(), 1);
  const FolderGamelistEntry &quest = snesPlan.games.first();
  QCOMPARE(quest.entry.title, QStringLiteral("Super Quest"));
  QCOMPARE(quest.entry.target, canonical(snes + QStringLiteral("/Super Quest (USA).sfc")));
  QCOMPARE(quest.entry.coverPath,
           canonical(snes + QStringLiteral("/images/Super Quest (USA)-thumb.png")));
  QCOMPARE(quest.entry.logoPath,
           canonical(snes + QStringLiteral("/images/Super Quest (USA)-marquee.png")));
  QCOMPARE(quest.entry.heroPath,
           canonical(snes + QStringLiteral("/images/Super Quest (USA)-image.png")));
  QVERIFY(quest.entry.videoPath.isEmpty());
  QVERIFY(quest.entry.launchArgs.isEmpty());
  QVERIFY(quest.entry.coverUrl.isEmpty());
  QCOMPARE(quest.description, QStringLiteral("A quest, but super."));
  QCOMPARE(quest.developer, QStringLiteral("Dev One"));
  QCOMPARE(quest.publisher, QStringLiteral("Pub One"));
  QCOMPARE(quest.genre, QStringLiteral("RPG"));
  QCOMPARE(quest.players, QStringLiteral("1"));
  QCOMPARE(quest.releaseDate, QStringLiteral("19940312T000000"));
  QVERIFY(snesPlan.launcher.launcherPath.isEmpty());
  QVERIFY(snesPlan.launcher.launchParameters.isEmpty());
  QVERIFY(snesPlan.launcher.launcherName.isEmpty());
  QVERIFY(snesPlan.launcher.corePath.isEmpty());
  QVERIFY(snesPlan.launcher.additionalLaunchers.isEmpty());

  const FolderGamelistPlan mdPlan = planFolderGamelist(md);
  QCOMPARE(mdPlan.slice.key, QStringLiteral("megadrive"));
  QCOMPARE(mdPlan.slice.displayName, QStringLiteral("megadrive"));
  QCOMPARE(mdPlan.slice.gameCount, 1);
  QCOMPARE(mdPlan.games.size(), 1);
  const FolderGamelistEntry &hedge = mdPlan.games.first();
  QCOMPARE(hedge.entry.title, QStringLiteral("Speedy Hedge"));
  QCOMPARE(hedge.entry.target, canonical(md + QStringLiteral("/sonic.md")));
  QCOMPARE(hedge.entry.coverPath, canonical(md + QStringLiteral("/media/box2dfront/sonic.png")));
  QCOMPARE(hedge.entry.logoPath, canonical(md + QStringLiteral("/media/wheel/sonic.png")));
  QCOMPARE(hedge.entry.heroPath, canonical(md + QStringLiteral("/media/fanart/sonic.png")));
  QCOMPARE(hedge.description, QStringLiteral("Fast."));
  QCOMPARE(hedge.developer, QStringLiteral("Dev Two"));
  QCOMPARE(hedge.publisher, QStringLiteral("Pub Two"));
  QCOMPARE(hedge.genre, QStringLiteral("Platform"));
  QCOMPARE(hedge.players, QStringLiteral("1-2"));
  QCOMPARE(hedge.releaseDate, QStringLiteral("19910623T000000"));
  QVERIFY(mdPlan.launcher.launcherPath.isEmpty());
  QVERIFY(mdPlan.launcher.launchParameters.isEmpty());
  QVERIFY(mdPlan.launcher.launcherName.isEmpty());

  // Neither plan leaks the other system's games.
  QVERIFY(!quest.entry.target.startsWith(canonical(md)));
  QVERIFY(!hedge.entry.target.startsWith(canonical(snes)));
}

void TestEmulationStationImportPlan::trailingSeparatorAndSymlinkKeepTheShortName() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString real = tmp.filePath(QStringLiteral("storage/sfc-dump"));
  QVERIFY(writeFile(real + QStringLiteral("/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(real + QStringLiteral("/Super Quest (USA).sfc"), "x"));

  const FolderGamelistPlan slashed = planFolderGamelist(real + QLatin1Char('/'));
  QCOMPARE(slashed.slice.key, QStringLiteral("sfc-dump"));
  QCOMPARE(slashed.games.size(), 1);

#ifdef Q_OS_UNIX
  QVERIFY(QDir().mkpath(tmp.filePath(QStringLiteral("roms"))));
  const QString link = tmp.filePath(QStringLiteral("roms/snes"));
  QVERIFY(QFile::link(real, link));
  const FolderGamelistPlan linked = planFolderGamelist(link);
  QCOMPARE(linked.slice.key, QStringLiteral("snes"));
  QCOMPARE(linked.games.size(), 1);
  QCOMPARE(linked.games.first().entry.target,
           canonical(real + QStringLiteral("/Super Quest (USA).sfc")));
#endif
}

void TestEmulationStationImportPlan::duplicateListingPlansOnce() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString nes = tmp.filePath(QStringLiteral("nes"));
  // Two spellings of one validated target, and a hidden first record: the
  // final visible record supplies everything (ES-DE: last record wins).
  QVERIFY(writeFile(nes + QStringLiteral("/gamelist.xml"), R"(<gameList>
  <game><path>./a.nes</path><name>First</name><desc>Old.</desc>
    <developer>Old Dev</developer><genre>Old Genre</genre><hidden>true</hidden></game>
  <game><path>a.nes</path><name>Second</name><desc>New.</desc>
    <developer>New Dev</developer><genre>New Genre</genre><players>2</players></game>
</gameList>)"));
  QVERIFY(writeFile(nes + QStringLiteral("/a.nes"), "x"));

  const FolderGamelistPlan plan = planFolderGamelist(nes);
  QCOMPARE(plan.games.size(), 1);
  QCOMPARE(plan.slice.gameCount, 1);
  const FolderGamelistEntry &game = plan.games.first();
  QCOMPARE(game.entry.title, QStringLiteral("Second"));
  QCOMPARE(game.entry.target, canonical(nes + QStringLiteral("/a.nes")));
  QCOMPARE(game.description, QStringLiteral("New."));
  QCOMPARE(game.developer, QStringLiteral("New Dev"));
  QCOMPARE(game.genre, QStringLiteral("New Genre"));
  QCOMPARE(game.players, QStringLiteral("2"));
}

void TestEmulationStationImportPlan::finalHiddenRecordHidesTheGame() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString nes = tmp.filePath(QStringLiteral("nes"));
  QVERIFY(writeFile(nes + QStringLiteral("/gamelist.xml"), R"(<gameList>
  <game><path>./a.nes</path><name>Visible First</name></game>
  <game><path>./b.nes</path><name>Kept</name></game>
  <game><path>./a.nes</path><name>Hidden Last</name><hidden>true</hidden></game>
</gameList>)"));
  QVERIFY(writeFile(nes + QStringLiteral("/a.nes"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/b.nes"), "x"));

  const FolderGamelistPlan plan = planFolderGamelist(nes);
  QCOMPARE(plan.games.size(), 1);
  QCOMPARE(plan.slice.gameCount, 1);
  QCOMPARE(plan.games.first().entry.title, QStringLiteral("Kept"));
  QCOMPARE(plan.games.first().entry.target, canonical(nes + QStringLiteral("/b.nes")));
}

void TestEmulationStationImportPlan::symlinkThenParentUsesOneSelectedDirectory() {
#ifdef Q_OS_UNIX
  // roms/link -> storage/inner, so "roms/link/../snes" is storage/snes on the
  // filesystem but roms/snes when cleaned lexically. Both are fixture folders
  // named snes, with the same ROM file name and different gamelist titles.
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString selected = tmp.filePath(QStringLiteral("storage/snes"));
  const QString decoy = tmp.filePath(QStringLiteral("roms/snes"));
  QVERIFY(QDir().mkpath(tmp.filePath(QStringLiteral("storage/inner"))));
  QVERIFY(writeFile(selected + QStringLiteral("/gamelist.xml"),
                    R"(<gameList><game><path>./game.sfc</path><name>Selected</name>)"
                    R"(<thumbnail>./cover.png</thumbnail></game></gameList>)"));
  QVERIFY(writeFile(selected + QStringLiteral("/game.sfc"), "x"));
  QVERIFY(writeFile(selected + QStringLiteral("/cover.png"), "x"));
  QVERIFY(writeFile(decoy + QStringLiteral("/gamelist.xml"),
                    R"(<gameList><game><path>./game.sfc</path><name>Decoy</name>)"
                    R"(<thumbnail>./cover.png</thumbnail></game></gameList>)"));
  QVERIFY(writeFile(decoy + QStringLiteral("/game.sfc"), "x"));
  QVERIFY(writeFile(decoy + QStringLiteral("/cover.png"), "x"));
  QVERIFY(QFile::link(tmp.filePath(QStringLiteral("storage/inner")),
                      tmp.filePath(QStringLiteral("roms/link"))));

  const QString given = tmp.filePath(QStringLiteral("roms/link/../snes"));
  for (const QString &path : QStringList{given, given + QStringLiteral("/")}) {
    const FolderGamelistPlan plan = planFolderGamelist(path);
    QCOMPARE(plan.slice.key, QStringLiteral("snes"));
    QCOMPARE(plan.slice.gameCount, 1);
    QCOMPARE(plan.games.size(), 1);
    QCOMPARE(plan.games.first().entry.title, QStringLiteral("Selected"));
    QCOMPARE(plan.games.first().entry.target, canonical(selected + QStringLiteral("/game.sfc")));
    QCOMPARE(plan.games.first().entry.coverPath,
             canonical(selected + QStringLiteral("/cover.png")));
  }

  // A trailing ".." names the directory it selects, not "..".
  const FolderGamelistPlan parent =
      planFolderGamelist(tmp.filePath(QStringLiteral("roms/link/..")));
  QCOMPARE(parent.slice.key, QStringLiteral("storage"));
#else
  QSKIP("directory symlinks need POSIX");
#endif
}

void TestEmulationStationImportPlan::unnamedListingFallsBackToFileBaseName() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString gb = tmp.filePath(QStringLiteral("gb"));
  QVERIFY(writeFile(gb + QStringLiteral("/gamelist.xml"),
                    R"(<gameList><game><path>./Tiny.Game.gb</path></game></gameList>)"));
  QVERIFY(writeFile(gb + QStringLiteral("/Tiny.Game.gb"), "x"));

  const FolderGamelistPlan plan = planFolderGamelist(gb);
  QCOMPARE(plan.games.size(), 1);
  QCOMPARE(plan.games.first().entry.title, QStringLiteral("Tiny.Game"));
  QVERIFY(plan.games.first().entry.coverPath.isEmpty());
  QVERIFY(plan.games.first().entry.logoPath.isEmpty());
  QVERIFY(plan.games.first().entry.heroPath.isEmpty());
}

void TestEmulationStationImportPlan::missingOrEmptyGamelistPlansNoGames() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString psx = tmp.filePath(QStringLiteral("psx"));
  QVERIFY(writeFile(psx + QStringLiteral("/game.cue"), "x"));

  const FolderGamelistPlan missing = planFolderGamelist(psx);
  QCOMPARE(missing.slice.key, QStringLiteral("psx"));
  QVERIFY(missing.games.isEmpty());
  QCOMPARE(missing.slice.gameCount, 0);

  QVERIFY(writeFile(psx + QStringLiteral("/gamelist.xml"), ""));
  const FolderGamelistPlan empty = planFolderGamelist(psx);
  QCOMPARE(empty.slice.key, QStringLiteral("psx"));
  QVERIFY(empty.games.isEmpty());
}

void TestEmulationStationImportPlan::unnamedOrFileRootPlansNothing() {
  const FolderGamelistPlan none = planFolderGamelist(QString());
  QVERIFY(none.slice.key.isEmpty());
  QVERIFY(none.games.isEmpty());

  const FolderGamelistPlan root = planFolderGamelist(QStringLiteral("/"));
  QVERIFY(root.slice.key.isEmpty());
  QVERIFY(root.games.isEmpty());

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString notADir = tmp.filePath(QStringLiteral("snes"));
  QVERIFY(writeFile(notADir, kBatoceraSnes));
  const FolderGamelistPlan file = planFolderGamelist(notADir, notADir);
  QVERIFY(file.games.isEmpty());
  QCOMPARE(file.slice.gameCount, 0);
}

void TestEmulationStationImportPlan::explicitGamelistPathIsUsed() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("snes"));
  QVERIFY(writeFile(snes + QStringLiteral("/Super Quest (USA).sfc"), "x"));
  const QString elsewhere = tmp.filePath(QStringLiteral("lists/snes.xml"));
  QVERIFY(writeFile(elsewhere, kBatoceraSnes));

  QVERIFY(planFolderGamelist(snes).games.isEmpty());
  const FolderGamelistPlan plan = planFolderGamelist(snes, elsewhere);
  QCOMPARE(plan.slice.key, QStringLiteral("snes"));
  QCOMPARE(plan.games.size(), 1);
  QCOMPARE(plan.games.first().entry.target,
           canonical(snes + QStringLiteral("/Super Quest (USA).sfc")));
}

QTEST_MAIN(TestEmulationStationImportPlan)
#include "test_emulationstationimportplan.moc"
