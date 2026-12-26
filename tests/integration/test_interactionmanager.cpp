#include "test_interactionmanager.h"

#include "applicationcontext.h"
#include "applicationmanager.h"
#include "collection/collectioncontext.h"
#include "eventmanager.h"
#include "idatabasemanager.h"
#include "interactionmanager.h"
#include "itemwidget.h"
#include "mainwindow.h"
#include "mainwindowfixture.h"
#include "metadataprovider.h"
#include "metadataproviderregistry.h"
#include "mocks/mockedmainwindowfixture.h"
#include "navigationmanager.h"
#include "scrollmanager.h"
#include "selectionmanager.h"
#include "sessionmanager.h"
#include "settingsmanager.h"

#include <memory>
#include <QAction>
#include <QApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace {
InteractionManager *interaction(KartendTest::MockedMainWindowFixture &fixture) {
  return fixture.window()->getApplicationManager()->getInteractionManager();
}

// QMenu::exec runs a nested loop inside the mouse press. Always close the
// popup, even if the expected action is missing, and assert after the click.
void withContextMenu(ItemWidget *tile, const auto &inspectMenu) {
  QTimer inspect;
  QDeadlineTimer deadline(5000);
  QObject::connect(&inspect, &QTimer::timeout, &inspect, [&] {
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    if (!menu) {
      // Unwind exec even if the platform never reports an active popup.
      if (deadline.hasExpired()) {
        if (auto *modal = QApplication::activeModalWidget()) modal->close();
        for (auto *widget : QApplication::topLevelWidgets()) {
          if (qobject_cast<QMenu *>(widget)) widget->close();
        }
      }
      return;
    }
    inspect.stop();
    inspectMenu(menu);
    menu->close();
  });
  inspect.start(10);
  // Open can delete the tile during the press. In that case deliver the
  // release to the surviving window instead of dereferencing a stale tile.
  QPointer<ItemWidget> target(tile);
  auto *window = tile->window();
  QTest::mousePress(tile, Qt::RightButton);
  QTest::mouseRelease(target ? target.data() : window, Qt::RightButton);
}
} // namespace

void TestInteractionManager::testSubManagersAreWired() {
  // The construction contract: ApplicationManager builds InteractionManager and
  // every sub-manager it coordinates. A null here means a wiring regression
  // that the rest of the input stack would crash on at first interaction.
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);
  QVERIFY(im->animationManager());
  QVERIFY(im->selectionManager());
  QVERIFY(im->keyboardManager());
  QVERIFY(im->mouseManager());
  QVERIFY(im->viewportManager());
  QVERIFY(im->eventManager());
  QVERIFY(im->searchManager());
  QVERIFY(im->launchManager());
}

void TestInteractionManager::testClearSelectionYieldsNoSelection() {
  // No selection invariant: after clearSelection() the index is -1 and the
  // selected file path is empty. The whole input stack treats index == -1 as
  // "nothing selected", so this contract is load-bearing.
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);

  im->clearSelection();
  QCOMPARE(im->currentSelectedIndex(), -1);
  QVERIFY(im->selectedFilePath().isEmpty());
}

void TestInteractionManager::testClearSelectionAndFocusYieldsNoSelection() {
  // clearSelectionAndFocus() is the IInteraction override the navigation /
  // overlay code calls when leaving a view; it must land in the same
  // no-selection state as clearSelection().
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);

  im->clearSelectionAndFocus();
  QCOMPARE(im->currentSelectedIndex(), -1);
}

void TestInteractionManager::testIsWheelScrollingInitiallyFalse() {
  // A freshly-built manager isn't mid wheel-scroll; the attract / idle paths
  // gate on this, so a stuck-true would suppress them forever.
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);
  QVERIFY(!im->isWheelScrolling());
}

void TestInteractionManager::testStopRepeatResetsTransientInputState() {
  // stopRepeat is the single funnel every input surface (key release, mouse
  // release, focus loss) uses to end continuous navigation. It must clear
  // the transient hold/click flags, or the next interaction starts in a
  // phantom "still holding" state (stuck fast-scroll, swallowed first click).
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);

  im->state().scroll().keyContinuous = true;
  im->state().scroll().horizHoldActive = true;
  im->state().click().armFirstClickDelay = true;
  im->state().click().pendingInitialCenter = true;

  im->stopRepeat();

  QVERIFY(!im->state().scroll().keyContinuous);
  QVERIFY(!im->state().scroll().horizHoldActive);
  QVERIFY(!im->state().click().armFirstClickDelay);
  QVERIFY(!im->state().click().pendingInitialCenter);
}

void TestInteractionManager::testStopRepeatFlushesPendingSuppressedSelection() {
  // During a hold-scroll row change the selection commit is deferred
  // (selectionSuppressed + pendingSelectionIndex). Releasing the hold routes
  // through stopRepeat, which must consume the pending pair — leaving it
  // armed would re-apply a stale selection on the next unrelated update.
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);

  im->state().click().selectionSuppressed = true;
  im->state().click().pendingSelectionIndex = 3;

  im->stopRepeat();

  QVERIFY(!im->state().click().selectionSuppressed);
  QCOMPARE(im->state().click().pendingSelectionIndex, -1);
}

void TestInteractionManager::testTeardownDiscardsPendingSelection() {
  auto fixture = std::make_unique<KartendTest::MockedMainWindowFixture>();
  auto *im = interaction(*fixture);
  auto *scroll = fixture->window()->getApplicationManager()->getScrollManager();
  QVERIFY(im && im->selectionManager() && scroll);
  CollectionContext context;
  context.filePaths = {QStringLiteral("/items/Alpha.bin"), QStringLiteral("/items/Beta.bin")};
  scroll->setupVirtualScrolling(context.filePaths.size(), context);
  QCOMPARE(scroll->getTotalItems(), 2);

  // A real release must still publish a pending selection.
  QSignalSpy changed(im, &InteractionManager::selectionChanged);
  QSignalSpy cleared(im->selectionManager(), &SelectionManager::selectionCleared);
  QVERIFY(changed.isValid() && cleared.isValid());
  im->state().beginSelectionSuppression(0);
  im->stopRepeat();
  QCOMPARE(im->currentSelectedIndex(), 0);
  QCOMPARE(changed.size(), 1);
  changed.clear();
  cleared.clear();

  // Destruction with another valid row pending must not call the window's
  // selection handlers after its controllers have been destroyed.
  im->state().beginSelectionSuppression(1);
  fixture.reset();
  QVERIFY(changed.isEmpty());
  QVERIFY(cleared.isEmpty());
}

void TestInteractionManager::testNewRowClickDoesNotLeaveSelectionSuppressionArmed() {
  // Kartend-s88dl. A click onto a different row arms the same deferred-commit
  // pair the hold-scroll above uses, but a single click has no gesture end to
  // drain it — so it used to stay armed for the rest of the session. Every
  // later `isSelectionSuppressed() ? pendingSelectionIndex() : live`
  // substitution then re-pushed that FIXED clicked index:
  // ViewportManager::onVScrollAnimationFinished fires at the end of every wheel
  // glide, so each notch dragged the selection rectangle and the viewport back
  // to the clicked row while the user was still scrolling.
  CollectionConfig seed;
  KartendTest::MockedMainWindowFixture fixture({seed});
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);
  SelectionManager *sm = im->selectionManager();
  QVERIFY(sm);

  sm->handleWidgetSelectionByIndex(0, QPoint(), nullptr);

  // Guards the assertions below against vacuity: rowChangeFirstClickIndex is
  // stamped at the tail of handleNewRowClickSelection, so this failing means
  // the click never took the new-row path and the suppression checks would
  // pass for the wrong reason.
  QCOMPARE(im->state().click().rowChangeFirstClickIndex, 0);
  QVERIFY(!im->state().click().selectionSuppressed);
  QCOMPARE(im->state().click().pendingSelectionIndex, -1);
}

void TestInteractionManager::testArtworkPreviewLaunchRequestClearsExpandState() {
  // The overlay-activation slot must always tear down the expand-mode state,
  // even when it cannot resolve a path to launch (empty view here) — a
  // lingering expandedItemIndex would make the NEXT activation on that index
  // read as second-stage and launch instead of expanding.
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);

  im->state().setExpandedItemIndex(5);
  im->onArtworkPreviewLaunchRequested(QString());

  QCOMPARE(im->state().expandedItemIndex(), -1);
  // Nothing was launched or selected as a side effect.
  QCOMPARE(im->currentSelectedIndex(), -1);
}

void TestInteractionManager::testSelectionChangeNotificationResetsExpandState() {
  // Wiring contract: SelectionManager::selectionChanged → expand state reset,
  // so moving the selection between the two activations of expand-mode makes
  // the next activation a fresh first-stage expand (never a surprise launch
  // of the newly-selected item).
  KartendTest::MockedMainWindowFixture fixture;
  InteractionManager *im = interaction(fixture);
  QVERIFY(im);

  im->state().setExpandedItemIndex(7);
  im->selectionManager()->notifySelectionChanged();

  QCOMPARE(im->state().expandedItemIndex(), -1);
}

void TestInteractionManager::testJumpToEdgePublishesSelectionNotJustTheRing() {
  // Committing a selection is three steps, not two: move the index, draw the
  // ring, and PUBLISH it — updateFilePathForSelection, the only place that
  // resolves the selection's file path and decides between item metadata and a
  // subcollection summary for the details pane.
  //
  // Home/End ran the first two and skipped the third. SelectionManager::
  // setSelectedIndex is a bare field write, so this handler hand-rolls the ring
  // and the counter itself; it simply never grew the publish. The ring moved,
  // the toolbar counter agreed an item was selected, and the pane went on
  // describing whatever was there before (Kartend-bioqp).
  //
  // selectedFilePath() is the precise witness: nothing but the publish step
  // sets it, so an empty path after a completed jump IS the missing step.
  KartendTest::MockedMainWindowFixture fixture;
  auto *appManager = fixture.window()->getApplicationManager();
  ScrollManager *sm = appManager->getScrollManager();
  InteractionManager *im = interaction(fixture);
  QVERIFY(sm);
  QVERIFY(im);

  // Three preloaded media items, no subcollections — same seeding pattern as
  // the ScrollManager suite.
  CollectionContext context;
  context.filePaths =
      QStringList{QStringLiteral("/items/Alpha.bin"), QStringLiteral("/items/Beta.bin"),
                  QStringLiteral("/items/Gamma.bin")};
  context.fileNames.insert(context.filePaths.at(0), QStringLiteral("Alpha"));
  context.fileNames.insert(context.filePaths.at(1), QStringLiteral("Beta"));
  context.fileNames.insert(context.filePaths.at(2), QStringLiteral("Gamma"));
  sm->setupVirtualScrolling(context.filePaths.size(), context);
  QCOMPARE(sm->getTotalItems(), 3);

  // The reported entry point: a fresh visit with nothing selected, Home as the
  // very first action.
  im->clearSelection();
  QCOMPARE(im->currentSelectedIndex(), -1);
  QVERIFY(im->selectedFilePath().isEmpty());

  // handleJumpToEdge is a private slot — reach it the way the KeyboardManager
  // connection does rather than widening the header for a test.
  QVERIFY(
      QMetaObject::invokeMethod(im, "handleJumpToEdge", Qt::DirectConnection, Q_ARG(bool, false)));

  QCOMPARE(im->currentSelectedIndex(), 0);
  QCOMPARE(im->selectedFilePath(), context.filePaths.at(0));

  // End must publish too — the same handler, the opposite edge.
  QVERIFY(
      QMetaObject::invokeMethod(im, "handleJumpToEdge", Qt::DirectConnection, Q_ARG(bool, true)));
  QCOMPARE(im->currentSelectedIndex(), 2);
  QCOMPARE(im->selectedFilePath(), context.filePaths.at(2));
}

void TestInteractionManager::testHomeResultMenu_data() {
  QTest::addColumn<int>("resultIndex");
  QTest::addColumn<bool>("missingOwner");
  QTest::newRow("game") << 0 << false;
  QTest::newRow("video") << 1 << false;
  QTest::newRow("missing-owner") << 1 << true;
}

void TestInteractionManager::testHomeResultMenu() {
  QFETCH(int, resultIndex);
  QFETCH(bool, missingOwner);
  QTemporaryDir gamesDir;
  QTemporaryDir videosDir;
  QVERIFY(gamesDir.isValid() && videosDir.isValid());
  const QStringList results{gamesDir.filePath(QStringLiteral("Orbit Alpha.rom")),
                            videosDir.filePath(QStringLiteral("Orbit Beta.mp4"))};
  for (const auto &path : results) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("media"), 5);
  }

  CollectionConfig games;
  games.name = QStringLiteral("Games");
  games.type = QStringLiteral("games");
  games.mediaDirectory = gamesDir.path();
  games.extensions = {QStringLiteral("rom")};
  // Use directory signatures to avoid repeat scans on subsecond mtimes.
  games.folderBrowsing.includeContentSubfolders = true;
  CollectionConfig videos = games;
  videos.name = QStringLiteral("Videos");
  videos.type = QStringLiteral("video");
  videos.mediaDirectory = videosDir.path();
  videos.extensions = {QStringLiteral("mp4")};
  KartendTest::MainWindowFixture fixture([&] {
    ApplicationContext ctx;
    SettingsManager settings(&ctx);
    if (settings.saveCollections({games, videos}).isError()) {
      qFatal("Failed to seed Home search collections");
    }
  });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *db = app->getDatabaseManager();
  auto *nav = app->getNavigationManager();
  auto *scroll = app->getScrollManager();
  auto *im = app->getInteractionManager();
  auto *bar = win->findChild<QLineEdit *>(QStringLiteral("searchBar"));
  QVERIFY(db && nav && scroll && im && bar);

  // A filtered query only searches previously scanned items.
  win->show();
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{results.at(0)}, 30000);
  QVERIFY(nav->showCollectionItems(1));
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{results.at(1)}, 30000);
  nav->loadRootView();
  bar->setText(QStringLiteral("Orbit"));
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), results, 10000);
  const QString path = results.at(resultIndex);
  QCOMPARE(db->getCollectionIndexForFile(path), resultIndex);
  if (missingOwner) {
    // A full load replaces the DB's owner map. Home ignores that collection's
    // itemsLoaded delivery, leaving the video result on screen without a mapping.
    CollectionContext context;
    context.currentIndex = 0;
    context.config = games;
    QSignalSpy loaded(db, &IDatabaseManager::itemsLoaded);
    db->loadItems(context, win->collections());
    QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), 10000);
    QCOMPARE(loaded.first().first().toStringList(), QStringList{results.at(0)});
  }
  const auto ready = [&] {
    auto *tile = scroll->getActiveWidgets().value(resultIndex);
    return tile && tile->isVisible() && tile->getFilePath() == path &&
           !im->selectionManager()->isRestoringSelection();
  };
  QTRY_VERIFY_WITH_TIMEOUT(ready(), 10000);
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QCOMPARE(db->getCollectionIndexForFile(path), missingOwner ? -1 : resultIndex);

  qRegisterMetaType<ItemWidget *>();
  QSignalSpy requested(im->eventManager(), &EventManager::contextMenuRequested);
  bool inspected = false;
  bool launchEnabled = false;
  QStringList entries;
  QStringList lookups;
  auto *tile = scroll->getActiveWidgets().value(resultIndex);
  withContextMenu(tile, [&](QMenu *menu) {
    for (auto *action : menu->actions()) {
      entries.append(action->text());
      if (action->text() == QStringLiteral("Launch")) {
        launchEnabled = action->isEnabled();
      }
      if (action->text() == QStringLiteral("Look up online") && action->menu()) {
        for (auto *provider : action->menu()->actions()) {
          lookups.append(provider->text());
        }
      }
    }
    inspected = true;
  });
  QVERIFY(inspected);
  QCOMPARE(requested.size(), 1);
  QCOMPARE(requested.first().at(0).value<ItemWidget *>(), tile);
  QCOMPARE(requested.first().at(1).toInt(), resultIndex);
  QVERIFY(launchEnabled);
  QVERIFY(entries.contains(QStringLiteral("Set manual file...")));
  QCOMPARE(entries.contains(QStringLiteral("Look up online")), !missingOwner);
  QCOMPARE(entries.contains(QStringLiteral("Scraper…")), !missingOwner);
  QCOMPARE(entries.contains(QStringLiteral("Scrape collection info && artwork…")), !missingOwner);
  if (!missingOwner) {
    const auto providers = MetadataProviderRegistry::builtIn();
    const auto webSearchNames = [&](const QString &type) {
      QStringList names;
      for (auto *provider : MetadataProviderRegistry::forCategory(providers, type)) {
        if (provider->capabilities().testFlag(MetadataProvider::Capability::WebSearch)) {
          names.append(provider->displayName());
        }
      }
      return names;
    };
    QVERIFY(webSearchNames(games.type) != webSearchNames(videos.type));
    const auto expected = webSearchNames(win->collections().at(resultIndex).type);
    QVERIFY(!expected.isEmpty());
    QCOMPARE(lookups, expected);
  }
}

void TestInteractionManager::testFolderSelection_data() {
  QTest::addColumn<QStringList>("folders");
  QTest::addColumn<int>("targetIndex");
  const QStringList folders{QStringLiteral("Orbit Extras"), QStringLiteral("Orbit")};
  QTest::newRow("two-folders") << folders << 1;
  QTest::newRow("single-folder") << QStringList{folders.first()} << 0;
  QTest::newRow("past-end") << folders << static_cast<int>(folders.size());
  QTest::newRow("negative") << folders << -1;
}

void TestInteractionManager::testFolderSelection() {
  QFETCH(QStringList, folders);
  QFETCH(int, targetIndex);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QDir root(media.path());
  for (const auto &folder : folders) {
    QVERIFY(root.mkdir(folder));
    QFile clip(QDir(root.filePath(folder)).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(clip.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(clip.write("clip"), 4);
  }

  CollectionConfig collection;
  collection.name = QStringLiteral("Videos");
  collection.type = QStringLiteral("video");
  collection.mediaDirectory = media.path();
  collection.extensions = {QStringLiteral("mp4")};
  collection.folderBrowsing.includeContentSubfolders = true;
  collection.folderBrowsing.showAllSubfolderItems = false;
  KartendTest::MainWindowFixture fixture([&] {
    ApplicationContext ctx;
    SettingsManager settings(&ctx);
    if (settings.saveCollections({collection}).isError()) {
      qFatal("Failed to seed virtual folders");
    }
  });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *scroll = app->getScrollManager();
  auto *im = app->getInteractionManager();
  QVERIFY(scroll && im && im->selectionManager());
  win->show();
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getVirtualFolderCount(), folders.size(), 30000);
  const auto ready = [&] {
    for (int i = 0; i < folders.size(); ++i) {
      auto *tile = scroll->getActiveWidgets().value(i);
      if (!tile || !tile->isVisible()) return false;
    }
    return !im->isRestoringSelection();
  };
  QTRY_VERIFY_WITH_TIMEOUT(ready(), 10000);
  QCOMPARE(scroll->getTotalItems(), folders.size());
  QCOMPARE(scroll->getSubcollectionCount(), 0);
  QVERIFY(scroll->getFilePaths().isEmpty());
  QCOMPARE(win->m_currentCollectionIndex, 0);
  QVERIFY(!win->collections().isEmpty());
  QCOMPARE(win->collections().first().name, collection.name);
  QVERIFY(win->collections().first().folderBrowsing.currentSubfolder.isEmpty());

  // Keep delayed startup restores from changing the selection inside menu.exec().
  im->cancelPendingSelectionRestore();
  im->clearSelection();
  QCOMPARE(im->currentSelectedIndex(), -1);
  if (folders.size() > 1) {
    // Seed the previous selection through the normal click path, independently
    // of the InteractionManager bounds check used by the context menu.
    im->selectionManager()->selectItemByIndex(0, true);
    QCOMPARE(im->currentSelectedIndex(), 0);
  }
  if (targetIndex < 0 || targetIndex >= folders.size()) {
    QSignalSpy changes(im, &InteractionManager::selectionChanged);
    QVERIFY(changes.isValid());
    im->selectItemByIndex(targetIndex, true);
    QCOMPARE(im->currentSelectedIndex(), 0);
    QVERIFY(changes.isEmpty());
    return;
  }

  auto *tile = scroll->getActiveWidgets().value(targetIndex);
  QVERIFY(tile && tile->isVirtualFolder());
  const QString expected = tile->virtualFolderPath();
  QVERIFY(folders.contains(expected));
  if (targetIndex == 1) {
    auto *first = scroll->getActiveWidgets().value(0);
    QVERIFY(first && first->isVirtualFolder());
    QVERIFY(folders.contains(first->virtualFolderPath()));
    QVERIFY(expected != first->virtualFolderPath());
  }

  bool triggered = false;
  int selectedAtOpen = -1;
  withContextMenu(tile, [&](QMenu *menu) {
    selectedAtOpen = im->currentSelectedIndex();
    for (auto *action : menu->actions()) {
      if (action->text() == InteractionManager::tr("Open") && action->isEnabled() &&
          action->isVisible() && !action->menu()) {
        action->trigger();
        triggered = true;
        break;
      }
    }
  });
  QVERIFY(triggered);
  QCOMPARE(win->collections().first().folderBrowsing.currentSubfolder, expected);
  QCOMPARE(selectedAtOpen, targetIndex);
}

void TestInteractionManager::testClearedClick_data() {
  QTest::addColumn<int>("replacementCount");
  QTest::addColumn<bool>("releaseAfterClear");
  QTest::newRow("single-item") << 1 << false;
  QTest::newRow("empty") << 0 << false;
  QTest::newRow("different-items-at-same-indices") << 4 << false;
  QTest::newRow("pending-release") << 4 << true;
  QTest::newRow("uninterrupted") << -1 << false;
}

void TestInteractionManager::testClearedClick() {
  QFETCH(int, replacementCount);
  QFETCH(bool, releaseAfterClear);
  QTemporaryDir sourceDir;
  QTemporaryDir otherDir;
  QVERIFY(sourceDir.isValid() && otherDir.isValid());
  QStringList paths;
  CollectionContext replacement;
  replacement.currentIndex = 1;
  for (int i = 0; i < 4; ++i) {
    paths.append(sourceDir.filePath(QStringLiteral("Game %1.rom").arg(i)));
    if (i < replacementCount) {
      const QString name = QStringLiteral("Other %1").arg(i);
      const QString path = otherDir.filePath(name + QStringLiteral(".rom"));
      replacement.filePaths.append(path);
      replacement.fileNames.insert(path, name);
    }
  }
  for (const auto &path : paths + replacement.filePaths) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("game"), 4);
  }

  CollectionConfig source;
  source.name = QStringLiteral("Games");
  source.type = QStringLiteral("games");
  source.mediaDirectory = sourceDir.path();
  source.extensions = {QStringLiteral("rom")};
  source.folderBrowsing.includeContentSubfolders = true;
  source.gridLayout.gridWidth = 4;
  source.gridLayout.itemWidth = 100;
  replacement.config = source;
  replacement.config.name = QStringLiteral("Other");
  replacement.config.mediaDirectory = otherDir.path();
  KartendTest::MainWindowFixture fixture([&] {
    ApplicationContext ctx;
    SettingsManager settings(&ctx);
    if (settings.saveCollections({source, replacement.config}).isError()) {
      qFatal("Failed to seed click selection collections");
    }
  });
  auto *win = fixture.window();
  auto *app = win->getApplicationManager();
  auto *scroll = app->getScrollManager();
  auto *im = app->getInteractionManager();
  auto *settings = app->getSettingsManager();
  auto *session = app->getSessionManager();
  QVERIFY(scroll && im && im->eventManager() && settings && session);
  win->resize(1200, 800);
  win->show();
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), paths, 30000);
  const auto ready = [&] {
    for (int i = 0; i < paths.size(); ++i) {
      auto *tile = scroll->getActiveWidgets().value(i);
      if (!tile || !tile->isVisible() || tile->getFilePath() != paths.at(i)) return false;
    }
    return !im->isRestoringSelection();
  };
  QTRY_VERIFY_WITH_TIMEOUT(ready(), 10000);
  im->cancelPendingSelectionRestore();
  QCOMPARE(win->m_currentCollectionIndex, 0);
  QCOMPARE(scroll->getTotalItems(), 4);
  QCOMPARE(scroll->getCurrentGridWidth(), 4);

  im->selectItemByIndex(0, true);
  QCOMPARE(im->currentSelectedIndex(), 0);
  QCOMPARE(im->selectedFilePath(), paths.at(0));
  QCOMPARE(settings->getLastSelectedItem(0), 0);
  QCOMPARE(session->getLastSelectedIndex(source.name), 0);
  QSignalSpy changes(im, &InteractionManager::selectionChanged);
  QVERIFY(changes.isValid());
  auto *target = scroll->getActiveWidgets().value(3);
  QVERIFY(target);
  emit im->eventManager()->widgetClicked(target, 3, target->rect().center(), nullptr);
  QVERIFY(im->state().horizAnimActive());
  QCOMPARE(im->currentSelectedIndex(), 0);
  QVERIFY(changes.isEmpty());

  if (replacementCount < 0) {
    QTRY_COMPARE_WITH_TIMEOUT(im->currentSelectedIndex(), 3, 3000);
    QVERIFY(!im->state().horizAnimActive());
    QCOMPARE(im->selectedFilePath(), paths.at(3));
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes.first().first().toInt(), 3);
    QCOMPARE(settings->getLastSelectedItem(0), 3);
    QCOMPARE(session->getLastSelectedIndex(source.name), 3);
    return;
  }

  // Replace the view before the first hop. Installing preloaded data directly
  // avoids scheduling navigation's own selection restore for the new view.
  if (releaseAfterClear) {
    // A held direction can also leave an index to commit on release.
    im->state().beginSelectionSuppression(0);
  }
  im->clearSelectionAndFocus();
  QVERIFY(!im->state().horizAnimActive());
  win->m_currentCollectionIndex = replacement.currentIndex;
  scroll->setupVirtualScrolling(replacementCount, replacement);
  QCOMPARE(scroll->getTotalItems(), replacementCount);
  QCOMPARE(scroll->getFilePaths(), replacement.filePaths);
  QCOMPARE(im->currentSelectedIndex(), -1);
  if (releaseAfterClear) {
    im->stopRepeat();
    QCOMPARE(im->currentSelectedIndex(), -1);
  }

  QTest::qWait(200); // Process events well past all three hops at 12, 24 and 36 ms.
  QCOMPARE(scroll->getTotalItems(), replacementCount);
  QCOMPARE(im->currentSelectedIndex(), -1);
  QVERIFY(im->selectedFilePath().isEmpty());
  QVERIFY(!im->state().horizAnimActive());
  QVERIFY(changes.isEmpty());
  QCOMPARE(settings->getLastSelectedItem(0), 0);
  QCOMPARE(session->getLastSelectedIndex(source.name), 0);
  QCOMPARE(settings->getLastSelectedItem(1), -1);
  QCOMPARE(session->getLastSelectedIndex(replacement.config.name), -1);
}
