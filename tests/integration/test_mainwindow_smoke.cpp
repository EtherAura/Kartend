#include "test_mainwindow_smoke.h"

#include "applicationmanager.h"
#include "applysettingsdialog.h"
#include "artworkmanager.h"
#include "artworkwizarddialog.h"
#include "bindingvisualizerdialog.h"
#include "bulkeditdialog.h"
#include "cachemanager.h"
#include "collectionhealthdialog.h"
#include "collectionpickerdialog.h"
#include "commandpalettedialog.h"
#include "createcollectiondialog.h"
#include "createsmartplaylistdialog.h"
#include "databasemanager.h"
#include "datauditdialog.h"
#include "datauditfixdialog.h"
#include "datauditprofiledialog.h"
#include "datlibraryreviewdialog.h"
#include "detailspanemanager.h"
#include "editmetadatadialog.h"
#include "errordialog.h"
#include "firstrunwizard.h"
#include "interactionmanager.h"
#include "itemartworklinksdialog.h"
#include "kartmergedialog.h"
#include "kartpreflightdialog.h"
#include "kartprogressdialog.h"
#include "launcherchooserdialog.h"
#include "launchereditordialog.h"
#include "launcherimportdialog.h"
#include "launchpreviewdialog.h"
#include "layoutprofilesdialog.h"
#include "libraryonboardingwizard.h"
#include "mainwindow.h"
#include "mainwindowfixture.h"
#include "metadatareviewdialog.h"
#include "mocks/mockedmainwindowfixture.h"
#include "navigationmanager.h"
#include "presentationprofilesdialog.h"
#include "scrapercredentialsdialog.h"
#include "scraperesultdialog.h"
#include "scraperprovidersdialog.h"
#include "scrollmanager.h"
#include "searchpresetsdialog.h"
#include "sessionmanager.h"
#include "settingsdialog.h"
#include "settingsmanager.h"
#include "shortcutsdialog.h"
#include "statisticsdialog.h"
#include "variantgroupingdialog.h"
#include <QAbstractButton>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QToolButton>

#include <QAction>
#include <QDir>
#include <QKeySequence>
#include <QList>
#include <QScreen>
#include <QStandardPaths>
#include <QString>
#include <QTest>

void TestMainWindowSmoke::testFixtureBuildsWithoutTouchingRealConfig() {
  KartendTest::MainWindowFixture fixture;
  QVERIFY(fixture.window() != nullptr);

  // setTestModeEnabled redirects ConfigLocation under ~/.qttest on Linux.
  // If real config ever leaked through, this path would not contain "qttest".
  const QString configRoot = KartendTest::MainWindowFixture::sandboxConfigPath();
  QVERIFY2(configRoot.contains(QStringLiteral("qttest")),
           qPrintable(QStringLiteral("ConfigLocation %1 escaped qttest sandbox").arg(configRoot)));
}

void TestMainWindowSmoke::testTopLevelManagersAreWired() {
  KartendTest::MainWindowFixture fixture;
  MainWindow *win = fixture.window();
  QVERIFY(win);

  QVERIFY(win->getApplicationManager());
  QVERIFY(win->getApplicationManager()->getSettingsManager());
  QVERIFY(win->getApplicationManager()->getSessionManager());
  QVERIFY(win->getApplicationManager()->getCacheManager());
  QVERIFY(win->getApplicationManager()->getArtworkManager());
  QVERIFY(win->getApplicationManager()->getDatabaseManager());
  QVERIFY(win->getApplicationManager()->getScrollManager());
  QVERIFY(win->getApplicationManager()->getNavigationManager());
  QVERIFY(win->getApplicationManager()->getInteractionManager());
  QVERIFY(win->getApplicationManager()->getDetailsPaneManager());
}

void TestMainWindowSmoke::testGridWidthAndZoomShortcutsAreDisambiguated() {
  // Regression guard for the grid add-column shortcut bug. On a US keyboard
  // '+' is Shift+'=', so text zoom-in's Ctrl++ (Ctrl+Plus) is the same
  // physical chord as grid add-column's Ctrl+Shift+= — binding both made the
  // chord ambiguous and Qt fired neither, silently breaking add-column. Lock
  // in the split: zoom-in is Ctrl+= only (never Ctrl+Plus); the Ctrl+Shift+=
  // family belongs to grid width.
  KartendTest::MainWindowFixture fixture;
  MainWindow *win = fixture.window();
  QVERIFY(win);

  const auto findAction = [win](const QString &text) -> QAction * {
    // Zoom + grid-width actions register via QWidget::addAction(); also scan
    // children so the lookup survives a future reparent.
    QList<QAction *> all = win->actions();
    all += win->findChildren<QAction *>();
    for (QAction *a : all) {
      if (a && a->text() == text) {
        return a;
      }
    }
    return nullptr;
  };

  QAction *zoomIn = findAction(QStringLiteral("Zoom Text In"));
  QAction *gridInc = findAction(QStringLiteral("Increase Grid Width"));
  QAction *gridDec = findAction(QStringLiteral("Decrease Grid Width"));
  QVERIFY2(zoomIn, "Zoom Text In action is not registered on the MainWindow");
  QVERIFY2(gridInc, "Increase Grid Width action is not registered on the MainWindow");
  QVERIFY2(gridDec, "Decrease Grid Width action is not registered on the MainWindow");

  const QKeySequence ctrlEqual(Qt::CTRL | Qt::Key_Equal);
  const QKeySequence ctrlPlus(Qt::CTRL | Qt::Key_Plus);
  const QKeySequence ctrlShiftPlus(Qt::CTRL | Qt::SHIFT | Qt::Key_Plus);
  const QKeySequence ctrlShiftEqual(Qt::CTRL | Qt::SHIFT | Qt::Key_Equal);
  const QKeySequence ctrlShiftMinus(Qt::CTRL | Qt::SHIFT | Qt::Key_Minus);

  // Zoom-in binds Ctrl+= and must never bind Ctrl+Plus (the collision source).
  QVERIFY2(zoomIn->shortcuts().contains(ctrlEqual), "zoom-in must bind Ctrl+=");
  QVERIFY2(!zoomIn->shortcuts().contains(ctrlPlus),
           "zoom-in must NOT bind Ctrl+Plus — on US keyboards it is the same "
           "chord as grid add-column Ctrl+Shift+= and makes both ambiguous");

  // Grid add-column keeps both Plus and Equal (US Shift+= and EU dedicated +);
  // remove-column stays on Ctrl+Shift+-.
  QVERIFY2(gridInc->shortcuts().contains(ctrlShiftPlus) &&
               gridInc->shortcuts().contains(ctrlShiftEqual),
           "grid add-column must bind both Ctrl+Shift+Plus and Ctrl+Shift+Equal");
  QVERIFY2(gridDec->shortcuts().contains(ctrlShiftMinus),
           "grid remove-column must bind Ctrl+Shift+Minus");

  // Defence in depth: the two actions must not literally share a sequence.
  const QList<QKeySequence> zoomSeqs = zoomIn->shortcuts();
  for (const QKeySequence &seq : zoomSeqs) {
    QVERIFY2(!gridInc->shortcuts().contains(seq),
             "zoom-in and grid add-column must not share a QKeySequence");
  }
}

void TestMainWindowSmoke::testCompactWindows() {
  CollectionConfig collection;
  collection.name = QStringLiteral("Example");
  KartendTest::MockedMainWindowFixture fixture({collection});
  auto *window = fixture.window();
  auto *toggle = window->findChild<QAction *>(QStringLiteral("actionTouchMode"));
  QVERIFY(toggle);
  auto *library = window->findChild<QScrollArea *>(QStringLiteral("itemScrollArea"));
  QVERIFY(library);
  auto *home = window->findChild<QToolButton *>(QStringLiteral("homeButton"));
  QVERIFY(home);
  const QRect screen = window->screen()->availableGeometry();
  auto *title = window->findChild<QLabel *>(QStringLiteral("itemsTitleLabel"));
  auto *search = window->findChild<QLineEdit *>(QStringLiteral("searchBar"));
  auto *panel = window->findChild<QWidget *>(QStringLiteral("detailsPaneWidget"));
  QVERIFY(title && search && panel);
  // Desktop state restored on a handheld must leave a usable library,
  // even with an unbroken name and a wide saved sidebar.
  title->setText(QString(200, u'W'));
  panel->setFixedWidth(750);
  window->show();
  auto *app = window->getApplicationManager();
  GeneralSettings general;
  const QList<CollectionConfig> collections{collection};
  for (bool touch : {false, true}) {
    toggle->setChecked(touch);
    auto check = [&](QWidget &widget) {
      widget.show();
      // Let child size changes reach the dialog, then lay out its final shell.
      QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
      QVERIFY2(screen.contains(widget.frameGeometry()), widget.metaObject()->className());
      for (auto *box : widget.findChildren<QDialogButtonBox *>()) {
        if (!box->isVisibleTo(&widget) || box->window() != &widget) continue;
        for (auto *button : box->buttons()) {
          if (button->isVisibleTo(box)) {
            QVERIFY2(box->rect().contains(button->geometry()), widget.metaObject()->className());
          }
        }
      }
    };
    check(*window);
    QVERIFY(library->viewport()->width() >= 180);
    QVERIFY(search->parentWidget()->rect().contains(search->geometry()));
    if (touch) {
      QVERIFY(search->height() >= 44);
      QVERIFY(home->minimumWidth() >= 44);
    }
    const auto checkDialog = [&](QDialog &&dialog) {
      check(dialog);
      if (auto *wizard = qobject_cast<QWizard *>(&dialog)) {
        for (int id : wizard->pageIds()) {
          wizard->setStartId(id);
          wizard->restart();
          check(dialog);
        }
      }
      dialog.hide();
    };
    checkDialog(ShortcutsDialog(window));
    checkDialog(DatAuditDialog(window));
    checkDialog(SettingsDialog(window, collections, 0));
    checkDialog(FirstRunWizard(false, window));
    checkDialog(LibraryOnboardingWizard(window));
    checkDialog(BindingVisualizerDialog(&general, nullptr, window));
    checkDialog(CommandPaletteDialog(window));
    checkDialog(ErrorDialog(window));
    checkDialog(SearchPresetsDialog(window));
    checkDialog(StatisticsDialog(app->getDatabaseManager(), &collections, false, &general,
                                 app->getSettingsManager(), window));
    checkDialog(CollectionPickerDialog(collections, {}, {}, window));
    checkDialog(CreateCollectionDialog(window));
    checkDialog(CreateSmartPlaylistDialog(window));
    checkDialog(ItemArtworkLinksDialog(window));
    checkDialog(LauncherImportDialog(window));
    checkDialog(DatAuditFixDialog({}, window));
    checkDialog(DatAuditProfileDialog({}, &collections, window));
    checkDialog(DatLibraryReviewDialog({}, {}, {}, {}, window));
    checkDialog(ArtworkWizardDialog(window));
    checkDialog(BulkEditDialog(window));
    checkDialog(CollectionHealthDialog(window));
    checkDialog(EditMetadataDialog(window));
    checkDialog(LaunchPreviewDialog(window));
    checkDialog(MetadataReviewDialog(window));
    checkDialog(VariantGroupingDialog({}, window));
    checkDialog(KartMergeDialog({}, {}, {}, window));
    checkDialog(KartPreflightDialog({}, window));
    checkDialog(KartProgressDialog(QStringLiteral("Loading"), window));
    checkDialog(LauncherChooserDialog(window, collection.name, {QStringLiteral("Player")}, 0));
    checkDialog(LauncherEditorDialog(window, {}, QStringLiteral("Player")));
    checkDialog(ScraperCredentialsDialog(&general, app->getSettingsManager(), window));
    checkDialog(ScraperProvidersDialog(&general, window));
    checkDialog(LayoutProfilesDialog(window));
    checkDialog(PresentationProfilesDialog(window));
    checkDialog(ApplySettingsDialog(ApplySettingsDialog::Mode::Push, collections, 0));
    checkDialog(ScrapeResultDialog(nullptr, {}, window));
  }
  toggle->setChecked(false);
}
