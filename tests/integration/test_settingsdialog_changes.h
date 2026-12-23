#ifndef TEST_SETTINGSDIALOG_CHANGES_H
#define TEST_SETTINGSDIALOG_CHANGES_H

#include <QObject>

// Integration tests for SettingsDialog dirty-detection.
// The 13 settingsdialog* TUs were previously covered only by the scope
// combobox test. These exercise the check*Changes path through the
// public hasUnsavedChanges() observer, validating that mutations to
// representative widget categories (line edit, checkbox, spinbox,
// combobox-as-enum) flip the dirty state — and that a no-mutation
// dialog reports clean.
class TestSettingsDialogChanges : public QObject {
  Q_OBJECT
private slots:
  void cleanDialogReportsNoChanges();
  void editingLineEditMarksDirty();
  void togglingCheckBoxMarksDirty();
  void spinBoxValueChangeMarksDirty();
  void comboIndexChangeMarksDirty();
  void revertingMutationReportsClean();

  // Kartend-auh7u: the details pane's Side and Position controls are one
  // setting. Reverting through the other control is a full revert, and neither
  // control carries a side over from the collection shown before.
  void revertingPaneSideThroughOtherControlReportsClean_data();
  void revertingPaneSideThroughOtherControlReportsClean();
  void switchingCollectionsShowsEachPaneSide();
  void switchingAwayFromPaneSideEdit_data();
  void switchingAwayFromPaneSideEdit();
  void removingLastCollectionResetsPaneSide();
};

#endif // TEST_SETTINGSDIALOG_CHANGES_H
