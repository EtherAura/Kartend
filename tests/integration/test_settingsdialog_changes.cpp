#include "test_settingsdialog_changes.h"
#include "applicationmanager.h"

#include "../support/modalanswerqueue.h"
#include "collection/collectionconfig.h"
#include "createcollectiondialog.h"
#include "settingsdialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

namespace {

QList<CollectionConfig> singleCollection() {
  CollectionConfig c;
  c.name = QStringLiteral("Edit Target");
  c.gridLayout.gridWidth = 5;
  c.gridLayout.itemWidth = 200;
  c.gridLayout.itemHeight = 300;
  c.gridLayout.fontSize = 12;
  c.gridLayout.cornerRadius = 4;
  c.hideTitles = false;
  c.folderBrowsing.includeContentSubfolders = false;
  c.launcher.launcherPath = QStringLiteral("/usr/bin/example");
  c.viewType = ViewType::Grid;
  return {c};
}

/// Two collections whose details panes sit on different sides.
QList<CollectionConfig> rightAndBottomPanes() {
  CollectionConfig right;
  right.name = QStringLiteral("Right pane");
  right.sidebar.sidebarPosition = DetailsPanePosition::Right;
  CollectionConfig bottom;
  bottom.name = QStringLiteral("Bottom pane");
  bottom.sidebar.sidebarPosition = DetailsPanePosition::Bottom;
  return {right, bottom};
}

/// The two controls that show the details pane's side, and the widgets around
/// them that the collection-switching cases drive.
struct PaneSideControls {
  explicit PaneSideControls(const SettingsDialog &dialog)
      : side(dialog.findChild<QComboBox *>(QStringLiteral("paneSideComboBox"))),
        position(dialog.findChild<QComboBox *>(QStringLiteral("sidebarPositionComboBox"))),
        tree(dialog.findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"))),
        save(dialog.findChild<QPushButton *>(QStringLiteral("saveButton"))) {}

  [[nodiscard]] bool found() const { return side && position && tree && save; }
  [[nodiscard]] bool bothShow(DetailsPanePosition value) const {
    return side->currentIndex() == static_cast<int>(value) &&
           position->currentIndex() == static_cast<int>(value);
  }

  QComboBox *side;
  QComboBox *position;
  QTreeWidget *tree;
  QPushButton *save;
};

} // namespace

void TestSettingsDialogChanges::cleanDialogReportsNoChanges() {
  SettingsDialog dialog(nullptr, singleCollection(), 0);
  // Right after load with no UI mutations the dirty checker must say clean.
  // Without this baseline, every other test in this slot would race against
  // the load path's synthetic widget setters firing changed() signals.
  QVERIFY2(!dialog.hasUnsavedChanges(),
           "SettingsDialog reports dirty immediately after construction");
}

void TestSettingsDialogChanges::editingLineEditMarksDirty() {
  SettingsDialog dialog(nullptr, singleCollection(), 0);
  auto *line = dialog.findChild<QLineEdit *>(QStringLiteral("launcherLineEdit"));
  QVERIFY2(line, "launcherLineEdit must exist on the dialog .ui");
  QVERIFY(!dialog.hasUnsavedChanges());
  line->setText(QStringLiteral("/usr/bin/different"));
  QVERIFY2(dialog.hasUnsavedChanges(),
           "Mutating launcherLineEdit must flip the dialog into dirty state");
}

void TestSettingsDialogChanges::togglingCheckBoxMarksDirty() {
  SettingsDialog dialog(nullptr, singleCollection(), 0);
  auto *box = dialog.findChild<QCheckBox *>(QStringLiteral("hideTitlesCheckBox"));
  QVERIFY2(box, "hideTitlesCheckBox must exist on the dialog .ui");
  QVERIFY(!dialog.hasUnsavedChanges());
  // Original value is false; toggling produces a real diff.
  box->setChecked(!box->isChecked());
  QVERIFY(dialog.hasUnsavedChanges());
}

void TestSettingsDialogChanges::spinBoxValueChangeMarksDirty() {
  SettingsDialog dialog(nullptr, singleCollection(), 0);
  auto *spin = dialog.findChild<QSpinBox *>(QStringLiteral("gridWidthSpinBox"));
  QVERIFY2(spin, "gridWidthSpinBox must exist on the dialog .ui");
  QVERIFY(!dialog.hasUnsavedChanges());
  spin->setValue(spin->value() + 2);
  QVERIFY(dialog.hasUnsavedChanges());
}

void TestSettingsDialogChanges::comboIndexChangeMarksDirty() {
  SettingsDialog dialog(nullptr, singleCollection(), 0);
  auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("viewTypeComboBox"));
  QVERIFY2(combo, "viewTypeComboBox must exist on the dialog .ui");
  if (combo->count() < 2) {
    QSKIP("viewTypeComboBox has too few entries to flip");
  }
  QVERIFY(!dialog.hasUnsavedChanges());
  // Pick an index different from the current one; comboEnumChanged() in
  // settingsdialogchecks compares against (int)originalConfig.viewType.
  const int target = (combo->currentIndex() == 0) ? 1 : 0;
  combo->setCurrentIndex(target);
  QVERIFY(dialog.hasUnsavedChanges());
}

void TestSettingsDialogChanges::revertingMutationReportsClean() {
  SettingsDialog dialog(nullptr, singleCollection(), 0);
  auto *spin = dialog.findChild<QSpinBox *>(QStringLiteral("gridWidthSpinBox"));
  QVERIFY(spin);
  const int original = spin->value();
  // Drive the value away then back; the dirty detector must report clean
  // again because checkBasicFieldChanges compares current to original, not
  // a "has-ever-mutated" flag.
  spin->setValue(original + 3);
  QVERIFY(dialog.hasUnsavedChanges());
  spin->setValue(original);
  QVERIFY2(!dialog.hasUnsavedChanges(),
           "Reverting a spinbox to its original value must clear the dirty flag");
}

void TestSettingsDialogChanges::revertingPaneSideThroughOtherControlReportsClean_data() {
  QTest::addColumn<QString>("edited");
  QTest::addColumn<QString>("reverted");
  const QString side = QStringLiteral("paneSideComboBox");
  const QString position = QStringLiteral("sidebarPositionComboBox");
  QTest::newRow("edit-side-revert-position") << side << position;
  QTest::newRow("edit-position-revert-side") << position << side;
}

void TestSettingsDialogChanges::revertingPaneSideThroughOtherControlReportsClean() {
  QFETCH(QString, edited);
  QFETCH(QString, reverted);
  SettingsDialog dialog(nullptr, singleCollection(), 0);
  auto *editedCombo = dialog.findChild<QComboBox *>(edited);
  auto *revertedCombo = dialog.findChild<QComboBox *>(reverted);
  auto *save = dialog.findChild<QPushButton *>(QStringLiteral("saveButton"));
  QVERIFY(editedCombo && revertedCombo && save);
  const int original = editedCombo->currentIndex();
  QCOMPARE(original, static_cast<int>(DetailsPanePosition::Right));
  QVERIFY(!dialog.hasUnsavedChanges());

  editedCombo->setCurrentIndex(static_cast<int>(DetailsPanePosition::Bottom));
  QVERIFY(dialog.hasUnsavedChanges());
  QVERIFY(save->isEnabled());

  revertedCombo->setCurrentIndex(original);
  QCOMPARE(editedCombo->currentIndex(), original);
  QVERIFY2(!dialog.hasUnsavedChanges(),
           "Restoring the side through the other control must clear the dirty flag");
  QVERIFY(!save->isEnabled());
}

void TestSettingsDialogChanges::switchingCollectionsShowsEachPaneSide() {
  SettingsDialog dialog(nullptr, rightAndBottomPanes(), 0);
  const PaneSideControls controls(dialog);
  QVERIFY(controls.found());
  QVERIFY(controls.bothShow(DetailsPanePosition::Right));

  // An unsaved change found on the way would raise a prompt; answer it so the
  // test fails instead of hanging.
  KartendTest::ModalAnswerQueue answers({});
  for (const int index : {1, 0, 1}) {
    controls.tree->setCurrentItem(controls.tree->topLevelItem(index));
    QCOMPARE(dialog.getSelectedCollectionIndex(), index);
    QVERIFY(
        controls.bothShow(index == 0 ? DetailsPanePosition::Right : DetailsPanePosition::Bottom));
    QVERIFY(!dialog.hasUnsavedChanges());
    QVERIFY(!controls.save->isEnabled());
  }
  QCOMPARE(answers.texts, QStringList());
}

void TestSettingsDialogChanges::switchingAwayFromPaneSideEdit_data() {
  QTest::addColumn<QString>("edited");
  QTest::addColumn<QMessageBox::StandardButton>("answer");
  QTest::addColumn<DetailsPanePosition>("kept");
  const QString side = QStringLiteral("paneSideComboBox");
  const QString position = QStringLiteral("sidebarPositionComboBox");
  QTest::newRow("side-discarded") << side << QMessageBox::Discard << DetailsPanePosition::Right;
  QTest::newRow("position-discarded")
      << position << QMessageBox::Discard << DetailsPanePosition::Right;
  QTest::newRow("side-saved") << side << QMessageBox::Save << DetailsPanePosition::Left;
  QTest::newRow("position-saved") << position << QMessageBox::Save << DetailsPanePosition::Left;
}

void TestSettingsDialogChanges::switchingAwayFromPaneSideEdit() {
  QFETCH(QString, edited);
  QFETCH(QMessageBox::StandardButton, answer);
  QFETCH(DetailsPanePosition, kept);
  SettingsDialog dialog(nullptr, rightAndBottomPanes(), 0);
  const PaneSideControls controls(dialog);
  QVERIFY(controls.found());
  auto *combo = dialog.findChild<QComboBox *>(edited);
  QVERIFY(combo);
  combo->setCurrentIndex(static_cast<int>(DetailsPanePosition::Left));

  // Saving also reports that this dialog has no settings host to write the
  // general settings through; the queue dismisses that box.
  KartendTest::ModalAnswerQueue answers({answer});
  controls.tree->setCurrentItem(controls.tree->topLevelItem(1));
  QCOMPARE(answers.texts.size(), 1);
  QCOMPARE(dialog.getSelectedCollectionIndex(), 1);
  QVERIFY(controls.bothShow(DetailsPanePosition::Bottom));
  QVERIFY(!dialog.hasUnsavedChanges());

  controls.tree->setCurrentItem(controls.tree->topLevelItem(0));
  QCOMPARE(answers.texts.size(), 1);
  QCOMPARE(dialog.getSelectedCollectionIndex(), 0);
  QVERIFY(controls.bothShow(kept));
  QVERIFY(!dialog.hasUnsavedChanges());
  QCOMPARE(dialog.getCollections().at(0).sidebar.sidebarPosition, kept);
  QCOMPARE(dialog.getCollections().at(1).sidebar.sidebarPosition, DetailsPanePosition::Bottom);
}

void TestSettingsDialogChanges::removingLastCollectionResetsPaneSide() {
  QList<CollectionConfig> collections = singleCollection();
  collections[0].sidebar.sidebarPosition = DetailsPanePosition::Bottom;
  SettingsDialog dialog(nullptr, collections, 0);
  const PaneSideControls controls(dialog);
  QVERIFY(controls.found());
  QVERIFY(controls.bothShow(DetailsPanePosition::Bottom));
  auto *remove = dialog.findChild<QPushButton *>(QStringLiteral("removeCollectionButton"));
  QVERIFY(remove);

  // Confirm the removal, then name the replacement collection the dialog asks
  // for. The form has been cleared by the time that second dialog opens.
  bool resetWhileEmpty = false;
  QTimer driver;
  driver.setInterval(0);
  connect(&driver, &QTimer::timeout, &dialog, [&]() {
    QWidget *modal = QApplication::activeModalWidget();
    if (auto *box = qobject_cast<QMessageBox *>(modal)) {
      if (auto *yes = box->button(QMessageBox::Yes)) {
        yes->click();
      } else {
        box->reject();
      }
    } else if (auto *create = qobject_cast<CreateCollectionDialog *>(modal)) {
      resetWhileEmpty =
          controls.bothShow(DetailsPanePosition::Right) && !dialog.hasUnsavedChanges();
      create->findChild<QLineEdit *>()->setText(QStringLiteral("Replacement"));
      create->accept();
    }
  });
  driver.start();
  remove->click();
  driver.stop();

  QVERIFY(resetWhileEmpty);
  QCOMPARE(dialog.getCollections().size(), 1);
  QCOMPARE(dialog.getCollections().at(0).name, QStringLiteral("Replacement"));
  QVERIFY(controls.bothShow(DetailsPanePosition::Right));
  QVERIFY(!controls.save->isEnabled());
}
