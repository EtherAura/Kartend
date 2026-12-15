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

#include "kartlink.h"
#include "launcherimportservice.h"

using LauncherImportService::FolderGamelistEntry;
using LauncherImportService::FolderGamelistPlan;
using LauncherImportService::planFolderGamelist;
using LauncherImportService::syncFolderGamelist;
using LauncherImportService::SyncResult;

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
  void missingOrEmptyGamelistPlansTheFolderRomFiles();
  void unnamedOrFileRootPlansNothing();
  void explicitGamelistPathIsUsed();
  void lastVisibleRecordWins();
  void colonEndedFolderWithTrailingSeparatorKeepsItsName();
  void romsRootPlansOneSlicePerSystem();
  void romsRootSkipsNonSystemFoldersAndDoesNotRecurse();
  void blankMissingOrFileRomsRootPlansNothing();
  void romsRootRefusesSystemLinkOutsideTheRoot();
  void unlistedRomsFollowListedOnesByFileName();
  void unlistedLinksAreConfinedAndPlannedOnce();
  void romsRootPlansRomFolderWithoutGamelist();
  void folderSyncWritesVisibleAndUnlistedStubsWithArt();
  void folderResyncAddsAndRemovesOnlyItsOwnStubs();
  void folderSyncArtIsFillMissing();
  void folderSyncsOfTwoSystemsKeepEachOthersStubs();
  void folderSyncOfMissingOrFileRootTouchesNothing();
  void syncSourceRefusesFolderSourceAndKeepsItsStubs();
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

  // Listed games first, then the unlisted ROM by its file name; the hidden one
  // stays out although its file exists.
  const FolderGamelistPlan snesPlan = planFolderGamelist(snes);
  QCOMPARE(snesPlan.slice.key, QStringLiteral("snes"));
  QCOMPARE(snesPlan.slice.displayName, QStringLiteral("snes"));
  QCOMPARE(snesPlan.slice.gameCount, 2);
  QCOMPARE(snesPlan.games.size(), 2);
  QCOMPARE(snesPlan.games.at(1).entry.title, QStringLiteral("Unlisted"));
  QCOMPARE(snesPlan.games.at(1).entry.target, canonical(snes + QStringLiteral("/Unlisted.sfc")));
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
  QCOMPARE(mdPlan.slice.gameCount, 2);
  QCOMPARE(mdPlan.games.size(), 2);
  QCOMPARE(mdPlan.games.at(1).entry.title, QStringLiteral("extra"));
  QCOMPARE(mdPlan.games.at(1).entry.target, canonical(md + QStringLiteral("/extra.md")));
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

void TestEmulationStationImportPlan::missingOrEmptyGamelistPlansTheFolderRomFiles() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  // No gamelist and no ROM file (a non-ROM file only): nothing to plan.
  const QString bare = tmp.filePath(QStringLiteral("saturn"));
  QVERIFY(writeFile(bare + QStringLiteral("/readme.txt"), "x"));
  const FolderGamelistPlan nothing = planFolderGamelist(bare);
  QCOMPARE(nothing.slice.key, QStringLiteral("saturn"));
  QVERIFY(nothing.games.isEmpty());
  QCOMPARE(nothing.slice.gameCount, 0);

  const QString psx = tmp.filePath(QStringLiteral("psx"));
  QVERIFY(writeFile(psx + QStringLiteral("/game.cue"), "x"));
  QVERIFY(writeFile(psx + QStringLiteral("/Another.Disc.CHD"), "x"));

  // Missing gamelist, then an empty one: both plan the ROM files by file name.
  for (const bool withEmptyList : {false, true}) {
    if (withEmptyList) {
      QVERIFY(writeFile(psx + QStringLiteral("/gamelist.xml"), ""));
    }
    const FolderGamelistPlan plan = planFolderGamelist(psx);
    QCOMPARE(plan.slice.key, QStringLiteral("psx"));
    QCOMPARE(plan.slice.gameCount, 2);
    QCOMPARE(plan.games.size(), 2);
    QCOMPARE(plan.games.at(0).entry.title, QStringLiteral("Another.Disc"));
    QCOMPARE(plan.games.at(0).entry.target, canonical(psx + QStringLiteral("/Another.Disc.CHD")));
    QCOMPARE(plan.games.at(1).entry.title, QStringLiteral("game"));
    QCOMPARE(plan.games.at(1).entry.target, canonical(psx + QStringLiteral("/game.cue")));
  }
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

  // Without the list the ROM is planned by its file name only; with it, the
  // record supplies the title.
  const FolderGamelistPlan unlisted = planFolderGamelist(snes);
  QCOMPARE(unlisted.games.size(), 1);
  QCOMPARE(unlisted.games.first().entry.title, QStringLiteral("Super Quest (USA)"));
  QVERIFY(unlisted.games.first().description.isEmpty());
  const FolderGamelistPlan plan = planFolderGamelist(snes, elsewhere);
  QCOMPARE(plan.games.first().entry.title, QStringLiteral("Super Quest"));
  QCOMPARE(plan.slice.key, QStringLiteral("snes"));
  QCOMPARE(plan.games.size(), 1);
  QCOMPARE(plan.games.first().entry.target,
           canonical(snes + QStringLiteral("/Super Quest (USA).sfc")));
}

void TestEmulationStationImportPlan::lastVisibleRecordWins() {
  // Two VISIBLE records for one ROM, every field different: the later one
  // supplies all of it, art included, with no hidden record involved.
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString nes = tmp.filePath(QStringLiteral("nes"));
  QVERIFY(writeFile(nes + QStringLiteral("/gamelist.xml"), R"(<gameList>
  <game><path>./a.nes</path><name>Early</name><desc>Early desc.</desc>
    <developer>Early Dev</developer><publisher>Early Pub</publisher>
    <genre>Early Genre</genre><players>1</players><releasedate>19850101T000000</releasedate>
    <thumbnail>./early-cover.png</thumbnail><marquee>./early-logo.png</marquee>
    <image>./early-hero.png</image></game>
  <game><path>./a.nes</path><name>Late</name><desc>Late desc.</desc>
    <developer>Late Dev</developer><publisher>Late Pub</publisher>
    <genre>Late Genre</genre><players>2</players><releasedate>19900101T000000</releasedate>
    <thumbnail>./late-cover.png</thumbnail><marquee>./late-logo.png</marquee>
    <image>./late-hero.png</image></game>
</gameList>)"));
  QVERIFY(writeFile(nes + QStringLiteral("/a.nes"), "x"));
  for (const char *art :
       {"early-cover", "early-logo", "early-hero", "late-cover", "late-logo", "late-hero"}) {
    QVERIFY(writeFile(nes + QLatin1Char('/') + QLatin1String(art) + QStringLiteral(".png"), "x"));
  }

  const FolderGamelistPlan plan = planFolderGamelist(nes);
  QCOMPARE(plan.games.size(), 1);
  QCOMPARE(plan.slice.gameCount, 1);
  const FolderGamelistEntry &game = plan.games.first();
  QCOMPARE(game.entry.title, QStringLiteral("Late"));
  QCOMPARE(game.entry.target, canonical(nes + QStringLiteral("/a.nes")));
  QCOMPARE(game.description, QStringLiteral("Late desc."));
  QCOMPARE(game.developer, QStringLiteral("Late Dev"));
  QCOMPARE(game.publisher, QStringLiteral("Late Pub"));
  QCOMPARE(game.genre, QStringLiteral("Late Genre"));
  QCOMPARE(game.players, QStringLiteral("2"));
  QCOMPARE(game.releaseDate, QStringLiteral("19900101T000000"));
  QCOMPARE(game.entry.coverPath, canonical(nes + QStringLiteral("/late-cover.png")));
  QCOMPARE(game.entry.logoPath, canonical(nes + QStringLiteral("/late-logo.png")));
  QCOMPARE(game.entry.heroPath, canonical(nes + QStringLiteral("/late-hero.png")));
}

void TestEmulationStationImportPlan::colonEndedFolderWithTrailingSeparatorKeepsItsName() {
#ifdef Q_OS_WIN
  // Windows has no "snes:" folder; there the exception is the drive root,
  // which still names no system.
  const FolderGamelistPlan drive = planFolderGamelist(QDir::rootPath());
  QVERIFY(drive.slice.key.isEmpty());
  QVERIFY(drive.games.isEmpty());
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString colon = tmp.filePath(QStringLiteral("roms/snes:"));
  QVERIFY(writeFile(colon + QStringLiteral("/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(colon + QStringLiteral("/Super Quest (USA).sfc"), "x"));
  for (const QString &given : {colon, colon + QStringLiteral("/"), colon + QStringLiteral("//")}) {
    const FolderGamelistPlan plan = planFolderGamelist(given);
    QCOMPARE(plan.slice.key, QStringLiteral("snes:"));
    QCOMPARE(plan.slice.displayName, QStringLiteral("snes:"));
    QCOMPARE(plan.games.size(), 1);
    QCOMPARE(plan.games.first().entry.target,
             canonical(colon + QStringLiteral("/Super Quest (USA).sfc")));
  }
  // "/" itself is still unnamed.
  QVERIFY(planFolderGamelist(QStringLiteral("//")).slice.key.isEmpty());
#endif
}

namespace {

// Stages roms/snes (Batocera tags) and roms/megadrive (RetroPie / Skyscraper
// fallback tags) under `romsRoot`, each with a hidden and an unlisted ROM.
bool stageTwoSystems(const QString &romsRoot) {
  const QString snes = romsRoot + QStringLiteral("/snes");
  const QString md = romsRoot + QStringLiteral("/megadrive");
  return writeFile(snes + QStringLiteral("/gamelist.xml"), kBatoceraSnes) &&
         writeFile(snes + QStringLiteral("/Super Quest (USA).sfc"), "x") &&
         writeFile(snes + QStringLiteral("/Hidden Thing.sfc"), "x") &&
         writeFile(snes + QStringLiteral("/Unlisted.sfc"), "x") &&
         writeFile(snes + QStringLiteral("/images/Super Quest (USA)-thumb.png"), "x") &&
         writeFile(snes + QStringLiteral("/images/Super Quest (USA)-marquee.png"), "x") &&
         writeFile(snes + QStringLiteral("/images/Super Quest (USA)-image.png"), "x") &&
         writeFile(md + QStringLiteral("/gamelist.xml"), kRetroPieMegadrive) &&
         writeFile(md + QStringLiteral("/sonic.md"), "x") &&
         writeFile(md + QStringLiteral("/secret.md"), "x") &&
         writeFile(md + QStringLiteral("/extra.md"), "x") &&
         writeFile(md + QStringLiteral("/media/box2dfront/sonic.png"), "x") &&
         writeFile(md + QStringLiteral("/media/wheel/sonic.png"), "x") &&
         writeFile(md + QStringLiteral("/media/fanart/sonic.png"), "x");
}

} // namespace

void TestEmulationStationImportPlan::romsRootPlansOneSlicePerSystem() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString roms = tmp.filePath(QStringLiteral("roms"));
  QVERIFY(stageTwoSystems(roms));
  const QString snes = roms + QStringLiteral("/snes");
  const QString md = roms + QStringLiteral("/megadrive");

  QStringList givenRoots{roms, roms + QStringLiteral("/")};
#ifdef Q_OS_UNIX
  // A symlinked ROMs root plans the same systems under the same names.
  const QString rootLink = tmp.filePath(QStringLiteral("roms-link"));
  QVERIFY(QFile::link(roms, rootLink));
  givenRoots.append(rootLink);
#endif
  for (const QString &given : givenRoots) {
    const QList<FolderGamelistPlan> plans = LauncherImportService::planGamelistRomsRoot(given);
    QCOMPARE(plans.size(), 2);

    // Deterministic order by folder name: megadrive before snes.
    const FolderGamelistPlan &mdPlan = plans.at(0);
    QCOMPARE(mdPlan.slice.key, QStringLiteral("megadrive"));
    QCOMPARE(mdPlan.slice.displayName, QStringLiteral("megadrive"));
    QCOMPARE(mdPlan.slice.gameCount, 2); // sonic (listed) + extra (unlisted)
    QCOMPARE(mdPlan.games.size(), 2);
    QCOMPARE(mdPlan.games.at(1).entry.target, canonical(md + QStringLiteral("/extra.md")));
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

    const FolderGamelistPlan &snesPlan = plans.at(1);
    QCOMPARE(snesPlan.slice.key, QStringLiteral("snes"));
    QCOMPARE(snesPlan.slice.displayName, QStringLiteral("snes"));
    QCOMPARE(snesPlan.slice.gameCount, 2); // Super Quest (listed) + Unlisted
    QCOMPARE(snesPlan.games.size(), 2);
    QCOMPARE(snesPlan.games.at(1).entry.target, canonical(snes + QStringLiteral("/Unlisted.sfc")));
    const FolderGamelistEntry &quest = snesPlan.games.first();
    QCOMPARE(quest.entry.title, QStringLiteral("Super Quest"));
    QCOMPARE(quest.entry.target, canonical(snes + QStringLiteral("/Super Quest (USA).sfc")));
    QCOMPARE(quest.entry.coverPath,
             canonical(snes + QStringLiteral("/images/Super Quest (USA)-thumb.png")));
    QCOMPARE(quest.entry.logoPath,
             canonical(snes + QStringLiteral("/images/Super Quest (USA)-marquee.png")));
    QCOMPARE(quest.entry.heroPath,
             canonical(snes + QStringLiteral("/images/Super Quest (USA)-image.png")));
    QCOMPARE(quest.description, QStringLiteral("A quest, but super."));
    QCOMPARE(quest.developer, QStringLiteral("Dev One"));
    QCOMPARE(quest.publisher, QStringLiteral("Pub One"));
    QCOMPARE(quest.genre, QStringLiteral("RPG"));
    QCOMPARE(quest.players, QStringLiteral("1"));
    QCOMPARE(quest.releaseDate, QStringLiteral("19940312T000000"));
    QVERIFY(snesPlan.launcher.launcherPath.isEmpty());

    // Each plan carries only its own system's ROMs and art.
    const QString mdPrefix = canonical(md) + QLatin1Char('/');
    const QString snesPrefix = canonical(snes) + QLatin1Char('/');
    for (const QString &path :
         {hedge.entry.target, hedge.entry.coverPath, hedge.entry.logoPath, hedge.entry.heroPath}) {
      QVERIFY2(path.startsWith(mdPrefix), qPrintable(path));
    }
    for (const QString &path :
         {quest.entry.target, quest.entry.coverPath, quest.entry.logoPath, quest.entry.heroPath}) {
      QVERIFY2(path.startsWith(snesPrefix), qPrintable(path));
    }
  }
}

void TestEmulationStationImportPlan::romsRootSkipsNonSystemFoldersAndDoesNotRecurse() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString roms = tmp.filePath(QStringLiteral("roms"));
  QVERIFY(stageTwoSystems(roms));
  // An empty folder, a folder of non-ROM files without a gamelist, one whose
  // gamelist lists only a hidden game (its file present), one whose gamelist
  // lists only missing ROMs, a stray file named like a system, a dot-named
  // folder with a valid gamelist and ROM (skipped by its name, which on Windows
  // sets no hidden attribute), and a valid system folder one level too deep:
  // none is a planned system.
  QVERIFY(QDir().mkpath(roms + QStringLiteral("/empty")));
  QVERIFY(writeFile(roms + QStringLiteral("/bios/readme.txt"), "x"));
  QVERIFY(writeFile(roms + QStringLiteral("/bios/images/cover.png"), "x"));
  QVERIFY(
      writeFile(roms + QStringLiteral("/ports/gamelist.xml"),
                R"(<gameList><game><path>./p.sh</path><hidden>true</hidden></game></gameList>)"));
  QVERIFY(writeFile(roms + QStringLiteral("/ports/p.sh"), "x"));
  QVERIFY(writeFile(roms + QStringLiteral("/gb/gamelist.xml"),
                    R"(<gameList><game><path>./gone.gb</path></game></gameList>)"));
  QVERIFY(writeFile(roms + QStringLiteral("/nes"), kBatoceraSnes));
  QVERIFY(writeFile(roms + QStringLiteral("/.cache/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(roms + QStringLiteral("/.cache/Super Quest (USA).sfc"), "x"));
  QVERIFY(writeFile(roms + QStringLiteral("/collections/n64/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(roms + QStringLiteral("/collections/n64/Super Quest (USA).sfc"), "x"));
  // A gamelist sitting directly in the root is not a system either.
  QVERIFY(writeFile(roms + QStringLiteral("/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(roms + QStringLiteral("/Super Quest (USA).sfc"), "x"));

  const QList<FolderGamelistPlan> plans = LauncherImportService::planGamelistRomsRoot(roms);
  QStringList keys;
  for (const FolderGamelistPlan &plan : plans) {
    keys.append(plan.slice.key);
  }
  QCOMPARE(keys, (QStringList{QStringLiteral("megadrive"), QStringLiteral("snes")}));

  // A root holding only non-system folders plans nothing.
  QTemporaryDir bare;
  QVERIFY(bare.isValid());
  QVERIFY(QDir().mkpath(bare.filePath(QStringLiteral("empty"))));
  QVERIFY(writeFile(bare.filePath(QStringLiteral("bios/readme.txt")), "x"));
  QVERIFY(LauncherImportService::planGamelistRomsRoot(bare.path()).isEmpty());
}

void TestEmulationStationImportPlan::blankMissingOrFileRomsRootPlansNothing() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  // The current directory IS a valid ROMs root, so a blank root taken as "."
  // would plan two systems here.
  QVERIFY(stageTwoSystems(tmp.path()));
  const QString previous = QDir::currentPath();
  QVERIFY(QDir::setCurrent(tmp.path()));
  const qsizetype fromBlank = LauncherImportService::planGamelistRomsRoot(QString()).size();
  const qsizetype fromSpaces =
      LauncherImportService::planGamelistRomsRoot(QStringLiteral("  ")).size();
  const qsizetype fromNewline =
      LauncherImportService::planGamelistRomsRoot(QStringLiteral("\n")).size();
  const qsizetype fromDot = LauncherImportService::planGamelistRomsRoot(QStringLiteral(".")).size();
  QVERIFY(QDir::setCurrent(previous));
  QCOMPARE(fromBlank, 0);
  QCOMPARE(fromSpaces, 0);
  QCOMPARE(fromNewline, 0);
  QCOMPARE(fromDot, 2); // an explicit "." is a real choice and still works

  QVERIFY(LauncherImportService::planGamelistRomsRoot(tmp.filePath(QStringLiteral("missing")))
              .isEmpty());
  // A system folder or a gamelist file given as the root is not a ROMs root.
  QVERIFY(
      LauncherImportService::planGamelistRomsRoot(tmp.filePath(QStringLiteral("snes/gamelist.xml")))
          .isEmpty());
  QVERIFY(
      LauncherImportService::planGamelistRomsRoot(tmp.filePath(QStringLiteral("snes"))).isEmpty());
}

void TestEmulationStationImportPlan::romsRootRefusesSystemLinkOutsideTheRoot() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString roms = tmp.filePath(QStringLiteral("roms"));
  QVERIFY(stageTwoSystems(roms));
#ifdef Q_OS_UNIX
  // roms/n64 -> outside/n64, a valid system folder outside the chosen root,
  // and roms/loop -> roms itself: neither is planned.
  const QString outside = tmp.filePath(QStringLiteral("outside/n64"));
  QVERIFY(writeFile(outside + QStringLiteral("/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(outside + QStringLiteral("/Super Quest (USA).sfc"), "x"));
  QVERIFY(QFile::link(outside, roms + QStringLiteral("/n64")));
  QVERIFY(QFile::link(roms, roms + QStringLiteral("/loop")));
  QVERIFY(
      QFile::link(roms + QStringLiteral("/snes/gamelist.xml"), roms + QStringLiteral("/filelink")));
  // An in-root link to a system folder keeps its own short name.
  QVERIFY(QDir().mkpath(roms + QStringLiteral("/storage")));
  QVERIFY(writeFile(roms + QStringLiteral("/storage/psx-real/gamelist.xml"), kBatoceraSnes));
  QVERIFY(writeFile(roms + QStringLiteral("/storage/psx-real/Super Quest (USA).sfc"), "x"));
  QVERIFY(QFile::link(roms + QStringLiteral("/storage/psx-real"), roms + QStringLiteral("/psx")));
#endif

  const QList<FolderGamelistPlan> plans = LauncherImportService::planGamelistRomsRoot(roms);
  QStringList keys;
  for (const FolderGamelistPlan &plan : plans) {
    keys.append(plan.slice.key);
    for (const FolderGamelistEntry &game : plan.games) {
      QVERIFY2(game.entry.target.startsWith(canonical(roms) + QLatin1Char('/')),
               qPrintable(game.entry.target));
    }
  }
#ifdef Q_OS_UNIX
  QCOMPARE(keys, (QStringList{QStringLiteral("megadrive"), QStringLiteral("psx"),
                              QStringLiteral("snes")}));
#else
  QCOMPARE(keys, (QStringList{QStringLiteral("megadrive"), QStringLiteral("snes")}));
#endif
}

void TestEmulationStationImportPlan::unlistedRomsFollowListedOnesByFileName() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString nes = tmp.filePath(QStringLiteral("nes"));
  // b.nes is listed (as "./b.nes"), h.nes is listed but finally hidden.
  QVERIFY(writeFile(nes + QStringLiteral("/gamelist.xml"), R"(<gameList>
  <game><path>./b.nes</path><name>Listed B</name><desc>Bee.</desc>
    <thumbnail>./images/b.png</thumbnail></game>
  <game><path>h.nes</path><name>Shown First</name></game>
  <game><path>./h.nes</path><name>Hidden Last</name><hidden>true</hidden></game>
</gameList>)"));
  QVERIFY(writeFile(nes + QStringLiteral("/b.nes"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/h.nes"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/images/b.png"), "x"));
  // Unlisted ROMs, out of order on disk and with an upper-case suffix and a
  // multi-dot name.
  QVERIFY(writeFile(nes + QStringLiteral("/z last.nes"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/A First.NES"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/m.v1.1.zip"), "x"));
  // Not ROMs: non-ROM suffixes, a suffix that merely contains "nes", the
  // gamelist and art, a hidden dot-file, a ROM one folder down, and a
  // directory named like a ROM.
  QVERIFY(writeFile(nes + QStringLiteral("/readme.txt"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/c.nes.bak"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/c.nesx"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/images/cover.nes"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/sub/deep.nes"), "x"));
  QVERIFY(QDir().mkpath(nes + QStringLiteral("/folder.nes")));
#ifdef Q_OS_UNIX
  QVERIFY(writeFile(nes + QStringLiteral("/.dotted.nes"), "x"));
#endif

  const FolderGamelistPlan plan = planFolderGamelist(nes);
  QStringList titles;
  QStringList targets;
  for (const FolderGamelistEntry &game : plan.games) {
    titles.append(game.entry.title);
    targets.append(game.entry.target);
  }
  QCOMPARE(titles, (QStringList{QStringLiteral("Listed B"), QStringLiteral("A First"),
                                QStringLiteral("m.v1.1"), QStringLiteral("z last")}));
  QCOMPARE(targets, (QStringList{canonical(nes + QStringLiteral("/b.nes")),
                                 canonical(nes + QStringLiteral("/A First.NES")),
                                 canonical(nes + QStringLiteral("/m.v1.1.zip")),
                                 canonical(nes + QStringLiteral("/z last.nes"))}));
  QCOMPARE(plan.slice.gameCount, 4);

  // The listed ROM keeps its record's metadata; an unlisted one has none.
  QCOMPARE(plan.games.at(0).description, QStringLiteral("Bee."));
  QCOMPARE(plan.games.at(0).entry.coverPath, canonical(nes + QStringLiteral("/images/b.png")));
  for (qsizetype i = 1; i < plan.games.size(); ++i) {
    const FolderGamelistEntry &game = plan.games.at(i);
    QVERIFY(game.entry.coverPath.isEmpty());
    QVERIFY(game.entry.logoPath.isEmpty());
    QVERIFY(game.entry.heroPath.isEmpty());
    QVERIFY(game.entry.videoPath.isEmpty());
    QVERIFY(game.description.isEmpty());
    QVERIFY(game.developer.isEmpty());
    QVERIFY(game.publisher.isEmpty());
    QVERIFY(game.genre.isEmpty());
    QVERIFY(game.players.isEmpty());
    QVERIFY(game.releaseDate.isEmpty());
  }
}

void TestEmulationStationImportPlan::unlistedLinksAreConfinedAndPlannedOnce() {
#ifdef Q_OS_UNIX
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString nes = tmp.filePath(QStringLiteral("roms/nes"));
  QVERIFY(
      writeFile(nes + QStringLiteral("/gamelist.xml"),
                R"(<gameList><game><path>./a.nes</path><name>Listed</name></game></gameList>)"));
  QVERIFY(writeFile(nes + QStringLiteral("/a.nes"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/c.nes"), "x"));
  QVERIFY(writeFile(nes + QStringLiteral("/store/kept.nes"), "x"));
  // A real ROM outside the system folder (one in the sibling system too).
  QVERIFY(writeFile(tmp.filePath(QStringLiteral("outside/evil.nes")), "x"));
  QVERIFY(writeFile(tmp.filePath(QStringLiteral("roms/snes/other.sfc")), "x"));
  QVERIFY(QFile::link(tmp.filePath(QStringLiteral("outside/evil.nes")),
                      nes + QStringLiteral("/escape.nes")));
  QVERIFY(QFile::link(tmp.filePath(QStringLiteral("roms/snes/other.sfc")),
                      nes + QStringLiteral("/sibling.nes")));
  // Another name for the LISTED ROM: never planned again.
  QVERIFY(QFile::link(nes + QStringLiteral("/a.nes"), nes + QStringLiteral("/alias-of-a.nes")));
  // Another name for an UNLISTED ROM: planned once, under the first file name.
  QVERIFY(QFile::link(nes + QStringLiteral("/c.nes"), nes + QStringLiteral("/d-alias.nes")));
  // An in-folder link to a ROM in a subfolder is admitted.
  QVERIFY(QFile::link(nes + QStringLiteral("/store/kept.nes"), nes + QStringLiteral("/kept.nes")));
  // Dangling, and a link to a directory named like a ROM.
  QVERIFY(QFile::link(nes + QStringLiteral("/gone.nes"), nes + QStringLiteral("/dangling.nes")));
  QVERIFY(QFile::link(nes + QStringLiteral("/store"), nes + QStringLiteral("/dirlink.nes")));
  // A newline inside a file name is still one name.
  QVERIFY(writeFile(nes + QStringLiteral("/two\nlines.nes"), "x"));

  const FolderGamelistPlan plan = planFolderGamelist(nes);
  QStringList titles;
  QStringList targets;
  for (const FolderGamelistEntry &game : plan.games) {
    titles.append(game.entry.title);
    targets.append(game.entry.target);
    QVERIFY2(game.entry.target.startsWith(canonical(nes) + QLatin1Char('/')),
             qPrintable(game.entry.target));
  }
  QCOMPARE(titles, (QStringList{QStringLiteral("Listed"), QStringLiteral("c"),
                                QStringLiteral("kept"), QStringLiteral("two\nlines")}));
  QCOMPARE(targets, (QStringList{canonical(nes + QStringLiteral("/a.nes")),
                                 canonical(nes + QStringLiteral("/c.nes")),
                                 canonical(nes + QStringLiteral("/store/kept.nes")),
                                 canonical(nes + QStringLiteral("/two\nlines.nes"))}));
  QCOMPARE(plan.slice.gameCount, 4);
#else
  QSKIP("file symlinks need POSIX");
#endif
}

void TestEmulationStationImportPlan::romsRootPlansRomFolderWithoutGamelist() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString roms = tmp.filePath(QStringLiteral("roms"));
  // psx: ROMs and no gamelist.xml at all. docs: neither ROMs nor a gamelist.
  // ports: a gamelist whose only game, present on disk, is finally hidden.
  QVERIFY(writeFile(roms + QStringLiteral("/psx/Disc Game.cue"), "x"));
  QVERIFY(writeFile(roms + QStringLiteral("/psx/Disc Game.bin"), "x"));
  QVERIFY(writeFile(roms + QStringLiteral("/docs/readme.txt"), "x"));
  QVERIFY(writeFile(roms + QStringLiteral("/docs/deeper/hidden.nes"), "x"));
  QVERIFY(
      writeFile(roms + QStringLiteral("/ports/gamelist.xml"),
                R"(<gameList><game><path>./p.sh</path><hidden>true</hidden></game></gameList>)"));
  QVERIFY(writeFile(roms + QStringLiteral("/ports/p.sh"), "x"));

  const QList<FolderGamelistPlan> plans = LauncherImportService::planGamelistRomsRoot(roms);
  QCOMPARE(plans.size(), 1);
  const FolderGamelistPlan &psx = plans.first();
  QCOMPARE(psx.slice.key, QStringLiteral("psx"));
  QCOMPARE(psx.slice.gameCount, 2);
  QCOMPARE(psx.games.size(), 2);
  QCOMPARE(psx.games.at(0).entry.title, QStringLiteral("Disc Game"));
  QCOMPARE(psx.games.at(0).entry.target, canonical(roms + QStringLiteral("/psx/Disc Game.bin")));
  QCOMPARE(psx.games.at(1).entry.title, QStringLiteral("Disc Game"));
  QCOMPARE(psx.games.at(1).entry.target, canonical(roms + QStringLiteral("/psx/Disc Game.cue")));
}

// --- syncFolderGamelist: one planned system folder synced into stubs + art ---

namespace {

// One snes folder: a listed game with cover/logo/hero, a hidden listed game
// whose file exists, and an unlisted ROM. Media bytes differ per kind so a
// test can tell which file landed in which artwork slot.
bool stageSnesFolder(const QString &snes) {
  return writeFile(snes + QStringLiteral("/gamelist.xml"), kBatoceraSnes) &&
         writeFile(snes + QStringLiteral("/Super Quest (USA).sfc"), "x") &&
         writeFile(snes + QStringLiteral("/Hidden Thing.sfc"), "x") &&
         writeFile(snes + QStringLiteral("/Unlisted.sfc"), "x") &&
         writeFile(snes + QStringLiteral("/images/Super Quest (USA)-thumb.png"), "cover") &&
         writeFile(snes + QStringLiteral("/images/Super Quest (USA)-marquee.png"), "logo") &&
         writeFile(snes + QStringLiteral("/images/Super Quest (USA)-image.png"), "hero");
}

QStringList stubNames(const QString &stubDir) {
  QStringList names = QDir(stubDir).entryList(
      {QStringLiteral("*.") + QLatin1String(KartLink::kExtension)}, QDir::Files, QDir::Name);
  return names;
}

QString stub(const QString &baseName) {
  return baseName + QLatin1Char('.') + QLatin1String(KartLink::kExtension);
}

QByteArray readAll(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return {};
  }
  return file.readAll();
}

} // namespace

void TestEmulationStationImportPlan::folderSyncWritesVisibleAndUnlistedStubsWithArt() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("roms/snes"));
  QVERIFY(stageSnesFolder(snes));
  const QString stubDir = tmp.filePath(QStringLiteral("managed/_snes/games"));
  const QString artDir = tmp.filePath(QStringLiteral("managed/_snes/artwork"));

  const SyncResult result = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY2(result.errors.isEmpty(), qPrintable(result.errors.join(QLatin1Char('\n'))));
  QCOMPARE(result.written, 2);
  QCOMPARE(result.removed, 0);
  QCOMPARE(result.totalPresent(), 2);
  QCOMPARE(result.artworkCopied, 3);
  // One stub per visible and unlisted game; none for the hidden one.
  QCOMPARE(stubNames(stubDir),
           QStringList({stub(QStringLiteral("Super Quest")), stub(QStringLiteral("Unlisted"))}));

  const auto quest =
      KartLink::read(stubDir + QLatin1Char('/') + stub(QStringLiteral("Super Quest")));
  QVERIFY(!quest.isError());
  QCOMPARE(quest.value().source, QLatin1String(LauncherImportService::kSourceEsFolder));
  QCOMPARE(quest.value().target, canonical(snes + QStringLiteral("/Super Quest (USA).sfc")));
  QCOMPARE(quest.value().title, QStringLiteral("Super Quest"));
  QVERIFY(quest.value().args.isEmpty());
  const auto unlisted =
      KartLink::read(stubDir + QLatin1Char('/') + stub(QStringLiteral("Unlisted")));
  QVERIFY(!unlisted.isError());
  QCOMPARE(unlisted.value().source, QLatin1String(LauncherImportService::kSourceEsFolder));
  QCOMPARE(unlisted.value().target, canonical(snes + QStringLiteral("/Unlisted.sfc")));

  // Cover → front, logo (marquee) → logo, hero (image) → fanart, named by the
  // stub's basename; the unlisted game has no art.
  QCOMPARE(readAll(artDir + QStringLiteral("/front/Super Quest.png")), QByteArray("cover"));
  QCOMPARE(readAll(artDir + QStringLiteral("/logo/Super Quest.png")), QByteArray("logo"));
  QCOMPARE(readAll(artDir + QStringLiteral("/fanart/Super Quest.png")), QByteArray("hero"));
  QCOMPARE(QDir(artDir + QStringLiteral("/front")).entryList(QDir::Files).size(), 1);
  QVERIFY(!QFileInfo::exists(artDir + QStringLiteral("/video")));

  // A second sync of an unchanged folder rewrites nothing.
  const SyncResult again = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(again.errors.isEmpty());
  QCOMPARE(again.written, 0);
  QCOMPARE(again.removed, 0);
  QCOMPARE(again.unchanged, 2);
  QCOMPARE(again.artworkCopied, 0);
}

void TestEmulationStationImportPlan::folderResyncAddsAndRemovesOnlyItsOwnStubs() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("roms/snes"));
  QVERIFY(stageSnesFolder(snes));
  const QString stubDir = tmp.filePath(QStringLiteral("managed/_snes/games"));
  const QString artDir = tmp.filePath(QStringLiteral("managed/_snes/artwork"));
  QVERIFY(syncFolderGamelist(snes, stubDir, artDir).errors.isEmpty());

  // Stubs this source does not own, in the same folder: the ES-DE source's,
  // and a hand-made one with no source at all.
  KartLink::LinkData esde;
  esde.source = QLatin1String(LauncherImportService::kSourceEsde);
  esde.target = snes + QStringLiteral("/Elsewhere.sfc");
  esde.title = QStringLiteral("Elsewhere");
  QVERIFY(KartLink::write(stubDir + QLatin1Char('/') + stub(QStringLiteral("Elsewhere")), esde));
  KartLink::LinkData handMade;
  handMade.target = snes + QStringLiteral("/Mine.sfc");
  handMade.title = QStringLiteral("Mine");
  QVERIFY(KartLink::write(stubDir + QLatin1Char('/') + stub(QStringLiteral("Mine")), handMade));

  // Drop the listed game's record and file.
  QVERIFY(writeFile(snes + QStringLiteral("/gamelist.xml"), R"(<gameList>
  <game><path>./Hidden Thing.sfc</path><name>Hidden Thing</name><hidden>true</hidden></game>
</gameList>)"));
  QVERIFY(QFile::remove(snes + QStringLiteral("/Super Quest (USA).sfc")));

  const SyncResult removed = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(removed.errors.isEmpty());
  QCOMPARE(removed.removed, 1);
  QCOMPARE(removed.written, 0);
  QCOMPARE(removed.unchanged, 1);
  QCOMPARE(stubNames(stubDir),
           QStringList({stub(QStringLiteral("Elsewhere")), stub(QStringLiteral("Mine")),
                        stub(QStringLiteral("Unlisted"))}));

  // Add a ROM (unlisted, so titled by its file name): exactly its stub appears.
  QVERIFY(writeFile(snes + QStringLiteral("/New Game (EU).sfc"), "x"));
  const SyncResult added = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(added.errors.isEmpty());
  QCOMPARE(added.written, 1);
  QCOMPARE(added.removed, 0);
  QCOMPARE(added.unchanged, 1);
  QCOMPARE(stubNames(stubDir),
           QStringList({stub(QStringLiteral("Elsewhere")), stub(QStringLiteral("Mine")),
                        stub(QStringLiteral("New Game (EU)")), stub(QStringLiteral("Unlisted"))}));
  const auto fresh =
      KartLink::read(stubDir + QLatin1Char('/') + stub(QStringLiteral("New Game (EU)")));
  QVERIFY(!fresh.isError());
  QCOMPARE(fresh.value().target, canonical(snes + QStringLiteral("/New Game (EU).sfc")));
  // The foreign stubs are untouched, content included.
  const auto keptEsde =
      KartLink::read(stubDir + QLatin1Char('/') + stub(QStringLiteral("Elsewhere")));
  QVERIFY(!keptEsde.isError());
  QCOMPARE(keptEsde.value(), esde);
}

void TestEmulationStationImportPlan::folderSyncArtIsFillMissing() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("roms/snes"));
  QVERIFY(stageSnesFolder(snes));
  const QString stubDir = tmp.filePath(QStringLiteral("managed/_snes/games"));
  const QString artDir = tmp.filePath(QStringLiteral("managed/_snes/artwork"));

  // A hand-placed (or scraped) logo under the stub's basename, other extension.
  QVERIFY(writeFile(artDir + QStringLiteral("/logo/Super Quest.jpg"), "mine"));

  const SyncResult first = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(first.errors.isEmpty());
  QCOMPARE(first.artworkCopied, 2); // front + fanart; the logo slot was taken
  QCOMPARE(readAll(artDir + QStringLiteral("/logo/Super Quest.jpg")), QByteArray("mine"));
  QVERIFY(!QFileInfo::exists(artDir + QStringLiteral("/logo/Super Quest.png")));
  QCOMPARE(readAll(artDir + QStringLiteral("/front/Super Quest.png")), QByteArray("cover"));

  // The gamelist's cover changes; the copy already in front/ is not overwritten.
  QVERIFY(writeFile(snes + QStringLiteral("/images/Super Quest (USA)-thumb.png"), "newer"));
  const SyncResult second = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(second.errors.isEmpty());
  QCOMPARE(second.artworkCopied, 0);
  QCOMPARE(readAll(artDir + QStringLiteral("/front/Super Quest.png")), QByteArray("cover"));
  QCOMPARE(readAll(artDir + QStringLiteral("/logo/Super Quest.jpg")), QByteArray("mine"));
}

void TestEmulationStationImportPlan::folderSyncsOfTwoSystemsKeepEachOthersStubs() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("roms/snes"));
  const QString md = tmp.filePath(QStringLiteral("roms/megadrive"));
  QVERIFY(stageSnesFolder(snes));
  QVERIFY(writeFile(md + QStringLiteral("/gamelist.xml"), kRetroPieMegadrive));
  QVERIFY(writeFile(md + QStringLiteral("/sonic.md"), "x"));
  QVERIFY(writeFile(md + QStringLiteral("/secret.md"), "x"));
  QVERIFY(writeFile(md + QStringLiteral("/media/box2dfront/sonic.png"), "md-cover"));

  // Per-slice dirs, laid out as defaultBaseDir(kSourceEsFolder, key) lays them.
  const QString base = tmp.filePath(QStringLiteral("launcher-imports/") +
                                    QLatin1String(LauncherImportService::kSourceEsFolder));
  const QString snesStubs = base + QStringLiteral("/_snes/games");
  const QString snesArt = base + QStringLiteral("/_snes/artwork");
  const QString mdStubs = base + QStringLiteral("/_megadrive/games");
  const QString mdArt = base + QStringLiteral("/_megadrive/artwork");

  QVERIFY(syncFolderGamelist(snes, snesStubs, snesArt).errors.isEmpty());
  QVERIFY(syncFolderGamelist(md, mdStubs, mdArt).errors.isEmpty());
  // Re-sync snes after megadrive, then megadrive again: nobody loses a stub.
  const SyncResult snesAgain = syncFolderGamelist(snes, snesStubs, snesArt);
  QCOMPARE(snesAgain.removed, 0);
  const SyncResult mdAgain = syncFolderGamelist(md, mdStubs, mdArt);
  QCOMPARE(mdAgain.removed, 0);

  QCOMPARE(stubNames(snesStubs),
           QStringList({stub(QStringLiteral("Super Quest")), stub(QStringLiteral("Unlisted"))}));
  QCOMPARE(stubNames(mdStubs), QStringList({stub(QStringLiteral("Speedy Hedge"))}));
  QCOMPARE(readAll(mdArt + QStringLiteral("/front/Speedy Hedge.png")), QByteArray("md-cover"));
  QVERIFY(!QFileInfo::exists(snesArt + QStringLiteral("/front/Speedy Hedge.png")));

  // The real per-slice paths differ per system, so the ownership rule holds.
  QVERIFY(LauncherImportService::defaultBaseDir(LauncherImportService::kSourceEsFolder,
                                                QStringLiteral("snes")) !=
          LauncherImportService::defaultBaseDir(LauncherImportService::kSourceEsFolder,
                                                QStringLiteral("megadrive")));
}

void TestEmulationStationImportPlan::folderSyncOfMissingOrFileRootTouchesNothing() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("roms/snes"));
  QVERIFY(stageSnesFolder(snes));
  const QString stubDir = tmp.filePath(QStringLiteral("managed/_snes/games"));
  const QString artDir = tmp.filePath(QStringLiteral("managed/_snes/artwork"));
  QVERIFY(syncFolderGamelist(snes, stubDir, artDir).errors.isEmpty());
  const QStringList before = stubNames(stubDir);
  QCOMPARE(before.size(), 2);

  // The folder goes away (unmounted card): an error, and every stub survives.
  QVERIFY(QDir(tmp.filePath(QStringLiteral("roms")))
              .rename(QStringLiteral("snes"), QStringLiteral("snes.gone")));
  const SyncResult missing = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(!missing.errors.isEmpty());
  QCOMPARE(missing.removed, 0);
  QCOMPARE(missing.written, 0);
  QCOMPARE(stubNames(stubDir), before);

  // A file where the folder should be, and a blank root: the same refusal.
  QVERIFY(writeFile(snes, "not a folder"));
  const SyncResult file = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(!file.errors.isEmpty());
  QCOMPARE(file.removed, 0);
  for (const QString &blank : {QString(), QStringLiteral("  ")}) {
    const SyncResult none = syncFolderGamelist(blank, stubDir, artDir);
    QVERIFY(!none.errors.isEmpty());
    QCOMPARE(none.removed, 0);
  }
  QCOMPARE(stubNames(stubDir), before);

#ifdef Q_OS_UNIX
  // A symlinked system folder syncs through the link, like a real folder.
  QVERIFY(QFile::remove(snes));
  QVERIFY(QFile::link(tmp.filePath(QStringLiteral("roms/snes.gone")), snes));
  const SyncResult linked = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(linked.errors.isEmpty());
  QCOMPARE(linked.removed, 0);
  QCOMPARE(linked.unchanged, 0); // targets now resolve under snes.gone
  QCOMPARE(stubNames(stubDir), before);
#endif
}

void TestEmulationStationImportPlan::syncSourceRefusesFolderSourceAndKeepsItsStubs() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString snes = tmp.filePath(QStringLiteral("roms/snes"));
  QVERIFY(stageSnesFolder(snes));
  const QString stubDir = tmp.filePath(QStringLiteral("managed/_snes/games"));
  const QString artDir = tmp.filePath(QStringLiteral("managed/_snes/artwork"));
  QVERIFY(syncFolderGamelist(snes, stubDir, artDir).errors.isEmpty());
  const QStringList before = stubNames(stubDir);
  QCOMPARE(before,
           QStringList({stub(QStringLiteral("Super Quest")), stub(QStringLiteral("Unlisted"))}));
  const QByteArray questBefore =
      readAll(stubDir + QLatin1Char('/') + stub(QStringLiteral("Super Quest")));
  QVERIFY(!questBefore.isEmpty());

  // By source id there is no ROMs root to list, so an empty list must not be
  // taken as "every game is gone": an error, nothing written or removed.
  const SyncResult refused = LauncherImportService::syncSource(
      QLatin1String(LauncherImportService::kSourceEsFolder), stubDir, artDir);
  QVERIFY(!refused.errors.isEmpty());
  QCOMPARE(refused.removed, 0);
  QCOMPARE(refused.written, 0);
  QCOMPARE(refused.unchanged, 0);
  QVERIFY(refused.syncedStubs.isEmpty());
  QCOMPARE(stubNames(stubDir), before);
  QCOMPARE(readAll(stubDir + QLatin1Char('/') + stub(QStringLiteral("Super Quest"))), questBefore);
  QCOMPARE(readAll(artDir + QStringLiteral("/front/Super Quest.png")), QByteArray("cover"));

  // The folder sync still owns them afterwards: nothing to redo.
  const SyncResult again = syncFolderGamelist(snes, stubDir, artDir);
  QVERIFY(again.errors.isEmpty());
  QCOMPARE(again.unchanged, 2);
  QCOMPARE(again.removed, 0);
}

QTEST_MAIN(TestEmulationStationImportPlan)
#include "test_emulationstationimportplan.moc"
