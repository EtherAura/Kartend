#ifndef TEST_COLLECTIONTREEPANEL_H
#define TEST_COLLECTIONTREEPANEL_H

#include <QObject>

// Integration tests for the collection tree panel's fold marker: a hidden
// tree must leave a visible, clickable way back at its dock edge (user
// request 2026-08-17). Runs against the real MainWindow wiring so the
// marker's layout insertion, visibility sync, and click path are all the
// production ones.
class TestCollectionTreePanel : public QObject {
  Q_OBJECT
private slots:
  // A hidden tree leaves NO on-screen affordance (user decision
  // 2026-08-18): it comes back via the shortcut, the gamepad, or the View
  // menu — never a floating tab.
  void hiddenTree_leavesNoIndicatorBehind();
  void showCollectionTree_tracksStartupTogglesAndCollectionSwitches();

  // Every branch opens EXPANDED on a fresh session (collapsed-set memory,
  // user decision 2026-08-17) — and childless rows never poison the
  // collapse memory during staged startup rebuilds.
  void tree_opensFullyExpanded_onFreshSession();

  // Pixel test: renders the real tree with a seeded icon on an INDENTED row
  // and measures where it lands — centred in the row's visible span, fully
  // inside the viewport. Guards the decoration-rect geometry that clipped
  // icons at the panel edge (field reports 2026-08-17).
  void icons_onIndentedRows_renderCenteredAtConfiguredSize();
  void iconAndText_drawsTheNameBesideTheIcon();

  // Kartend-1kkk2: the RetroArch system glyph is an option set of its own, so
  // it must render in the DEFAULT Name-only mode and with no collectionIcon
  // set — i.e. without borrowing anything from the row-artwork pipeline. That
  // independence is the whole design decision, so it is what gets pinned.
  void systemIcon_drawsInNameOnlyModeAtTheConfiguredSize();

  // Kartend-1kkk2, field report 2026-08-22 ("still shows controller icon
  // after choosing console"): editing ONLY the glyph's settings must rebake
  // the rows. The rebake test enumerated the tree's own icon prefs and not
  // this separate cluster, so the setting saved and the screen did not move.
  void systemIcon_settingsChangeRebakesTheRow();

  // Select+direction section chord (2026-08-17): left focuses the tree,
  // right returns to the grid; a hidden tree is skipped.
  void focusSectionChord_movesBetweenTreeAndGrid();

  // Modifier HUD (2026-08-18): holding the gamepad modifier shows the
  // desaturating overlay with a section indicator; releasing hides it.
  void focusModifierHud_showsWhileHeldAndHidesOnRelease();

  // Right-stick routing (2026-08-18): up from the grid lands on the
  // toolbar, and once a section owns focus the stick drives that section's
  // list instead of switching sections.
  void rightStick_upFocusesToolbar_andDrivesTheFocusedSection();

  // 2026-08-18: vertical reaches the toolbar ONLY with the modifier held;
  // unheld it drives the details pane, and the pulsing ring marks what is
  // selected.
  void rightStick_upFromGridFocusesToolbar_paneWalkKeepsVertical();

  // 2026-08-18: traversing collections from the tree must not hand focus
  // back to the window, or the stick stops driving the tree mid-traversal.
  void treeTraversal_keepsTreeFocusedAcrossCollectionSwitch();

  // Kartend-edaes: the highlight moves on every right-stick step, but the
  // collection is viewed only once the highlight has rested for the
  // cooldown. Steps at a deliberate stepping pace commit only the last row,
  // a single step followed by a rest commits on its own, and every step
  // restarts the cooldown.
  void rightStickTree_cooldownCommitsOnlyTheRestingRow();

  // 2026-08-18: expand mode owns the gamepad — Back dismisses the artwork
  // instead of leaving the collection behind it.
  void expandedArtwork_backDismissesInsteadOfLeavingCollection();

  // 2026-08-18: a second of no stick input hands focus back to the grid
  // and drops the pane ring.
  void paneSelection_idleReturnsFocusToGrid();

  // 2026-08-18: cycling artwork stops at the ends and reports a boundary
  // (the interaction layer steps to the neighbouring item) instead of
  // wrapping back to the same item's first picture.
  void expandedArtwork_cyclesThenReportsBoundaryInsteadOfWrapping();

  // 2026-08-18: the boundary hand-off must be connected however expand
  // mode was opened — keyboard and wheel reach the overlay directly and
  // never ask the interaction layer for anything.
  void expandedArtwork_boundaryIsHookedRegardlessOfInput();

  // 2026-08-18: one artwork per wheel gesture, however hard the scroll.
  void expandedArtwork_wheelAdvancesOneArtworkPerGesture();

  // 2026-08-18: an item with no artwork shows the grid's hatched
  // placeholder instead of leaving the previous item's picture up, and the
  // wheel never leaks to the grid behind the overlay.
  void expandedArtwork_artlessItemShowsPlaceholder_andWheelNeverLeaks();

  // 2026-08-18: a kinetic wheel streams events for as long as it coasts.
  // The gallery must advance ONCE for the whole stream, not once per
  // cooldown period — that steady march was the filmed runaway.
  void expandedArtwork_kineticWheelStreamAdvancesOnlyOnce();

  // 2026-08-18: stepping items programmatically must not leave the
  // keyboard's "key is held" flag armed — that phantom hold is what kept
  // the grid scrolling after a traversal.
  void expandedArtwork_itemStepLeavesNoPhantomKeyHeld();

  // 2026-08-18 styling contract, measured rather than asserted by eye:
  // overlay scrollbars really replace the native ones on the tree, the
  // first row matches the toolbar's height, and the chrome is one colour.
  void navPanel_matchesToolbarHeightAndTone_andHidesNativeScrollbar();

  // Kartend-b8955: the chrome row (the topmost root collection, "Games")
  // wears the TOOLBAR's fill, not the desktop titlebar colour the bar usually
  // matches. Measured on screen with the row selected, as it is whenever its
  // collection is active, and again after the bar changes colour without a
  // tree rebuild.
  void chromeRow_matchesTheToolbarFill_whateverItsSource();

  // Kartend-auh7u: with the navigation sidebar AND the details pane both
  // fixed, full-height and docked LEFT, the outermost row stacks them
  // deterministically — navigation sidebar outermost, then the details pane,
  // then the toolbar/content column. Layout membership and order only; the
  // right-side case and the on-screen look are not covered here.
  void bothFullHeightLeft_stackNavOutermostThenPaneThenColumn();

  // Kartend-auh7u: the same stacking mirrored RIGHT — the toolbar/content
  // column, then the details pane, then the navigation sidebar outermost at
  // the row's right end. Relative order and row membership only; the
  // on-screen look is not covered here.
  void bothFullHeightRight_stackColumnThenPaneThenNavOutermost();

  void bothFullHeightOppositeSides_flankToolbarColumn_data();
  void bothFullHeightOppositeSides_flankToolbarColumn();

  // Kartend-auh7u: the two fixed panels honour different per-collection
  // justifications at once, both docked RIGHT — the details pane full-height
  // in the outer row right of the toolbar/content column, the navigation
  // sidebar below the toolbar in the content row. Row membership and
  // relative order only; the on-screen look is not covered here.
  void mixedJustificationRight_paneFullHeightNavBelowToolbar();

  void navigationSide_isSharedBySidebarSettingsAndViewMenu();
  void detailsPaneSide_isSharedBySidebarSettingsControls();

  // Kartend-auh7u: Side and Position are one setting shown twice on the
  // Sidebar settings page. While the dialog is open an edit to either shows in
  // the other at once, the Width/Height rows follow it, and OK saves the edit
  // made last.
  void detailsPaneSideControls_mirrorEachOtherWhileSettingsIsOpen();
  void detailsPaneSideControls_saveTheLastEdit_data();
  void detailsPaneSideControls_saveTheLastEdit();

  void detailsPaneFullHeight_preservesTopBottomAndOverlayPlacement_data();
  void detailsPaneFullHeight_preservesTopBottomAndOverlayPlacement();
  void detailsPaneJustification_movesBetweenRowsThroughSidebarSettings();
  void navigationJustification_movesBetweenRowsThroughSidebarSettings();

  // Kartend-auh7u: the details pane and navigation sidebar justifications
  // persist PER COLLECTION. Two collections saved together with opposite
  // pairs through the real saveCollections path read back from the sandbox
  // INI, via a fresh SettingsManager, each with its own pair. Settings
  // round-trip only; layout is covered by the tests above.
  void justification_roundTripsPerCollectionThroughIni();
  void justification_switchingCollectionsRestoresPanelRows();

  // Kartend-jdu7f: the sidebar's inner edge is a drag zone over the tree. Only
  // a left press or left double click there starts a drag, and only a left
  // release ends and saves it. Any other press, hiding the panel or moving it
  // to the other side drops the drag without saving, so the next click on a row
  // opens that row.
  void sidebarEdge_rightPressLeavesTheNextRowClickAlone();
  void sidebarEdge_rightClickWithoutMenuSavesNothing_data();
  void sidebarEdge_rightClickWithoutMenuSavesNothing();
  void sidebarEdge_togglingThePanelMidDragDropsTheDrag();
  void sidebarEdge_doubleClickDragsInsteadOfOpeningTheRow();
  void sidebarEdge_leftDragResizesAndSavesEveryCollection_data();
  void sidebarEdge_leftDragResizesAndSavesEveryCollection();
  void sidebarEdge_onlyTheLeftReleaseEndsTheDrag();
  void sidebarEdge_otherPressMidDragDropsTheDrag_data();
  void sidebarEdge_otherPressMidDragDropsTheDrag();
  void sidebarEdge_hidingOrMovingThePanelDropsTheDrag_data();
  void sidebarEdge_hidingOrMovingThePanelDropsTheDrag();
  void sidebarEdge_droppedDragNeverReachesTheRows();

  // Kartend-j8fi7: a load or scrape that finishes during a drag applies the
  // active collection again. The panel keeps the dragged width, unless what is
  // applied ends the drag: then the saved width is back.
  void sidebarEdge_applyingTheCollectionMidDragKeepsTheWidth_data();
  void sidebarEdge_applyingTheCollectionMidDragKeepsTheWidth();
  void sidebarEdge_applyingADropMidDragRestoresTheSavedWidth_data();
  void sidebarEdge_applyingADropMidDragRestoresTheSavedWidth();
};

#endif // TEST_COLLECTIONTREEPANEL_H
