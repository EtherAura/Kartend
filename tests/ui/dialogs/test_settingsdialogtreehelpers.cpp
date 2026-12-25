// SettingsTreeHelpers: the pure tree-mutation / tree-sync logic extracted
// from the SettingsDialog tree partials. Covers the per-category
// appearance/layout allowlist (one slot per FieldCategory + the never-copied
// identity/path fields), the mask-aware bulk apply over both collection
// lists, subcollection inheritance on add, both parent-combo row models
// (self/cycle exclusion vs playlist exclusion), duplicate-name validation,
// duplicate-config scrubbing, additionalParentNames rename/removal
// propagation, and the post-drop reparent walk driven with a real offscreen
// QTreeWidget (linked-appearance mirrors skipped but recursed through).

#include "settingsdialogtreehelpers.h"

#include "collection/collectionconfig.h"
#include "collection/hierarchyhelpers.h"
#include "uiconstants/grid.h"
#include "uiconstants/item.h"

#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItem>

using SettingsTreeHelpers::DuplicateNameError;
using SettingsTreeHelpers::ParentComboModel;

class TestSettingsDialogTreeHelpers : public QObject {
  Q_OBJECT

private slots:
  // copyAppearanceAndLayoutFields
  void gridLayoutCategory_copiesOnlyGridFields();
  void itemTextCategory_copiesFontAndFamily();
  void visibilityCategory_copiesTitleAndScrollbarFlags();
  void colorsCategory_copiesBackgroundClusterIncludingEffects();
  void listViewCategory_copiesListFields();
  void emptyMask_copiesNothingButStillClamps();
  void allMask_neverTouchesIdentityOrPaths();

  // applyCategoriesToLists
  void applyCategories_invalidSourceOrEmptyMaskReturnsZero();
  void applyCategories_skipsSelfAndOutOfRangeTargets();
  void applyCategories_mutatesBothLists();
  void applyCategories_workingListShorterStillMutatesLive();

  // Kartend-1kkk2: the system glyph is the one part of the sidebar block that
  // is not purely presentational, so the Sidebars category splits it — look
  // travels, machine identity does not.
  void sidebarsCategory_copiesGlyphLookButNotItsSystem();
  void resolveSystemIcons_fillsBlankTargetsFromTheirOwnNames();
  void resolveSystemIcons_neverOverwritesADeliberatePick();
  void resolveSystemIcons_skipsShellsAndLauncherImports();
  void resolveSystemIcons_refreshesItsOwnGuessButNotAHandPick();
  void applySidebars_keepsWhoChoseTheTargetsSystem_data();
  void applySidebars_keepsWhoChoseTheTargetsSystem();

  // applySubcollectionDefaults
  void subcollectionDefaults_setLinkageAndInheritedSubset();

  // buildParentComboModel
  void parentCombo_excludesSelfAndCycleCandidates();
  void parentCombo_selectsCurrentParentRow();
  void parentCombo_invalidCurrentSelectsNoneRow();
  void parentCombo_noCycleCheckKeepsDescendants();

  // buildDuplicateParentModel
  void duplicateParentModel_skipsPlaylistsKeepsSelf();
  void duplicateParentModel_selectsSourceParent();

  // validateDuplicateName
  void validateDuplicateName_matrix();

  // makeDuplicateConfig
  void makeDuplicateConfig_overridesAndScrubsRuntimeState();

  // propagateNameChange
  void propagateNameChange_renameRewritesBothLists();
  void propagateNameChange_emptyNewNameRemovesReferences();
  void propagateNameChange_noopWhenUnchanged();

  // resyncParentIndicesFromTree (real offscreen QTreeWidget)
  void resyncParentIndices_reflectsReparentedTree();
  void resyncParentIndices_skipsLinkedMirrorsButVisitsChildren();
};

namespace {

CollectionConfig makeCol(const QString &name, int parent = -1) {
  CollectionConfig c;
  c.name = name;
  c.parentCollectionIndex = parent;
  c.isSubcollection = (parent >= 0);
  return c;
}

/// Source with a distinctive value in every field the copy allowlist covers,
/// all inside clampValues() bounds so clamping can't mask a copy.
CollectionConfig styledSource() {
  CollectionConfig c = makeCol(QStringLiteral("Styled"));
  c.type = QStringLiteral("Video");
  c.mediaDirectory = QStringLiteral("/media/styled");
  c.artworkDirectory = QStringLiteral("/art/styled");
  c.extensions = QStringList{QStringLiteral("mp4")};
  c.launcher.launcherPath = QStringLiteral("/usr/bin/player");
  c.collectionIcon = QStringLiteral("/icons/styled.png");
  // GridLayout category
  c.gridLayout.gridWidth = 9;
  c.gridLayout.horizontalGridHeight = 5;
  c.gridLayout.gridWidthSidebarHidden = 11;
  c.gridLayout.horizontalGridHeightSidebarHidden = 6;
  c.gridLayout.horizontalSpacing = 33;
  c.gridLayout.verticalSpacing = 44;
  c.gridLayout.itemWidth = 321;
  c.gridLayout.itemHeight = 345;
  c.gridLayout.cornerRadius = 12;
  c.horizontalAlignment = HorizontalAlignment::Right;
  c.viewType = ViewType::List;
  // ItemText category
  c.gridLayout.fontSize = 19;
  c.customFontFamily = QStringLiteral("Styled Sans");
  // Visibility category
  c.hideTitles = true;
  c.hideSubcollectionTitles = true;
  c.gridLayout.horizontalScrollbarMode = ScrollbarMode::Hide;
  c.gridLayout.verticalScrollbarMode = ScrollbarMode::Hide;
  c.sidebar.sidebarMode = DetailsPaneMode::Expand;
  // Colors category (background cluster incl. logo/vignette/parallax/blur)
  c.background.backgroundType = BackgroundType::Image;
  c.background.backgroundColor = QStringLiteral("#101010");
  c.background.backgroundImage = QStringLiteral("/bg/styled.png");
  c.background.backgroundVideo = QStringLiteral("/bg/styled.mp4");
  c.background.primaryColor = QStringLiteral("#202020");
  c.background.tileColor = QStringLiteral("#303030");
  c.background.selectionColor = QStringLiteral("#404040");
  c.background.headerLogoImage = QStringLiteral("/logo/styled.png");
  c.background.headerLogoPosition = HeaderLogoPosition::TopRight;
  c.background.vignetteEnabled = true;
  c.background.vignetteIntensity = 77;
  c.background.wallpaperParallax = true;
  c.background.parallaxStrength = 55;
  c.background.toolbarBackdropBlur = true;
  c.background.backdropBlurRadius = 24;
  // ListView category
  c.listView.listFontSize = 15;
  c.listView.listRowHeight = 48;
  c.listView.listRowColor = QStringLiteral("#505050");
  c.listView.listAltRowColor = QStringLiteral("#606060");
  return c;
}

/// Target whose pre-copy values differ from styledSource() in every
/// category, so an unexpected copy is always observable.
CollectionConfig plainTarget() {
  CollectionConfig c = makeCol(QStringLiteral("Plain"));
  c.type = QStringLiteral("Audio");
  c.mediaDirectory = QStringLiteral("/media/plain");
  c.artworkDirectory = QStringLiteral("/art/plain");
  c.extensions = QStringList{QStringLiteral("flac")};
  c.launcher.launcherPath = QStringLiteral("/usr/bin/other");
  c.collectionIcon = QStringLiteral("/icons/plain.png");
  return c;
}

} // namespace

void TestSettingsDialogTreeHelpers::gridLayoutCategory_copiesOnlyGridFields() {
  const CollectionConfig src = styledSource();
  CollectionConfig dst = plainTarget();

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::GridLayout);

  QCOMPARE(dst.gridLayout.gridWidth, 9);
  QCOMPARE(dst.gridLayout.horizontalGridHeight, 5);
  QCOMPARE(dst.gridLayout.gridWidthSidebarHidden, 11);
  QCOMPARE(dst.gridLayout.horizontalGridHeightSidebarHidden, 6);
  QCOMPARE(dst.gridLayout.horizontalSpacing, 33);
  QCOMPARE(dst.gridLayout.verticalSpacing, 44);
  QCOMPARE(dst.gridLayout.itemWidth, 321);
  QCOMPARE(dst.gridLayout.itemHeight, 345);
  QCOMPARE(dst.gridLayout.cornerRadius, 12);
  QCOMPARE(dst.horizontalAlignment, HorizontalAlignment::Right);
  QCOMPARE(dst.viewType, ViewType::List);

  // The other categories stay untouched.
  QCOMPARE(dst.gridLayout.fontSize, UIConstants::Item::DEFAULT_FONT_SIZE);
  QVERIFY(dst.customFontFamily.isEmpty());
  QVERIFY(!dst.hideTitles);
  QCOMPARE(dst.sidebar.sidebarMode, DetailsPaneMode::Overlay);
  QCOMPARE(dst.background.backgroundType, BackgroundType::Color);
  QVERIFY(dst.background.primaryColor.isEmpty());
  QVERIFY(dst.listView.listRowColor.isEmpty());
}

void TestSettingsDialogTreeHelpers::itemTextCategory_copiesFontAndFamily() {
  const CollectionConfig src = styledSource();
  CollectionConfig dst = plainTarget();

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::ItemText);

  QCOMPARE(dst.gridLayout.fontSize, 19);
  QCOMPARE(dst.customFontFamily, QStringLiteral("Styled Sans"));
  // Grid dimensions belong to GridLayout, not ItemText.
  QCOMPARE(dst.gridLayout.gridWidth, 4);
  QCOMPARE(dst.viewType, ViewType::Grid);
}

void TestSettingsDialogTreeHelpers::visibilityCategory_copiesTitleAndScrollbarFlags() {
  const CollectionConfig src = styledSource();
  CollectionConfig dst = plainTarget();

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::Visibility);

  QVERIFY(dst.hideTitles);
  QVERIFY(dst.hideSubcollectionTitles);
  QVERIFY(dst.gridLayout.horizontalScrollbarMode);
  QVERIFY(dst.gridLayout.verticalScrollbarMode);
  QCOMPARE(dst.sidebar.sidebarMode, DetailsPaneMode::Expand);
  // Font size rides with ItemText, not Visibility.
  QCOMPARE(dst.gridLayout.fontSize, UIConstants::Item::DEFAULT_FONT_SIZE);
}

void TestSettingsDialogTreeHelpers::colorsCategory_copiesBackgroundClusterIncludingEffects() {
  const CollectionConfig src = styledSource();
  CollectionConfig dst = plainTarget();

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::Colors);

  QCOMPARE(dst.background.backgroundType, BackgroundType::Image);
  QCOMPARE(dst.background.backgroundColor, QStringLiteral("#101010"));
  QCOMPARE(dst.background.backgroundImage, QStringLiteral("/bg/styled.png"));
  QCOMPARE(dst.background.backgroundVideo, QStringLiteral("/bg/styled.mp4"));
  QCOMPARE(dst.background.primaryColor, QStringLiteral("#202020"));
  QCOMPARE(dst.background.tileColor, QStringLiteral("#303030"));
  QCOMPARE(dst.background.selectionColor, QStringLiteral("#404040"));
  // Header logo / vignette / parallax / backdrop blur ride along with Colors.
  QCOMPARE(dst.background.headerLogoImage, QStringLiteral("/logo/styled.png"));
  QCOMPARE(dst.background.headerLogoPosition, HeaderLogoPosition::TopRight);
  QVERIFY(dst.background.vignetteEnabled);
  QCOMPARE(dst.background.vignetteIntensity, 77);
  QVERIFY(dst.background.wallpaperParallax);
  QCOMPARE(dst.background.parallaxStrength, 55);
  QVERIFY(dst.background.toolbarBackdropBlur);
  QCOMPARE(dst.background.backdropBlurRadius, 24);
  // List-row colors belong to the ListView category, not Colors.
  QVERIFY(dst.listView.listRowColor.isEmpty());
}

void TestSettingsDialogTreeHelpers::listViewCategory_copiesListFields() {
  const CollectionConfig src = styledSource();
  CollectionConfig dst = plainTarget();

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::ListView);

  QCOMPARE(dst.listView.listFontSize, 15);
  QCOMPARE(dst.listView.listRowHeight, 48);
  QCOMPARE(dst.listView.listRowColor, QStringLiteral("#505050"));
  QCOMPARE(dst.listView.listAltRowColor, QStringLiteral("#606060"));
  QCOMPARE(dst.background.backgroundType, BackgroundType::Color);
}

void TestSettingsDialogTreeHelpers::emptyMask_copiesNothingButStillClamps() {
  const CollectionConfig src = styledSource();
  CollectionConfig dst = plainTarget();
  dst.gridLayout.gridWidth = 0; // below the MIN_WIDTH floor

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::None);

  // No category copied...
  QVERIFY(!dst.hideTitles);
  QCOMPARE(dst.background.backgroundType, BackgroundType::Color);
  QVERIFY(dst.customFontFamily.isEmpty());
  // ...but the unconditional clamp still ran.
  QCOMPARE(dst.gridLayout.gridWidth, UIConstants::Grid::MIN_WIDTH);
}

void TestSettingsDialogTreeHelpers::allMask_neverTouchesIdentityOrPaths() {
  const CollectionConfig src = styledSource();
  CollectionConfig dst = plainTarget();
  dst.parentCollectionIndex = 3;
  dst.isSubcollection = true;

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::All);

  QCOMPARE(dst.name, QStringLiteral("Plain"));
  QCOMPARE(dst.type, QStringLiteral("Audio"));
  QCOMPARE(dst.parentCollectionIndex, 3);
  QVERIFY(dst.isSubcollection);
  QCOMPARE(dst.mediaDirectory, QStringLiteral("/media/plain"));
  QCOMPARE(dst.artworkDirectory, QStringLiteral("/art/plain"));
  QCOMPARE(dst.extensions, QStringList{QStringLiteral("flac")});
  QCOMPARE(dst.launcher.launcherPath, QStringLiteral("/usr/bin/other"));
  QCOMPARE(dst.collectionIcon, QStringLiteral("/icons/plain.png"));
}

void TestSettingsDialogTreeHelpers::sidebarsCategory_copiesGlyphLookButNotItsSystem() {
  // Field report 2026-08-22: after applying a root collection's settings to
  // all its subcollections, no glyph appeared on any of them. The Sidebars
  // category whole-struct-copies cfg.sidebar and cfg.collectionTree, and the
  // new systemIcon cluster was in neither — so it propagated nothing at all.
  CollectionConfig src = styledSource();
  src.systemIcon.enabled = true;
  src.systemIcon.systemName = QStringLiteral("Nintendo - Game Boy");
  src.systemIcon.subject = SystemIconSubject::Console;
  src.systemIcon.packOverride = QStringLiteral("systematic");
  src.systemIcon.iconSize = 24;

  CollectionConfig dst = plainTarget();
  QVERIFY(!dst.systemIcon.enabled);

  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, dst, ApplySettingsDialog::Sidebars);

  // How it LOOKS travels.
  QVERIFY(dst.systemIcon.enabled);
  QCOMPARE(dst.systemIcon.subject, SystemIconSubject::Console);
  QCOMPARE(dst.systemIcon.packOverride, QStringLiteral("systematic"));
  QCOMPARE(dst.systemIcon.iconSize, 24);
  // Which MACHINE it names does not. Copied verbatim, every subcollection
  // under a shell would claim the shell's system and a column of different
  // platforms would wear one identical icon.
  QVERIFY2(dst.systemIcon.systemName.isEmpty(),
           "the source's system must not be stamped onto the target");

  // And a target that already names its own system keeps it.
  CollectionConfig owned = plainTarget();
  owned.systemIcon.systemName = QStringLiteral("Sega - Mega Drive - Genesis");
  SettingsTreeHelpers::copyAppearanceAndLayoutFields(src, owned, ApplySettingsDialog::Sidebars);
  QCOMPARE(owned.systemIcon.systemName, QStringLiteral("Sega - Mega Drive - Genesis"));
}

void TestSettingsDialogTreeHelpers::resolveSystemIcons_fillsBlankTargetsFromTheirOwnNames() {
  // The other half of the fix: propagating the look alone would switch the
  // glyph on everywhere and leave every row blank. Each target resolves its
  // OWN machine from its OWN name, which is what the user was reaching for.
  const QStringList systems{QStringLiteral("Nintendo - Game Boy"),
                            QStringLiteral("Nintendo - Super Nintendo Entertainment System"),
                            QStringLiteral("Sega - Mega Drive - Genesis")};
  QList<CollectionConfig> live;
  for (const QString &name : {QStringLiteral("SNES"), QStringLiteral("Mega Drive"),
                              QStringLiteral("Assorted Oddities")}) {
    CollectionConfig c;
    c.name = name;
    c.systemIcon.enabled = true;
    live.append(c);
  }
  QList<CollectionConfig> working = live;

  const int resolved =
      SettingsTreeHelpers::resolveSystemIconIdentities(live, &working, {0, 1, 2}, systems);

  QCOMPARE(resolved, 2);
  QCOMPARE(live[0].systemIcon.systemName,
           QStringLiteral("Nintendo - Super Nintendo Entertainment System"));
  QCOMPARE(live[1].systemIcon.systemName, QStringLiteral("Sega - Mega Drive - Genesis"));
  // No confident match — left blank rather than guessed at, so the row keeps
  // its name and simply carries no glyph.
  QVERIFY(live[2].systemIcon.systemName.isEmpty());
  // Both lists move together, or the dialog's working copy would revert the
  // change on the next reload.
  QCOMPARE(working[0].systemIcon.systemName, live[0].systemIcon.systemName);
  QCOMPARE(working[1].systemIcon.systemName, live[1].systemIcon.systemName);

  // No RetroArch (empty candidate list) resolves nothing and clears nothing.
  QList<CollectionConfig> untouched = live;
  QCOMPARE(SettingsTreeHelpers::resolveSystemIconIdentities(untouched, nullptr, {0, 1, 2}, {}), 0);
  QCOMPARE(untouched[0].systemIcon.systemName, live[0].systemIcon.systemName);
}

void TestSettingsDialogTreeHelpers::resolveSystemIcons_neverOverwritesADeliberatePick() {
  const QStringList systems{QStringLiteral("Nintendo - Game Boy"),
                            QStringLiteral("Nintendo - Super Nintendo Entertainment System")};
  QList<CollectionConfig> live;
  // Named SNES but deliberately pointed at the Game Boy icon — a bulk apply of
  // somebody else's settings has no business overruling that.
  CollectionConfig deliberate;
  deliberate.name = QStringLiteral("SNES");
  deliberate.systemIcon.enabled = true;
  deliberate.systemIcon.systemName = QStringLiteral("Nintendo - Game Boy");
  live.append(deliberate);
  // Glyph switched OFF: nothing to resolve, so it stays empty.
  CollectionConfig disabled;
  disabled.name = QStringLiteral("SNES");
  live.append(disabled);

  QCOMPARE(SettingsTreeHelpers::resolveSystemIconIdentities(live, nullptr, {0, 1}, systems), 0);
  QCOMPARE(live[0].systemIcon.systemName, QStringLiteral("Nintendo - Game Boy"));
  QVERIFY(live[1].systemIcon.systemName.isEmpty());
}

void TestSettingsDialogTreeHelpers::resolveSystemIcons_skipsShellsAndLauncherImports() {
  // Field report 2026-08-22: "manufacturers should show their logos instead of
  // a console icon". A row called "Nintendo" or "Sega" GROUPS systems rather
  // than being one, and matching a bare manufacturer against system names can
  // only pick one of its children arbitrarily — those rows ended up wearing a
  // Wii and a 32X. A launcher import is skipped for the same class of reason:
  // a storefront is not a machine.
  const QStringList systems{QStringLiteral("Nintendo - Wii"), QStringLiteral("Nintendo - Game Boy"),
                            QStringLiteral("Sega - Mega Drive - Genesis")};
  QList<CollectionConfig> live;
  CollectionConfig shell; // index 0 — has a child, so a manufacturer
  shell.name = QStringLiteral("Nintendo");
  shell.systemIcon.enabled = true;
  live.append(shell);
  CollectionConfig leaf; // index 1 — child of the shell
  leaf.name = QStringLiteral("Game Boy");
  leaf.parentCollectionIndex = 0;
  leaf.isSubcollection = true;
  leaf.systemIcon.enabled = true;
  live.append(leaf);
  CollectionConfig store; // index 2 — launcher import
  store.name = QStringLiteral("Steam");
  store.importSource = QStringLiteral("steam");
  store.systemIcon.enabled = true;
  live.append(store);

  // 3 changes: the leaf gains its system, and the shell and the import are
  // each pointed at their own artwork.
  QCOMPARE(SettingsTreeHelpers::resolveSystemIconIdentities(live, nullptr, {0, 1, 2}, systems), 3);
  QVERIFY2(live[0].systemIcon.systemName.isEmpty(),
           "a shell groups systems and must not claim one of them");
  QVERIFY(live[0].systemIcon.useCollectionArtwork);
  QCOMPARE(live[1].systemIcon.systemName, QStringLiteral("Nintendo - Game Boy"));
  QVERIFY(live[2].systemIcon.systemName.isEmpty());

  // CLEARING, not just skipping (user 2026-08-23: "regenerated through options
  // but still seeing some wrong icons"). A shell or a launcher import that
  // already holds a bad guess from an earlier run must be CORRECTED by
  // re-running, or the obvious fix does nothing.
  QList<CollectionConfig> stale = live;
  QList<CollectionConfig> staleWorking = live;
  stale[0].systemIcon.systemName = QStringLiteral("Nintendo - Wii"); // shell
  staleWorking[0].systemIcon.systemName = QStringLiteral("Nintendo - Wii");
  stale[2].systemIcon.systemName = QStringLiteral("Sega - Mega Drive - Genesis"); // import
  staleWorking[2].systemIcon.systemName = QStringLiteral("Sega - Mega Drive - Genesis");

  QCOMPARE(
      SettingsTreeHelpers::resolveSystemIconIdentities(stale, &staleWorking, {0, 1, 2}, systems),
      2);
  QVERIFY2(stale[0].systemIcon.systemName.isEmpty(),
           "re-running must clear a shell's stale system, not preserve it");
  QVERIFY(stale[2].systemIcon.systemName.isEmpty());
  // ...and point it at its own artwork, so the row shows the company /
  // storefront logo rather than nothing at all.
  QVERIFY(stale[0].systemIcon.useCollectionArtwork);
  QVERIFY(stale[2].systemIcon.useCollectionArtwork);
  // Both lists move together, or the dialog's working copy reinstates it.
  QVERIFY(staleWorking[0].systemIcon.systemName.isEmpty());
  QVERIFY(staleWorking[2].systemIcon.systemName.isEmpty());
  // The real system on the leaf is untouched — clearing is for rows that must
  // not have one, never a correction of the user's own pick.
  QCOMPARE(stale[1].systemIcon.systemName, QStringLiteral("Nintendo - Game Boy"));
}

void TestSettingsDialogTreeHelpers::resolveSystemIcons_refreshesItsOwnGuessButNotAHandPick() {
  // Field report 2026-08-23: "cant seem to get the snes icon". An older,
  // buggier matcher had written the NES onto an SNES collection, and
  // "already has a system" was read as "the user picked it" — so re-running
  // detection, the obvious way to correct it, refused to touch it forever.
  //
  // Provenance is what separates the two cases: detection may revise its OWN
  // past guess, and must still never override a hand pick.
  const QStringList systems{
      QStringLiteral("Nintendo - Nintendo Entertainment System"),
      QStringLiteral("Nintendo - Super Nintendo Entertainment System"),
  };
  CollectionConfig guessed;
  guessed.name = QStringLiteral("Super Famicom - Super Nintendo Entertainment System");
  guessed.systemIcon.enabled = true;
  guessed.systemIcon.systemName = QStringLiteral("Nintendo - Nintendo Entertainment System");
  guessed.systemIcon.systemAutoDetected = true; // detection's own, stale answer

  CollectionConfig handPicked = guessed;
  handPicked.systemIcon.systemAutoDetected = false; // the user chose the NES

  QList<CollectionConfig> live{guessed, handPicked};
  QCOMPARE(SettingsTreeHelpers::resolveSystemIconIdentities(live, nullptr, {0, 1}, systems), 1);
  QCOMPARE(live[0].systemIcon.systemName,
           QStringLiteral("Nintendo - Super Nintendo Entertainment System"));
  QVERIFY2(live[1].systemIcon.systemName ==
               QStringLiteral("Nintendo - Nintendo Entertainment System"),
           "a hand-picked system must survive a re-run, however wrong it looks");

  // Re-running once the guess is already right is not a change.
  QCOMPARE(SettingsTreeHelpers::resolveSystemIconIdentities(live, nullptr, {0, 1}, systems), 0);
}

void TestSettingsDialogTreeHelpers::applySidebars_keepsWhoChoseTheTargetsSystem_data() {
  // The same target name and the same (wrong-looking) NES in both rows; only who
  // chose it differs, and the source always says the opposite.
  QTest::addColumn<bool>("sourceDetected");
  QTest::addColumn<bool>("targetDetected");
  QTest::addColumn<QString>("expectedSystem");

  QTest::newRow("detected source, hand-picked target")
      << true << false << QStringLiteral("Nintendo - Nintendo Entertainment System");
  QTest::newRow("hand-picked source, guessed target")
      << false << true << QStringLiteral("Nintendo - Super Nintendo Entertainment System");
}

void TestSettingsDialogTreeHelpers::applySidebars_keepsWhoChoseTheTargetsSystem() {
  // Kartend-8s6qg: the Sidebars category kept the target's system but stamped
  // the source's systemAutoDetected onto it. The resolve that follows then
  // replaced a hand-picked system, or took the target's own wrong guess for a
  // hand pick and never corrected it. Both steps run here in the order
  // SettingsDialog::applyCategoriesToIndices runs them.
  QFETCH(bool, sourceDetected);
  QFETCH(bool, targetDetected);
  QFETCH(QString, expectedSystem);

  const QStringList systems{
      QStringLiteral("Nintendo - Game Boy"),
      QStringLiteral("Nintendo - Nintendo Entertainment System"),
      QStringLiteral("Nintendo - Super Nintendo Entertainment System"),
  };
  CollectionConfig source = makeCol(QStringLiteral("Handhelds"));
  source.systemIcon.enabled = true;
  source.systemIcon.systemName = QStringLiteral("Nintendo - Game Boy");
  source.systemIcon.systemAutoDetected = sourceDetected;
  source.systemIcon.subject = SystemIconSubject::Console;
  source.systemIcon.packOverride = QStringLiteral("systematic");
  source.systemIcon.style = TreeIconStyle::MonochromeDark;
  source.systemIcon.placement = SystemIconPlacement::AfterName;
  source.systemIcon.iconSize = 24;

  CollectionConfig named =
      makeCol(QStringLiteral("Super Famicom - Super Nintendo Entertainment System"), 0);
  named.systemIcon.systemName = QStringLiteral("Nintendo - Nintendo Entertainment System");
  named.systemIcon.systemAutoDetected = targetDetected;
  named.systemIcon.subject = SystemIconSubject::Content;
  named.systemIcon.packOverride = QStringLiteral("monochrome");
  named.systemIcon.style = TreeIconStyle::MonochromeLight;
  named.systemIcon.placement = SystemIconPlacement::BeforeName;
  named.systemIcon.iconSize = 32;

  CollectionConfig blank = named;
  blank.name = QStringLiteral("SNES");
  blank.systemIcon.systemName.clear();
  blank.systemIcon.systemAutoDetected = false;

  QList<CollectionConfig> live{source, named, blank};
  QList<CollectionConfig> working = live;

  QCOMPARE(SettingsTreeHelpers::applyCategoriesToLists(live, working, {1, 2},
                                                       ApplySettingsDialog::Sidebars, 0),
           2);
  SettingsTreeHelpers::resolveSystemIconIdentities(live, &working, {1, 2}, systems);

  for (const QList<CollectionConfig> &list : {live, working}) {
    QCOMPARE(list[1].systemIcon.systemName, expectedSystem);
    QCOMPARE(list[1].systemIcon.systemAutoDetected, targetDetected);
    // A target without a system still gets one from its own name.
    QCOMPARE(list[2].systemIcon.systemName,
             QStringLiteral("Nintendo - Super Nintendo Entertainment System"));
    QVERIFY(list[2].systemIcon.systemAutoDetected);
    // How the icon looks still comes from the source.
    for (int idx : {1, 2}) {
      QVERIFY(list[idx].systemIcon.enabled);
      QCOMPARE(list[idx].systemIcon.subject, SystemIconSubject::Console);
      QCOMPARE(list[idx].systemIcon.packOverride, QStringLiteral("systematic"));
      QCOMPARE(list[idx].systemIcon.style, TreeIconStyle::MonochromeDark);
      QCOMPARE(list[idx].systemIcon.placement, SystemIconPlacement::AfterName);
      QCOMPARE(list[idx].systemIcon.iconSize, 24);
    }
  }
}

void TestSettingsDialogTreeHelpers::applyCategories_invalidSourceOrEmptyMaskReturnsZero() {
  QList<CollectionConfig> live{styledSource(), plainTarget()};
  QList<CollectionConfig> working = live;

  QCOMPARE(
      SettingsTreeHelpers::applyCategoriesToLists(live, working, {1}, ApplySettingsDialog::None, 0),
      0);
  QCOMPARE(
      SettingsTreeHelpers::applyCategoriesToLists(live, working, {1}, ApplySettingsDialog::All, -1),
      0);
  QCOMPARE(
      SettingsTreeHelpers::applyCategoriesToLists(live, working, {1}, ApplySettingsDialog::All, 2),
      0);
  QCOMPARE(live[1], plainTarget());
}

void TestSettingsDialogTreeHelpers::applyCategories_skipsSelfAndOutOfRangeTargets() {
  QList<CollectionConfig> live{styledSource(), plainTarget()};
  QList<CollectionConfig> working = live;

  const int applied = SettingsTreeHelpers::applyCategoriesToLists(
      live, working, {-3, 0, 1, 7}, ApplySettingsDialog::GridLayout, 0);

  QCOMPARE(applied, 1); // only index 1 — self and out-of-range skipped
  QCOMPARE(live[0], styledSource());
  QCOMPARE(live[1].gridLayout.gridWidth, 9);
}

void TestSettingsDialogTreeHelpers::applyCategories_mutatesBothLists() {
  QList<CollectionConfig> live{styledSource(), plainTarget(), plainTarget()};
  QList<CollectionConfig> working = live;

  const int applied = SettingsTreeHelpers::applyCategoriesToLists(live, working, {1, 2},
                                                                  ApplySettingsDialog::Colors, 0);

  QCOMPARE(applied, 2);
  for (int idx : {1, 2}) {
    QCOMPARE(live[idx].background.primaryColor, QStringLiteral("#202020"));
    QCOMPARE(working[idx].background.primaryColor, QStringLiteral("#202020"));
    // Non-Colors categories untouched in both lists.
    QCOMPARE(live[idx].gridLayout.gridWidth, 4);
    QCOMPARE(working[idx].gridLayout.gridWidth, 4);
  }
}

void TestSettingsDialogTreeHelpers::applyCategories_workingListShorterStillMutatesLive() {
  QList<CollectionConfig> live{styledSource(), plainTarget()};
  QList<CollectionConfig> working{live[0]}; // index 1 missing from working

  const int applied = SettingsTreeHelpers::applyCategoriesToLists(live, working, {1},
                                                                  ApplySettingsDialog::ListView, 0);

  QCOMPARE(applied, 1);
  QCOMPARE(live[1].listView.listRowColor, QStringLiteral("#505050"));
  QCOMPARE(working.size(), 1);
}

void TestSettingsDialogTreeHelpers::subcollectionDefaults_setLinkageAndInheritedSubset() {
  const CollectionConfig parent = styledSource();
  CollectionConfig child = makeCol(QStringLiteral("Fresh Child"));
  child.mediaDirectory = QStringLiteral("/media/child");
  child.extensions = QStringList{QStringLiteral("mkv")};

  SettingsTreeHelpers::applySubcollectionDefaults(child, parent, 0);

  QCOMPARE(child.parentCollectionIndex, 0);
  QVERIFY(child.isSubcollection);
  // Inherited layout/view subset.
  QCOMPARE(child.gridLayout.gridWidth, 9);
  QCOMPARE(child.gridLayout.horizontalGridHeight, 5);
  QCOMPARE(child.gridLayout.gridWidthSidebarHidden, 11);
  QCOMPARE(child.gridLayout.horizontalGridHeightSidebarHidden, 6);
  QCOMPARE(child.gridLayout.horizontalSpacing, 33);
  QCOMPARE(child.gridLayout.verticalSpacing, 44);
  QCOMPARE(child.gridLayout.itemWidth, 321);
  QCOMPARE(child.gridLayout.itemHeight, 345);
  QCOMPARE(child.gridLayout.fontSize, 19);
  QVERIFY(child.gridLayout.horizontalScrollbarMode);
  QVERIFY(child.gridLayout.verticalScrollbarMode);
  QCOMPARE(child.sidebar.sidebarMode, DetailsPaneMode::Expand);
  QCOMPARE(child.viewType, ViewType::List);
  QCOMPARE(child.showAllSubcollectionItems, parent.showAllSubcollectionItems);
  QCOMPARE(child.horizontalAlignment, HorizontalAlignment::Right);
  QVERIFY(child.hideTitles);
  QVERIFY(child.hideSubcollectionTitles);
  // Identity / paths / extensions are the child's own.
  QCOMPARE(child.name, QStringLiteral("Fresh Child"));
  QCOMPARE(child.mediaDirectory, QStringLiteral("/media/child"));
  QCOMPARE(child.extensions, QStringList{QStringLiteral("mkv")});
  // Corner radius / colors are NOT part of the inheritance subset.
  QCOMPARE(child.gridLayout.cornerRadius, UIConstants::Item::DEFAULT_CORNER_RADIUS);
  QVERIFY(child.background.primaryColor.isEmpty());
}

void TestSettingsDialogTreeHelpers::parentCombo_excludesSelfAndCycleCandidates() {
  // Root(0) → Child(1) → Grandchild(2); Other(3) is unrelated.
  QList<CollectionConfig> cols{makeCol(QStringLiteral("Root")), makeCol(QStringLiteral("Child"), 0),
                               makeCol(QStringLiteral("Grandchild"), 1),
                               makeCol(QStringLiteral("Other"))};
  const auto cycleCheck = [&cols](int child, int parent) {
    return CollectionUtils::wouldCreateCircularReference(child, parent, cols);
  };

  const ParentComboModel model =
      SettingsTreeHelpers::buildParentComboModel(cols, 0, QStringLiteral("None"), cycleCheck);

  // Root can't be its own parent, and its descendants would form cycles —
  // only the none row and Other remain.
  QCOMPARE(model.labels, (QStringList{QStringLiteral("None"), QStringLiteral("Other")}));
  QCOMPARE(model.mapping, (QList<int>{-1, 3}));
  QCOMPARE(model.selectedRow, 0);
}

void TestSettingsDialogTreeHelpers::parentCombo_selectsCurrentParentRow() {
  QList<CollectionConfig> cols{makeCol(QStringLiteral("Root")), makeCol(QStringLiteral("Child"), 0),
                               makeCol(QStringLiteral("Other"))};
  const auto cycleCheck = [&cols](int child, int parent) {
    return CollectionUtils::wouldCreateCircularReference(child, parent, cols);
  };

  const ParentComboModel model =
      SettingsTreeHelpers::buildParentComboModel(cols, 1, QStringLiteral("None"), cycleCheck);

  QCOMPARE(model.labels,
           (QStringList{QStringLiteral("None"), QStringLiteral("Root"), QStringLiteral("Other")}));
  QCOMPARE(model.mapping, (QList<int>{-1, 0, 2}));
  QCOMPARE(model.selectedRow, 1); // Child's current parent is Root
}

void TestSettingsDialogTreeHelpers::parentCombo_invalidCurrentSelectsNoneRow() {
  QList<CollectionConfig> cols{makeCol(QStringLiteral("A")), makeCol(QStringLiteral("B"))};

  // No cycle check: with an invalid current index every collection is listed
  // and the none row is selected.
  const ParentComboModel model = SettingsTreeHelpers::buildParentComboModel(
      cols, -1, QStringLiteral("None"), SettingsTreeHelpers::CycleCheck());

  QCOMPARE(model.labels,
           (QStringList{QStringLiteral("None"), QStringLiteral("A"), QStringLiteral("B")}));
  QCOMPARE(model.mapping, (QList<int>{-1, 0, 1}));
  QCOMPARE(model.selectedRow, 0);
}

void TestSettingsDialogTreeHelpers::parentCombo_noCycleCheckKeepsDescendants() {
  QList<CollectionConfig> cols{makeCol(QStringLiteral("Root")),
                               makeCol(QStringLiteral("Child"), 0)};

  const ParentComboModel model = SettingsTreeHelpers::buildParentComboModel(
      cols, 0, QStringLiteral("None"), SettingsTreeHelpers::CycleCheck());

  // Only self-exclusion applies when no cycle predicate is wired.
  QCOMPARE(model.labels, (QStringList{QStringLiteral("None"), QStringLiteral("Child")}));
  QCOMPARE(model.mapping, (QList<int>{-1, 1}));
}

void TestSettingsDialogTreeHelpers::duplicateParentModel_skipsPlaylistsKeepsSelf() {
  QList<CollectionConfig> cols{makeCol(QStringLiteral("Source")),
                               makeCol(QStringLiteral("Playlist")),
                               makeCol(QStringLiteral("Other"))};
  cols[1].isPlaylist = true;

  const ParentComboModel model =
      SettingsTreeHelpers::buildDuplicateParentModel(cols, -1, QStringLiteral("None"));

  // The source itself stays eligible (a duplicate may nest under its
  // original); playlists are dropped.
  QCOMPARE(model.labels, (QStringList{QStringLiteral("None"), QStringLiteral("Source"),
                                      QStringLiteral("Other")}));
  QCOMPARE(model.mapping, (QList<int>{-1, 0, 2}));
  QCOMPARE(model.selectedRow, 0);
}

void TestSettingsDialogTreeHelpers::duplicateParentModel_selectsSourceParent() {
  QList<CollectionConfig> cols{makeCol(QStringLiteral("Root")),
                               makeCol(QStringLiteral("Child"), 0)};

  const ParentComboModel model =
      SettingsTreeHelpers::buildDuplicateParentModel(cols, 0, QStringLiteral("None"));
  QCOMPARE(model.selectedRow, 1); // row of "Root"

  // A parent index that maps to no row (e.g. stale) falls back to none.
  const ParentComboModel stale =
      SettingsTreeHelpers::buildDuplicateParentModel(cols, 99, QStringLiteral("None"));
  QCOMPARE(stale.selectedRow, 0);
}

void TestSettingsDialogTreeHelpers::validateDuplicateName_matrix() {
  const QList<CollectionConfig> cols{makeCol(QStringLiteral("Existing"))};

  QCOMPARE(SettingsTreeHelpers::validateDuplicateName(QString(), cols), DuplicateNameError::Empty);
  QCOMPARE(SettingsTreeHelpers::validateDuplicateName(QStringLiteral("a/b"), cols),
           DuplicateNameError::Unsafe);
  QCOMPARE(SettingsTreeHelpers::validateDuplicateName(QStringLiteral("a\\b"), cols),
           DuplicateNameError::Unsafe);
  QCOMPARE(SettingsTreeHelpers::validateDuplicateName(QStringLiteral(".."), cols),
           DuplicateNameError::Unsafe);
  QCOMPARE(SettingsTreeHelpers::validateDuplicateName(QStringLiteral("Existing"), cols),
           DuplicateNameError::Duplicate);
  QCOMPARE(SettingsTreeHelpers::validateDuplicateName(QStringLiteral("Existing copy"), cols),
           DuplicateNameError::Ok);
}

void TestSettingsDialogTreeHelpers::makeDuplicateConfig_overridesAndScrubsRuntimeState() {
  CollectionConfig source = styledSource();
  source.folderBrowsing.currentSubfolder = QStringLiteral("Deep/Path");
  source.isPlaylist = true;
  source.playlistId = QStringLiteral("uuid-1234");
  source.playlistReservedKind = QStringLiteral("favorites");
  source.parentCollectionIndex = 5;

  const CollectionConfig copy =
      SettingsTreeHelpers::makeDuplicateConfig(source, QStringLiteral("Styled copy"), 2);

  QCOMPARE(copy.name, QStringLiteral("Styled copy"));
  QCOMPARE(copy.parentCollectionIndex, 2);
  QVERIFY(copy.isSubcollection);
  // Runtime-only state scrubbed.
  QVERIFY(copy.folderBrowsing.currentSubfolder.isEmpty());
  QVERIFY(!copy.isPlaylist);
  QVERIFY(copy.playlistId.isEmpty());
  QVERIFY(copy.playlistReservedKind.isEmpty());
  // Everything else is a full copy.
  QCOMPARE(copy.mediaDirectory, source.mediaDirectory);
  QCOMPARE(copy.artworkDirectory, source.artworkDirectory);
  QCOMPARE(copy.extensions, source.extensions);
  QCOMPARE(copy.launcher.launcherPath, source.launcher.launcherPath);
  QCOMPARE(copy.gridLayout, source.gridLayout);
  QCOMPARE(copy.background, source.background);

  // Root duplicate: parent -1 clears the subcollection flag.
  const CollectionConfig rootCopy =
      SettingsTreeHelpers::makeDuplicateConfig(source, QStringLiteral("Styled root"), -1);
  QCOMPARE(rootCopy.parentCollectionIndex, -1);
  QVERIFY(!rootCopy.isSubcollection);
}

void TestSettingsDialogTreeHelpers::propagateNameChange_renameRewritesBothLists() {
  QList<CollectionConfig> live{makeCol(QStringLiteral("Alias Parent")),
                               makeCol(QStringLiteral("Linked"))};
  live[1].additionalParentNames = QStringList{QStringLiteral("Alias Parent")};
  QList<CollectionConfig> working = live;

  SettingsTreeHelpers::propagateNameChange(live, &working, QStringLiteral("Alias Parent"),
                                           QStringLiteral("Renamed Parent"));

  QCOMPARE(live[1].additionalParentNames, QStringList{QStringLiteral("Renamed Parent")});
  QCOMPARE(working[1].additionalParentNames, QStringList{QStringLiteral("Renamed Parent")});

  // A working list shorter than live is tolerated (row skipped, no crash).
  QList<CollectionConfig> shortWorking{live[0]};
  SettingsTreeHelpers::propagateNameChange(live, &shortWorking, QStringLiteral("Renamed Parent"),
                                           QStringLiteral("Again"));
  QCOMPARE(live[1].additionalParentNames, QStringList{QStringLiteral("Again")});
  QCOMPARE(shortWorking.size(), 1);
}

void TestSettingsDialogTreeHelpers::propagateNameChange_emptyNewNameRemovesReferences() {
  QList<CollectionConfig> live{makeCol(QStringLiteral("Linked"))};
  live[0].additionalParentNames = QStringList{QStringLiteral("Vanishing"), QStringLiteral("Keeper"),
                                              QStringLiteral("Vanishing")};

  SettingsTreeHelpers::propagateNameChange(live, nullptr, QStringLiteral("Vanishing"), QString());

  QCOMPARE(live[0].additionalParentNames, QStringList{QStringLiteral("Keeper")});
}

void TestSettingsDialogTreeHelpers::propagateNameChange_noopWhenUnchanged() {
  QList<CollectionConfig> live{makeCol(QStringLiteral("Linked"))};
  live[0].additionalParentNames = QStringList{QStringLiteral("Same")};

  SettingsTreeHelpers::propagateNameChange(live, nullptr, QStringLiteral("Same"),
                                           QStringLiteral("Same"));

  QCOMPARE(live[0].additionalParentNames, QStringList{QStringLiteral("Same")});
}

void TestSettingsDialogTreeHelpers::resyncParentIndices_reflectsReparentedTree() {
  // Collections believe: A(root), B(root), C(child of B). The tree says
  // otherwise after a simulated drop: A > B > C. The walk must rewrite the
  // lists to match the tree.
  QList<CollectionConfig> live{makeCol(QStringLiteral("A")), makeCol(QStringLiteral("B")),
                               makeCol(QStringLiteral("C"), 1)};
  QList<CollectionConfig> working = live;

  QTreeWidget tree;
  auto *itemA = new QTreeWidgetItem(&tree);
  auto *itemB = new QTreeWidgetItem(itemA);
  auto *itemC = new QTreeWidgetItem(itemB);
  for (auto *item : {itemA, itemB, itemC}) {
    item->setData(0, Qt::UserRole, false); // canonical rows
  }
  QHash<const QTreeWidgetItem *, int> indexMap{{itemA, 0}, {itemB, 1}, {itemC, 2}};
  const auto indexOf = [&indexMap](const QTreeWidgetItem *item) {
    return indexMap.value(item, -1);
  };

  SettingsTreeHelpers::resyncParentIndicesFromTree(&tree, indexOf, live, working);

  QCOMPARE(live[0].parentCollectionIndex, -1);
  QVERIFY(!live[0].isSubcollection);
  QCOMPARE(live[1].parentCollectionIndex, 0);
  QVERIFY(live[1].isSubcollection);
  QCOMPARE(live[2].parentCollectionIndex, 1);
  QVERIFY(live[2].isSubcollection);
  for (int i = 0; i < live.size(); ++i) {
    QCOMPARE(working[i].parentCollectionIndex, live[i].parentCollectionIndex);
    QCOMPARE(working[i].isSubcollection, live[i].isSubcollection);
  }
}

void TestSettingsDialogTreeHelpers::resyncParentIndices_skipsLinkedMirrorsButVisitsChildren() {
  // Root(0) holds a linked-appearance mirror of collection 1; the mirror in
  // turn holds collection 2's canonical row (mirrors shuffle along with
  // their parent on drop). The mirror must NOT reparent collection 1, but
  // collection 2 under it resolves against the mirror's OUTER parent (0).
  QList<CollectionConfig> live{makeCol(QStringLiteral("Root")),
                               makeCol(QStringLiteral("Mirrored"), -1),
                               makeCol(QStringLiteral("Nested"), -1)};
  live[1].additionalParentNames = QStringList{QStringLiteral("Root")};
  QList<CollectionConfig> working = live;

  QTreeWidget tree;
  auto *root = new QTreeWidgetItem(&tree);
  root->setData(0, Qt::UserRole, false);
  auto *mirror = new QTreeWidgetItem(root);
  mirror->setData(0, Qt::UserRole, true); // linked-appearance mirror
  auto *nested = new QTreeWidgetItem(mirror);
  nested->setData(0, Qt::UserRole, false);
  QHash<const QTreeWidgetItem *, int> indexMap{{root, 0}, {mirror, 1}, {nested, 2}};
  const auto indexOf = [&indexMap](const QTreeWidgetItem *item) {
    return indexMap.value(item, -1);
  };

  SettingsTreeHelpers::resyncParentIndicesFromTree(&tree, indexOf, live, working);

  // The mirror's collection keeps its canonical (root) parent.
  QCOMPARE(live[1].parentCollectionIndex, -1);
  QVERIFY(!live[1].isSubcollection);
  // The canonical row under the mirror reparents to the mirror's own parent.
  QCOMPARE(live[2].parentCollectionIndex, 0);
  QVERIFY(live[2].isSubcollection);
}

QTEST_MAIN(TestSettingsDialogTreeHelpers)
#include "test_settingsdialogtreehelpers.moc"
