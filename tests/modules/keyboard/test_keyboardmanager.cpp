/**
 * @file test_keyboardmanager.cpp
 * @brief Unit tests for KeyboardManager selection helpers and held-key repeat
 *
 * Covers the pure logic that drives arrow-key navigation:
 *  - calculateHorizontalSelection
 *  - calculateVerticalSelection
 *  - calculateNewSelection (dispatcher)
 *  - hasRowChanged
 *  - deriveDirectionForKey
 *
 * Repeat tests cover individual steps and timed holds across key releases.
 */

#include "applicationcontext.h"
#include "interactionstateholder.h"
#include "iselectionoverlayscroll.h"
#include "keyboardmanager.h"
#include "scrollmanager.h"
#include <QSignalSpy>
#include <QStackedWidget>
#include <Qt>
#include <QTest>

namespace {
class StubScrollOverlay final : public ISelectionOverlayScroll {
public:
  void updateSelectionForIndex(int) override {}
  void refreshSelectionOverlayState() override {}
  void setForceSelectionOverlayVisible(bool) override {}
  void setPendingSelectionRestoreByPath(const QString &) override {}
  [[nodiscard]] bool hasPendingSelectionRestoreByPath() const override { return false; }
};
} // namespace

class TestKeyboardManager : public QObject {
  Q_OBJECT

private slots:
  // calculateHorizontalSelection
  void testHorizontal_moveRightWithinRow();
  void testHorizontal_moveLeftWithinRow();
  void testHorizontal_clampAtStartNoWrap();
  void testHorizontal_clampAtEndNoWrap();
  void testHorizontal_wrapFromStartToEnd();
  void testHorizontal_wrapFromEndToStart();
  void testHorizontal_singleItem();

  // calculateVerticalSelection
  void testVertical_moveDownWithinGrid();
  void testVertical_moveUpWithinGrid();
  void testVertical_clampAtTopNoWrap();
  void testVertical_clampAtBottomNoWrap();
  void testVertical_wrapUpFromFirstRowFullColumn();
  void testVertical_wrapUpFromFirstRowPartialLastRow();
  void testVertical_wrapDownFromLastRow();
  void testVertical_wrapDownClampsToLastItem();
  void testVertical_zeroGridWidthDoesNotWrap();

  // calculateNewSelection (dispatcher)
  void testDispatcher_routesHorizontal();
  void testDispatcher_routesVertical();
  void testDispatcher_resetsDidWrap();

  // hasRowChanged
  void testHasRowChanged_sameRow();
  void testHasRowChanged_differentRow();
  void testHasRowChanged_zeroGridWidth();

  // deriveDirectionForKey
  void testDerive_leftKey();
  void testDerive_rightKey();
  void testDerive_upKey();
  void testDerive_downKey();
  void testDerive_unhandledKey();

  // Horizontal layout (column-major) selection helper
  void testHorizontalLayout_downStepWithinColumn();
  void testHorizontalLayout_downAtBottomOfColumnNoWrap();
  void testHorizontalLayout_downAtBottomOfColumnWrapsWithinColumn();
  void testHorizontalLayout_rightAdvancesOneColumn();
  void testHorizontalLayout_rightAtLastColumnWrapsToFirst();
  void testHorizontalLayout_rightClampsToShortFinalColumn();

  void testRepeatStep_data();
  void testRepeatStep();
  void testNavigationHoldSurvivesRelease_data();
  void testNavigationHoldSurvivesRelease();
  void testActiveKeyReleaseDuringDelay();
  void testReleaseWithoutRepeatKey();
};

// ─────────────────────────────────────────────────────────────────────────────
// calculateHorizontalSelection
// ─────────────────────────────────────────────────────────────────────────────

void TestKeyboardManager::testHorizontal_moveRightWithinRow() {
  bool didWrap = true;
  const int result =
      KeyboardManager::calculateHorizontalSelection(10, 3, 1, /*wrapEnabled=*/false, didWrap);
  QCOMPARE(result, 4);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testHorizontal_moveLeftWithinRow() {
  bool didWrap = true;
  const int result =
      KeyboardManager::calculateHorizontalSelection(10, 5, -1, /*wrapEnabled=*/false, didWrap);
  QCOMPARE(result, 4);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testHorizontal_clampAtStartNoWrap() {
  bool didWrap = true;
  const int result =
      KeyboardManager::calculateHorizontalSelection(10, 0, -1, /*wrapEnabled=*/false, didWrap);
  QCOMPARE(result, 0);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testHorizontal_clampAtEndNoWrap() {
  bool didWrap = true;
  const int result =
      KeyboardManager::calculateHorizontalSelection(10, 9, 1, /*wrapEnabled=*/false, didWrap);
  QCOMPARE(result, 9);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testHorizontal_wrapFromStartToEnd() {
  bool didWrap = false;
  const int result =
      KeyboardManager::calculateHorizontalSelection(10, 0, -1, /*wrapEnabled=*/true, didWrap);
  QCOMPARE(result, 9);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testHorizontal_wrapFromEndToStart() {
  bool didWrap = false;
  const int result =
      KeyboardManager::calculateHorizontalSelection(10, 9, 1, /*wrapEnabled=*/true, didWrap);
  QCOMPARE(result, 0);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testHorizontal_singleItem() {
  bool didWrap = false;
  // wrap right with single item -> wraps back to 0
  const int result =
      KeyboardManager::calculateHorizontalSelection(1, 0, 1, /*wrapEnabled=*/true, didWrap);
  QCOMPARE(result, 0);
  QVERIFY(didWrap);
}

// ─────────────────────────────────────────────────────────────────────────────
// calculateVerticalSelection
// ─────────────────────────────────────────────────────────────────────────────

void TestKeyboardManager::testVertical_moveDownWithinGrid() {
  bool didWrap = true;
  // 4-wide grid, item 5 (row 1 col 1) moving down by gridWidth=4 -> 9
  const int result =
      KeyboardManager::calculateVerticalSelection(20, 5, 4, /*wrapEnabled=*/false, 4, didWrap);
  QCOMPARE(result, 9);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testVertical_moveUpWithinGrid() {
  bool didWrap = true;
  // 4-wide grid, item 9 moving up by 4 -> 5
  const int result =
      KeyboardManager::calculateVerticalSelection(20, 9, -4, /*wrapEnabled=*/false, 4, didWrap);
  QCOMPARE(result, 5);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testVertical_clampAtTopNoWrap() {
  bool didWrap = true;
  // first row, moving up with no wrap -> clamped to 0
  const int result =
      KeyboardManager::calculateVerticalSelection(20, 1, -4, /*wrapEnabled=*/false, 4, didWrap);
  QCOMPARE(result, 0);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testVertical_clampAtBottomNoWrap() {
  bool didWrap = true;
  // last row of 5x4 grid (20 items), item 18 moving down with no wrap
  const int result =
      KeyboardManager::calculateVerticalSelection(20, 18, 4, /*wrapEnabled=*/false, 4, didWrap);
  QCOMPARE(result, 19);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testVertical_wrapUpFromFirstRowFullColumn() {
  bool didWrap = false;
  // 4-wide grid, 20 items (5 full rows). Item 2 wrap-up -> last row col 2 = 18
  const int result =
      KeyboardManager::calculateVerticalSelection(20, 2, -4, /*wrapEnabled=*/true, 4, didWrap);
  QCOMPARE(result, 18);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testVertical_wrapUpFromFirstRowPartialLastRow() {
  bool didWrap = false;
  // 4-wide grid, 18 items. Last row = items 16, 17 (cols 0, 1).
  // Item 3 (col 3) wraps up -> last-row-first(16) + col(3) = 19, clamped to 17.
  const int result =
      KeyboardManager::calculateVerticalSelection(18, 3, -4, /*wrapEnabled=*/true, 4, didWrap);
  QCOMPARE(result, 17);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testVertical_wrapDownFromLastRow() {
  bool didWrap = false;
  // 4-wide grid, 20 items. Item 17 (last row col 1) wrap-down -> col 1 = 1
  const int result =
      KeyboardManager::calculateVerticalSelection(20, 17, 4, /*wrapEnabled=*/true, 4, didWrap);
  QCOMPARE(result, 1);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testVertical_wrapDownClampsToLastItem() {
  bool didWrap = false;
  // 4-wide grid, 3 items only. Item 2 (col 2) wrap-down: target col 2,
  // but col 2 < totalItems(3) so result is 2 (wraps to itself).
  const int result =
      KeyboardManager::calculateVerticalSelection(3, 2, 4, /*wrapEnabled=*/true, 4, didWrap);
  QCOMPARE(result, 2);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testVertical_zeroGridWidthDoesNotWrap() {
  bool didWrap = true;
  // gridWidth=0 disables wrap branch; direction 0 means no movement, clamped.
  const int result =
      KeyboardManager::calculateVerticalSelection(10, 5, 0, /*wrapEnabled=*/true, 0, didWrap);
  QCOMPARE(result, 5);
  QVERIFY(!didWrap);
}

// ─────────────────────────────────────────────────────────────────────────────
// calculateNewSelection (dispatcher)
// ─────────────────────────────────────────────────────────────────────────────

void TestKeyboardManager::testDispatcher_routesHorizontal() {
  bool didWrap = false;
  const int result = KeyboardManager::calculateNewSelection(10, 3, 1, /*wrapEnabled=*/false,
                                                            /*vertical=*/false, 4, didWrap);
  QCOMPARE(result, 4);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testDispatcher_routesVertical() {
  bool didWrap = false;
  const int result = KeyboardManager::calculateNewSelection(20, 5, 4, /*wrapEnabled=*/false,
                                                            /*vertical=*/true, 4, didWrap);
  QCOMPARE(result, 9);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testDispatcher_resetsDidWrap() {
  bool didWrap = true; // caller-provided stale value
  const int result = KeyboardManager::calculateNewSelection(10, 3, 1, /*wrapEnabled=*/false,
                                                            /*vertical=*/false, 4, didWrap);
  QCOMPARE(result, 4);
  QVERIFY(!didWrap); // must be reset to false
}

// ─────────────────────────────────────────────────────────────────────────────
// hasRowChanged
// ─────────────────────────────────────────────────────────────────────────────

void TestKeyboardManager::testHasRowChanged_sameRow() {
  // 4-wide grid, items 0 and 3 are both in row 0
  QVERIFY(!KeyboardManager::hasRowChanged(4, 0, 3));
  // Items 4 and 7 both in row 1
  QVERIFY(!KeyboardManager::hasRowChanged(4, 4, 7));
}

void TestKeyboardManager::testHasRowChanged_differentRow() {
  // Item 3 (row 0) -> item 4 (row 1)
  QVERIFY(KeyboardManager::hasRowChanged(4, 3, 4));
  // Item 0 (row 0) -> item 8 (row 2)
  QVERIFY(KeyboardManager::hasRowChanged(4, 0, 8));
}

void TestKeyboardManager::testHasRowChanged_zeroGridWidth() {
  QVERIFY(!KeyboardManager::hasRowChanged(0, 3, 7));
  QVERIFY(!KeyboardManager::hasRowChanged(-1, 3, 7));
}

// ─────────────────────────────────────────────────────────────────────────────
// deriveDirectionForKey
// ─────────────────────────────────────────────────────────────────────────────

void TestKeyboardManager::testDerive_leftKey() {
  int direction = 99;
  bool vertical = true;
  const bool handled = KeyboardManager::deriveDirectionForKey(Qt::Key_Left, 4, direction, vertical);
  QVERIFY(handled);
  QCOMPARE(direction, -1);
  QVERIFY(!vertical);
}

void TestKeyboardManager::testDerive_rightKey() {
  int direction = 99;
  bool vertical = true;
  const bool handled =
      KeyboardManager::deriveDirectionForKey(Qt::Key_Right, 4, direction, vertical);
  QVERIFY(handled);
  QCOMPARE(direction, 1);
  QVERIFY(!vertical);
}

void TestKeyboardManager::testDerive_upKey() {
  int direction = 99;
  bool vertical = false;
  const bool handled = KeyboardManager::deriveDirectionForKey(Qt::Key_Up, 6, direction, vertical);
  QVERIFY(handled);
  QCOMPARE(direction, -6);
  QVERIFY(vertical);
}

void TestKeyboardManager::testDerive_downKey() {
  int direction = 99;
  bool vertical = false;
  const bool handled = KeyboardManager::deriveDirectionForKey(Qt::Key_Down, 6, direction, vertical);
  QVERIFY(handled);
  QCOMPARE(direction, 6);
  QVERIFY(vertical);
}

void TestKeyboardManager::testDerive_unhandledKey() {
  int direction = 99;
  bool vertical = true;
  const bool handled =
      KeyboardManager::deriveDirectionForKey(Qt::Key_Space, 4, direction, vertical);
  QVERIFY(!handled);
  // Out-params are reset to defaults even on unhandled keys
  QCOMPARE(direction, 0);
  QVERIFY(!vertical);
}

// ─── Horizontal layout (column-major) tests ────────────────────

void TestKeyboardManager::testHorizontalLayout_downStepWithinColumn() {
  // 9 items, 3 per column → 3 columns. Down at idx 0 (col 0, row 0) → idx 1.
  bool didWrap = true;
  int next = KeyboardManager::calculateHorizontalLayoutSelection(
      9, 0, /*direction=*/+1, /*wrapEnabled=*/false, /*itemsPerCol=*/3, /*downAxis=*/true, didWrap);
  QCOMPARE(next, 1);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testHorizontalLayout_downAtBottomOfColumnNoWrap() {
  // idx 2 is the bottom of column 0 (rows 0-2). Down with no wrap → stay.
  bool didWrap = true;
  int next = KeyboardManager::calculateHorizontalLayoutSelection(
      9, 2, +1, /*wrapEnabled=*/false, /*itemsPerCol=*/3, /*downAxis=*/true, didWrap);
  QCOMPARE(next, 2);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testHorizontalLayout_downAtBottomOfColumnWrapsWithinColumn() {
  // idx 2 (bottom of col 0). Down with wrap → wrap to idx 0 (top of *same* col).
  bool didWrap = false;
  int next = KeyboardManager::calculateHorizontalLayoutSelection(
      9, 2, +1, /*wrapEnabled=*/true, /*itemsPerCol=*/3, /*downAxis=*/true, didWrap);
  QCOMPARE(next, 0);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testHorizontalLayout_rightAdvancesOneColumn() {
  // idx 1 (col 0, row 1). Right by +itemsPerCol → idx 4 (col 1, row 1).
  bool didWrap = true;
  int next = KeyboardManager::calculateHorizontalLayoutSelection(
      9, 1, /*direction=*/+3, /*wrapEnabled=*/false, /*itemsPerCol=*/3, /*downAxis=*/false,
      didWrap);
  QCOMPARE(next, 4);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testHorizontalLayout_rightAtLastColumnWrapsToFirst() {
  // 9 items, 3/col → 3 cols. idx 7 (col 2, row 1). Right with wrap → idx 1.
  bool didWrap = false;
  int next = KeyboardManager::calculateHorizontalLayoutSelection(
      9, 7, +3, /*wrapEnabled=*/true, /*itemsPerCol=*/3, /*downAxis=*/false, didWrap);
  QCOMPARE(next, 1);
  QVERIFY(didWrap);
}

void TestKeyboardManager::testHorizontalLayout_rightClampsToShortFinalColumn() {
  // 8 items, 3/col → 3 cols (last col only has 2 rows: idx 6, 7).
  // idx 5 (col 1, row 2). Right (+3) lands in col 2 — but col 2 has no row 2.
  // Should clamp to row 1 of col 2 → idx 7.
  bool didWrap = true;
  int next = KeyboardManager::calculateHorizontalLayoutSelection(
      8, 5, +3, /*wrapEnabled=*/false, /*itemsPerCol=*/3, /*downAxis=*/false, didWrap);
  QCOMPARE(next, 7);
  QVERIFY(!didWrap);
}

void TestKeyboardManager::testRepeatStep_data() {
  QTest::addColumn<int>("viewIndex");
  QTest::addColumn<bool>("itemsPageActive");
  QTest::addColumn<bool>("shouldRepeat");

  QTest::newRow("home") << -1 << true << true;
  QTest::newRow("collection") << 0 << true << true;
  QTest::newRow("below-home") << -2 << true << false;
  QTest::newRow("at-collection-count") << 1 << true << false;
  QTest::newRow("inactive-home") << -1 << false << false;
  QTest::newRow("inactive-collection") << 0 << false << false;
}

void TestKeyboardManager::testRepeatStep() {
  QFETCH(int, viewIndex);
  QFETCH(bool, itemsPageActive);
  QFETCH(bool, shouldRepeat);

  QList<CollectionConfig> collections(1);
  QStackedWidget stack;
  QWidget itemsPage;
  QWidget otherPage;
  stack.addWidget(&itemsPage);
  stack.addWidget(&otherPage);

  StubScrollOverlay overlay;
  ApplicationContext ctx;
  ctx.managers.scrollOverlay = &overlay;
  KeyboardManagerSetup setup;
  setup.ctx = &ctx;
  setup.stackedWidget = &stack;
  setup.itemsPage = &itemsPage;
  setup.collections = &collections;
  setup.currentCollectionIndex = &viewIndex;
  KeyboardManager keyboard;
  keyboard.setupReferences(setup);
  keyboard.prepareKeyNavigationState();
  keyboard.finalizeKeyRepeatForKey(Qt::Key_Right, 1, /*vertical=*/false);
  keyboard.beginHoldRepeat();
  QVERIFY(keyboard.isPhysicalKeyDown());
  QVERIFY(keyboard.isRepeating());

  if (!itemsPageActive) {
    stack.setCurrentWidget(&otherPage);
  }
  QSignalSpy steps(&keyboard, &KeyboardManager::repeatStepRequested);
  QVERIFY(QMetaObject::invokeMethod(&keyboard, "onRepeatStep", Qt::DirectConnection));
  QCOMPARE(steps.count(), shouldRepeat ? 1 : 0);
  QCOMPARE(keyboard.isRepeating(), shouldRepeat);
}

void TestKeyboardManager::testNavigationHoldSurvivesRelease_data() {
  QTest::addColumn<Qt::Key>("leftKey");
  QTest::addColumn<Qt::Key>("rightKey");
  QTest::addColumn<bool>("repeating");
  QTest::addColumn<bool>("autoRepeat");

  QTest::newRow("older-during-delay") << Qt::Key_Left << Qt::Key_Right << false << false;
  QTest::newRow("older-during-repeat") << Qt::Key_Left << Qt::Key_Right << true << false;
  QTest::newRow("rebound-keys") << Qt::Key_A << Qt::Key_D << true << false;
  QTest::newRow("auto-release-during-delay") << Qt::Key_Left << Qt::Key_Right << false << true;
  QTest::newRow("auto-release-during-repeat") << Qt::Key_Left << Qt::Key_Right << true << true;
}

void TestKeyboardManager::testNavigationHoldSurvivesRelease() {
  QFETCH(Qt::Key, leftKey);
  QFETCH(Qt::Key, rightKey);
  QFETCH(bool, repeating);
  QFETCH(bool, autoRepeat);

  GeneralSettings settings;
  settings.keybindings.keyNavLeft = leftKey;
  settings.keybindings.keyNavRight = rightKey;
  settings.input.keyboardRepeatDelayMs = 20;
  settings.input.keyboardRepeatIntervalMs = 20;
  QList<CollectionConfig> collections(1);
  const int index = 0;
  QStackedWidget stack;
  QWidget itemsPage;
  stack.addWidget(&itemsPage);
  ScrollManager scroll;
  InteractionStateHolder state;
  ApplicationContext ctx;
  ctx.managers.seedScrollRoles(&scroll);
  ctx.managers.interactionState = &state;
  KeyboardManagerSetup setup;
  setup.ctx = &ctx;
  setup.generalSettings = &settings;
  setup.stackedWidget = &stack;
  setup.itemsPage = &itemsPage;
  setup.collections = &collections;
  setup.currentCollectionIndex = &index;
  KeyboardManager keyboard;
  keyboard.setupReferences(setup);

  // Follow ArrowNavigationHandler's handoff so repeat uses the physical binding.
  connect(&keyboard, &KeyboardManager::requestSelectionMove, &keyboard,
          [&keyboard](int direction, bool vertical) {
            keyboard.prepareKeyNavigationState();
            Qt::Key key = Qt::Key_unknown;
            QVERIFY(keyboard.consumePendingNavigationKey(key));
            keyboard.finalizeKeyRepeatForKey(key, direction, vertical);
          });
  QSignalSpy steps(&keyboard, &KeyboardManager::repeatStepRequested);
  QSignalSpy stops(&keyboard, &KeyboardManager::stopRepeatRequested);
  QKeyEvent leftPress(QEvent::KeyPress, leftKey, Qt::NoModifier);
  QVERIFY(keyboard.handleKeyPress(&leftPress, false));
  QCOMPARE(keyboard.repeatKey(), leftKey);
  if (repeating) {
    QVERIFY(steps.wait());
  }

  QKeyEvent rightPress(QEvent::KeyPress, rightKey, Qt::NoModifier);
  QVERIFY(keyboard.handleKeyPress(&rightPress, false));
  QCOMPARE(keyboard.repeatKey(), rightKey);
  QCOMPARE(keyboard.isRepeating(), repeating);
  QCOMPARE(state.scroll().horizHoldActive, repeating);

  QKeyEvent release(QEvent::KeyRelease, autoRepeat ? rightKey : leftKey, Qt::NoModifier, {},
                    autoRepeat);
  QVERIFY(!keyboard.handleKeyRelease(&release));
  QCOMPARE(keyboard.repeatKey(), rightKey);
  QVERIFY(keyboard.isPhysicalKeyDown());
  QCOMPARE(keyboard.isRepeating(), repeating);
  QCOMPARE(state.scroll().horizHoldActive, repeating);
  QVERIFY(steps.wait());
  QCOMPARE(keyboard.repeatDelta(), 1);
  QVERIFY(keyboard.isRepeating());
  QVERIFY(state.scroll().horizHoldActive);
  QCOMPARE(stops.count(), 0);

  QKeyEvent rightRelease(QEvent::KeyRelease, rightKey, Qt::NoModifier);
  QVERIFY(keyboard.handleKeyRelease(&rightRelease));
  QCOMPARE(stops.count(), 1);
  QVERIFY(!keyboard.isPhysicalKeyDown());
  QVERIFY(!keyboard.isRepeating());
  QVERIFY(!state.scroll().horizHoldActive);
  QCOMPARE(keyboard.repeatKey(), Qt::Key_unknown);
}

void TestKeyboardManager::testActiveKeyReleaseDuringDelay() {
  KeyboardManager keyboard;
  keyboard.prepareKeyNavigationState();
  keyboard.finalizeKeyRepeatForKey(Qt::Key_Right, 1, false);
  QKeyEvent release(QEvent::KeyRelease, Qt::Key_Right, Qt::NoModifier);
  QVERIFY(!keyboard.handleKeyRelease(&release));
  QVERIFY(!keyboard.isPhysicalKeyDown());
  QVERIFY(!keyboard.isRepeating());
  for (const auto *timer : keyboard.findChildren<QTimer *>()) {
    QVERIFY(!timer->isActive());
  }
}

void TestKeyboardManager::testReleaseWithoutRepeatKey() {
  // An empty view can return after preparing navigation, before arming repeat.
  KeyboardManager keyboard;
  keyboard.prepareKeyNavigationState();
  QKeyEvent release(QEvent::KeyRelease, Qt::Key_Left, Qt::NoModifier);
  QVERIFY(!keyboard.handleKeyRelease(&release));
  QVERIFY(!keyboard.isPhysicalKeyDown());
}

QTEST_MAIN(TestKeyboardManager)
#include "test_keyboardmanager.moc"
