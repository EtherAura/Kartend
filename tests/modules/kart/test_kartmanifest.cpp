#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include "kartformat.h"
#include "kartmanifest.h"

class TestKartManifest : public QObject {
  Q_OBJECT

private slots:
  void testFormatMagicConstants();
  void testEmptyManifestRoundTrip();
  void testFullManifestRoundTrip();
  void testCollectionConfigAllFieldsRoundTrip();
  void testImportClampsOutOfRangeLayout();
  void testItemMetadataRoundTrip();
  void testParseRejectsInvalidJson();
  void testParseRejectsNonObjectRoot();
  void testParseRejectsMissingFormatVersion();
  void testParseRejectsMissingUuid();
  void testParseRejectsMissingName();
  void testParseRequiredFieldValues_data();
  void testParseRequiredFieldValues();
  void testParseRejectsNewerFormatVersion();
  void testParseRejectsOversizedLaunchersArray();
  void testParseRejectsOversizedItemsArray();
  void testParseRejectsOversizedPlaylistsArray();
  void testParseRejectsOversizedPlaylistItemsArray();
  void testParseAcceptsLaunchersAtCap();
  void testPlaylistRoundTrip();
  void testV1ManifestParsesWithEmptyPlaylists();

  // Kartend-auh7u: sidebar justification manifest compat.
  void testSidebarJustificationDefaultsWhenKeyAbsent();
  void testSidebarJustificationFullHeightSurvivesRoundTrip();
  void testSidebarJustificationLegacyValues_data();
  void testSidebarJustificationLegacyValues();
  // Kartend-fh3ab: the user-state fields and hand-linked artwork carriers.
  void testUserStateFieldsDefaultWhenKeysAbsent();
  void testUserStateRatingIsClamped();
  void testParseRejectsOversizedArtworkLinksArray();

  // Kartend-0wri2: navigation-sidebar clusters in the bundle.
  void testNavigationSidebarDefaultsWhenKeysAbsent();
  void testNavigationSidebarSizesAreClamped();
  void testSystemIconIdentitiesRejectPathTraversal();
};

namespace {
// Minimal valid manifest JSON whose `field` array holds `count` copies of
// `element` — built textually so an over-cap array costs kilobytes of JSON
// instead of serializing hundreds of thousands of populated structs.
QByteArray manifestWithArray(const char *field, qsizetype count, const char *element) {
  QByteArray arr = (QByteArray(element) + ',').repeated(count);
  arr.chop(1); // trailing comma
  return QByteArray("{\"format_version\":1,\"uuid\":\"u\",\"name\":\"n\",\"") + field + "\":[" +
         arr + "]}";
}
} // namespace

void TestKartManifest::testFormatMagicConstants() {
  QCOMPARE(KartFormat::MAGIC_SIZE, 8);
  QCOMPARE(KartFormat::CURRENT_VERSION, 2u);
  QCOMPARE(KartFormat::SHA256_SIZE, 32);
  const char good[] = {'K', 'A', 'R', 'T', 0, 0, 0, 1};
  QVERIFY(KartFormat::hasMagic(good, 8));
  const char bad[] = {'F', 'A', 'I', 'L', 0, 0, 0, 1};
  QVERIFY(!KartFormat::hasMagic(bad, 8));
  QVERIFY(!KartFormat::hasMagic(good, 7));
  QVERIFY(!KartFormat::hasMagic(nullptr, 8));
}

void TestKartManifest::testEmptyManifestRoundTrip() {
  KartManifest::Manifest m;
  m.uuid = "11111111-2222-3333-4444-555555555555";
  m.name = "Empty";
  m.version = "1.0.0";
  m.createdAt = "2026-05-05T00:00:00Z";

  const QByteArray bytes = KartManifest::serialize(m);
  QVERIFY(!bytes.isEmpty());

  auto result = KartManifest::parse(bytes);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  const auto &parsed = result.value();
  QCOMPARE(parsed.uuid, m.uuid);
  QCOMPARE(parsed.name, m.name);
  QCOMPARE(parsed.version, m.version);
  QCOMPARE(parsed.formatVersion, KartFormat::CURRENT_VERSION);
  QVERIFY(parsed.items.isEmpty());
  QVERIFY(parsed.launchers.isEmpty());
}

void TestKartManifest::testFullManifestRoundTrip() {
  KartManifest::Manifest m;
  m.uuid = "abc";
  m.version = "2.1.0";
  m.createdAt = "2026-05-05T12:34:56Z";
  m.name = "Test Cart";
  m.author = "tester";
  m.description = "A test kart";
  m.license = "CC0";

  m.collectionConfig.name = "Genesis";
  m.collectionConfig.type = "Games";
  m.collectionConfig.mediaDirectory = "media";
  m.collectionConfig.artworkDirectory = "artwork";
  m.collectionConfig.gridLayout.gridWidth = 6;
  m.collectionConfig.viewType = ViewType::CoverFlow;
  m.collectionConfig.extensions = {"bin", "smd", "md"};

  LauncherPreset preset;
  preset.id = "preset-1";
  preset.name = "RetroArch";
  preset.launcherPath = "/usr/bin/retroarch";
  preset.corePath = "/cores/genesis_plus_gx_libretro.so";
  preset.launchParameters = "-L %CORE% %ROM%";
  m.launchers.append(preset);

  KartManifest::Item item;
  item.mediaPath = "media/Sonic.bin";
  item.artworkPath = "artwork/Sonic.png";
  item.videoPath = "video/Sonic.mp4";
  item.title = "Sonic the Hedgehog";
  item.metadata.title = "Sonic the Hedgehog";
  item.metadata.description = "Side-scrolling platformer";
  item.metadata.genre = "Platformer";
  item.metadata.developer = "Sonic Team";
  item.metadata.releaseDate = "1991-06-23";
  item.metadata.runtimeSeconds = 7200;
  item.metadata.tags = "[\"classic\"]";
  item.metadata.launcherIndex = 1;
  item.launcherIndex = 1;
  m.items.append(item);

  const QByteArray bytes = KartManifest::serialize(m);
  auto result = KartManifest::parse(bytes);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));

  const auto &parsed = result.value();
  QCOMPARE(parsed, m);
}

void TestKartManifest::testCollectionConfigAllFieldsRoundTrip() {
  KartManifest::Manifest m;
  m.uuid = "u";
  m.name = "n";

  CollectionConfig &c = m.collectionConfig;
  c.name = "C";
  c.type = "T";
  c.launcher.launcherPath = "/lp";
  c.launcher.corePath = "/cp";
  c.launcher.launchParameters = "-p";
  c.launcher.launcherName = "Primary";
  // Two launchers exist (the primary above + the "Secondary" additional
  // launcher appended below), so index 1 is in range and round-trips. An
  // out-of-range value is intentionally clamped at the import boundary now
  // (Kartend-aep2e), so this must stay within [0, launcherCount()-1].
  c.launcher.defaultLauncherIndex = 1;
  c.mediaDirectory = "md";
  c.artworkDirectory = "ad";
  c.videoDirectory = "vd";
  c.manualDirectory = "mand";
  c.placeholderArtwork = "ph.png";
  c.collectionIcon = "icon.png";
  c.extensions = {"a", "b"};
  c.customArtworkTypes = {"flyer", "marquee"};
  c.gridLayout.gridWidth = 7;
  c.gridLayout.horizontalGridHeight = 4;
  c.sidebar.sidebarVisible = true;
  c.parentCollectionIndex = 3;
  c.isSubcollection = true;
  c.showAllSubcollectionItems = true;
  c.hideTitles = true;
  c.hideSubcollectionTitles = true;
  c.filter.titleExclusionPatterns = {"\\(USA\\)"};
  c.filter.titleExclusionEnabled = false;
  c.horizontalAlignment = HorizontalAlignment::Right;
  c.sidebar.sidebarMode = DetailsPaneMode::Expand;
  c.sidebar.sidebarPosition = DetailsPanePosition::Left;
  // Kartend-auh7u: non-default so the operator== round-trip below proves the
  // manifest carries it.
  c.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  c.sidebar.sidebarBackgroundType = DetailsPaneBackgroundType::Pattern;
  c.sidebar.sidebarBackgroundColor = "#112233";
  c.sidebar.sidebarBackgroundImage = "bg.png";
  c.sidebar.sidebarPattern = DetailsPanePattern::Crosshatch;
  c.sidebar.sidebarPatternIntensity = 75;
  c.sidebar.sidebarPatternColor = "#ffffff";
  c.sidebar.sidebarTextColor = "#000000";
  c.sidebar.sidebarAccentColor = "#ff00ff";
  c.sidebar.sidebarHeaderBgColor = "#aabbcc";
  c.sidebar.sidebarSectionBgColor = "#ccbbaa";
  c.sidebar.sidebarHeaderBgOpacity = 100;
  c.sidebar.sidebarSectionBgOpacity = 80;
  c.sidebar.sidebarWidth = 320;
  c.sidebar.sidebarWidthLocked = false;
  c.sidebar.sidebarActiveTab = DetailsPaneTab::Collection;
  c.sidebar.sidebarFontFamily = "Inter";
  c.sidebar.sidebarFontPointSize = 12;
  c.viewType = ViewType::Horizontal;
  c.hideMissingArtwork = true;
  c.gridLayout.horizontalSpacing = 25;
  c.gridLayout.verticalSpacing = 30;
  // Autohide on one axis and Hide on the other, so a writer that collapsed
  // the mode back to a bool would lose the distinction here.
  c.gridLayout.horizontalScrollbarMode = ScrollbarMode::Autohide;
  c.gridLayout.verticalScrollbarMode = ScrollbarMode::Hide;
  c.gridLayout.itemWidth = 200;
  c.gridLayout.itemHeight = 250;
  c.gridLayout.fontSize = 14;
  c.gridLayout.cornerRadius = 8;
  c.background.backgroundType = BackgroundType::Video;
  c.background.backgroundColor = "#1a1a2e";
  c.background.backgroundImage = "bg2.png";
  c.background.backgroundVideo = "bg.mp4";
  c.background.primaryColor = "#abcdef";
  c.background.tileColor = "#fedcba";
  c.background.selectionColor = "#00ff00";
  c.background.headerLogoImage = "logo.png";
  c.background.headerLogoPosition = HeaderLogoPosition::TopRight;
  c.background.vignetteEnabled = true;
  c.background.vignetteIntensity = 80;
  c.background.wallpaperParallax = true;
  c.background.parallaxStrength = 50;
  c.background.toolbarBackdropBlur = true;
  c.background.backdropBlurRadius = 20;
  c.archive.extractArchives = true;
  c.archive.extractedExtension = "iso";
  c.expandMode = true;
  c.importSource = "steam";
  c.folderBrowsing.includeContentSubfolders = true;
  c.folderBrowsing.includeArtworkSubfolders = true;
  c.folderBrowsing.showAllSubfolderItems = true;
  c.folderBrowsing.hideSubfolderTitles = true;
  c.folderBrowsing.showHiddenFolders = true;
  c.listView.listFontSize = 11;
  c.listView.listRowHeight = 28;
  c.listView.listRowColor = "#222222";
  c.listView.listAltRowColor = "#333333";
  c.customFontFamily = "Roboto";
  c.additionalParentNames = {"P1", "P2"};

  // Kartend-0wri2: the navigation sidebar's two clusters. Every field is set
  // AWAY from its default, so the whole-struct QCOMPARE below fails for any
  // one the manifest forgets — which is exactly how they were lost before.
  c.collectionTree.treeVisible = false;
  c.collectionTree.treePosition = DetailsPanePosition::Right;
  c.collectionTree.treeJustification = SidebarJustification::BelowToolbar;
  c.collectionTree.treeMode = DetailsPaneMode::Overlay;
  c.collectionTree.treeWidth = 300;
  c.collectionTree.treeIconDisplay = TreeIconDisplay::IconAndText;
  c.collectionTree.treeScrollClippedLabels = true;
  c.collectionTree.treeScrollClippedLabelsOnHover = false;
  c.collectionTree.treeShowLines = true;
  c.collectionTree.treeIconSize = 48;
  c.collectionTree.treeIconStyle = TreeIconStyle::MonochromeDark;
  c.collectionTree.treeColorizeSelected = true;
  c.collectionTree.treeScrollbarMode = ScrollbarMode::Autohide;
  c.collectionTree.treeIconTintColor = "#778899";

  c.systemIcon.enabled = true;
  c.systemIcon.systemName = "Nintendo - Game Boy Advance";
  c.systemIcon.systemAutoDetected = true;
  c.systemIcon.subject = SystemIconSubject::Console;
  c.systemIcon.packOverride = "monochrome";
  c.systemIcon.style = TreeIconStyle::Tinted;
  c.systemIcon.useCollectionArtwork = true;
  c.systemIcon.placement = SystemIconPlacement::AfterName;
  c.systemIcon.iconSize = 24;

  LauncherConfig lc;
  lc.name = "Secondary";
  lc.launcherPath = "/lp2";
  lc.corePath = "/cp2";
  lc.launchParameters = "-q";
  lc.presetId = "preset-x";
  c.launcher.additionalLaunchers.append(lc);

  const QByteArray bytes = KartManifest::serialize(m);
  auto result = KartManifest::parse(bytes);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  QCOMPARE(result.value().collectionConfig, c);
}

// A bundle written before Kartend-0wri2 has none of these keys. Each must read
// as its STRUCT DEFAULT, not as false/0 — otherwise importing an older bundle
// would hide the panel and blank the glyph rather than leaving them alone.
void TestKartManifest::testNavigationSidebarDefaultsWhenKeysAbsent() {
  const QByteArray json = R"({"format_version":1,"uuid":"u","name":"n",
                              "collection":{"name":"C"}})";
  auto result = KartManifest::parse(json);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  const CollectionConfig &c = result.value().collectionConfig;

  const CollectionTreeSettings treeDefaults;
  QCOMPARE(c.collectionTree.treeVisible, treeDefaults.treeVisible);
  QCOMPARE(c.collectionTree.treePosition, treeDefaults.treePosition);
  QCOMPARE(c.collectionTree.treeJustification, treeDefaults.treeJustification);
  QCOMPARE(c.collectionTree.treeMode, treeDefaults.treeMode);
  QCOMPARE(c.collectionTree.treeWidth, treeDefaults.treeWidth);
  QCOMPARE(c.collectionTree.treeIconDisplay, treeDefaults.treeIconDisplay);
  QCOMPARE(c.collectionTree.treeScrollClippedLabelsOnHover,
           treeDefaults.treeScrollClippedLabelsOnHover);
  QCOMPARE(c.collectionTree.treeIconSize, treeDefaults.treeIconSize);
  QCOMPARE(c.collectionTree.treeIconStyle, treeDefaults.treeIconStyle);
  QCOMPARE(c.collectionTree.treeScrollbarMode, treeDefaults.treeScrollbarMode);

  const SystemIconSettings iconDefaults;
  QCOMPARE(c.systemIcon.enabled, iconDefaults.enabled);
  QCOMPARE(c.systemIcon.systemName, QString());
  QCOMPARE(c.systemIcon.subject, iconDefaults.subject);
  QCOMPARE(c.systemIcon.style, iconDefaults.style);
  QCOMPARE(c.systemIcon.placement, iconDefaults.placement);
  QCOMPARE(c.systemIcon.iconSize, iconDefaults.iconSize);
}

// The sizes travel as plain numbers, so a hand-edited bundle can carry a panel
// wider than any screen or a glyph big enough to be an allocation. They are
// bounded by CollectionConfig::clampValues() the same way the layout fields
// are — the clamp lives there rather than in the loaders alone precisely
// because the bundle is now a second entry point.
void TestKartManifest::testNavigationSidebarSizesAreClamped() {
  KartManifest::Manifest m;
  m.uuid = "u";
  m.name = "n";
  m.collectionConfig.name = "C";
  m.collectionConfig.collectionTree.treeWidth = 9'000'000;
  m.collectionConfig.collectionTree.treeIconSize = -50;
  m.collectionConfig.systemIcon.iconSize = 100'000;

  auto result = KartManifest::parse(KartManifest::serialize(m));
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  const CollectionConfig &c = result.value().collectionConfig;
  QCOMPARE(c.collectionTree.treeWidth, CollectionTreeSettings::kMaxWidth);
  QCOMPARE(c.collectionTree.treeIconSize, CollectionTreeSettings::kMinIconSize);
  QCOMPARE(c.systemIcon.iconSize, SystemIconSettings::kMaxIconSize);
}

// systemName and packOverride are identities, not paths — but they BECOME path
// components when RetroArchIcons resolves the glyph, so a hostile bundle must
// not be able to smuggle a traversal through them. Dropped rather than
// sanitised: the row simply gets no glyph, which is the same outcome as naming
// a system the importing machine does not have.
void TestKartManifest::testSystemIconIdentitiesRejectPathTraversal() {
  KartManifest::Manifest m;
  m.uuid = "u";
  m.name = "n";
  m.collectionConfig.name = "C";
  m.collectionConfig.systemIcon.systemName = "../../../../etc/passwd";
  m.collectionConfig.systemIcon.packOverride = "..";

  auto result = KartManifest::parse(KartManifest::serialize(m));
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  QCOMPARE(result.value().collectionConfig.systemIcon.systemName, QString());
  QCOMPARE(result.value().collectionConfig.systemIcon.packOverride, QString());

  // A separator-bearing name is refused for the same reason.
  m.collectionConfig.systemIcon.systemName = "packs/evil";
  auto slashed = KartManifest::parse(KartManifest::serialize(m));
  QVERIFY(slashed.isOk());
  QCOMPARE(slashed.value().collectionConfig.systemIcon.systemName, QString());

  // ...while an ordinary libretro system name survives untouched.
  m.collectionConfig.systemIcon.systemName = "Nintendo - Game Boy Advance";
  m.collectionConfig.systemIcon.packOverride = "monochrome";
  auto good = KartManifest::parse(KartManifest::serialize(m));
  QVERIFY(good.isOk());
  QCOMPARE(good.value().collectionConfig.systemIcon.systemName,
           QStringLiteral("Nintendo - Game Boy Advance"));
  QCOMPARE(good.value().collectionConfig.systemIcon.packOverride, QStringLiteral("monochrome"));
}

void TestKartManifest::testImportClampsOutOfRangeLayout() {
  // An untrusted / corrupt .kart can carry absurd or negative numeric layout
  // fields. The importer must clamp them at the boundary (Kartend audit E-03)
  // to the same UI-enforced ranges the settings loader applies, so they can't
  // drive a degenerate layout or a huge allocation downstream.
  KartManifest::Manifest m;
  m.uuid = "u";
  m.name = "n";
  CollectionConfig &c = m.collectionConfig;
  c.name = "C";
  c.gridLayout.itemWidth = 9'000'000;
  c.gridLayout.itemHeight = -50;
  c.gridLayout.fontSize = 100'000;
  c.gridLayout.gridWidth = 0;
  c.background.vignetteIntensity = 999;
  c.background.parallaxStrength = -10;
  c.background.backdropBlurRadius = 9999;
  c.sidebar.sidebarWidth = -1;

  const QByteArray bytes = KartManifest::serialize(m);
  const auto result = KartManifest::parse(bytes);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  const CollectionConfig &got = result.value().collectionConfig;

  // Parsed values match the canonical clamp the settings path applies.
  CollectionConfig expected = m.collectionConfig;
  expected.clampValues();
  QCOMPARE(got.gridLayout.itemWidth, expected.gridLayout.itemWidth);
  QCOMPARE(got.gridLayout.itemHeight, expected.gridLayout.itemHeight);
  QCOMPARE(got.gridLayout.fontSize, expected.gridLayout.fontSize);
  QCOMPARE(got.gridLayout.gridWidth, expected.gridLayout.gridWidth);
  QCOMPARE(got.sidebar.sidebarWidth, expected.sidebar.sidebarWidth);

  // The absurd inputs were actually narrowed (documented clamp bounds).
  QVERIFY(got.gridLayout.itemWidth < 9'000'000);
  QVERIFY(got.gridLayout.itemHeight > 0);
  QCOMPARE(got.background.vignetteIntensity, 100);
  QCOMPARE(got.background.parallaxStrength, 0);
  QCOMPARE(got.background.backdropBlurRadius, 32);
}

void TestKartManifest::testItemMetadataRoundTrip() {
  KartManifest::Manifest m;
  m.uuid = "u";
  m.name = "n";

  KartManifest::Item it;
  it.mediaPath = "media/x.bin";
  it.title = "X";
  it.metadata.title = "Long X";
  it.metadata.description = "desc";
  it.metadata.genre = "g";
  it.metadata.developer = "dev";
  it.metadata.publisher = "pub";
  it.metadata.releaseDate = "2026";
  it.metadata.contentRating = "E";
  it.metadata.players = "1-2";
  it.metadata.runtimeSeconds = 120;
  it.metadata.tags = "[\"a\"]";
  it.metadata.customFields = "{\"k\":\"v\"}";
  it.metadata.manualPath = "manual/x.pdf";
  it.metadata.launcherIndex = 3;
  it.metadata.source = "user";
  // Kartend-fh3ab: the user-state half of item_metadata — these six were
  // silently dropped by the serializer while the backup doc promised they
  // round-trip. The operator== compare below covers them from now on.
  it.metadata.notes = "multi\nline notes";
  it.metadata.sourceUrl = "https://example.org/where-i-found-it";
  it.metadata.rating = 7;
  it.metadata.isPinned = true;
  it.metadata.isHidden = true;
  it.metadata.continueLater = true;
  it.launcherIndex = 3;
  // Kartend-fh3ab: bundled hand-linked artwork travels per item; the type
  // string is carried exactly, custom types included.
  it.artworkLinks.append({QStringLiteral("front"), QStringLiteral("item_artwork/0/front.png")});
  it.artworkLinks.append(
      {QStringLiteral("My Custom Type!"), QStringLiteral("item_artwork/0/my_custom_type_.jpg")});
  m.items.append(it);

  const QByteArray bytes = KartManifest::serialize(m);
  auto result = KartManifest::parse(bytes);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  QCOMPARE(result.value().items.size(), 1);
  QCOMPARE(result.value().items.first(), it);
}

void TestKartManifest::testParseRejectsInvalidJson() {
  auto result = KartManifest::parse("{not-valid-json");
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestParseFailed));
}

void TestKartManifest::testParseRejectsNonObjectRoot() {
  auto result = KartManifest::parse("[1,2,3]");
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseRejectsMissingFormatVersion() {
  auto result = KartManifest::parse("{\"uuid\":\"u\",\"name\":\"n\"}");
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseRejectsMissingUuid() {
  auto result = KartManifest::parse("{\"format_version\":1,\"name\":\"n\"}");
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseRejectsMissingName() {
  auto result = KartManifest::parse("{\"format_version\":1,\"uuid\":\"u\"}");
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseRequiredFieldValues_data() {
  QTest::addColumn<QString>("field");
  QTest::addColumn<QJsonValue>("value");
  QTest::addColumn<bool>("valid");

  const QString formatVersion = QStringLiteral("format_version");
  QTest::newRow("version-string") << formatVersion << QJsonValue(QStringLiteral("1")) << false;
  QTest::newRow("version-fractional") << formatVersion << QJsonValue(1.5) << false;
  QTest::newRow("version-zero") << formatVersion << QJsonValue(0) << false;
  QTest::newRow("version-supported")
      << formatVersion << QJsonValue(static_cast<int>(KartFormat::CURRENT_VERSION)) << true;

  const QString uuid = QStringLiteral("uuid");
  QTest::newRow("uuid-empty") << uuid << QJsonValue(QStringLiteral("")) << false;
  QTest::newRow("uuid-null") << uuid << QJsonValue(QJsonValue::Null) << false;
  QTest::newRow("uuid-number") << uuid << QJsonValue(123) << false;
  QTest::newRow("uuid-nonempty") << uuid
                                 << QJsonValue(
                                        QStringLiteral("11111111-2222-3333-4444-555555555555"))
                                 << true;

  const QString name = QStringLiteral("name");
  QTest::newRow("name-empty") << name << QJsonValue(QStringLiteral("")) << false;
  QTest::newRow("name-null") << name << QJsonValue(QJsonValue::Null) << false;
  QTest::newRow("name-number") << name << QJsonValue(123) << false;
  QTest::newRow("name-nonempty") << name << QJsonValue(QStringLiteral("Collection\nExtras"))
                                 << true;
}

void TestKartManifest::testParseRequiredFieldValues() {
  QFETCH(QString, field);
  QFETCH(QJsonValue, value);
  QFETCH(bool, valid);

  QJsonObject root{{"format_version", 1}, {"uuid", "u"}, {"name", "Collection"}};
  root.insert(field, value);

  const auto result = KartManifest::parse(QJsonDocument(root).toJson(QJsonDocument::Compact));
  if (valid) {
    QVERIFY2(result.isOk(), qPrintable(result.error().message));
    QCOMPARE(result.value().formatVersion,
             static_cast<unsigned>(root.value("format_version").toInt()));
    QCOMPARE(result.value().uuid, root.value("uuid").toString());
    QCOMPARE(result.value().name, root.value("name").toString());
  } else {
    QVERIFY(result.isError());
    QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
  }
}

void TestKartManifest::testParseRejectsNewerFormatVersion() {
  auto result = KartManifest::parse("{\"format_version\":99,\"uuid\":\"u\",\"name\":\"n\"}");
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartVersionUnsupported));
}

void TestKartManifest::testParseRejectsOversizedLaunchersArray() {
  // The 64 MiB manifest-size cap alone still admits arrays whose parsed form
  // expands far beyond the JSON text; parse must reject — not truncate — any
  // array past its ceiling, matching the extraction loop's contract.
  auto result = KartManifest::parse(
      manifestWithArray("launchers", KartFormat::MAX_MANIFEST_LAUNCHERS + 1, "{}"));
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseRejectsOversizedItemsArray() {
  auto result =
      KartManifest::parse(manifestWithArray("items", KartFormat::MAX_MANIFEST_ITEMS + 1, "{}"));
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseRejectsOversizedPlaylistsArray() {
  auto result = KartManifest::parse(
      manifestWithArray("playlists", KartFormat::MAX_MANIFEST_PLAYLISTS + 1, "{}"));
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseRejectsOversizedPlaylistItemsArray() {
  // One playlist whose own items array crosses the ceiling — the per-playlist
  // list gets the same bound as the top-level items array.
  QByteArray items = QByteArray("{},").repeated(KartFormat::MAX_MANIFEST_ITEMS + 1);
  items.chop(1);
  const QByteArray json =
      QByteArray(
          "{\"format_version\":2,\"uuid\":\"u\",\"name\":\"n\",\"playlists\":[{\"items\":[") +
      items + "]}]}";
  auto result = KartManifest::parse(json);
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

void TestKartManifest::testParseAcceptsLaunchersAtCap() {
  // The ceiling is exclusive-over, not at: exactly MAX_MANIFEST_LAUNCHERS
  // entries must still parse.
  auto result =
      KartManifest::parse(manifestWithArray("launchers", KartFormat::MAX_MANIFEST_LAUNCHERS, "{}"));
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  QCOMPARE(result.value().launchers.size(), KartFormat::MAX_MANIFEST_LAUNCHERS);
}

void TestKartManifest::testPlaylistRoundTrip() {
  KartManifest::Manifest m;
  m.uuid = "11111111-2222-3333-4444-555555555555";
  m.name = "Demos";

  KartManifest::PlaylistEntry staticPl;
  staticPl.name = "Favorites";
  staticPl.icon = "star";
  staticPl.reservedKind = "favorites";
  staticPl.isSmart = false;
  KartManifest::PlaylistItemEntry it;
  it.mediaPath = "media/x.mkv";
  it.position = 0;
  staticPl.items.append(it);
  m.playlists.append(staticPl);

  KartManifest::PlaylistEntry smartPl;
  smartPl.name = "Recently played";
  smartPl.isSmart = true;
  smartPl.smartFilterJson = "{\"kind\":\"played\",\"limit\":50}";
  m.playlists.append(smartPl);

  const QByteArray json = KartManifest::serialize(m);
  auto parsed = KartManifest::parse(json);
  QVERIFY(parsed.isOk());
  QCOMPARE(parsed.value().playlists.size(), 2);
  QCOMPARE(parsed.value().playlists.at(0).name, QStringLiteral("Favorites"));
  QCOMPARE(parsed.value().playlists.at(0).items.size(), 1);
  QCOMPARE(parsed.value().playlists.at(0).items.first().mediaPath, QStringLiteral("media/x.mkv"));
  QVERIFY(parsed.value().playlists.at(1).isSmart);
  QCOMPARE(parsed.value().playlists.at(1).smartFilterJson,
           QStringLiteral("{\"kind\":\"played\",\"limit\":50}"));
}

void TestKartManifest::testV1ManifestParsesWithEmptyPlaylists() {
  // A v1 bundle that pre-dated playlist bundling omits the field
  // entirely. Parse must accept the manifest (v1 is <= CURRENT_VERSION)
  // and emit an empty playlists list rather than failing.
  const QByteArray v1Json = R"({"format_version":1,"uuid":"u","name":"n"})";
  auto result = KartManifest::parse(v1Json);
  QVERIFY(result.isOk());
  QVERIFY(result.value().playlists.isEmpty());
}

// ----- Kartend-fh3ab: user-state fields + artwork links -----

void TestKartManifest::testSidebarJustificationDefaultsWhenKeyAbsent() {
  // Kartend-auh7u: a pre-justification bundle carries no
  // sidebar_justification key — it must import as BelowToolbar (the classic
  // layout), not whatever an empty string might coerce to.
  const QByteArray json = "{\"format_version\":1,\"uuid\":\"u\",\"name\":\"n\","
                          "\"collection_config\":{\"name\":\"C\",\"sidebar_position\":\"left\"}}";
  auto result = KartManifest::parse(json);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  QCOMPARE(result.value().collectionConfig.sidebar.sidebarJustification,
           SidebarJustification::BelowToolbar);
  QCOMPARE(result.value().collectionConfig.sidebar.sidebarPosition, DetailsPanePosition::Left);
}

namespace {
// An ordinary collection whose details pane is set AWAY from its defaults in
// several fields besides justification, so a parser that dropped the sidebar
// block — or rebuilt it from defaults — cannot match it by accident.
KartManifest::Manifest sidebarJustificationManifest() {
  KartManifest::Manifest m;
  m.uuid = "00000000-0000-4000-8000-000000000001";
  m.name = "Synthetic Collection";
  m.version = "1.0.0";
  CollectionConfig &c = m.collectionConfig;
  c.name = "Synthetic";
  c.type = "Games";
  c.mediaDirectory = "media";
  c.artworkDirectory = "artwork";
  c.extensions = {"bin"};
  c.sidebar.sidebarVisible = true;
  c.sidebar.sidebarMode = DetailsPaneMode::Expand;
  c.sidebar.sidebarPosition = DetailsPanePosition::Left;
  c.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  c.sidebar.sidebarBackgroundColor = "#123456";
  c.sidebar.sidebarTextColor = "#fafafa";
  c.sidebar.sidebarWidth = 333;
  c.sidebar.sidebarWidthLocked = false;
  c.sidebar.sidebarActiveTab = DetailsPaneTab::Collection;
  c.sidebar.sidebarFontPointSize = 13;
  return m;
}
} // namespace

void TestKartManifest::testSidebarJustificationFullHeightSurvivesRoundTrip() {
  // Kartend-auh7u: FullHeight is not the default, so it surviving serialize ->
  // parse proves both ends carry it rather than defaulting on each side.
  const KartManifest::Manifest m = sidebarJustificationManifest();
  QVERIFY(SidebarAppearance().sidebarJustification != SidebarJustification::FullHeight);

  const QByteArray bytes = KartManifest::serialize(m);

  // The modern representation itself names the non-default value.
  const QJsonObject root = QJsonDocument::fromJson(bytes).object();
  const QJsonObject config = root.value("collection_config").toObject();
  QVERIFY(config.contains("sidebar_justification"));
  QCOMPARE(config.value("sidebar_justification").toString(), QStringLiteral("full-height"));

  auto result = KartManifest::parse(bytes);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  const CollectionConfig &got = result.value().collectionConfig;
  QCOMPARE(got.sidebar.sidebarJustification, SidebarJustification::FullHeight);
  QCOMPARE(got.sidebar, m.collectionConfig.sidebar);
  QCOMPARE(got, m.collectionConfig);
}

void TestKartManifest::testSidebarJustificationLegacyValues_data() {
  QTest::addColumn<bool>("present");
  QTest::addColumn<QJsonValue>("value");
  QTest::addColumn<SidebarJustification>("expected");

  // Old bundles: the key is simply not there.
  QTest::newRow("absent") << false << QJsonValue() << SidebarJustification::BelowToolbar;
  // Hand-edited or damaged forms of the key fall back to the classic layout.
  QTest::newRow("empty") << true << QJsonValue(QString()) << SidebarJustification::BelowToolbar;
  QTest::newRow("null") << true << QJsonValue(QJsonValue::Null)
                        << SidebarJustification::BelowToolbar;
  QTest::newRow("number") << true << QJsonValue(1) << SidebarJustification::BelowToolbar;
  QTest::newRow("longer name") << true << QJsonValue(QStringLiteral("full-height-wide"))
                               << SidebarJustification::BelowToolbar;
  QTest::newRow("trailing newline")
      << true << QJsonValue(QStringLiteral("full-height\n")) << SidebarJustification::BelowToolbar;
  // The recognised spellings still read as themselves.
  QTest::newRow("explicit below-toolbar")
      << true << QJsonValue(QStringLiteral("below-toolbar")) << SidebarJustification::BelowToolbar;
  QTest::newRow("upper-case full-height")
      << true << QJsonValue(QStringLiteral("FULL-HEIGHT")) << SidebarJustification::FullHeight;
}

void TestKartManifest::testSidebarJustificationLegacyValues() {
  // Kartend-auh7u: a bundle written before sidebar_justification existed still
  // carries the rest of the sidebar block. Start from a real serialized
  // manifest (FullHeight, so a default-on-both-ends reader cannot pass the
  // other rows), rewrite only the justification key, and mark it format 1.
  QFETCH(bool, present);
  QFETCH(QJsonValue, value);
  QFETCH(SidebarJustification, expected);

  const KartManifest::Manifest m = sidebarJustificationManifest();
  QJsonObject root = QJsonDocument::fromJson(KartManifest::serialize(m)).object();
  QJsonObject config = root.value("collection_config").toObject();
  QCOMPARE(config.value("sidebar_justification").toString(), QStringLiteral("full-height"));
  config.remove("sidebar_justification");
  if (present) config.insert("sidebar_justification", value);
  QCOMPARE(config.contains("sidebar_justification"), present);
  // The rest of the sidebar block is still there.
  QVERIFY(config.contains("sidebar_position"));
  QVERIFY(config.contains("sidebar_width"));
  root.insert("collection_config", config);
  root.insert("format_version", 1);

  auto result = KartManifest::parse(QJsonDocument(root).toJson(QJsonDocument::Compact));
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  const CollectionConfig &got = result.value().collectionConfig;
  QCOMPARE(got.sidebar.sidebarJustification, expected);

  // Every other details-pane value is preserved, and nothing else moved.
  CollectionConfig want = m.collectionConfig;
  want.sidebar.sidebarJustification = expected;
  QCOMPARE(got.sidebar.sidebarPosition, DetailsPanePosition::Left);
  QCOMPARE(got.sidebar.sidebarWidth, 333);
  QCOMPARE(got.sidebar, want.sidebar);
  QCOMPARE(got, want);
}

void TestKartManifest::testUserStateFieldsDefaultWhenKeysAbsent() {
  // A bundle written before these fields were serialized carries none of the
  // keys — every one must come back at its unset default, not at whatever a
  // missing QJsonValue coerces to.
  const QByteArray json = "{\"format_version\":1,\"uuid\":\"u\",\"name\":\"n\","
                          "\"items\":[{\"media_path\":\"media/x.bin\","
                          "\"metadata\":{\"title\":\"X\"}}]}";
  auto result = KartManifest::parse(json);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  const auto &meta = result.value().items.first().metadata;
  QCOMPARE(meta.title, QString("X"));
  QVERIFY(meta.notes.isEmpty());
  QVERIFY(meta.sourceUrl.isEmpty());
  QCOMPARE(meta.rating, -1);
  QVERIFY(!meta.isPinned);
  QVERIFY(!meta.isHidden);
  QVERIFY(!meta.continueLater);
  QVERIFY(result.value().items.first().artworkLinks.isEmpty());
}

void TestKartManifest::testUserStateRatingIsClamped() {
  // Manifest numbers are untrusted: the store renders 0..10 as half-stars
  // and a hostile bundle doesn't get to invent an 11 (or a -7 that isn't
  // the -1 sentinel).
  const QByteArray over = "{\"format_version\":1,\"uuid\":\"u\",\"name\":\"n\","
                          "\"items\":[{\"media_path\":\"m\",\"metadata\":{\"rating\":99}}]}";
  auto result = KartManifest::parse(over);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  QCOMPARE(result.value().items.first().metadata.rating, 10);

  const QByteArray under = "{\"format_version\":1,\"uuid\":\"u\",\"name\":\"n\","
                           "\"items\":[{\"media_path\":\"m\",\"metadata\":{\"rating\":-7}}]}";
  result = KartManifest::parse(under);
  QVERIFY2(result.isOk(), qPrintable(result.error().message));
  QCOMPARE(result.value().items.first().metadata.rating, -1);
}

void TestKartManifest::testParseRejectsOversizedArtworkLinksArray() {
  // One item whose artwork_links array crosses the per-item ceiling — same
  // reject-never-truncate contract as every other manifest array.
  QByteArray links = QByteArray("{\"type\":\"t\",\"path\":\"p\"},")
                         .repeated(KartFormat::MAX_MANIFEST_ARTWORK_LINKS_PER_ITEM + 1);
  links.chop(1);
  const QByteArray json = QByteArray("{\"format_version\":1,\"uuid\":\"u\",\"name\":\"n\","
                                     "\"items\":[{\"media_path\":\"m\",\"artwork_links\":[") +
                          links + "]}]}";
  auto result = KartManifest::parse(json);
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::KartManifestInvalid));
}

QTEST_MAIN(TestKartManifest)
#include "test_kartmanifest.moc"
