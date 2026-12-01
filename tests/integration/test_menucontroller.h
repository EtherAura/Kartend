/**
 * @file test_menucontroller.h
 * @brief Integration tests for MenuController's menu-state sync logic.
 *
 * MenuController (src/core/menucontroller*.cpp) wires the menu bar and keeps
 * action checked-states in sync with the active configuration. It directly
 * references Ui_MainWindow, so it can't be unit-tested in isolation; these
 * tests build a real Ui_MainWindow on a throwaway QMainWindow, drive a
 * MenuController via a stub context, and assert the sync methods set the
 * correct QAction::checked states. Covered: syncSortActions (incl. the
 * list-view-only modes that intentionally leave the prior selection) and
 * syncLayoutActions (exactly the active ViewType's entry checked), and the
 * View → Show Status Bar toggle, and the Help → Support Kartend link.
 */

#ifndef KARTEND_TESTS_TEST_MENUCONTROLLER_H
#define KARTEND_TESTS_TEST_MENUCONTROLLER_H

#include <QList>
#include <QObject>
#include <QUrl>

/// Records URLs that QDesktopServices::openUrl hands to an installed scheme
/// handler, so a test can observe the browser handoff without starting one.
class UrlHandoffRecorder : public QObject {
  Q_OBJECT

public:
  QList<QUrl> urls;

public slots:
  void record(const QUrl &url) { urls << url; }
};

class TestMenuController : public QObject {
  Q_OBJECT

private slots:
  void syncSortActions_checksMatchingEntry_data();
  void syncSortActions_checksMatchingEntry();
  void syncSortActions_listViewOnlyModeLeavesPriorSelection();
  void syncSortActions_reflectsExcludeSubfoldersToggle();
  void syncLayoutActions_checksExactlyActiveViewType_data();
  void syncLayoutActions_checksExactlyActiveViewType();
  void setupMenuBar_keepsExitLastInFileMenu();
  void setupMenuBar_keepsAboutAtTailOfHelpMenu();
  void setupMenuBar_supportActionOpensPatreonOnlyWhenTriggered();
  void setupMenuBar_routesLibraryToolsToToolsMenu();
  void setupMenuBar_groupsImportAndExportIntoSubmenus();
  void setupMenuBar_bindsImportFromLauncherShortcut();
  void showStatusBar_hiddenSettingSurvivesStatusMessages();
  void showStatusBar_toggleShowsHidesAndPersists();
};

#endif // KARTEND_TESTS_TEST_MENUCONTROLLER_H
