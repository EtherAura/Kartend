#include "test_menucontroller.h"

#include "collection/generalsettings.h"
#include "collectiontypes.h"
#include "menucontroller.h"
#include "ui_mainwindow.h"

#include <QAction>
#include <QByteArray>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QList>
#include <QMainWindow>
#include <QMenu>
#include <QStatusBar>
#include <QString>
#include <QTest>

namespace {

// All layout actions, so a sync test can assert the non-active ones are
// explicitly unchecked (syncLayoutActions sets checked = match for every entry).
const QList<QByteArray> kLayoutActionNames = {
    QByteArrayLiteral("actionLayoutGrid"), QByteArrayLiteral("actionLayoutList"),
    QByteArrayLiteral("actionLayoutCoverFlow"), QByteArrayLiteral("actionLayoutHorizontal")};

// Non-separator entry texts of a menu, in display order.
QStringList visibleEntries(const QMenu *menu) {
  QStringList out;
  if (!menu) return out;
  const auto actions = menu->actions();
  for (const QAction *action : actions) {
    if (!action->isSeparator()) out << action->text();
  }
  return out;
}

// Routes http/https openUrl calls to a recorder for the guard's lifetime, so
// no browser starts and no request leaves the machine; the destructor removes
// the handlers on every exit path, including a failed QVERIFY's early return.
class UrlHandlerGuard {
public:
  explicit UrlHandlerGuard(QObject *receiver) {
    for (const QString &scheme : schemes()) {
      QDesktopServices::setUrlHandler(scheme, receiver, "record");
    }
  }
  ~UrlHandlerGuard() {
    for (const QString &scheme : schemes()) {
      QDesktopServices::unsetUrlHandler(scheme);
    }
  }
  UrlHandlerGuard(const UrlHandlerGuard &) = delete;
  UrlHandlerGuard &operator=(const UrlHandlerGuard &) = delete;

private:
  static QStringList schemes() { return {QStringLiteral("https"), QStringLiteral("http")}; }
};

} // namespace

void TestMenuController::syncSortActions_checksMatchingEntry_data() {
  QTest::addColumn<int>("sortMode");
  QTest::addColumn<QByteArray>("expectedAction");
  QTest::addColumn<QString>("expectedLabel");

  // Only the modes that have a menu entry (the list-view-only modes are
  // covered separately). Names mirror kSortActions in menucontroller.cpp.
  QTest::newRow("NameAscending") << int(SortMode::NameAscending)
                                 << QByteArrayLiteral("actionSortNameAsc")
                                 << QStringLiteral("Name (A → Z)");
  QTest::newRow("NameDescending") << int(SortMode::NameDescending)
                                  << QByteArrayLiteral("actionSortNameDesc")
                                  << QStringLiteral("Name (Z → A)");
  QTest::newRow("DateDescending") << int(SortMode::DateDescending)
                                  << QByteArrayLiteral("actionSortDateDesc")
                                  << QStringLiteral("Date (Newest First)");
  QTest::newRow("DateAscending") << int(SortMode::DateAscending)
                                 << QByteArrayLiteral("actionSortDateAsc")
                                 << QStringLiteral("Date (Oldest First)");
  QTest::newRow("SizeDescending") << int(SortMode::SizeDescending)
                                  << QByteArrayLiteral("actionSortSizeDesc")
                                  << QStringLiteral("Size (Largest First)");
  QTest::newRow("SizeAscending") << int(SortMode::SizeAscending)
                                 << QByteArrayLiteral("actionSortSizeAsc")
                                 << QStringLiteral("Size (Smallest First)");
  QTest::newRow("Random") << int(SortMode::Random) << QByteArrayLiteral("actionSortRandom")
                          << QStringLiteral("Random");
}

void TestMenuController::syncSortActions_checksMatchingEntry() {
  QFETCH(int, sortMode);
  QFETCH(QByteArray, expectedAction);
  QFETCH(QString, expectedLabel);

  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;

  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);
  controller.setupMenuBar();

  // Establish a different checkmark so each row must replace a prior selection.
  const bool selectsRandom = SortMode(sortMode) == SortMode::Random;
  settings.view.sortMode = selectsRandom ? SortMode::NameDescending : SortMode::Random;
  controller.syncSortActions();
  const QAction *priorAction = selectsRandom ? ui.actionSortNameDesc : ui.actionSortRandom;
  QVERIFY(priorAction->isChecked());

  settings.view.sortMode = SortMode(sortMode);
  controller.syncSortActions();

  auto *action = win.findChild<QAction *>(QString::fromLatin1(expectedAction));
  QVERIFY2(
      action,
      qPrintable(QStringLiteral("missing action %1").arg(QString::fromLatin1(expectedAction))));
  QVERIFY2(
      action->isChecked(),
      qPrintable(
          QStringLiteral("expected %1 to be checked").arg(QString::fromLatin1(expectedAction))));

  QVERIFY(ui.menuSort);
  int modeActionCount = 0;
  QList<QAction *> checkedModeActions;
  for (QAction *menuAction : ui.menuSort->actions()) {
    if (menuAction->isSeparator() || menuAction == ui.actionSortSubfolders) continue;
    ++modeActionCount;
    QVERIFY(menuAction->isCheckable());
    if (menuAction->isChecked()) checkedModeActions.append(menuAction);
  }
  QCOMPARE(modeActionCount, 7);
  QCOMPARE(checkedModeActions.size(), 1);
  QCOMPARE(checkedModeActions.first(), action);
  QCOMPARE(checkedModeActions.first()->text(), expectedLabel);
}

void TestMenuController::syncSortActions_listViewOnlyModeLeavesPriorSelection() {
  // The list-view-only sort modes (Collection*/Artwork*) have no menu entry,
  // so syncSortActions finds no match and must leave the previously-checked
  // sort action alone rather than clearing the menu.
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  // Establish a prior selection from a mode that DOES have an entry.
  settings.view.sortMode = SortMode::NameDescending;
  controller.syncSortActions();
  auto *priorAction = win.findChild<QAction *>(QStringLiteral("actionSortNameDesc"));
  QVERIFY(priorAction);
  QVERIFY(priorAction->isChecked());

  // Each list-view-only mode must leave that checkmark in place.
  for (const SortMode listOnly : {SortMode::ArtworkFirst, SortMode::ArtworkLast,
                                  SortMode::CollectionAscending, SortMode::CollectionDescending}) {
    settings.view.sortMode = listOnly;
    controller.syncSortActions();
    QVERIFY2(priorAction->isChecked(),
             "a list-view-only sort mode must leave the prior sort selection checked");
  }
}

void TestMenuController::syncSortActions_reflectsExcludeSubfoldersToggle() {
  // The independent "exclude subfolders from sort" toggle is mirrored from
  // GeneralSettings each sync, separately from the mutually-exclusive group.
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  auto *subfolders = win.findChild<QAction *>(QStringLiteral("actionSortSubfolders"));
  QVERIFY(subfolders);

  settings.view.excludeSubfoldersFromSort = true;
  controller.syncSortActions();
  QVERIFY(subfolders->isChecked());

  settings.view.excludeSubfoldersFromSort = false;
  controller.syncSortActions();
  QVERIFY(!subfolders->isChecked());
}

void TestMenuController::syncLayoutActions_checksExactlyActiveViewType_data() {
  QTest::addColumn<int>("viewType");
  QTest::addColumn<QByteArray>("expectedAction");

  QTest::newRow("Grid") << int(ViewType::Grid) << QByteArrayLiteral("actionLayoutGrid");
  QTest::newRow("List") << int(ViewType::List) << QByteArrayLiteral("actionLayoutList");
  QTest::newRow("CoverFlow") << int(ViewType::CoverFlow)
                             << QByteArrayLiteral("actionLayoutCoverFlow");
  QTest::newRow("Horizontal") << int(ViewType::Horizontal)
                              << QByteArrayLiteral("actionLayoutHorizontal");
}

void TestMenuController::syncLayoutActions_checksExactlyActiveViewType() {
  QFETCH(int, viewType);
  QFETCH(QByteArray, expectedAction);

  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  controller.setContext(ctx);

  controller.syncLayoutActions(ViewType(viewType));

  // syncLayoutActions sets checked == (entry matches) for every layout entry,
  // so exactly the active view type's action is checked and the rest are not.
  for (const QByteArray &name : kLayoutActionNames) {
    auto *action = win.findChild<QAction *>(QString::fromLatin1(name));
    QVERIFY2(action,
             qPrintable(QStringLiteral("missing action %1").arg(QString::fromLatin1(name))));
    QCOMPARE(action->isChecked(), name == expectedAction);
  }
}

// --- menu composition (Kartend-7lsh1) ------------------------------------
//
// setupMenuBar() builds each menu by appending, so call order is display
// order. Before Kartend-7lsh1 the dynamic File entries appended *past* the
// .ui's trailing Exit, stranding it mid-menu with 14 items below it, and the
// .ui's About / About Qt sat above every dynamic Help entry. These pin the
// resulting composition so a newly-added action can't silently re-break it.

void TestMenuController::setupMenuBar_keepsExitLastInFileMenu() {
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  controller.setupMenuBar();

  QVERIFY(ui.menuFile);
  const QStringList entries = visibleEntries(ui.menuFile);
  QVERIFY2(!entries.isEmpty(), "File menu is empty");
  QCOMPARE(entries.last(), ui.actionExit->text());

  // New Library Wizard heads the menu, above the refresh pair.
  QCOMPARE(entries.first(), QStringLiteral("New Library Wizard..."));

  // The whole point of the reorganization: File stays small. The old layout
  // was 25 rows; anything approaching that is a regression in grouping.
  QVERIFY2(entries.size() <= 12,
           qPrintable(QStringLiteral("File menu grew to %1 entries; move new tools to the Tools "
                                     "menu instead of appending to File")
                          .arg(entries.size())));
}

void TestMenuController::setupMenuBar_keepsAboutAtTailOfHelpMenu() {
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  controller.setupMenuBar();

  QVERIFY(ui.menuHelp);
  const QStringList entries = visibleEntries(ui.menuHelp);
  QVERIFY2(entries.size() >= 2, "Help menu should hold more than About / About Qt");
  QCOMPARE(entries.at(entries.size() - 2), ui.actionAbout->text());
  QCOMPARE(entries.last(), ui.actionAboutQt->text());
}

void TestMenuController::setupMenuBar_supportActionOpensPatreonOnlyWhenTriggered() {
  // Kartend-h40q7: one quiet Help entry hands the Patreon page to the
  // browser, and only when the user picks it.
  UrlHandoffRecorder recorder;
  const UrlHandlerGuard guard(&recorder);

  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  controller.setupMenuBar();
  QCoreApplication::processEvents();
  QVERIFY2(recorder.urls.isEmpty(), "menu setup must not open any URL");

  QVERIFY(ui.menuHelp);
  const QList<QAction *> helpActions = ui.menuHelp->actions();
  QList<QAction *> supportActions;
  for (QAction *action : helpActions) {
    if (!action->isSeparator() &&
        action->text().contains(QStringLiteral("Support"), Qt::CaseInsensitive)) {
      supportActions << action;
    }
  }
  QCOMPARE(supportActions.size(), 1);
  QAction *support = supportActions.first();
  QCOMPARE(support->objectName(), QStringLiteral("actionSupportKartend"));
  QCOMPARE(support->text(), QStringLiteral("Support Kartend"));
  QVERIFY(support->isEnabled());
  QVERIFY(support->isVisible());
  QVERIFY(!support->isCheckable());
  QVERIFY2(support->shortcut().isEmpty(), "the support link must not carry a shortcut");

  // Last entry of the upper group: the separator and the About / About Qt
  // tail follow it unchanged.
  const int supportIndex = helpActions.indexOf(support);
  QCOMPARE(supportIndex, helpActions.size() - 4);
  QVERIFY(helpActions.at(supportIndex + 1)->isSeparator());
  QCOMPARE(helpActions.at(supportIndex + 2), ui.actionAbout);
  QCOMPARE(helpActions.at(supportIndex + 3), ui.actionAboutQt);

  QVERIFY2(recorder.urls.isEmpty(), "inspecting the menu must not open any URL");

  support->trigger();
  QCOMPARE(recorder.urls.size(), 1);
  QCOMPARE(recorder.urls.first().toString(), QStringLiteral("https://www.patreon.com/EtherAura"));
  QCOMPARE(recorder.urls.first().scheme(), QStringLiteral("https"));
}

void TestMenuController::setupMenuBar_routesLibraryToolsToToolsMenu() {
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  controller.setupMenuBar();

  QVERIFY(ui.menuTools);
  const QStringList tools = visibleEntries(ui.menuTools);
  // The five LibraryToolsController dialogs plus the two scan/catalogue tools.
  for (const QString &expected :
       {QStringLiteral("Collection Health..."), QStringLiteral("Review Missing Metadata..."),
        QStringLiteral("Assign Missing Artwork..."), QStringLiteral("Duplicates and variants..."),
        QStringLiteral("Bulk Edit Items...")}) {
    QVERIFY2(tools.contains(expected),
             qPrintable(QStringLiteral("Tools menu missing %1").arg(expected)));
  }
  // ...and none of them leaked back into File.
  const QStringList file = visibleEntries(ui.menuFile);
  QVERIFY2(!file.contains(QStringLiteral("Bulk Edit Items...")),
           "library tools belong in Tools, not File");
}

void TestMenuController::setupMenuBar_groupsImportAndExportIntoSubmenus() {
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  bool addedPort = false;
  ctx.onAddInstalledPort = [&addedPort] { addedPort = true; };
  controller.setContext(ctx);

  controller.setupMenuBar();

  QVERIFY(ui.menuImport);
  QVERIFY(ui.menuExport);
  QCOMPARE(
      visibleEntries(ui.menuImport),
      QStringList({QStringLiteral("Import Kart..."), QStringLiteral("Import Theme..."),
                   QStringLiteral("Import from Launcher..."), QStringLiteral("Add Installed Port…"),
                   QStringLiteral("Sync Launcher Collections")}));
  const auto importActions = ui.menuImport->actions();
  const auto addPort =
      std::find_if(importActions.begin(), importActions.end(), [](QAction *action) {
        return action->text() == QStringLiteral("Add Installed Port…");
      });
  QVERIFY(addPort != importActions.end());
  QVERIFY(!addedPort);
  (*addPort)->trigger();
  QVERIFY(addedPort);
  QCOMPARE(visibleEntries(ui.menuExport),
           QStringList({QStringLiteral("Export Collection as Kart..."),
                        QStringLiteral("Export Current Theme...")}));
}

void TestMenuController::setupMenuBar_bindsImportFromLauncherShortcut() {
  // Kartend-xv4if: the importer sits two levels deep under File → Import and
  // has no other entry point, so without a shortcut the only way in is the
  // mouse. Re-running it is the normal way to pick up newly-installed games,
  // and it is what the docs walkthrough drives. Asserting the exact sequence
  // is deliberate — a silent rebinding would break both.
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  controller.setupMenuBar();

  QVERIFY(ui.menuImport);
  const QList<QAction *> actions = ui.menuImport->actions();
  const auto it = std::find_if(actions.begin(), actions.end(), [](const QAction *action) {
    return action->text() == QStringLiteral("Import from Launcher...");
  });
  QVERIFY2(it != actions.end(), "Import from Launcher... is missing from the Import menu");
  QCOMPARE((*it)->shortcut(), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I));
}

// View → Show Status Bar (user request 2026-11-21). QMainWindow builds its
// status bar on the first statusBar() call, which is the first status
// message, and shows a bar built that way — through a queued call, so each
// check below drains events first or it would pass without the fix. A saved
// "hidden" therefore has to survive a message that arrives after startup.

void TestMenuController::showStatusBar_hiddenSettingSurvivesStatusMessages() {
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings;
  settings.view.showStatusBar = false;
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  controller.setupMenuBar();
  win.show();

  QVERIFY(ui.actionShowStatusBar);
  QVERIFY(!ui.actionShowStatusBar->isChecked());
  QVERIFY(ui.menuView->actions().contains(ui.actionShowStatusBar));

  // The same call the launcher-sync / DAT-audit closures make.
  win.statusBar()->showMessage(QStringLiteral("Launcher collections are up to date."), 10000);
  QCoreApplication::processEvents();
  QVERIFY2(!win.statusBar()->isVisible(), "a status message re-showed a hidden status bar");
}

void TestMenuController::showStatusBar_toggleShowsHidesAndPersists() {
  QMainWindow win;
  Ui_MainWindow ui;
  ui.setupUi(&win);

  GeneralSettings settings; // showStatusBar defaults to true
  MenuController controller;
  MenuControllerContext ctx;
  ctx.ui = &ui;
  ctx.mainWindow = &win;
  ctx.getGeneralSettings = [&settings] { return &settings; };
  controller.setContext(ctx);

  controller.setupMenuBar();
  win.show();

  QVERIFY(ui.actionShowStatusBar->isChecked());
  // Shown stays lazy: no empty strip until something is reported.
  QVERIFY2(!win.findChild<QStatusBar *>(), "the default must not create an empty status bar");

  ui.actionShowStatusBar->trigger(); // off
  QCoreApplication::processEvents();
  QVERIFY(!ui.actionShowStatusBar->isChecked());
  QVERIFY(!settings.view.showStatusBar);
  QVERIFY(win.findChild<QStatusBar *>());
  QVERIFY(!win.statusBar()->isVisible());

  ui.actionShowStatusBar->trigger(); // back on
  QVERIFY(ui.actionShowStatusBar->isChecked());
  QVERIFY(settings.view.showStatusBar);
  QVERIFY(win.statusBar()->isVisible());
}
