// Platform-background candidate source (Kartend-ji94z foundation slice).
//
// A platform scrape keeps every still image under
// _shared/<type>/platform_<systemeid>.<ext>, but only one is wired into the
// collection background. The helper under test lists the retained
// illustration / photo / background candidates for ONE platform so a later
// picker can show them; these tests pin what it returns (and what it must not
// leak) against a real on-disk shared-art tree of synthetic files. The
// PlatformBackgroundChoice cases then feed that real list to the value-level
// pick operation and check the proposed CollectionBackground.
#include "platformbackgroundcandidates.h"
#include "platformbackgroundchoice.h"

#include "collection/collectionbackground_persistence.h"
#include "collection/collectionconfig.h"
#include "collectionplatformbackgrounds.h"
#include "screenscrapersystemcache.h"
#include "screenscrapersystems.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QMap>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include <memory>
#include <utility>

using PlatformBackgroundCandidates::Candidate;

namespace {

/// Write a small synthetic file (content is irrelevant — the helper must not
/// decode anything) at `root/relPath`, creating parent dirs.
void touch(const QString &root, const QString &relPath, const QByteArray &content = "x") {
  const QString full = QDir(root).filePath(relPath);
  QVERIFY(QDir().mkpath(QFileInfo(full).absolutePath()));
  QFile f(full);
  QVERIFY(f.open(QIODevice::WriteOnly));
  QCOMPARE(f.write(content), content.size());
}

/// Relative path -> SHA-1 of every file under `root`, to prove enumeration
/// leaves the tree untouched.
QMap<QString, QByteArray> snapshot(const QString &root) {
  QMap<QString, QByteArray> out;
  QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
  const QDir base(root);
  while (it.hasNext()) {
    const QString path = it.next();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) continue;
    out[base.relativeFilePath(path)] =
        QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha1);
  }
  return out;
}

/// A background with every field moved off its default, so a choice that
/// clobbers anything besides the three wallpaper fields shows up in QCOMPARE.
CollectionBackground videoBackgroundWithEverythingSet() {
  CollectionBackground bg;
  bg.backgroundType = BackgroundType::Video;
  bg.backgroundColor = QStringLiteral("#1a1a2e");
  bg.backgroundImage = QStringLiteral("/old/wallpaper.png");
  bg.backgroundImageChosenPath = QString();
  bg.backgroundVideo = QStringLiteral("/old/loop.mp4");
  bg.primaryColor = QStringLiteral("#223344");
  bg.toolbarColorSource = ToolbarColorSource::CollectionPrimary;
  bg.tileColor = QStringLiteral("#556677");
  bg.selectionColor = QStringLiteral("#8899aa");
  bg.headerLogoImage = QStringLiteral("/old/header-logo.png");
  bg.headerLogoPosition = HeaderLogoPosition::TopLeft;
  bg.vignetteEnabled = true;
  bg.vignetteIntensity = 41;
  bg.wallpaperParallax = true;
  bg.parallaxStrength = 77;
  bg.toolbarBackdropBlur = true;
  bg.backdropBlurRadius = 19;
  return bg;
}

/// A two-row synthetic systems catalog: autodetect lands on 1 for a
/// "megadrive" collection scanning .md and on 2 for "snes" / .sfc.
QList<ScreenScraperSystems::System> syntheticSystems() {
  ScreenScraperSystems::System md;
  md.id = 1;
  md.displayName = QStringLiteral("Mega Drive");
  md.extensions = {QStringLiteral("md")};
  md.aliases = {QStringLiteral("megadrive")};
  ScreenScraperSystems::System snes;
  snes.id = 2;
  snes.displayName = QStringLiteral("Super Nintendo");
  snes.extensions = {QStringLiteral("sfc")};
  snes.aliases = {QStringLiteral("snes")};
  return {md, snes};
}

CollectionConfig collectionAt(const QString &name, const QString &artworkDir, int overrideId,
                              const QStringList &extensions = {}) {
  CollectionConfig cfg;
  cfg.name = name;
  cfg.artworkDirectory = artworkDir;
  cfg.extensions = extensions;
  cfg.scraperOverrides.screenscraperSystemId = overrideId;
  return cfg;
}

} // namespace

class TestPlatformBackgroundCandidates : public QObject {
  Q_OBJECT

private slots:
  void backgroundTypesMirrorProviderPriority();
  void findsAllThreeTypesForOnePlatform();
  void keepsSupportedStillImageExtensions();
  void excludesUnrelatedFiles();
  void missingOrEmptyRootYieldsNothing();
  void platformWithoutArtYieldsNothing();
  void rejectsNonNumericIds();
  void repeatedEnumerationIsDeterministicAndReadOnly();
  void choiceSwitchesToImageAndMarksExactPath();
  void choiceOfDisplayedUnmarkedImageRecordsMarker();
  void choiceRejectsEmptyMissingStaleAndOtherPlatformPaths();
  void collectionSourceListsOnlyItsOwnPlatformAndRoot();
  void collectionSourceResolvesTheScrapeSystemId();
  void collectionSourceUnmappedOrRootlessYieldsNothing();
  void cachedSourceListsTheCachedMatchingPlatformOffline();
  void cachedSourceOverrideWinsAndNeedsNoCache();
  void cachedSourceMissingMalformedOrEmptyCacheYieldsNothing();
  void cacheTestModeMappingRequiresTheExactNativeRelationship();
  void privateCacheDirsShareAnAbsentParentWithoutRemovingIt();
  void privateCacheDirRefusesExistingOrRedirectedTargets();
  void defaultCacheSourceUsesTheResolvedDefaultLocation();
  void newPickReplacesSavedChoiceAndSurvivesReopen();
};

void TestPlatformBackgroundCandidates::backgroundTypesMirrorProviderPriority() {
  // kPlatformMediaTypes Background rolePriority: illustration 0, photo 1,
  // background 2.
  QCOMPARE(PlatformBackgroundCandidates::backgroundTypes(),
           (QStringList{QStringLiteral("illustration"), QStringLiteral("photo"),
                        QStringLiteral("background")}));
}

void TestPlatformBackgroundCandidates::findsAllThreeTypesForOnePlatform() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("background/platform_57.png"));
  touch(shared, QStringLiteral("photo/platform_57.png"));
  touch(shared, QStringLiteral("illustration/platform_57.png"));

  const QList<Candidate> got =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("57"));
  const QDir s(shared);
  const QList<Candidate> want{
      {QStringLiteral("illustration"), s.filePath(QStringLiteral("illustration/platform_57.png"))},
      {QStringLiteral("photo"), s.filePath(QStringLiteral("photo/platform_57.png"))},
      {QStringLiteral("background"), s.filePath(QStringLiteral("background/platform_57.png"))},
  };
  QCOMPARE(got, want);
  for (const Candidate &c : got) QVERIFY(QFileInfo::exists(c.path));
}

void TestPlatformBackgroundCandidates::keepsSupportedStillImageExtensions() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("illustration/platform_3.png"));
  touch(shared, QStringLiteral("illustration/platform_3.jpg"));
  touch(shared, QStringLiteral("photo/platform_3.jpeg"));
  touch(shared, QStringLiteral("photo/platform_3.webp"));
  touch(shared, QStringLiteral("background/platform_3.JPG"));

  const QList<Candidate> got = PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("3"));
  const QDir s(shared);
  const QList<Candidate> want{
      {QStringLiteral("illustration"), s.filePath(QStringLiteral("illustration/platform_3.jpg"))},
      {QStringLiteral("illustration"), s.filePath(QStringLiteral("illustration/platform_3.png"))},
      {QStringLiteral("photo"), s.filePath(QStringLiteral("photo/platform_3.jpeg"))},
      {QStringLiteral("photo"), s.filePath(QStringLiteral("photo/platform_3.webp"))},
      {QStringLiteral("background"), s.filePath(QStringLiteral("background/platform_3.JPG"))},
  };
  QCOMPARE(got, want);
}

void TestPlatformBackgroundCandidates::excludesUnrelatedFiles() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  // The one real candidate.
  touch(shared, QStringLiteral("illustration/platform_1.png"));
  // Other platforms — including id prefixes/suffixes of "1".
  touch(shared, QStringLiteral("illustration/platform_12.png"));
  touch(shared, QStringLiteral("photo/platform_21.png"));
  touch(shared, QStringLiteral("background/platform_10.png"));
  // Collection / company / group scoped art in the same type dirs.
  touch(shared, QStringLiteral("background/collection_1.png"));
  touch(shared, QStringLiteral("background/company_1.png"));
  touch(shared, QStringLiteral("photo/group_1.png"));
  // Non-background platform types.
  touch(shared, QStringLiteral("wheel/platform_1.png"));
  touch(shared, QStringLiteral("logo/platform_1.png"));
  touch(shared, QStringLiteral("logo-svg/platform_1.svg"));
  touch(shared, QStringLiteral("controller/platform_1.png"));
  touch(shared, QStringLiteral("box-2D/platform_1.png"));
  // Non-image / non-still files and odd names for the right platform.
  touch(shared, QStringLiteral("photo/platform_1.txt"));
  touch(shared, QStringLiteral("photo/platform_1.svg"));
  touch(shared, QStringLiteral("photo/platform_1.mp4"));
  touch(shared, QStringLiteral("photo/platform_1.old.png"));
  touch(shared, QStringLiteral("photo/platform_1"));
  // A directory that merely looks like a candidate.
  QVERIFY(QDir().mkpath(QDir(shared).filePath(QStringLiteral("background/platform_1.png.d"))));
  QVERIFY(QDir().mkpath(QDir(shared).filePath(QStringLiteral("background/platform_1.png"))));
  // Per-item art outside _shared.
  touch(tmp.path(), QStringLiteral("illustration/platform_1.png"));
  touch(tmp.path(), QStringLiteral("box-2D/Some Game.png"));

  const QList<Candidate> got = PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("1"));
  const QList<Candidate> want{
      {QStringLiteral("illustration"),
       QDir(shared).filePath(QStringLiteral("illustration/platform_1.png"))},
  };
  QCOMPARE(got, want);
}

void TestPlatformBackgroundCandidates::missingOrEmptyRootYieldsNothing() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString missing = QDir(tmp.path()).filePath(QStringLiteral("nope/_shared"));
  QVERIFY(PlatformBackgroundCandidates::enumerate(missing, QStringLiteral("1")).isEmpty());
  QVERIFY(!QFileInfo::exists(missing)); // and it did not create it

  QVERIFY(PlatformBackgroundCandidates::enumerate(QString(), QStringLiteral("1")).isEmpty());

  const QString empty = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  QVERIFY(QDir().mkpath(empty));
  QVERIFY(PlatformBackgroundCandidates::enumerate(empty, QStringLiteral("1")).isEmpty());

  // Type dirs present but empty.
  QVERIFY(QDir().mkpath(QDir(empty).filePath(QStringLiteral("illustration"))));
  QVERIFY(QDir().mkpath(QDir(empty).filePath(QStringLiteral("photo"))));
  QVERIFY(PlatformBackgroundCandidates::enumerate(empty, QStringLiteral("1")).isEmpty());
}

void TestPlatformBackgroundCandidates::platformWithoutArtYieldsNothing() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("illustration/platform_4.png"));
  touch(shared, QStringLiteral("wheel/platform_9.png")); // logo only for 9
  QVERIFY(PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("9")).isEmpty());
  QVERIFY(PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("5")).isEmpty());
  QVERIFY(PlatformBackgroundCandidates::enumerate(shared, QString()).isEmpty());
}

void TestPlatformBackgroundCandidates::rejectsNonNumericIds() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("illustration/platform_4.png"));
  touch(shared, QStringLiteral("illustration/platform_abc.png"));
  // A wildcard must not widen the match to every platform.
  QVERIFY(PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("*")).isEmpty());
  QVERIFY(PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("4*")).isEmpty());
  QVERIFY(PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("abc")).isEmpty());
  QVERIFY(PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("../4")).isEmpty());
}

void TestPlatformBackgroundCandidates::repeatedEnumerationIsDeterministicAndReadOnly() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("photo/platform_8.webp"), "photo-bytes");
  touch(shared, QStringLiteral("illustration/platform_8.png"), "illus-bytes");
  touch(shared, QStringLiteral("background/platform_8.jpg"), "bg-bytes");
  touch(shared, QStringLiteral("illustration/platform_8.jpg"), "illus2-bytes");
  touch(shared, QStringLiteral("wheel/platform_8.png"), "wheel-bytes");

  const QMap<QString, QByteArray> before = snapshot(tmp.path());
  QCOMPARE(before.size(), 5);

  const QList<Candidate> first =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("8"));
  const QList<Candidate> second =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("8"));
  QCOMPARE(first.size(), 4);
  QCOMPARE(second, first);
  QCOMPARE(first.at(0).type, QStringLiteral("illustration"));
  QCOMPARE(first.at(0).path, QDir(shared).filePath(QStringLiteral("illustration/platform_8.jpg")));
  QCOMPARE(first.at(3).type, QStringLiteral("background"));
  QCOMPARE(first.at(3).path, QDir(shared).filePath(QStringLiteral("background/platform_8.jpg")));

  QCOMPARE(snapshot(tmp.path()), before);
}

void TestPlatformBackgroundCandidates::choiceSwitchesToImageAndMarksExactPath() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("illustration/platform_57.png"));
  touch(shared, QStringLiteral("photo/platform_57.jpg"));
  const QList<Candidate> candidates =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("57"));
  QCOMPARE(candidates.size(), 2);
  const QString picked = candidates.at(1).path;

  const CollectionBackground current = videoBackgroundWithEverythingSet();
  const CollectionBackground original = current;
  const std::optional<CollectionBackground> got =
      PlatformBackgroundChoice::choose(current, candidates, picked);
  QVERIFY(got.has_value());
  QCOMPARE(current, original);

  QCOMPARE(got->backgroundType, BackgroundType::Image);
  QCOMPARE(got->backgroundImage, picked);
  QCOMPARE(got->backgroundImageChosenPath, picked);

  // Everything else — header logo and the prior video path included — kept.
  CollectionBackground want = original;
  want.backgroundType = BackgroundType::Image;
  want.backgroundImage = picked;
  want.backgroundImageChosenPath = picked;
  QCOMPARE(*got, want);
  QCOMPARE(got->headerLogoImage, QStringLiteral("/old/header-logo.png"));
  QCOMPARE(got->headerLogoPosition, HeaderLogoPosition::TopLeft);
  QCOMPARE(got->backgroundVideo, QStringLiteral("/old/loop.mp4"));
}

void TestPlatformBackgroundCandidates::choiceOfDisplayedUnmarkedImageRecordsMarker() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("background/platform_3.png"));
  const QList<Candidate> candidates =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("3"));
  QCOMPARE(candidates.size(), 1);
  const QString displayed = candidates.at(0).path;

  // The scrape already wired this file in, but nobody chose it.
  CollectionBackground current = videoBackgroundWithEverythingSet();
  current.backgroundType = BackgroundType::Image;
  current.backgroundImage = displayed;
  current.backgroundImageChosenPath.clear();

  const std::optional<CollectionBackground> got =
      PlatformBackgroundChoice::choose(current, candidates, displayed);
  QVERIFY(got.has_value());
  QVERIFY(*got != current);
  CollectionBackground want = current;
  want.backgroundImageChosenPath = displayed;
  QCOMPARE(*got, want);
}

void TestPlatformBackgroundCandidates::choiceRejectsEmptyMissingStaleAndOtherPlatformPaths() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = QDir(tmp.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("illustration/platform_1.png"));
  touch(shared, QStringLiteral("photo/platform_1.png"));
  touch(shared, QStringLiteral("illustration/platform_2.png"));
  const QDir s(shared);

  const QList<Candidate> platform1 =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("1"));
  const QList<Candidate> platform2 =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("2"));
  QCOMPARE(platform1.size(), 2);
  QCOMPARE(platform2.size(), 1);

  const CollectionBackground original = videoBackgroundWithEverythingSet();
  const CollectionBackground current = original;
  const auto choose = [&](const QList<Candidate> &list, const QString &path) {
    return PlatformBackgroundChoice::choose(current, list, path);
  };

  // Cancelled pick.
  QVERIFY(!choose(platform1, QString()).has_value());
  // Path that was never a candidate (and does not exist), and look-alikes that
  // share the extension, directory prefix or file name of a real candidate.
  QVERIFY(!choose(platform1, s.filePath(QStringLiteral("background/platform_1.png"))).has_value());
  QVERIFY(!choose(platform1, s.filePath(QStringLiteral("illustration"))).has_value());
  QVERIFY(!choose(platform1, QStringLiteral("platform_1.png")).has_value());
  QVERIFY(!choose(platform1, platform1.at(0).path + QStringLiteral(".png")).has_value());
  QVERIFY(
      !choose(platform1, platform1.at(0).path.left(platform1.at(0).path.size() - 1)).has_value());
  // Another platform's candidate against this platform's list.
  QVERIFY(!choose(platform1, platform2.at(0).path).has_value());
  // Empty list: nothing can match.
  QVERIFY(!choose({}, platform1.at(0).path).has_value());

  // Stale: the file was listed earlier but is gone from a fresh enumeration.
  const QString stalePath = s.filePath(QStringLiteral("photo/platform_1.png"));
  QVERIFY(QFile::remove(stalePath));
  const QList<Candidate> fresh =
      PlatformBackgroundCandidates::enumerate(shared, QStringLiteral("1"));
  QCOMPARE(fresh.size(), 1);
  QVERIFY(!choose(fresh, stalePath).has_value());

  QCOMPARE(current, original);
}

void TestPlatformBackgroundCandidates::collectionSourceListsOnlyItsOwnPlatformAndRoot() {
  // Two collections' art roots. Root A holds platform 1 AND platform 2 art in
  // the same _shared tree; root B holds identically named platform 1 files.
  QTemporaryDir rootA;
  QTemporaryDir rootB;
  QVERIFY(rootA.isValid());
  QVERIFY(rootB.isValid());
  const QString sharedA = QDir(rootA.path()).filePath(QStringLiteral("_shared"));
  const QString sharedB = QDir(rootB.path()).filePath(QStringLiteral("_shared"));
  touch(sharedA, QStringLiteral("background/platform_1.jpg"));
  touch(sharedA, QStringLiteral("illustration/platform_1.png"));
  touch(sharedA, QStringLiteral("wheel/platform_1.png")); // not a background role
  touch(sharedA, QStringLiteral("photo/platform_2.png"));
  touch(sharedA, QStringLiteral("illustration/platform_2.png"));
  touch(sharedB, QStringLiteral("illustration/platform_1.png"));
  touch(sharedB, QStringLiteral("photo/platform_1.png"));
  const QMap<QString, QByteArray> beforeA = snapshot(rootA.path());

  const QList<ScreenScraperSystems::System> systems = syntheticSystems();
  const CollectionConfig cfgA = collectionAt(QStringLiteral("Genesis"), rootA.path(), 1);

  QCOMPARE(CollectionPlatformBackgrounds::sharedRoot(cfgA), sharedA);
  QCOMPARE(CollectionPlatformBackgrounds::systemId(cfgA, systems), 1);
  const QList<Candidate> got = CollectionPlatformBackgrounds::forCollection(cfgA, systems);
  const QDir a(sharedA);
  const QList<Candidate> want{
      {QStringLiteral("illustration"), a.filePath(QStringLiteral("illustration/platform_1.png"))},
      {QStringLiteral("background"), a.filePath(QStringLiteral("background/platform_1.jpg"))},
  };
  QCOMPARE(got, want);
  // Exactly the enumerator's answer for the resolved root/id: same order,
  // same paths, same supported types.
  QCOMPARE(got, PlatformBackgroundCandidates::enumerate(sharedA, QStringLiteral("1")));
  for (const Candidate &c : got) {
    QVERIFY2(c.path.startsWith(sharedA + QLatin1Char('/')), qPrintable(c.path));
    QVERIFY(!c.path.contains(QStringLiteral("platform_2")));
  }
  QCOMPARE(snapshot(rootA.path()), beforeA);

  // The same platform under the other root lists root B's files only.
  const CollectionConfig cfgB = collectionAt(QStringLiteral("Mega Drive B"), rootB.path(), 1);
  const QDir b(sharedB);
  const QList<Candidate> wantB{
      {QStringLiteral("illustration"), b.filePath(QStringLiteral("illustration/platform_1.png"))},
      {QStringLiteral("photo"), b.filePath(QStringLiteral("photo/platform_1.png"))},
  };
  QCOMPARE(CollectionPlatformBackgrounds::forCollection(cfgB, systems), wantB);

  // Platform 2 in root A sees platform 2's art, never platform 1's.
  const CollectionConfig cfgA2 = collectionAt(QStringLiteral("SFC"), rootA.path(), 2);
  const QList<Candidate> wantA2{
      {QStringLiteral("illustration"), a.filePath(QStringLiteral("illustration/platform_2.png"))},
      {QStringLiteral("photo"), a.filePath(QStringLiteral("photo/platform_2.png"))},
  };
  QCOMPARE(CollectionPlatformBackgrounds::forCollection(cfgA2, systems), wantA2);
}

void TestPlatformBackgroundCandidates::collectionSourceResolvesTheScrapeSystemId() {
  // No override: the id comes from the same override → autodetect resolver
  // ScreenScraperProvider::resolveSystemId delegates to.
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString shared = QDir(root.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("photo/platform_1.png"));
  touch(shared, QStringLiteral("photo/platform_2.png"));
  const QList<ScreenScraperSystems::System> systems = syntheticSystems();

  const CollectionConfig snes =
      collectionAt(QStringLiteral("snes"), root.path(), -1, {QStringLiteral("sfc")});
  QCOMPARE(ScreenScraperSystems::resolveForCollection(-1, snes.name, snes.type, snes.extensions,
                                                      systems),
           2);
  QCOMPARE(CollectionPlatformBackgrounds::systemId(snes, systems), 2);
  const QList<Candidate> want{
      {QStringLiteral("photo"), QDir(shared).filePath(QStringLiteral("photo/platform_2.png"))}};
  QCOMPARE(CollectionPlatformBackgrounds::forCollection(snes, systems), want);

  // An explicit override wins over what the name would autodetect to.
  const CollectionConfig pinned =
      collectionAt(QStringLiteral("snes"), root.path(), 1, {QStringLiteral("sfc")});
  QCOMPARE(CollectionPlatformBackgrounds::systemId(pinned, systems), 1);
  const QList<Candidate> wantPinned{
      {QStringLiteral("photo"), QDir(shared).filePath(QStringLiteral("photo/platform_1.png"))}};
  QCOMPARE(CollectionPlatformBackgrounds::forCollection(pinned, systems), wantPinned);
}

void TestPlatformBackgroundCandidates::collectionSourceUnmappedOrRootlessYieldsNothing() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString shared = QDir(root.path()).filePath(QStringLiteral("_shared"));
  touch(shared, QStringLiteral("illustration/platform_0.png"));
  touch(shared, QStringLiteral("illustration/platform_1.png"));
  touch(shared, QStringLiteral("illustration/platform_2.png"));
  const QList<ScreenScraperSystems::System> systems = syntheticSystems();

  // Unmapped: no override and nothing autodetects.
  const CollectionConfig unmapped =
      collectionAt(QStringLiteral("Something Else"), root.path(), -1, {QStringLiteral("xyz")});
  QCOMPARE(CollectionPlatformBackgrounds::systemId(unmapped, systems), 0);
  QVERIFY(CollectionPlatformBackgrounds::forCollection(unmapped, systems).isEmpty());

  // Autodetectable name, but no catalog loaded: nothing is guessed.
  const CollectionConfig noCatalog =
      collectionAt(QStringLiteral("snes"), root.path(), -1, {QStringLiteral("sfc")});
  QVERIFY(CollectionPlatformBackgrounds::forCollection(noCatalog, {}).isEmpty());

  // Override 0 is the "any system" sentinel, not a platform: platform_0 is
  // never offered.
  QVERIFY(CollectionPlatformBackgrounds::forCollection(
              collectionAt(QStringLiteral("Any"), root.path(), 0), systems)
              .isEmpty());

  // A playlist has no single platform even with an override.
  CollectionConfig playlist = collectionAt(QStringLiteral("Favourites"), root.path(), 1);
  playlist.isPlaylist = true;
  QVERIFY(CollectionPlatformBackgrounds::forCollection(playlist, systems).isEmpty());

  // No artwork directory of its own: no root is borrowed from another
  // collection (root above holds platform_1 art), so nothing is listed.
  const CollectionConfig rootless = collectionAt(QStringLiteral("Genesis"), QString(), 1);
  QVERIFY(CollectionPlatformBackgrounds::sharedRoot(rootless).isEmpty());
  QVERIFY(CollectionPlatformBackgrounds::forCollection(rootless, systems).isEmpty());

  // An artwork directory that does not exist, or one without _shared/.
  const CollectionConfig missing = collectionAt(
      QStringLiteral("Genesis"), QDir(root.path()).filePath(QStringLiteral("gone")), 1);
  QVERIFY(CollectionPlatformBackgrounds::forCollection(missing, systems).isEmpty());
  QTemporaryDir bare;
  QVERIFY(bare.isValid());
  QVERIFY(CollectionPlatformBackgrounds::forCollection(
              collectionAt(QStringLiteral("Genesis"), bare.path(), 1), systems)
              .isEmpty());
}

namespace {

/// A shared-art tree under `<base>/art/snes/_shared` holding platform 2 (the
/// catalog's "snes") AND platform 1 art side by side, so a resolver that
/// picked the wrong platform under the right root shows up as a wrong list.
QString writeSnesArtTree(const QString &base) {
  const QString shared = QDir(base).filePath(QStringLiteral("art/snes/_shared"));
  touch(shared, QStringLiteral("photo/platform_2.jpg"));
  touch(shared, QStringLiteral("illustration/platform_2.png"));
  touch(shared, QStringLiteral("wheel/platform_2.png")); // not a background role
  touch(shared, QStringLiteral("illustration/platform_1.png"));
  touch(shared, QStringLiteral("background/platform_1.png"));
  return shared;
}

/// The synthetic catalog persisted through the real cache writer.
QString writeSyntheticCache(const QString &base) {
  const QString path = QDir(base).filePath(QStringLiteral("cache/screenscraper-systems.json"));
  if (!ScreenScraperSystemCache::saveSystems(path, syntheticSystems())) return {};
  return path;
}

/// `<base>/art/%collection%` — the placeholder the scrape expands with the
/// collection name.
QString placeholderArtworkDir(const QString &base) {
  return QDir(base).filePath(QStringLiteral("art/%collection%"));
}

} // namespace

void TestPlatformBackgroundCandidates::cachedSourceListsTheCachedMatchingPlatformOffline() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = writeSnesArtTree(tmp.path());
  const QString cachePath = writeSyntheticCache(tmp.path());
  QVERIFY(!cachePath.isEmpty());
  // Age the cache past its TTL: listing retained art must still use it and
  // must not refresh (rewrite) it.
  QFile cacheFile(cachePath);
  QVERIFY(cacheFile.open(QIODevice::ReadWrite));
  QVERIFY(cacheFile.setFileTime(
      QDateTime::currentDateTime().addDays(-(ScreenScraperSystemCache::CACHE_TTL_DAYS + 30)),
      QFileDevice::FileModificationTime));
  cacheFile.close();
  QVERIFY(ScreenScraperSystemCache::isCacheStale(cachePath));
  const QMap<QString, QByteArray> before = snapshot(tmp.path());
  const QDateTime cacheMtime = QFileInfo(cachePath).lastModified();

  // No override: the platform comes from the cached catalog's autodetect.
  const CollectionConfig snes = collectionAt(
      QStringLiteral("snes"), placeholderArtworkDir(tmp.path()), -1, {QStringLiteral("sfc")});
  QCOMPARE(CollectionPlatformBackgrounds::sharedRoot(snes), shared);

  const QList<Candidate> got =
      CollectionPlatformBackgrounds::forCollectionFromCache(snes, cachePath);
  const QDir s(shared);
  const QList<Candidate> want{
      {QStringLiteral("illustration"), s.filePath(QStringLiteral("illustration/platform_2.png"))},
      {QStringLiteral("photo"), s.filePath(QStringLiteral("photo/platform_2.jpg"))},
  };
  QCOMPARE(got, want);
  // Same answer as the catalog-in-hand entry point.
  QCOMPARE(got, CollectionPlatformBackgrounds::forCollection(snes, syntheticSystems()));
  for (const Candidate &c : got) QVERIFY(!c.path.contains(QStringLiteral("platform_1")));

  // Repeatable, and nothing on disk (art or cache) was touched.
  QCOMPARE(CollectionPlatformBackgrounds::forCollectionFromCache(snes, cachePath), want);
  QCOMPARE(snapshot(tmp.path()), before);
  QCOMPARE(QFileInfo(cachePath).lastModified(), cacheMtime);
}

void TestPlatformBackgroundCandidates::cachedSourceOverrideWinsAndNeedsNoCache() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = writeSnesArtTree(tmp.path());
  const QString cachePath = writeSyntheticCache(tmp.path());
  QVERIFY(!cachePath.isEmpty());
  const QString missingCache = QDir(tmp.path()).filePath(QStringLiteral("nocache/systems.json"));
  const QString malformedCache = QDir(tmp.path()).filePath(QStringLiteral("bad/systems.json"));
  touch(tmp.path(), QStringLiteral("bad/systems.json"), "{ not json");

  // The name autodetects to 2 against the cache, but the override pins 1.
  const CollectionConfig pinned = collectionAt(
      QStringLiteral("snes"), placeholderArtworkDir(tmp.path()), 1, {QStringLiteral("sfc")});
  const QDir s(shared);
  const QList<Candidate> want{
      {QStringLiteral("illustration"), s.filePath(QStringLiteral("illustration/platform_1.png"))},
      {QStringLiteral("background"), s.filePath(QStringLiteral("background/platform_1.png"))},
  };
  QCOMPARE(CollectionPlatformBackgrounds::forCollectionFromCache(pinned, cachePath), want);
  QCOMPARE(CollectionPlatformBackgrounds::forCollectionFromCache(pinned, missingCache), want);
  QCOMPARE(CollectionPlatformBackgrounds::forCollectionFromCache(pinned, QString()), want);
  QCOMPARE(CollectionPlatformBackgrounds::forCollectionFromCache(pinned, malformedCache), want);
  QVERIFY(!QFileInfo::exists(missingCache)); // never created
}

void TestPlatformBackgroundCandidates::cachedSourceMissingMalformedOrEmptyCacheYieldsNothing() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  writeSnesArtTree(tmp.path());
  const QString missingCache = QDir(tmp.path()).filePath(QStringLiteral("nocache/systems.json"));
  touch(tmp.path(), QStringLiteral("bad/systems.json"), "{ not json");
  const QString malformedCache = QDir(tmp.path()).filePath(QStringLiteral("bad/systems.json"));
  const QString emptyCache = QDir(tmp.path()).filePath(QStringLiteral("empty/systems.json"));
  QVERIFY(ScreenScraperSystemCache::saveSystems(emptyCache, {}));
  // A directory where the cache file should be: exists, but cannot be read.
  const QString dirCache = QDir(tmp.path()).filePath(QStringLiteral("dir/systems.json"));
  QVERIFY(QDir().mkpath(dirCache));
  const QMap<QString, QByteArray> before = snapshot(tmp.path());

  // Autodetectable name and art for both platforms on disk, but no override
  // and no usable catalog: nothing is guessed.
  const CollectionConfig snes = collectionAt(
      QStringLiteral("snes"), placeholderArtworkDir(tmp.path()), -1, {QStringLiteral("sfc")});
  QVERIFY(CollectionPlatformBackgrounds::forCollectionFromCache(snes, missingCache).isEmpty());
  QVERIFY(CollectionPlatformBackgrounds::forCollectionFromCache(snes, QString()).isEmpty());
  QVERIFY(CollectionPlatformBackgrounds::forCollectionFromCache(snes, malformedCache).isEmpty());
  QVERIFY(CollectionPlatformBackgrounds::forCollectionFromCache(snes, emptyCache).isEmpty());
  QVERIFY(CollectionPlatformBackgrounds::forCollectionFromCache(snes, dirCache).isEmpty());

  QVERIFY(!QFileInfo::exists(missingCache));
  QCOMPARE(snapshot(tmp.path()), before);
}

namespace {

/// The QStandardPaths backends whose test-mode CacheLocation mapping
/// testCacheMapping() knows. A parameter, not only the host, so the
/// synthetic checks exercise every branch on any build host.
enum class CacheOs { Xdg, MacOS, Windows, Unsupported };

constexpr CacheOs kHostCacheOs =
#if defined(Q_OS_MACOS)
    CacheOs::MacOS;
#elif defined(Q_OS_WIN)
    CacheOs::Windows;
#elif defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN) && !defined(Q_OS_ANDROID)
    CacheOs::Xdg;
#else
    CacheOs::Unsupported;
#endif

Qt::CaseSensitivity pathCase(CacheOs os) {
  return os == CacheOs::Windows ? Qt::CaseInsensitive : Qt::CaseSensitive;
}

/// An absolute path already in Qt's clean '/'-separated form for `os`: no
/// '..', '.', doubled or trailing separator, backslash or control character.
bool isCleanAbsolute(CacheOs os, const QString &path) {
  if (path.isEmpty() || path != QDir::cleanPath(path)) return false;
  for (const QChar c : path) {
    if (c.unicode() < 0x20 || c == QLatin1Char('\\')) return false;
  }
  if (os == CacheOs::Windows) {
    return path.size() >= 3 && path.at(0).isLetter() && path.at(1) == QLatin1Char(':') &&
           path.at(2) == QLatin1Char('/');
  }
  return path.startsWith(QLatin1Char('/'));
}

/// True when `path` lies strictly inside `root` (both clean and absolute).
bool isInside(const QString &path, const QString &root, Qt::CaseSensitivity cs) {
  return !root.isEmpty() && path.startsWith(root + QLatin1Char('/'), cs);
}

/// True when `path` is `root` itself or lies inside it.
bool isAtOrInside(const QString &path, const QString &root, Qt::CaseSensitivity cs) {
  return path.compare(root, cs) == 0 || isInside(path, root, cs);
}

/// A symlink, Windows junction or shortcut, dangling or not.
bool isLink(const QString &path) {
  const QFileInfo info(path);
  return info.isSymLink() || info.isJunction();
}

/// What testCacheMapping() proved: Qt's test tree for this platform and the
/// one directory a run may own inside it. `problem` is empty on success.
struct CacheMapping {
  QString testBase;
  QString privateDir;
  QString problem;
};

/// Proves from Qt's own two answers that test mode switched cache trees.
/// `normal` and `test` are writableLocation(CacheLocation) with test mode off
/// and on, both under organization "" and application `token`; `home` is
/// QDir::homePath() at that moment. Qt 6 builds them natively as follows:
///  - XDG (qstandardpaths_unix.cpp): test = <home>/.qttest/cache/<app>; normal
///    = $XDG_CACHE_HOME (or <home>/.cache) + /<app>, so normal is free-form.
///  - macOS (qstandardpaths_mac.mm): normal = NSCachesDirectory + /<app>, from
///    Foundation; test = normal with QDir::homePath() replaced by
///    <home>/.qttest, which only changes a normal path below <home>/.
///  - Windows (qstandardpaths_win.cpp): <base> = SHGetKnownFolderPath(
///    FOLDERID_LocalAppData), ignoring HOME and the environment; normal =
///    <base>/<app>/cache, test = <base>/qttest/<app>/cache.
/// Only that exact relationship is accepted: a test-like directory name
/// somewhere in a path, or two paths that merely differ, proves nothing. Any
/// other platform or shape fails closed.
CacheMapping testCacheMapping(CacheOs os, const QString &normal, const QString &test,
                              const QString &home, const QString &token) {
  const Qt::CaseSensitivity cs = pathCase(os);
  const auto fail = [](const QString &why) { return CacheMapping{{}, {}, why}; };
  if (token.isEmpty() || token.contains(QLatin1Char('/')) || token.contains(QLatin1Char('\\')))
    return fail(QStringLiteral("unusable token"));
  if (!isCleanAbsolute(os, normal) || !isCleanAbsolute(os, test))
    return fail(QStringLiteral("cache locations are not clean absolute paths"));
  if (normal.compare(test, cs) == 0)
    return fail(QStringLiteral("test mode left the cache location unchanged: ") + normal);
  const QString app = QLatin1Char('/') + token;
  CacheMapping m;
  switch (os) {
  case CacheOs::Xdg:
  case CacheOs::MacOS: {
    if (!isCleanAbsolute(os, home) || home == QLatin1String("/"))
      return fail(QStringLiteral("unusable home: ") + home);
    if (!normal.endsWith(app, cs))
      return fail(QStringLiteral("normal location does not end in the token: ") + normal);
    m.testBase = home + QStringLiteral("/.qttest");
    QString expected;
    if (os == CacheOs::Xdg) {
      expected = m.testBase + QStringLiteral("/cache") + app;
    } else {
      if (!normal.startsWith(home + QLatin1Char('/'), cs))
        return fail(QStringLiteral("Foundation cache ") + normal +
                    QStringLiteral(" is not below home ") + home);
      expected = m.testBase + normal.mid(home.size());
    }
    if (test.compare(expected, cs) != 0)
      return fail(QStringLiteral("test location ") + test + QStringLiteral(" is not ") + expected);
    m.privateDir = test;
    break;
  }
  case CacheOs::Windows: {
    const QString tail = app + QStringLiteral("/cache");
    if (!normal.endsWith(tail, cs))
      return fail(QStringLiteral("normal location does not end in <token>/cache: ") + normal);
    const QString base = normal.chopped(tail.size());
    if (!isCleanAbsolute(os, base))
      return fail(QStringLiteral("unusable Local AppData base: ") + base);
    m.testBase = base + QStringLiteral("/qttest");
    if (test.compare(m.testBase + tail, cs) != 0)
      return fail(QStringLiteral("test location ") + test + QStringLiteral(" is not ") +
                  m.testBase + tail);
    m.privateDir = m.testBase + app;
    break;
  }
  case CacheOs::Unsupported:
    return fail(QStringLiteral("no known test-mode cache mapping on this platform"));
  }
  if (!isInside(m.privateDir, m.testBase, cs) || !isAtOrInside(test, m.privateDir, cs) ||
      isAtOrInside(normal, m.privateDir, cs) || isAtOrInside(m.privateDir, normal, cs))
    return fail(m.privateDir + QStringLiteral(" overlaps the normal cache ") + normal);
  return m;
}

/// Exactly one private directory, `dir`, strictly inside `base`. reserve()
/// creates it with a single exclusive mkdir after checking that nothing sits
/// there yet and that no link between `base` and it could redirect the I/O;
/// shared parents may be created (mkpath) but are never removed. Only a
/// directory this object created is removed, on destruction.
class PrivateCacheDir {
public:
  PrivateCacheDir(QString base, QString dir, Qt::CaseSensitivity cs)
      : m_base(std::move(base)), m_dir(std::move(dir)), m_cs(cs) {}
  ~PrivateCacheDir() {
    if (m_owned) QDir(m_dir).removeRecursively();
  }
  PrivateCacheDir(const PrivateCacheDir &) = delete;
  PrivateCacheDir &operator=(const PrivateCacheDir &) = delete;

  /// Empty on success; otherwise why nothing (more) was reserved.
  QString reserve() {
    if (m_owned) return QStringLiteral("already reserved");
    if (!isInside(m_dir, m_base, m_cs)) return m_dir + QStringLiteral(" is not inside ") + m_base;
    if (QFileInfo::exists(m_dir) || isLink(m_dir)) return m_dir + QStringLiteral(" already exists");
    QString why = linkBetweenBaseAndDir();
    if (!why.isEmpty()) return why;
    const QString parent = QFileInfo(m_dir).path();
    if (!QDir().mkpath(parent)) return QStringLiteral("could not create ") + parent;
    why = linkBetweenBaseAndDir();
    if (!why.isEmpty()) return why;
    // Exclusive: fails if anything appeared at m_dir meanwhile, so an
    // existing directory is never adopted.
    if (!QDir().mkdir(m_dir)) return QStringLiteral("could not create ") + m_dir;
    m_owned = true;
    if (isLink(m_dir) || !QFileInfo(m_dir).isDir())
      return m_dir + QStringLiteral(" is not a real directory");
    return {};
  }

  bool owned() const { return m_owned; }
  const QString &path() const { return m_dir; }

private:
  /// Each existing component from `base` down to the parent of `dir` must be
  /// a real directory, not a symlink or junction.
  QString linkBetweenBaseAndDir() const {
    for (QString a = QFileInfo(m_dir).path();; a = QFileInfo(a).path()) {
      if (isLink(a)) return a + QStringLiteral(" is a link");
      if (QFileInfo::exists(a) && !QFileInfo(a).isDir())
        return a + QStringLiteral(" is not a directory");
      if (a.compare(m_base, m_cs) == 0) return {};
      if (!isInside(a, m_base, m_cs)) return a + QStringLiteral(" left ") + m_base;
    }
  }

  QString m_base;
  QString m_dir;
  Qt::CaseSensitivity m_cs;
  bool m_owned = false;
};

/// Scoped Qt identity for the real default-cache lookup: records test mode,
/// organization and application name, resolves (as strings only) the
/// original identity's normal and fixed shared test caches, then switches to
/// organization "" / a fresh unique application token and resolves that
/// identity's normal and test-mode CacheLocation plus QDir::homePath(). It
/// leaves test mode on and restores all three settings on every exit.
class ScopedTokenIdentity {
public:
  ScopedTokenIdentity()
      : m_wasTestMode(QStandardPaths::isTestModeEnabled()),
        m_oldOrg(QCoreApplication::organizationName()),
        m_oldApp(QCoreApplication::applicationName()),
        m_token(QStringLiteral("kartend-pbc-") +
                QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    QStandardPaths::setTestModeEnabled(false);
    m_originalNormal = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QStandardPaths::setTestModeEnabled(true);
    m_originalTest = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QCoreApplication::setOrganizationName(QString());
    QCoreApplication::setApplicationName(m_token);
    QStandardPaths::setTestModeEnabled(false);
    m_normal = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QStandardPaths::setTestModeEnabled(true);
    m_test = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    m_home = QDir::homePath();
  }
  ~ScopedTokenIdentity() {
    QCoreApplication::setOrganizationName(m_oldOrg);
    QCoreApplication::setApplicationName(m_oldApp);
    QStandardPaths::setTestModeEnabled(m_wasTestMode);
  }
  ScopedTokenIdentity(const ScopedTokenIdentity &) = delete;
  ScopedTokenIdentity &operator=(const ScopedTokenIdentity &) = delete;

  const QString &token() const { return m_token; }
  const QString &normal() const { return m_normal; }
  const QString &test() const { return m_test; }
  const QString &home() const { return m_home; }
  const QString &originalNormal() const { return m_originalNormal; }
  const QString &originalTest() const { return m_originalTest; }

private:
  bool m_wasTestMode;
  QString m_oldOrg;
  QString m_oldApp;
  QString m_token;
  QString m_originalNormal;
  QString m_originalTest;
  QString m_normal;
  QString m_test;
  QString m_home;
};

} // namespace

void TestPlatformBackgroundCandidates::defaultCacheSourceUsesTheResolvedDefaultLocation() {
  // The gallery will call the one-argument overload, which reads the catalog
  // from ScreenScraperSystemCache::defaultCachePath(). Exercise that real
  // resolution inside a private, per-run namespace of Qt's native test-mode
  // cache tree (see ScopedCacheNamespace).
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = writeSnesArtTree(tmp.path());

  ScopedTokenIdentity id;
  QVERIFY(QStandardPaths::isTestModeEnabled());
  QCOMPARE(QCoreApplication::applicationName(), id.token());
  QVERIFY(QCoreApplication::organizationName().isEmpty());
  // Containment first, before any directory is created or any cache file is
  // read or written. Qt's own normal and test-mode answers for this token
  // must stand in the exact native relationship (testCacheMapping), and the
  // default path the production resolver gives now must lie in the one
  // private directory that relationship yields, inside test-mode
  // CacheLocation, and away from the normal caches of both identities and
  // this binary's fixed shared test cache. On failure the test stops here
  // with nothing on disk touched.
  const QString defaultPath = ScreenScraperSystemCache::defaultCachePath();
  QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::CacheLocation), id.test());
  const CacheMapping map =
      testCacheMapping(kHostCacheOs, id.normal(), id.test(), id.home(), id.token());
  QVERIFY2(map.problem.isEmpty(), qPrintable(map.problem));
  const Qt::CaseSensitivity cs = pathCase(kHostCacheOs);
  QVERIFY2(isCleanAbsolute(kHostCacheOs, defaultPath) && isInside(defaultPath, id.test(), cs) &&
               isInside(defaultPath, map.privateDir, cs),
           qPrintable(defaultPath));
  for (const QString &other : {id.normal(), id.originalNormal(), id.originalTest()}) {
    QVERIFY2(!other.isEmpty(), "a reference cache location did not resolve");
    QVERIFY2(!isAtOrInside(defaultPath, other, cs) && !isAtOrInside(map.privateDir, other, cs) &&
                 !isAtOrInside(other, map.privateDir, cs),
             qPrintable(map.privateDir + QStringLiteral(" overlaps ") + other));
  }
  qInfo("containment: default cache path is in this run's private dir of Qt's test tree");

  // First disk change: the private directory, created exclusively.
  PrivateCacheDir dir(map.testBase, map.privateDir, cs);
  const QString reserveProblem = dir.reserve();
  QVERIFY2(reserveProblem.isEmpty(), qPrintable(reserveProblem));
  QVERIFY(snapshot(dir.path()).isEmpty());
  QVERIFY(!QFileInfo::exists(defaultPath));

  // Autodetectable name, no ScreenScraper system-id override, art for its
  // platform (2) and for another platform (1) plus a non-background role.
  const CollectionConfig snes = collectionAt(
      QStringLiteral("snes"), placeholderArtworkDir(tmp.path()), -1, {QStringLiteral("sfc")});
  QCOMPARE(snes.scraperOverrides.screenscraperSystemId, -1);
  QCOMPARE(CollectionPlatformBackgrounds::sharedRoot(snes), shared);

  // No cache at the default location: nothing is guessed, nothing created.
  const QMap<QString, QByteArray> beforeEmpty = snapshot(tmp.path());
  QVERIFY(CollectionPlatformBackgrounds::forCollectionFromCache(snes).isEmpty());
  QVERIFY(!QFileInfo::exists(defaultPath));
  QCOMPARE(snapshot(tmp.path()), beforeEmpty);
  QVERIFY(snapshot(dir.path()).isEmpty());
  QVERIFY(QDir(dir.path())
              .isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System));
  qInfo("missing cache: no candidates, no cache file or directory created");

  // Seed the synthetic catalog at the resolved default through the real
  // cache writer; the one-argument overload now lists platform 2 alone.
  QVERIFY(ScreenScraperSystemCache::saveSystems(defaultPath, syntheticSystems()));
  QVERIFY(QFileInfo::exists(defaultPath));
  const QMap<QString, QByteArray> beforeSeeded = snapshot(tmp.path());
  const QMap<QString, QByteArray> cacheBefore = snapshot(dir.path());
  QCOMPARE(cacheBefore.keys(), QStringList{QDir(dir.path()).relativeFilePath(defaultPath)});

  const QList<Candidate> got = CollectionPlatformBackgrounds::forCollectionFromCache(snes);
  const QDir s(shared);
  const QList<Candidate> want{
      {QStringLiteral("illustration"), s.filePath(QStringLiteral("illustration/platform_2.png"))},
      {QStringLiteral("photo"), s.filePath(QStringLiteral("photo/platform_2.jpg"))},
  };
  QCOMPARE(got, want);
  QCOMPARE(snapshot(tmp.path()), beforeSeeded);
  QCOMPARE(snapshot(dir.path()), cacheBefore);
  QCOMPARE(ScreenScraperSystemCache::defaultCachePath(), defaultPath);
  qInfo("seeded cache: exact illustration/photo list, art and cache unchanged");
}

void TestPlatformBackgroundCandidates::cacheTestModeMappingRequiresTheExactNativeRelationship() {
  // Synthetic path values only; nothing on disk. Each platform branch runs on
  // every host so the fail-closed cases are checked everywhere.
  const QString t = QStringLiteral("kartend-pbc-token");
  const QString homeX = QStringLiteral("/home/u");

  // XDG: test mode yields exactly <home>/.qttest/cache/<token>.
  CacheMapping m = testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache/") + t,
                                    QStringLiteral("/home/u/.qttest/cache/") + t, homeX, t);
  QVERIFY2(m.problem.isEmpty(), qPrintable(m.problem));
  QCOMPARE(m.testBase, QStringLiteral("/home/u/.qttest"));
  QCOMPARE(m.privateDir, QStringLiteral("/home/u/.qttest/cache/") + t);
  // Unchanged normal base that happens to contain test-like names
  // (XDG_CACHE_HOME pointed at a .qttest/cache directory): rejected.
  const QString markerOnly = QStringLiteral("/home/u/.qttest/cache/") + t;
  QVERIFY(!testCacheMapping(CacheOs::Xdg, markerOnly, markerOnly, homeX, t).problem.isEmpty());
  // Test tree below another home, or a longer home containing the expected one.
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache/") + t,
                            QStringLiteral("/srv/x/.qttest/cache/") + t, homeX, t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache/") + t,
                            QStringLiteral("/home/uv/.qttest/cache/") + t, homeX, t)
               .problem.isEmpty());
  // Diverging app names, or a normal cache nested in the private dir.
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache/other"),
                            QStringLiteral("/home/u/.qttest/cache/") + t, homeX, t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, markerOnly + QLatin1Char('/') + t, markerOnly, homeX, t)
               .problem.isEmpty());
  // Empty, relative, unclean, newline-bearing values, or an unusable home.
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QString(), markerOnly, homeX, t).problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral(".cache/") + t, markerOnly, homeX, t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache/") + t,
                            QStringLiteral("/home/u/x/../.qttest/cache/") + t, homeX, t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache/") + t,
                            QStringLiteral("/home/u\n/.qttest/cache/") + t,
                            QStringLiteral("/home/u\n"), t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/.cache/") + t,
                            QStringLiteral("//.qttest/cache/") + t, QStringLiteral("/"), t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache/") + t, markerOnly,
                            QString(), t)
               .problem.isEmpty());

  // macOS: the Foundation cache below <home>/ mapped to <home>/.qttest/...
  const QString homeM = QStringLiteral("/Users/u");
  const QString macNormal = QStringLiteral("/Users/u/Library/Caches/") + t;
  m = testCacheMapping(CacheOs::MacOS, macNormal,
                       QStringLiteral("/Users/u/.qttest/Library/Caches/") + t, homeM, t);
  QVERIFY2(m.problem.isEmpty(), qPrintable(m.problem));
  QCOMPARE(m.testBase, QStringLiteral("/Users/u/.qttest"));
  QCOMPARE(m.privateDir, QStringLiteral("/Users/u/.qttest/Library/Caches/") + t);
  // Synthetic HOME: Qt leaves the Foundation path unchanged, even one that
  // already contains a .qttest directory, so both answers are equal.
  const QString macMarker = QStringLiteral("/Users/u/.qttest/Library/Caches/") + t;
  QVERIFY(!testCacheMapping(CacheOs::MacOS, macMarker, macMarker, QStringLiteral("/tmp/h"), t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::MacOS, macNormal, macNormal, QStringLiteral("/tmp/h"), t)
               .problem.isEmpty());
  // HOME a prefix of the account home (/Users/u vs /Users/uv): Qt's plain
  // string replace yields /Users/u/.qttestv/...; not a real mapping.
  QVERIFY(!testCacheMapping(CacheOs::MacOS, QStringLiteral("/Users/uv/Library/Caches/") + t,
                            QStringLiteral("/Users/u/.qttestv/Library/Caches/") + t, homeM, t)
               .problem.isEmpty());
  // A best-guess directory that is not the prefix mapping.
  QVERIFY(!testCacheMapping(CacheOs::MacOS, macNormal,
                            QStringLiteral("/Users/u/.qttest/Caches/") + t, homeM, t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::MacOS, macNormal,
                            QStringLiteral("/Users/u/Library/Caches/qttest/") + t, homeM, t)
               .problem.isEmpty());

  // Windows: <LocalAppData>/<token>/cache vs <LocalAppData>/qttest/<token>/cache.
  const QString lad = QStringLiteral("C:/Users/u/AppData/Local");
  m = testCacheMapping(CacheOs::Windows, lad + QLatin1Char('/') + t + QStringLiteral("/cache"),
                       lad + QStringLiteral("/qttest/") + t + QStringLiteral("/cache"), QString(),
                       t);
  QVERIFY2(m.problem.isEmpty(), qPrintable(m.problem));
  QCOMPARE(m.testBase, lad + QStringLiteral("/qttest"));
  QCOMPARE(m.privateDir, lad + QStringLiteral("/qttest/") + t);
  // Paths compare case-insensitively there.
  QVERIFY(testCacheMapping(
              CacheOs::Windows, lad.toLower() + QLatin1Char('/') + t + QStringLiteral("/cache"),
              lad + QStringLiteral("/QtTest/") + t + QStringLiteral("/cache"), QString(), t)
              .problem.isEmpty());
  // Unchanged base that contains a qttest directory.
  const QString winMarker = lad + QStringLiteral("/qttest/") + t + QStringLiteral("/cache");
  QVERIFY(
      !testCacheMapping(CacheOs::Windows, winMarker, winMarker, QString(), t).problem.isEmpty());
  // Diverging app names under the same base.
  QVERIFY(!testCacheMapping(CacheOs::Windows, lad + QStringLiteral("/other/cache"), winMarker,
                            QString(), t)
               .problem.isEmpty());
  // A different base (the environment's LOCALAPPDATA vs the known folder).
  QVERIFY(!testCacheMapping(CacheOs::Windows, lad + QLatin1Char('/') + t + QStringLiteral("/cache"),
                            QStringLiteral("D:/sandbox/qttest/") + t + QStringLiteral("/cache"),
                            QString(), t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Windows,
                            QStringLiteral("C:\\x\\") + t + QStringLiteral("\\cache"), winMarker,
                            QString(), t)
               .problem.isEmpty());

  // Unsupported platforms, or an unusable token, fail closed.
  QVERIFY(!testCacheMapping(CacheOs::Unsupported, QStringLiteral("/a/") + t,
                            QStringLiteral("/b/") + t, QStringLiteral("/a"), t)
               .problem.isEmpty());
  QVERIFY(!testCacheMapping(CacheOs::Xdg, QStringLiteral("/home/u/.cache"),
                            QStringLiteral("/home/u/.qttest/cache"), homeX, QString())
               .problem.isEmpty());
}

void TestPlatformBackgroundCandidates::privateCacheDirsShareAnAbsentParentWithoutRemovingIt() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString base = tmp.filePath(QStringLiteral("home/.qttest"));
  const QString parent = base + QStringLiteral("/cache");
  QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("home"))));

  // Two overlapping lifetimes, the common parent initially absent.
  auto a =
      std::make_unique<PrivateCacheDir>(base, parent + QStringLiteral("/tok-a"), Qt::CaseSensitive);
  auto b =
      std::make_unique<PrivateCacheDir>(base, parent + QStringLiteral("/tok-b"), Qt::CaseSensitive);
  QCOMPARE(a->reserve(), QString());
  QCOMPARE(b->reserve(), QString());
  QVERIFY(a->owned() && b->owned());
  QVERIFY(QFileInfo(a->path()).isDir() && QFileInfo(b->path()).isDir());
  touch(a->path(), QStringLiteral("kartend/a.json"));
  touch(b->path(), QStringLiteral("kartend/b.json"));

  // Cleaning one leaves the other and the parent usable.
  a.reset();
  QVERIFY(!QFileInfo::exists(parent + QStringLiteral("/tok-a")));
  QVERIFY(QFileInfo(parent).isDir());
  QVERIFY(QFileInfo::exists(b->path() + QStringLiteral("/kartend/b.json")));
  touch(b->path(), QStringLiteral("kartend/b2.json"));
  auto c =
      std::make_unique<PrivateCacheDir>(base, parent + QStringLiteral("/tok-c"), Qt::CaseSensitive);
  QCOMPARE(c->reserve(), QString());

  // Cleanup never removes the shared parent, even once it is empty.
  b.reset();
  QVERIFY(!QFileInfo::exists(parent + QStringLiteral("/tok-b")));
  QVERIFY(QFileInfo(parent).isDir());
  QVERIFY(QFileInfo(c->path()).isDir());
  c.reset();
  QVERIFY(!QFileInfo::exists(parent + QStringLiteral("/tok-c")));
  QVERIFY(QFileInfo(parent).isDir());
  QVERIFY(
      QDir(parent).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System));
  QVERIFY(QFileInfo(base).isDir());
}

void TestPlatformBackgroundCandidates::privateCacheDirRefusesExistingOrRedirectedTargets() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString base = tmp.filePath(QStringLiteral(".qttest"));
  const QString parent = base + QStringLiteral("/cache");

  // A pre-existing private directory is refused and never adopted or removed.
  touch(parent, QStringLiteral("taken/keep.json"), "keep");
  {
    PrivateCacheDir taken(base, parent + QStringLiteral("/taken"), Qt::CaseSensitive);
    QVERIFY(!taken.reserve().isEmpty());
    QVERIFY(!taken.owned());
  }
  QVERIFY(QFileInfo::exists(parent + QStringLiteral("/taken/keep.json")));
  // A file where the directory would go.
  touch(parent, QStringLiteral("plain"), "f");
  {
    PrivateCacheDir file(base, parent + QStringLiteral("/plain"), Qt::CaseSensitive);
    QVERIFY(!file.reserve().isEmpty());
    QVERIFY(!file.owned());
  }
  QVERIFY(QFileInfo(parent + QStringLiteral("/plain")).isFile());
  // A target outside the base, or the base itself.
  {
    PrivateCacheDir outside(base, tmp.filePath(QStringLiteral("elsewhere/tok")), Qt::CaseSensitive);
    QVERIFY(!outside.reserve().isEmpty());
    PrivateCacheDir itself(base, base, Qt::CaseSensitive);
    QVERIFY(!itself.reserve().isEmpty());
  }
  QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("elsewhere"))));

#ifdef Q_OS_UNIX
  // Links: a dangling link at the target, and a linked parent between the
  // base and the target, would redirect the I/O; both are refused and
  // nothing is created at the link targets.
  const QString away = tmp.filePath(QStringLiteral("away"));
  QVERIFY(QDir().mkpath(away));
  QVERIFY(QFile::link(tmp.filePath(QStringLiteral("away/dangling")),
                      parent + QStringLiteral("/dangling")));
  {
    PrivateCacheDir dangling(base, parent + QStringLiteral("/dangling"), Qt::CaseSensitive);
    QVERIFY(!dangling.reserve().isEmpty());
    QVERIFY(!dangling.owned());
  }
  QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("away/dangling"))));
  QVERIFY(QFile::link(away, base + QStringLiteral("/linked")));
  {
    PrivateCacheDir viaLink(base, base + QStringLiteral("/linked/tok"), Qt::CaseSensitive);
    QVERIFY(!viaLink.reserve().isEmpty());
    QVERIFY(!viaLink.owned());
  }
  QVERIFY(QDir(away).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden));
  // The base itself a link.
  const QString linkedBase = tmp.filePath(QStringLiteral("linkedbase"));
  QVERIFY(QFile::link(away, linkedBase));
  {
    PrivateCacheDir linkBase(linkedBase, linkedBase + QStringLiteral("/cache/tok"),
                             Qt::CaseSensitive);
    QVERIFY(!linkBase.reserve().isEmpty());
  }
  QVERIFY(QDir(away).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden));
#endif
}

void TestPlatformBackgroundCandidates::newPickReplacesSavedChoiceAndSurvivesReopen() {
  // Integrated slice: the offline cache source lists the collection's retained
  // platform art, the choice helper picks a different image than the one
  // already saved as the user's, and the real collection-background
  // serializer writes it over the same INI. Reopening must show the new pick
  // as the marked wallpaper. This exercises the serializer, not the
  // application's settings-manager caller or its path sanitizer: the
  // sanitizer here is the identity used by the settings round-trip tests.
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString shared = writeSnesArtTree(tmp.path());
  const QString cachePath = writeSyntheticCache(tmp.path());
  QVERIFY(!cachePath.isEmpty());
  const QString iniPath = QDir(tmp.path()).filePath(QStringLiteral("collection.ini"));
  const auto identitySanitize = [](const QString &value, const QString &) { return value; };
  const auto saveTo = [&](const CollectionBackground &bg) {
    QSettings out(iniPath, QSettings::IniFormat);
    CollectionBackgroundPersistence::save(out, bg, identitySanitize);
    out.sync();
    QCOMPARE(out.status(), QSettings::NoError);
  };
  const auto loadFrom = [&]() {
    QSettings in(iniPath, QSettings::IniFormat);
    CollectionBackground bg;
    CollectionBackgroundPersistence::load(in, bg, QStringLiteral("snes"), identitySanitize);
    return bg;
  };

  const QDir s(shared);
  const QString oldPath = s.filePath(QStringLiteral("illustration/platform_2.png"));
  const QString newPath = s.filePath(QStringLiteral("photo/platform_2.jpg"));

  // An earlier user pick of the illustration, already marked, is saved.
  CollectionBackground saved = videoBackgroundWithEverythingSet();
  saved.backgroundType = BackgroundType::Image;
  saved.backgroundImage = oldPath;
  saved.backgroundImageChosenPath = oldPath;
  saveTo(saved);
  const CollectionBackground before = loadFrom();
  QCOMPARE(before.backgroundType, BackgroundType::Image);
  QCOMPARE(before.backgroundImage, oldPath);
  QCOMPARE(before.backgroundImageChosenPath, oldPath);

  // The collection's candidates, via the explicit-path offline cache entry
  // point: no override, platform autodetected from the synthetic catalog.
  const CollectionConfig snes = collectionAt(
      QStringLiteral("snes"), placeholderArtworkDir(tmp.path()), -1, {QStringLiteral("sfc")});
  const QList<Candidate> candidates =
      CollectionPlatformBackgrounds::forCollectionFromCache(snes, cachePath);
  const QList<Candidate> want{
      {QStringLiteral("illustration"), oldPath},
      {QStringLiteral("photo"), newPath},
  };
  QCOMPARE(candidates, want);

  // Pick the other retained image and save the helper's result as-is.
  const std::optional<CollectionBackground> picked =
      PlatformBackgroundChoice::choose(before, candidates, newPath);
  QVERIFY(picked.has_value());
  saveTo(*picked);

  // Reopen: the new pick replaced the old one, and is still the user's.
  const CollectionBackground after = loadFrom();
  QCOMPARE(after.backgroundType, BackgroundType::Image);
  QCOMPARE(after.backgroundImage, newPath);
  QCOMPARE(after.backgroundImageChosenPath, newPath);
  QVERIFY(after.backgroundImageChosenPath != oldPath);
  // Unrelated persisted fields are unchanged by the replacement.
  QCOMPARE(after.headerLogoImage, before.headerLogoImage);
  QCOMPARE(after.headerLogoImage, QStringLiteral("/old/header-logo.png"));
  QCOMPARE(after.backgroundVideo, QStringLiteral("/old/loop.mp4"));
  QCOMPARE(after.vignetteIntensity, 41);
  QCOMPARE(after, *picked);
}

QTEST_GUILESS_MAIN(TestPlatformBackgroundCandidates)
#include "test_platformbackgroundcandidates.moc"
