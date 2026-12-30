#include "test_collectiontreepanel.h"

#include "applicationcontext.h"
#include "applicationmanager.h"
#include "artworkpreviewoverlay.h"
#include "collection/collectionconfig.h"
#include "collectiontreecontroller.h"
#include "detailspane.h"
#include "detailspanemanager.h"
#include "interactionmanager.h"
#include "keyboardmanager.h"
#include "mainwindow.h"
#include "mainwindowfixture.h"
#include "mocks/mockedmainwindowfixture.h"
#include "navigationmanager.h"
#include "overlayscrollbars.h"
#include "settingsdialog.h"
#include "settingskeys.h"
#include "settingsmanager.h"
#include "settingsutils.h"
#include "uiconstants/gamepad.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>

void TestCollectionTreePanel::hiddenTree_leavesNoIndicatorBehind() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  KartendTest::MockedMainWindowFixture fixture({shell, child});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  auto *controller = win->findChild<CollectionTreeController *>();
  QVERIFY(controller);
  QWidget *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  QVERIFY(panel);
  if (!panel->isVisible()) {
    controller->toggleVisible();
  }
  QVERIFY(panel->isVisible());

  controller->toggleVisible();
  QVERIFY(!panel->isVisible());
  QVERIFY2(!win->findChild<QWidget *>(QStringLiteral("collectionTreeFoldMarker")),
           "a hidden tree must leave nothing on screen");
}

void TestCollectionTreePanel::showCollectionTree_tracksStartupTogglesAndCollectionSwitches() {
  QTemporaryDir shownDir;
  QTemporaryDir hiddenDir;
  for (const auto *dir : {&shownDir, &hiddenDir}) {
    QVERIFY(dir->isValid());
    QFile media(QDir(dir->path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  CollectionConfig shown;
  shown.name = QStringLiteral("With tree");
  shown.type = QStringLiteral("video");
  shown.mediaDirectory = shownDir.path();
  shown.extensions = QStringList{QStringLiteral("mp4")};
  shown.collectionTree.treeVisible = true;
  CollectionConfig hidden = shown;
  hidden.name = QStringLiteral("Without tree");
  hidden.mediaDirectory = hiddenDir.path();
  hidden.collectionTree.treeVisible = false;
  hidden.collectionTree.treePosition = DetailsPanePosition::Right;
  hidden.collectionTree.treeJustification = SidebarJustification::BelowToolbar;

  KartendTest::MainWindowFixture fixture([&]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    GeneralSettings settings;
    settings.startup.firstRunComplete = true;
    settings.startup.startupCollection = shown.name;
    if (seedSettings.saveGeneralSettings(settings).isError() ||
        seedSettings.saveCollections({shown, hidden}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  auto *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  auto *action = win->findChild<QAction *>(QStringLiteral("actionShowCollectionTree"));
  auto *nav = win->getApplicationManager()->getNavigationManager();
  QVERIFY(panel);
  QVERIFY(action);
  QVERIFY(nav);

  // The root panel is already enabled before the window's first show.
  // Restoring the visible collection won't produce a visibility transition.
  QVERIFY(!panel->isHidden());
  QVERIFY(action->isChecked());
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex >= 0, 10000);
  const int shownIndex = win->m_currentCollectionIndex;
  QCOMPARE(win->m_collections.at(shownIndex).name, shown.name);
  QVERIFY(panel->isVisible());
  QVERIFY(action->isChecked());

  win->activateWindow();
  QTRY_VERIFY(win->isActiveWindow());
  QTest::keyClick(win, Qt::Key_F6);
  QVERIFY(!panel->isVisible());
  QVERIFY(!action->isChecked());
  action->trigger();
  QVERIFY(panel->isVisible());
  QVERIFY(action->isChecked());

  int hiddenIndex = -1;
  for (int i = 0; i < win->m_collections.size(); ++i) {
    if (win->m_collections.at(i).name == hidden.name) {
      hiddenIndex = i;
      break;
    }
  }
  QVERIFY(hiddenIndex >= 0);
  QVERIFY(nav->showCollectionItems(hiddenIndex));
  QTRY_COMPARE(win->m_currentCollectionIndex, hiddenIndex);
  QVERIFY(!panel->isVisible());
  QVERIFY(!action->isChecked());
  QVERIFY(nav->showCollectionItems(shownIndex));
  QTRY_COMPARE(win->m_currentCollectionIndex, shownIndex);
  QVERIFY(panel->isVisible());
  QVERIFY(action->isChecked());
}

void TestCollectionTreePanel::tree_opensFullyExpanded_onFreshSession() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, child});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  bool sawParentRow = false;
  for (QTreeWidgetItemIterator it(tree); *it; ++it) {
    if ((*it)->childCount() == 0) {
      continue;
    }
    sawParentRow = true;
    QVERIFY2(
        (*it)->isExpanded(),
        qPrintable(
            QStringLiteral("row '%1' must open expanded on a fresh session").arg((*it)->text(0))));
  }
  QVERIFY2(sawParentRow, "seeded parent/child must produce at least one branch row");
}

void TestCollectionTreePanel::icons_onIndentedRows_renderCenteredAtConfiguredSize() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  const QString iconPath = artDir.path() + QStringLiteral("/wide.png");
  {
    QImage art(240, 24, QImage::Format_ARGB32);
    art.fill(QColor(255, 0, 0));
    QVERIFY(art.save(iconPath));
  }
  const QString squarePath = artDir.path() + QStringLiteral("/square.png");
  {
    QImage art(24, 24, QImage::Format_ARGB32);
    art.fill(QColor(0, 0, 255));
    QVERIFY(art.save(squarePath));
  }

  // Depth-3 probe at MINIMUM panel width — the exact conditions of the
  // field report (2026-08-17): the deeper the row and the narrower the
  // panel, the further Qt's decoration-rect centring used to push the
  // icon past the edge. Normal style everywhere: the tinted DEFAULT would
  // recolour the probe and the red-pixel scan below would find nothing.
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  shell.collectionTree.treeIconStyle = TreeIconStyle::Normal;
  // Kartend-j1mtg: centring is the ICON-ONLY contract. The default is now
  // IconAndText, which left-aligns a small icon and puts the name beside it —
  // so this test has to say which mode it is asserting rather than inherit it.
  shell.collectionTree.treeIconDisplay = TreeIconDisplay::IconOnly;
  shell.collectionTree.treeWidth = CollectionTreeSettings::kMinWidth;
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  child.collectionIcon = squarePath; // square: must NOT inherit boost height
  child.collectionTree.treeIconStyle = TreeIconStyle::Normal;
  child.collectionTree.treeIconDisplay = TreeIconDisplay::IconOnly;
  child.collectionTree.treeWidth = CollectionTreeSettings::kMinWidth;
  CollectionConfig grand;
  grand.name = QStringLiteral("Grand");
  grand.parentCollectionIndex = 1;
  grand.collectionIcon = iconPath; // depth-3 row carries the probe icon
  grand.collectionTree.treeIconStyle = TreeIconStyle::Normal;
  grand.collectionTree.treeIconDisplay = TreeIconDisplay::IconOnly;
  grand.collectionTree.treeWidth = CollectionTreeSettings::kMinWidth;
  KartendTest::MockedMainWindowFixture fixture({shell, child, grand});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  auto *controller = win->findChild<CollectionTreeController *>();
  QVERIFY(controller);
  // Activate Shell so its collectionTree state (min width, Normal) applies.
  controller->onCollectionSwitched(0);

  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  QVERIFY(tree->viewport());
  // Let deferred icon rebakes (viewport-resize singleShots) settle.
  QTest::qWait(80);

  const QPixmap grabbed = tree->viewport()->grab();
  const QImage frame = grabbed.toImage();
  QVERIFY(!frame.isNull());
  // Debug aid: KARTEND_TEST_DUMP_DIR=<dir> saves the grabbed frame so a
  // human can eyeball exactly what the assertions measured.
  if (const QByteArray dumpDir = qgetenv("KARTEND_TEST_DUMP_DIR"); !dumpDir.isEmpty()) {
    frame.save(QString::fromLocal8Bit(dumpDir) + QStringLiteral("/treepanel-dpr") +
               QString::number(grabbed.devicePixelRatio()) + QStringLiteral(".png"));
  }
  // The grab is PHYSICAL pixels; every widget metric below is logical.
  // Convert once and measure everything in physical, or a 2x display
  // "fails" this test on pure unit mixing (which happened — 2026-08-17).
  const qreal dpr = grabbed.devicePixelRatio() > 0 ? grabbed.devicePixelRatio() : 1.0;
  int left = frame.width();
  int right = -1;
  for (int y = 0; y < frame.height(); ++y) {
    for (int x = 0; x < frame.width(); ++x) {
      const QColor c = frame.pixelColor(x, y);
      if (c.red() > 180 && c.green() < 90 && c.blue() < 90) {
        left = qMin(left, x);
        right = qMax(right, x);
      }
    }
  }
  QVERIFY2(right >= 0, "probe icon must be rendered somewhere in the viewport");

  // NOT asserted any more: that the icon fits inside the viewport.
  //
  // It used to be, and the guarantee came from a width clamp that shrank any
  // logo too wide for the panel. That clamp was also what made the rendered
  // size track the panel width, reported twice (2026-08-18, and 2026-08-20:
  // "expanding nav pane also increases icon size ... the icon size should
  // remain fixed"). The two cannot both hold for a logo wider than the panel:
  // either it shrinks (size follows width) or it overflows (size is fixed).
  // The maintainer chose fixed, so a wide logo in a narrow panel now clips at
  // the edges — deliberately, and adjustable with the width and icon-size
  // settings.

  // LEAF rows centre on the PANEL itself (user direction 2026-08-17), not
  // the indent span. All PHYSICAL pixels; tolerance covers the style's
  // decoration pad slop and scales with dpr.
  const int spanCenter = frame.width() / 2;
  const int iconCenter = (left + right) / 2;
  QVERIFY2(qAbs(iconCenter - spanCenter) <= qRound(8 * dpr),
           qPrintable(QStringLiteral("leaf icon centre %1 vs panel centre %2 (viewport %3, "
                                     "dpr %4)")
                          .arg(iconCenter)
                          .arg(spanCenter)
                          .arg(frame.width())
                          .arg(dpr)));

  // Row DENSITY, twice revised on 2026-08-20 and worth reading as a whole.
  //
  // Originally (field report 2026-08-17: every row ballooned to the boost
  // headroom) a square icon's row had to hug the BASE icon height. Then
  // compact marks were lifted toward the visual weight of wide wordmarks
  // ("wide ones are easy to see, but others aren't"), which raised their
  // rows. Then row heights were NORMALISED across logo-bearing rows
  // ("category height should be normalized"), which by definition puts every
  // such row at the tallest icon present.
  //
  // So the original per-row density rule is genuinely superseded: rows are
  // meant to be even now, not individually tight. What survives is the part
  // that still protects the user — growth is BOUNDED. A row may not exceed
  // what the widest-logo boost can justify, so open-ended ballooning is
  // still caught. Logical units throughout (visualItemRect).
  // WHERE THE LOGO-BEARING ROW LIVES depends on the tree's shape, which
  // changed on 2026-08-22: the topmost row reads as a heading for the panel, so
  // its children are promoted to TOP-LEVEL items to align them with the
  // Playlists heading (Kartend-xzxaj). topLevelItem(0) is therefore the heading
  // and has no children, where it used to be a shell with the row under test
  // beneath it.
  //
  // Resolved rather than hard-coded to either shape: take a child of the first
  // row when there is one, otherwise the next top-level row. The assertion
  // below is about row HEIGHT for a logo-bearing row and does not care which
  // depth that row sits at, so this stays honest under either structure.
  QTreeWidgetItem *shellItem = tree->topLevelItem(0);
  QVERIFY(shellItem);
  QTreeWidgetItem *childItem =
      shellItem->childCount() >= 1 ? shellItem->child(0) : tree->topLevelItem(1);
  QVERIFY2(childItem, "expected a logo-bearing row below the heading row");
  const int baseIconSize = CollectionTreeSettings{}.treeIconSize;
  const int childRowH = tree->visualItemRect(childItem).height();
  // Tallest-boost height + the proportional row pad + slack. Rows carrying a
  // logo are NORMALISED to the tallest icon present, so a square-icon row is
  // expected to match a wordmark row — bounding it at the compact ceiling
  // would now fail by design. kThinHeightBoost (2.2) is private to the
  // controller; expressed as elevenths/fifths so the two cannot drift apart
  // without this failing.
  const int tallestCeiling = (baseIconSize * 11) / 5; // 2.2x
  QVERIFY2(childRowH <= tallestCeiling + qMax(16, (baseIconSize * 3) / 4) + 6,
           qPrintable(QStringLiteral("row is %1px tall for a %2px icon — taller than even the "
                                     "widest-logo boost ceiling allows")
                          .arg(childRowH)
                          .arg(baseIconSize)));
}

void TestCollectionTreePanel::iconAndText_drawsTheNameBesideTheIcon() {
  // Kartend-j1mtg. The DEFAULT mode. Before this existed, TreeIconDelegate did
  // opt.text.clear() on any row carrying artwork, so the name was set on the
  // item and then silently dropped — every 0.0.19 screenshot showed unlabelled
  // tiles. The icon is now drawn small and LEFT-ALIGNED with the label beside
  // it, which is what this pins: an icon centred on the panel means the
  // icon-only path ran and the label is gone again.
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  const QString iconPath = artDir.path() + QStringLiteral("/probe.png");
  {
    QImage art(24, 24, QImage::Format_ARGB32);
    art.fill(QColor(255, 0, 0));
    QVERIFY(art.save(iconPath));
  }
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  shell.collectionIcon = iconPath;
  shell.collectionTree.treeIconStyle = TreeIconStyle::Normal;
  shell.collectionTree.treeIconDisplay = TreeIconDisplay::IconAndText;
  KartendTest::MockedMainWindowFixture fixture({shell});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  auto *controller = win->findChild<CollectionTreeController *>();
  QVERIFY(controller);
  controller->onCollectionSwitched(0);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  QVERIFY(tree->viewport());
  QTest::qWait(80);

  const QImage frame = tree->viewport()->grab().toImage();
  QVERIFY(!frame.isNull());
  int left = frame.width();
  int right = -1;
  for (int y = 0; y < frame.height(); ++y) {
    for (int x = 0; x < frame.width(); ++x) {
      const QColor c = frame.pixelColor(x, y);
      if (c.red() > 180 && c.green() < 90 && c.blue() < 90) {
        left = qMin(left, x);
        right = qMax(right, x);
      }
    }
  }
  QVERIFY2(right >= 0, "the icon must still be drawn in icon-and-text mode");
  const int iconCenter = (left + right) / 2;
  QVERIFY2(iconCenter < frame.width() / 2,
           qPrintable(QStringLiteral("icon centre %1 should sit LEFT of the panel centre %2 — "
                                     "centred means the icon-only path ran and the name was "
                                     "dropped")
                          .arg(iconCenter)
                          .arg(frame.width() / 2)));
}

void TestCollectionTreePanel::systemIcon_drawsInNameOnlyModeAtTheConfiguredSize() {
  // A miniature RetroArch assets tree, so the test says the same thing on a
  // machine with no RetroArch installed — which is every CI runner.
  QTemporaryDir raDir;
  QVERIFY(raDir.isValid());
  const QString pngDir = raDir.path() + QStringLiteral("/assets/xmb/monochrome/png");
  QVERIFY(QDir().mkpath(pngDir));
  const QString system = QStringLiteral("Nintendo - Game Boy");
  // Deliberately NOT a flat fill. A single-colour mark is a silhouette by the
  // delegate's own test and gets recoloured to the label ink, which would
  // leave nothing to scan for — so the probe carries a second colour across
  // enough of its area to read as coloured art and pass through as-is.
  // That also exercises the "colour packs keep their colours" branch.
  {
    QImage art(24, 24, QImage::Format_ARGB32);
    art.fill(QColor(255, 0, 255));
    QPainter painter(&art);
    painter.fillRect(QRect(0, 0, 8, 8), QColor(90, 90, 90));
    painter.end();
    QVERIFY(art.save(pngDir + QLatin1Char('/') + system + QStringLiteral(".png")));
    // The -content sibling is what makes this count as a SYSTEM rather than a
    // menu glyph, so discovery needs it present even though the Controller
    // subject resolves the plain file.
    QVERIFY(art.save(pngDir + QLatin1Char('/') + system + QStringLiteral("-content.png")));
  }

  constexpr int kGlyphSize = 16;
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  // No collectionIcon, and the DEFAULT display mode — the two things that
  // would hide a glyph that had been folded into the row-artwork pipeline.
  QCOMPARE(shell.collectionTree.treeIconDisplay, TreeIconDisplay::TextOnly);
  QVERIFY(shell.collectionIcon.isEmpty());
  shell.systemIcon.enabled = true;
  shell.systemIcon.systemName = system;
  shell.systemIcon.subject = SystemIconSubject::Controller;
  shell.systemIcon.packOverride = QStringLiteral("monochrome");
  shell.systemIcon.iconSize = kGlyphSize;

  KartendTest::MockedMainWindowFixture fixture({shell});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  // The same override the core picker uses. Set BEFORE the bake — resolution
  // reads it once per refresh pass.
  win->generalSettings().launchers.retroarchConfigPath = raDir.path() + QStringLiteral("/assets");
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  auto *controller = win->findChild<CollectionTreeController *>();
  QVERIFY(controller);
  controller->onCollectionSwitched(0);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  QVERIFY(tree->viewport());
  QTest::qWait(80);

  const QPixmap grabbed = tree->viewport()->grab();
  const QImage frame = grabbed.toImage();
  QVERIFY(!frame.isNull());
  if (const QByteArray dumpDir = qgetenv("KARTEND_TEST_DUMP_DIR"); !dumpDir.isEmpty()) {
    frame.save(QString::fromLocal8Bit(dumpDir) + QStringLiteral("/treepanel-systemicon.png"));
  }
  int left = frame.width();
  int right = -1;
  int top = frame.height();
  int bottom = -1;
  for (int y = 0; y < frame.height(); ++y) {
    for (int x = 0; x < frame.width(); ++x) {
      const QColor c = frame.pixelColor(x, y);
      // Magenta, and two channels HIGH with one LOW — see the sibling test:
      // a blue probe collides with Qt's default selection highlight.
      if (c.red() > 200 && c.blue() > 200 && c.green() < 60) {
        left = qMin(left, x);
        right = qMax(right, x);
        top = qMin(top, y);
        bottom = qMax(bottom, y);
      }
    }
  }
  QVERIFY2(right >= 0,
           "the system glyph must be drawn in Name-only mode — it is a separate option set "
           "from the row artwork, not a mode of it");

  // The grab is in PHYSICAL pixels while iconSize is logical (the same unit
  // trap the icon test above documents), so convert before comparing.
  const qreal dpr = grabbed.devicePixelRatio() > 0 ? grabbed.devicePixelRatio() : 1.0;
  const int expected = qRound(kGlyphSize * dpr);
  const int drawnHeight = bottom - top + 1;
  // Tolerance covers the trim-then-scale rounding; the point is that the
  // configured size is honoured, not that it is exact to the pixel.
  QVERIFY2(qAbs(drawnHeight - expected) <= qMax(2, expected / 4),
           qPrintable(QStringLiteral("glyph height %1px should be about the configured %2px")
                          .arg(drawnHeight)
                          .arg(expected)));
  // Left of centre: it introduces the name rather than replacing it.
  QVERIFY2((left + right) / 2 < frame.width() / 2, "the glyph belongs to the LEFT of the name");
}

void TestCollectionTreePanel::systemIcon_settingsChangeRebakesTheRow() {
  // Two sets, two visibly different colours for the SAME system, so "did the
  // row rebake" is answerable by looking at the pixels rather than by
  // inspecting internals. Green stands in for the controller set, blue for
  // the console set.
  QTemporaryDir raDir;
  QVERIFY(raDir.isValid());
  const QString system = QStringLiteral("Nintendo - Game Boy");
  const auto writeSet = [&](const QString &pack, const QColor &fill) {
    const QString dir =
        raDir.path() + QStringLiteral("/assets/xmb/") + pack + QStringLiteral("/png");
    QVERIFY(QDir().mkpath(dir));
    QImage art(24, 24, QImage::Format_ARGB32);
    art.fill(fill);
    // Second colour across enough area to read as COLOURED art, so the
    // silhouette recolouring leaves it alone and the probe colour survives.
    QPainter painter(&art);
    painter.fillRect(QRect(0, 0, 8, 8), QColor(90, 90, 90));
    painter.end();
    QVERIFY(art.save(dir + QLatin1Char('/') + system + QStringLiteral(".png")));
    QVERIFY(art.save(dir + QLatin1Char('/') + system + QStringLiteral("-content.png")));
  };
  // MAGENTA and YELLOW, not green and blue. The probe has to be a colour no
  // widget chrome can produce, and blue is exactly what Qt's default palette
  // paints the selection highlight — so on a runner (default palette,
  // offscreen) the selected row's own pill counted as "the console set's
  // glyph" and the before-flip assertion saw 22 phantom pixels. It passed
  // locally only because the developer's colour scheme has no blue in it.
  writeSet(QStringLiteral("monochrome"), QColor(255, 0, 255)); // curated CONTROLLER set
  writeSet(QStringLiteral("systematic"), QColor(255, 255, 0)); // curated CONSOLE set

  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  shell.systemIcon.enabled = true;
  shell.systemIcon.systemName = system;
  shell.systemIcon.subject = SystemIconSubject::Controller;
  shell.systemIcon.iconSize = 16;

  KartendTest::MockedMainWindowFixture fixture({shell});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->generalSettings().launchers.retroarchConfigPath = raDir.path() + QStringLiteral("/assets");
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  auto *controller = win->findChild<CollectionTreeController *>();
  QVERIFY(controller);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  QVERIFY(tree->viewport());
  controller->onCollectionSwitched(0);
  QTest::qWait(80);

  // Both predicates require two channels HIGH and one LOW, which no palette
  // colour in play satisfies: window/base greys are high on all three,
  // text is low on all three, and the highlight is mid-green with a low red.
  const auto countPixels = [&tree](bool wantController) {
    const QImage frame = tree->viewport()->grab().toImage();
    int hits = 0;
    for (int y = 0; y < frame.height(); ++y) {
      for (int x = 0; x < frame.width(); ++x) {
        const QColor c = frame.pixelColor(x, y);
        const bool magenta = c.red() > 200 && c.blue() > 200 && c.green() < 60;
        const bool yellow = c.red() > 200 && c.green() > 200 && c.blue() < 60;
        if (wantController ? magenta : yellow) ++hits;
      }
    }
    return hits;
  };
  QVERIFY2(countPixels(/*wantController=*/true) > 0,
           "the controller set's glyph should be on screen");
  QCOMPARE(countPixels(/*wantController=*/false), 0);

  // Flip ONLY the subject — nothing in cfg.collectionTree moves. Before the
  // fix, applyStateForCollection's rebake test enumerated only the tree's own
  // icon prefs, so this changed nothing on screen and the row kept showing
  // the set it was baked with.
  auto &collections = const_cast<QList<CollectionConfig> &>(win->collections());
  collections[0].systemIcon.subject = SystemIconSubject::Console;
  controller->onCollectionSwitched(0);
  QTest::qWait(80);

  QVERIFY2(countPixels(/*wantController=*/false) > 0,
           "changing the subject must rebake the row — the console set's glyph should now be "
           "on screen");
  QCOMPARE(countPixels(/*wantController=*/true), 0);
}

void TestCollectionTreePanel::focusSectionChord_movesBetweenTreeAndGrid() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, child});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QApplication::setActiveWindow(win);

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  QVERIFY(tree->isVisible());

  im->moveFocusSection(-1, 0); // grid -> left sidebar
  QVERIFY2(tree->hasFocus(), "Select+Left must focus the collection tree");

  // Plain d-pad/left-stick always control the grid (user decision
  // 2026-08-17): a plain direction pulls focus home from a sidebar.
  im->returnGamepadFocusToGrid();
  QVERIFY2(!tree->hasFocus(), "a plain direction must pull focus back to the grid");

  im->moveFocusSection(-1, 0); // back to the tree for the next leg
  QVERIFY2(tree->hasFocus(), "chord re-focuses the tree");

  im->moveFocusSection(1, 0); // tree -> grid
  QVERIFY2(!tree->hasFocus(), "Select+Right must hand focus back to the grid");

  // Hidden tree is skipped: fold the panel, chord left again — focus must
  // NOT land on a hidden section.
  auto *controller = win->findChild<CollectionTreeController *>();
  QVERIFY(controller);
  if (controller->isPanelVisible()) {
    controller->toggleVisible();
  }
  im->moveFocusSection(-1, 0);
  QVERIFY2(!tree->hasFocus(), "a folded tree must not receive chord focus");
}

void TestCollectionTreePanel::focusModifierHud_showsWhileHeldAndHidesOnRelease() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, child});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QApplication::setActiveWindow(win);

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  QVERIFY2(!win->findChild<QWidget *>(QStringLiteral("focusSectionOverlay")),
           "the HUD must not exist before the modifier is held");

  im->setFocusModifierActive(true);
  auto *hud = win->findChild<QWidget *>(QStringLiteral("focusSectionOverlay"));
  QVERIFY2(hud, "holding the modifier must create the HUD");
  QVERIFY2(hud->isVisible(), "the HUD must be visible while the modifier is held");
  QVERIFY2(!hud->mask().isEmpty(),
           "the HUD masks out the focused section, so its mask must be set");
  // Same human-eyeball hook the icon test uses: KARTEND_TEST_DUMP_DIR=<dir>
  // writes the composited window so the HUD can be reviewed, not just
  // asserted.
  if (const QByteArray dumpDir = qgetenv("KARTEND_TEST_DUMP_DIR"); !dumpDir.isEmpty()) {
    win->grab().toImage().save(QString::fromLocal8Bit(dumpDir) + QStringLiteral("/focus-hud.png"));
  }

  im->setFocusModifierActive(false);
  QVERIFY2(!hud->isVisible(), "releasing the modifier must hide the HUD");
}

void TestCollectionTreePanel::rightStick_upFocusesToolbar_andDrivesTheFocusedSection() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  CollectionConfig sibling;
  sibling.name = QStringLiteral("Sibling");
  sibling.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, child, sibling});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QApplication::setActiveWindow(win);

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *topBar = win->findChild<QWidget *>(QStringLiteral("itemsTopBar"));
  QVERIFY(topBar);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);

  // From the grid: UP lands on the toolbar while the modifier is held.
  im->returnGamepadFocusToGrid();
  im->setFocusModifierActive(true);
  im->routeSectionInput(0, -1);
  QWidget *focused = QApplication::focusWidget();
  QVERIFY2(focused && (focused == topBar || topBar->isAncestorOf(focused)),
           "right-stick up from the grid must focus the toolbar");

  // Down from the toolbar returns to the grid (still modifier-held).
  im->routeSectionInput(0, 1);
  focused = QApplication::focusWidget();
  QVERIFY2(!focused || !(focused == topBar || topBar->isAncestorOf(focused)),
           "down from the toolbar must leave it");

  im->setFocusModifierActive(false);

  // With the tree focused, the stick moves the TREE's rows, not sections.
  im->moveFocusSection(-1, 0);
  QVERIFY(tree->hasFocus());
  tree->setCurrentItem(tree->topLevelItem(0));
  QTreeWidgetItem *before = tree->currentItem();
  QVERIFY(before);
  const bool consumed = im->routeSectionInput(0, 1);
  QVERIFY2(consumed, "a vertical flick must be consumed by the focused tree");
  QVERIFY2(tree->hasFocus(), "driving the tree list must not change section");
  QVERIFY2(tree->currentItem() != before, "the tree's current row must advance");
}

void TestCollectionTreePanel::rightStick_upFromGridFocusesToolbar_paneWalkKeepsVertical() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, child});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QApplication::setActiveWindow(win);

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *topBar = win->findChild<QWidget *>(QStringLiteral("itemsTopBar"));
  QVERIFY(topBar);
  const auto onToolbar = [topBar]() {
    QWidget *fw = QApplication::focusWidget();
    return fw && (fw == topBar || topBar->isAncestorOf(fw));
  };

  // Unheld up from the grid hops to the toolbar (user request 2026-08-24,
  // superseding the 2026-08-18 chord-only rule)…
  im->returnGamepadFocusToGrid();
  im->routeSectionInput(0, -1);
  QVERIFY2(onToolbar(), "unheld up from the grid must focus the toolbar");

  // …and unheld down returns to the grid, so the hop is not a trap.
  im->routeSectionInput(0, 1);
  QVERIFY2(!onToolbar(), "unheld down from the toolbar must return to the grid");

  // While the ring is walking the pane, vertical stays with the pane:
  // up steps back through its regions instead of leaving for the toolbar.
  im->returnGamepadFocusToGrid();
  if (im->driveDetailsPane(1, /*allowAdvance=*/true)) {
    im->routeSectionInput(0, -1);
    QVERIFY2(!onToolbar(), "up must keep driving the pane while its ring is active");
  }

  // Held: vertical switches sections as before.
  im->returnGamepadFocusToGrid();
  im->setFocusModifierActive(true);
  im->routeSectionInput(0, -1);
  QVERIFY2(onToolbar(), "with the modifier held, up must focus the toolbar");
  // The ring marks the focused section during chord mode.
  auto *ring = win->findChild<QWidget *>(QStringLiteral("selectionIndicator"));
  QVERIFY2(ring && ring->isVisible(), "chord mode must show the focus ring");
  if (const QByteArray dumpDir = qgetenv("KARTEND_TEST_DUMP_DIR"); !dumpDir.isEmpty()) {
    win->grab().toImage().save(QString::fromLocal8Bit(dumpDir) + QStringLiteral("/chord-ring.png"));
  }
  im->setFocusModifierActive(false);
}

void TestCollectionTreePanel::treeTraversal_keepsTreeFocusedAcrossCollectionSwitch() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  CollectionConfig sibling;
  sibling.name = QStringLiteral("Sibling");
  sibling.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, child, sibling});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QApplication::setActiveWindow(win);

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);

  im->moveFocusSection(-1, 0);
  QVERIFY2(tree->hasFocus(), "chord-left must focus the tree");
  tree->setCurrentItem(tree->topLevelItem(0));

  // Walk a few rows, letting the auto-activation cooldown fire between
  // steps — the switch must not pull focus out from under the stick. The
  // wait follows the cooldown (Kartend-edaes lengthened it past 320 ms) so
  // each step still really switches the collection.
  for (int step = 0; step < 3; ++step) {
    im->routeSectionInput(0, 1);
    QTest::qWait(InteractionManager::kTreeActivateCooldownMs + 120);
    QVERIFY2(tree->hasFocus(),
             qPrintable(QStringLiteral("tree lost focus after traversal step %1").arg(step)));
  }
}

namespace {
// Eats Return/Enter presses the way macOS's QAbstractItemView does in effect:
// there Return is an edit key, not activation, so a synthesized Return never
// emits itemActivated (Kartend-edaes, the macOS CI failure). With this filter
// on the tree, Linux runs see the macOS behaviour.
class ReturnKeyEater : public QObject {
public:
  using QObject::QObject;

protected:
  bool eventFilter(QObject *watched, QEvent *event) override {
    if (event->type() == QEvent::KeyPress) {
      const int key = static_cast<QKeyEvent *>(event)->key();
      if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        return true;
      }
    }
    return QObject::eventFilter(watched, event);
  }
};
} // namespace

void TestCollectionTreePanel::rightStickTree_cooldownCommitsOnlyTheRestingRow() {
  // Four rows: A (Shell) and its children B, C, D.
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig childB;
  childB.name = QStringLiteral("Bravo");
  childB.parentCollectionIndex = 0;
  CollectionConfig childC;
  childC.name = QStringLiteral("Charlie");
  childC.parentCollectionIndex = 0;
  CollectionConfig childD;
  childD.name = QStringLiteral("Delta");
  childD.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, childB, childC, childD});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QApplication::setActiveWindow(win);

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);

  // The commit must not depend on the tree acting on a synthesized Return,
  // which macOS does not: swallow Return/Enter for the whole test.
  ReturnKeyEater returnEater;
  tree->installEventFilter(&returnEater);
  tree->viewport()->installEventFilter(&returnEater);
  const auto removeEater = qScopeGuard([tree, &returnEater]() {
    tree->removeEventFilter(&returnEater);
    tree->viewport()->removeEventFilter(&returnEater);
  });

  im->moveFocusSection(-1, 0);
  QVERIFY2(tree->hasFocus(), "chord-left must focus the tree");
  tree->setCurrentItem(tree->topLevelItem(0));
  QVERIFY(tree->currentItem());

  // Every activation the tree sees, by row name: this is the path that
  // views a collection (CollectionTreeController::onItemActivated).
  QStringList activated;
  const QMetaObject::Connection conn =
      connect(tree, &QTreeWidget::itemActivated, tree, [&activated](QTreeWidgetItem *item, int) {
        activated << (item ? item->text(0) : QString());
      });
  const auto disconnectSpy = qScopeGuard([conn]() { QObject::disconnect(conn); });

  const int stepGap = UIConstants::Gamepad::RIGHT_STICK_STEP_GAP_MS;
  const int cooldown = InteractionManager::kTreeActivateCooldownMs;

  // Put the tree back into a known state between phases. A collection switch
  // fans out into queued rebuilds that may move focus or reset the current
  // row, and how long that takes differs per platform (macOS CI saw no
  // activation at all with the earlier fixed 400 ms waits). So instead of
  // sleeping for a guessed time, wait for the queue to drain, give the tree
  // focus again, and start the next phase from a named row.
  const auto settleOn = [&](int row) {
    QCoreApplication::processEvents();
    QTest::qWait(300); // lets the 250 ms delayed focus re-assert finish
    QCoreApplication::processEvents();
    if (!tree->hasFocus()) {
      im->moveFocusSection(-1, 0);
    }
    QTRY_VERIFY_WITH_TIMEOUT(tree->hasFocus(), 10000);
    // Row 0 is where the test started (A); rows below it are reached by
    // walking the visible rows, whatever the tree's heading layout is.
    QTreeWidgetItem *target = tree->topLevelItem(0);
    for (int i = 0; target && i < row; ++i) {
      target = tree->itemBelow(target);
    }
    QVERIFY(target);
    tree->setCurrentItem(target);
    QCOMPARE(tree->currentItem(), target);
    QVERIFY(im->treeActivateTimer());
    im->treeActivateTimer()->stop();
    activated.clear();
  };

  // A -> B -> C -> D at the stick's deliberate stepping pace. The timer is
  // driven by hand, not by wall-clock waits: between two steps stepGap ms
  // pass, so a cooldown no longer than that would have run out and fired —
  // the test fires it then, exactly as the real timer would.
  QStringList highlighted;
  for (int step = 0; step < 3; ++step) {
    QVERIFY(im->routeSectionInput(0, 1));
    QTreeWidgetItem *current = tree->currentItem();
    QVERIFY(current);
    QVERIFY(!current->text(0).isEmpty());
    highlighted << current->text(0);
    QVERIFY2(highlighted.size() < 2 || highlighted.at(step) != highlighted.at(step - 1),
             "every move must advance the highlight at once");
    QTimer *timer = im->treeActivateTimer();
    QVERIFY(timer);
    QVERIFY(timer->isSingleShot());
    QVERIFY2(timer->isActive(), "every move must (re)start the cooldown");
    QCOMPARE(timer->interval(), cooldown);
    QVERIFY2(activated.isEmpty(), "moving the highlight must not view a collection by itself");
    if (step < 2 && timer->interval() <= stepGap) {
      timer->stop();
      QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
    }
    QVERIFY2(activated.isEmpty(),
             qPrintable(QStringLiteral("stepping on at stick pace viewed %1 in passing")
                            .arg(activated.join(QStringLiteral(", ")))));
  }

  // The highlight rests on D: the cooldown runs out once, for D only.
  QTimer *timer = im->treeActivateTimer();
  QVERIFY(timer);
  QVERIFY(timer->isActive());
  timer->stop();
  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
  QCOMPARE(activated, QStringList{highlighted.last()});
  // The switch keeps the stick on the tree (focus re-assert after it).
  QTRY_VERIFY(tree->hasFocus());

  // The cooldown restarts on each move: a second move partway through the
  // first one's cooldown puts the full cooldown back. No wall-clock wait is
  // needed to show it: the first move's remaining time is read at once, a
  // short pause passes, and the second move must push it back above that.
  settleOn(2); // C
  QVERIFY(!QTest::currentTestFailed());
  QVERIFY(im->routeSectionInput(0, -1)); // C -> B
  QVERIFY(timer->isActive());
  // QTimer is a coarse timer: its deadline may be nudged by up to 5 % of the
  // interval, so the pause must be well above that (35 ms) and well below the
  // cooldown (700 ms); 150 ms is both, with room either way.
  QTest::qWait(150);
  const int remainingBefore = timer->remainingTime();
  QVERIFY2(remainingBefore >= 0, "the cooldown ran out within the pause");
  QVERIFY(im->routeSectionInput(0, -1)); // B -> A
  QVERIFY(timer->isActive());
  QVERIFY2(timer->remainingTime() > remainingBefore, "a new move must restart the cooldown");
  QVERIFY(activated.isEmpty());
  const QString restedOn = tree->currentItem()->text(0);
  // Left alone, the timer commits the resting row exactly once. Its timeout
  // is fired by hand: the real expiry only matters for the interval, which
  // is checked above, and a hand-fired timeout cannot race a slow machine.
  QCOMPARE(timer->interval(), cooldown);
  timer->stop();
  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
  QCOMPARE(activated, QStringList{restedOn});

  // A single move followed by a rest switches on its own, once. This phase
  // lets the real timer run, with a generous margin.
  settleOn(1); // B
  QVERIFY(!QTest::currentTestFailed());
  QSignalSpy expirations(timer, &QTimer::timeout);
  QVERIFY(expirations.isValid());
  QVERIFY(im->routeSectionInput(0, -1)); // B -> A
  QVERIFY(timer->isActive());
  QVERIFY(tree->hasFocus());
  QVERIFY(activated.isEmpty());
  const QString single = tree->currentItem()->text(0);
  QTRY_COMPARE_WITH_TIMEOUT(activated.size(), 1, 10000);
  QCOMPARE(expirations.size(), 1);
  QCOMPARE(activated.first(), single);
  QTest::qWait(cooldown + 200);
  QCOMPARE(activated.size(), 1);
  QCOMPARE(expirations.size(), 1);

  // An explicit confirm during the cooldown opens the highlighted row at
  // once, and the cooldown it cut short does not open it a second time.
  settleOn(0); // A
  QVERIFY(!QTest::currentTestFailed());
  QVERIFY(im->routeSectionInput(0, 1)); // A -> B
  QVERIFY(timer->isActive());
  const QString confirmed = tree->currentItem()->text(0);
  QVERIFY(im->activateFocusedSection());
  QCOMPARE(activated, QStringList{confirmed});
  QVERIFY2(!timer->isActive(), "confirm must spend the pending cooldown");
  QTest::qWait(cooldown + 200);
  QCOMPARE(activated, QStringList{confirmed});
}

void TestCollectionTreePanel::expandedArtwork_backDismissesInsteadOfLeavingCollection() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  const QString artPath = artDir.path() + QStringLiteral("/expand.png");
  {
    QImage art(64, 64, QImage::Format_ARGB32);
    art.fill(QColor(0, 200, 0));
    QVERIFY(art.save(artPath));
  }

  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  KartendTest::MockedMainWindowFixture fixture({shell});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *pane = win->findChild<DetailsPane *>();
  QVERIFY(pane);
  QVERIFY2(!im->visibleArtworkOverlay(), "no overlay before anything is expanded");

  pane->openArtworkExpanded(artPath, /*isVideo=*/false);
  QVERIFY2(im->visibleArtworkOverlay(), "expanding artwork must raise the overlay");
  // Let the async artwork decode land before dismissing — a human never
  // presses Back within the same millisecond, and an in-flight delivery
  // re-shows the overlay (see the dismissal race noted alongside).
  QTest::qWait(300);

  // The gamepad Back path: Escape reaches the overlay's own handler.
  QVERIFY(im->sendKeyToArtworkOverlay(Qt::Key_Escape));
  QTest::qWait(50);
  QVERIFY2(!im->visibleArtworkOverlay(), "Back must dismiss the expanded artwork");
}

void TestCollectionTreePanel::paneSelection_idleReturnsFocusToGrid() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({shell, child});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QApplication::setActiveWindow(win);

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);

  // Park focus away from the grid, then let the pane-idle timeout run. It
  // must return focus to the grid even if the pane had nothing to drive.
  im->moveFocusSection(-1, 0);
  QVERIFY(tree->hasFocus());
  im->driveDetailsPane(1, /*allowAdvance=*/true);
  QTest::qWait(1300);
  if (im->driveDetailsPane(0, /*allowAdvance=*/false)) {
    QVERIFY2(!tree->hasFocus(), "the idle timeout must hand focus back to the grid");
  }
  // With no pane regions the drive is a no-op and focus is untouched —
  // assert only that nothing crashed and the ring is gone.
  auto *ring = win->findChild<QWidget *>(QStringLiteral("selectionIndicator"));
  QVERIFY2(!ring || !ring->isVisible(), "the ring must not linger after the idle timeout");
}

void TestCollectionTreePanel::expandedArtwork_cyclesThenReportsBoundaryInsteadOfWrapping() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  QStringList paths;
  for (int i = 0; i < 2; ++i) {
    const QString path = artDir.path() + QStringLiteral("/art%1.png").arg(i);
    QImage art(32, 32, QImage::Format_ARGB32);
    art.fill(i == 0 ? QColor(200, 0, 0) : QColor(0, 0, 200));
    QVERIFY(art.save(path));
    paths << path;
  }

  ArtworkPreviewOverlay overlay;
  overlay.resize(400, 300);
  overlay.showArtworkAtPath(paths.at(0));
  overlay.setGalleryEntries({{QStringLiteral("first"), paths.at(0), false},
                             {QStringLiteral("second"), paths.at(1), false}});
  overlay.show();
  QTest::qWait(20); // key handling needs no exposure, just a live widget

  QSignalSpy boundary(&overlay, &ArtworkPreviewOverlay::galleryBoundaryReached);
  const auto pressRight = [&overlay]() {
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
    QApplication::sendEvent(&overlay, &press);
  };

  // First press moves within the item's artwork: no hand-off yet.
  pressRight();
  QCOMPARE(boundary.count(), 0);

  // Second press runs off the end — report it rather than wrapping.
  pressRight();
  QCOMPARE(boundary.count(), 1);
  QCOMPARE(boundary.at(0).at(0).toInt(), 1);
}

void TestCollectionTreePanel::expandedArtwork_boundaryIsHookedRegardlessOfInput() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  const QString artPath = artDir.path() + QStringLiteral("/hooked.png");
  {
    QImage art(48, 48, QImage::Format_ARGB32);
    art.fill(QColor(120, 0, 120));
    QVERIFY(art.save(artPath));
  }

  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  KartendTest::MockedMainWindowFixture fixture({shell});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  auto *pane = win->findChild<DetailsPane *>();
  QVERIFY(pane);
  // Opened WITHOUT any gamepad involvement, as a mouse click would.
  pane->openArtworkExpanded(artPath, /*isVideo=*/false);
  QTest::qWait(50);

  auto *overlay = win->findChild<ArtworkPreviewOverlay *>();
  QVERIFY(overlay);
  QVERIFY(overlay->isVisible());
  // The interaction layer must already be listening for the hand-off, so
  // a keyboard/wheel boundary reaches item stepping. disconnect() reports
  // whether a connection existed — a destructive probe, but this is the
  // last assertion in the test.
  QVERIFY2(QObject::disconnect(overlay, &ArtworkPreviewOverlay::galleryBoundaryReached, nullptr,
                               nullptr),
           "the artwork boundary hand-off must be connected as soon as the overlay shows");
}

void TestCollectionTreePanel::expandedArtwork_wheelAdvancesOneArtworkPerGesture() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  QStringList paths;
  for (int i = 0; i < 2; ++i) {
    const QString path = artDir.path() + QStringLiteral("/wheel%1.png").arg(i);
    QImage art(32, 32, QImage::Format_ARGB32);
    art.fill(i == 0 ? QColor(10, 90, 10) : QColor(90, 10, 10));
    QVERIFY(art.save(path));
    paths << path;
  }

  ArtworkPreviewOverlay overlay;
  overlay.resize(400, 300);
  overlay.showArtworkAtPath(paths.at(0));
  overlay.setGalleryEntries({{QStringLiteral("first"), paths.at(0), false},
                             {QStringLiteral("second"), paths.at(1), false}});
  overlay.show();
  QTest::qWait(20);

  QSignalSpy boundary(&overlay, &ArtworkPreviewOverlay::galleryBoundaryReached);
  const auto spinWheel = [&overlay]() {
    QWheelEvent wheel(QPointF(10, 10), overlay.mapToGlobal(QPoint(10, 10)), QPoint(0, -120),
                      QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                      /*inverted=*/false);
    QApplication::sendEvent(&overlay, &wheel);
  };

  // A hard flick: five events in one burst. Only the first may count, so
  // the two-entry gallery lands on the second artwork and stops — reaching
  // the boundary here would prove the burst advanced more than once.
  for (int i = 0; i < 5; ++i) {
    spinWheel();
  }
  QCOMPARE(boundary.count(), 0);

  // After the cooldown the wheel works again, and now the second tick runs
  // off the end as expected.
  QTest::qWait(300);
  spinWheel();
  QCOMPARE(boundary.count(), 1);
}

void TestCollectionTreePanel::expandedArtwork_artlessItemShowsPlaceholder_andWheelNeverLeaks() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  // A media file with NO artwork anywhere near it.
  const QString mediaPath = dir.path() + QStringLiteral("/Some Game (USA).zip");
  {
    QFile f(mediaPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }

  QWidget host;
  host.resize(800, 600);
  auto *overlay = new ArtworkPreviewOverlay(&host);
  host.show();
  QTest::qWait(20);

  overlay->showArtworkForFile(mediaPath, dir.path());
  QTest::qWait(20);
  QVERIFY2(overlay->isVisible(),
           "an item with no artwork must still present the overlay with a placeholder");
  const QList<QLabel *> labels = overlay->findChildren<QLabel *>();
  bool sawTile = false;
  for (QLabel *label : labels) {
    if (label->isVisible() && !label->pixmap().isNull()) {
      sawTile = true;
      break;
    }
  }
  QVERIFY2(sawTile, "the placeholder tile must be painted into the overlay");

  // A wheel tick on an artless item must never reach the grid, AND must
  // still let the user travel: with nothing to cycle it hands straight
  // off to item stepping (field report 2026-08-18: artless items were a
  // dead end you could not scroll past).
  QSignalSpy handoff(overlay, &ArtworkPreviewOverlay::galleryBoundaryReached);
  QWheelEvent wheel(QPointF(10, 10), overlay->mapToGlobal(QPoint(10, 10)), QPoint(0, -120),
                    QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                    /*inverted=*/false);
  QApplication::sendEvent(overlay, &wheel);
  QVERIFY2(wheel.isAccepted(), "expand mode must consume the wheel, never pass it to the grid");
  QCOMPARE(handoff.count(), 1);
  QCOMPARE(handoff.at(0).at(0).toInt(), 1);

  // Keyboard travels off an artless item too.
  QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
  QApplication::sendEvent(overlay, &left);
  QCOMPARE(handoff.count(), 2);
  QCOMPARE(handoff.at(1).at(0).toInt(), -1);
}

void TestCollectionTreePanel::expandedArtwork_kineticWheelStreamAdvancesOnlyOnce() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  QList<ArtworkPreviewOverlay::GalleryEntry> entries;
  for (int i = 0; i < 3; ++i) {
    const QString path = artDir.path() + QStringLiteral("/stream%1.png").arg(i);
    QImage art(32, 32, QImage::Format_ARGB32);
    art.fill(QColor(20 * i, 60, 120));
    QVERIFY(art.save(path));
    entries.append({QStringLiteral("art%1").arg(i), path, false});
  }

  ArtworkPreviewOverlay overlay;
  overlay.resize(400, 300);
  overlay.showArtworkAtPath(entries.at(0).path);
  overlay.setGalleryEntries(entries);
  overlay.show();
  QTest::qWait(20);

  QSignalSpy boundary(&overlay, &ArtworkPreviewOverlay::galleryBoundaryReached);
  // ~500ms of coasting: one event every ~16ms, exactly what a kinetic
  // wheel or trackpad emits after a single flick.
  for (int i = 0; i < 30; ++i) {
    QWheelEvent wheel(QPointF(10, 10), overlay.mapToGlobal(QPoint(10, 10)), QPoint(0, -120),
                      QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                      /*inverted=*/false);
    QApplication::sendEvent(&overlay, &wheel);
    QTest::qWait(16);
  }
  // Three entries starting at the first: a single advance lands on the
  // second and stops. Reaching the boundary would mean the stream marched
  // through the gallery — the runaway.
  QCOMPARE(boundary.count(), 0);
}

void TestCollectionTreePanel::expandedArtwork_itemStepLeavesNoPhantomKeyHeld() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  const QString artPath = artDir.path() + QStringLiteral("/phantom.png");
  {
    QImage art(48, 48, QImage::Format_ARGB32);
    art.fill(QColor(0, 140, 140));
    QVERIFY(art.save(artPath));
  }

  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  KartendTest::MockedMainWindowFixture fixture({shell});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  auto *im = win->getApplicationManager()->getInteractionManager();
  QVERIFY(im);
  auto *keyboard = im->keyboardManager();
  QVERIFY(keyboard);
  auto *pane = win->findChild<DetailsPane *>();
  QVERIFY(pane);

  pane->openArtworkExpanded(artPath, /*isVideo=*/false);
  QTest::qWait(20);
  QVERIFY(im->visibleArtworkOverlay());
  QVERIFY2(!keyboard->isPhysicalKeyDown(), "nothing is held before the step");

  // The real traversal path. It runs the KEYBOARD navigation internally,
  // which arms "physical key down" expecting a release that a wheel tick
  // or gamepad flick never sends — that phantom hold kept the grid
  // scrolling after every traversal (field report 2026-08-18).
  im->stepExpandedItem(1);
  QVERIFY2(!keyboard->isPhysicalKeyDown(),
           "the item step must release the phantom key hold it arms internally");
}

namespace {
int panelWidthOf(QWidget *win) {
  QWidget *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  return panel ? panel->width() : 0;
}
} // namespace

void TestCollectionTreePanel::navPanel_matchesToolbarHeightAndTone_andHidesNativeScrollbar() {
  QList<CollectionConfig> seeds;
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  seeds << shell;
  // Enough rows that the tree genuinely overflows and would show a bar.
  for (int i = 0; i < 40; ++i) {
    CollectionConfig child;
    child.name = QStringLiteral("Child %1").arg(i);
    child.parentCollectionIndex = 0;
    seeds << child;
  }
  KartendTest::MockedMainWindowFixture fixture(seeds);
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->resize(1200, 700);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTest::qWait(120); // let deferred re-bakes settle

  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  QWidget *topBar = win->findChild<QWidget *>(QStringLiteral("itemsTopBar"));
  QVERIFY(topBar);

  // (a) Native scrollbar must be gone when overlays are enabled.
  OverlayScrollbars::apply(tree, true);
  QTest::qWait(60);
  QVERIFY2(!tree->verticalScrollBar()->isVisible(),
           "with overlay scrollbars on, the tree's native bar must not be visible");

  // (a2) The viewport must NOT resize when other code re-asserts a
  // scrollbar policy — that width change is what relaid the grid and made
  // items jump between frames (field report 2026-08-18).
  const int viewportBefore = tree->viewport()->width();
  tree->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  QTest::qWait(60);
  QCOMPARE(tree->viewport()->width(), viewportBefore);

  // (b) The first top-level row matches the toolbar's height.
  QTreeWidgetItem *first = tree->topLevelItem(0);
  QVERIFY(first);
  const int rowHeight = tree->visualItemRect(first).height();
  QVERIFY2(qAbs(rowHeight - topBar->height()) <= 2,
           qPrintable(QStringLiteral("top-level row is %1px, toolbar is %2px")
                          .arg(rowHeight)
                          .arg(topBar->height())));

  // (c) NO divider column: the sidebar must butt straight against the
  // content. A grip WIDGET of any colour shows as a band between them
  // (field report 2026-08-18, twice), so the tree has to reach the
  // panel's full inner width.
  QVERIFY2(tree->width() >= panelWidthOf(win) - 2,
           qPrintable(QStringLiteral("tree is %1px inside a %2px panel — that difference is the "
                                     "visible divider")
                          .arg(tree->width())
                          .arg(panelWidthOf(win))));

  // (d) One tone: the toolbar and the tree panel resolve to the same
  // colour, whatever the active palette is.
  QWidget *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  QVERIFY(panel);
  QCOMPARE(topBar->palette().color(topBar->backgroundRole()),
           panel->palette().color(QPalette::Window));
}

namespace {
/// What the user sees at the left edge of the tree's top row, pinned copy
/// included — grabbed from the viewport, not read back from the model.
QColor topRowPixel(QTreeWidget *tree) {
  QTreeWidgetItem *top = tree->topLevelItem(0);
  if (!top) {
    return {};
  }
  const QRect row = tree->visualItemRect(top);
  const QImage frame = tree->viewport()->grab().toImage();
  const qreal dpr = frame.devicePixelRatio() > 0 ? frame.devicePixelRatio() : 1.0;
  return frame.pixelColor(qRound(2 * dpr), qRound(row.center().y() * dpr));
}

/// What the toolbar paints at its left edge, inside the layout margin where
/// no control sits — its own background, however it was set.
QColor barPixel(QWidget *bar) {
  const QImage frame = bar->grab().toImage();
  const qreal dpr = frame.devicePixelRatio() > 0 ? frame.devicePixelRatio() : 1.0;
  return frame.pixelColor(qRound(2 * dpr), qRound(bar->height() / 2.0 * dpr));
}
} // namespace

void TestCollectionTreePanel::chromeRow_matchesTheToolbarFill_whateverItsSource() {
  CollectionConfig games;
  games.name = QStringLiteral("Games");
  // The collection's own colour, which no desktop titlebar or palette will
  // produce by accident — the row used to take the titlebar colour whatever
  // the bar was painted.
  games.background.toolbarColorSource = ToolbarColorSource::CollectionPrimary;
  games.background.primaryColor = QStringLiteral("#3366cc");
  games.collectionTree.treeIconDisplay = TreeIconDisplay::TextOnly;
  CollectionConfig child;
  child.name = QStringLiteral("Child");
  child.parentCollectionIndex = 0;
  KartendTest::MockedMainWindowFixture fixture({games, child});
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->resize(1200, 700);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  auto *controller = win->findChild<CollectionTreeController *>();
  QVERIFY(controller);
  QWidget *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  QVERIFY(panel);
  if (!panel->isVisible()) {
    controller->toggleVisible();
  }
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(tree);
  QWidget *topBar = win->findChild<QWidget *>(QStringLiteral("itemsTopBar"));
  QVERIFY(topBar);
  NavigationManager *nav = win->getApplicationManager()->getNavigationManager();
  QVERIFY(nav);

  // Games is the ACTIVE collection, so its row is selected — the state the
  // user looks at it in, and the one where the selection tint used to paint
  // over the row's fill.
  nav->applyPrimaryColorForCollection(0);
  controller->onCollectionSwitched(0);
  QTest::qWait(80);
  QVERIFY(tree->topLevelItem(0));
  QVERIFY2(tree->topLevelItem(0)->isSelected(), "the active collection's row must be selected");
  QCOMPARE(topRowPixel(tree).name(), QColor(QStringLiteral("#3366cc")).name());
  QCOMPARE(topRowPixel(tree).name(), barPixel(topBar).name());

  // The bar changes colour with no tree rebuild in between (a settings edit,
  // a desktop colour change): the row follows it.
  win->m_collections[0].background.primaryColor = QStringLiteral("#cc6633");
  nav->applyPrimaryColorForCollection(0);
  QTest::qWait(30);
  QCOMPARE(topRowPixel(tree).name(), QColor(QStringLiteral("#cc6633")).name());
  QCOMPARE(topRowPixel(tree).name(), barPixel(topBar).name());

  // The collection's own colour unset: the bar falls back (to the titlebar
  // colour where the desktop has one, to its palette where it has not), and
  // the row follows whichever it is.
  win->m_collections[0].background.primaryColor.clear();
  nav->applyPrimaryColorForCollection(0);
  QTest::qWait(30);
  QCOMPARE(topRowPixel(tree).name(), barPixel(topBar).name());
}

void TestCollectionTreePanel::bothFullHeightLeft_stackNavOutermostThenPaneThenColumn() {
  // A real collection on disk, so the window's own start-up load can make it
  // the current collection: a collection with no media fails the navigation
  // guard and the window stays in the root view (index -1).
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    media.write("fake video bytes");
  }

  // Seeded tree width, distinct from the struct default, so the tree's
  // per-collection state is observable once applied.
  constexpr int kTreeWidth = 300;
  QVERIFY(kTreeWidth != CollectionTreeSettings{}.treeWidth);
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  // Both panels visible, fixed (docked into the layout), full-height, left.
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = DetailsPaneMode::Expand;
  cfg.sidebar.sidebarPosition = DetailsPanePosition::Left;
  cfg.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  cfg.collectionTree.treeVisible = true;
  cfg.collectionTree.treeMode = DetailsPaneMode::Expand;
  cfg.collectionTree.treePosition = DetailsPanePosition::Left;
  cfg.collectionTree.treeJustification = SidebarJustification::FullHeight;
  cfg.collectionTree.treeWidth = kTreeWidth;

  // Real fixture, real on-disk SQLite sandbox: the collection must be in the
  // sandbox INI before MainWindow loads it.
  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx; // saveCollections never reads ctx
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  DetailsPaneManager *paneMgr = win->getApplicationManager()->getDetailsPaneManager();
  QVERIFY(paneMgr);
  QHBoxLayout *row = win->m_sidebarRowLayout;
  QWidget *column = win->m_toolbarColumnWidget;
  QVERIFY(row);
  QVERIFY(column);
  QWidget *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  QVERIFY(panel);
  auto *pane = win->findChild<DetailsPane *>();
  QVERIFY(pane);

  // Loaded into the config, but not applied yet: start-up is queued on the
  // event loop, and the pane still sits in its root-view (non-row) layout.
  QCOMPARE(win->m_collections.size(), 1);
  QCOMPARE(win->m_collections[0].sidebar.sidebarJustification, SidebarJustification::FullHeight);
  QCOMPARE(win->m_collections[0].sidebar.sidebarPosition, DetailsPanePosition::Left);
  QCOMPARE(win->m_collections[0].sidebar.sidebarMode, DetailsPaneMode::Expand);
  QCOMPARE(win->m_collections[0].collectionTree.treeJustification,
           SidebarJustification::FullHeight);
  QCOMPARE(win->m_collections[0].collectionTree.treePosition, DetailsPanePosition::Left);
  QCOMPARE(win->m_collections[0].collectionTree.treeWidth, kTreeWidth);
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QCOMPARE(row->indexOf(pane), -1);

  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  // Ready: the window's own start-up made the seeded collection current and
  // the details pane manager applied its sidebar state.
  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex == 0 && paneMgr->isSidebarVisible() &&
                               row->indexOf(pane) != -1,
                           10000);
  // The tree's per-collection state was applied too, not just the root-view
  // default insert (which is already left + full-height).
  QTRY_COMPARE_WITH_TIMEOUT(panel->maximumWidth(), kTreeWidth, 10000);
  QCOMPARE(panel->minimumWidth(), kTreeWidth);
  QVERIFY(panel->isVisible());
  QVERIFY(pane->isVisible());

  // Both panels belong to the outermost row, not the below-toolbar row.
  QCOMPARE(win->m_mainHorizontalLayout->indexOf(panel), -1);
  QCOMPARE(win->m_mainHorizontalLayout->indexOf(pane), -1);
  const int panelAt = row->indexOf(panel);
  const int paneAt = row->indexOf(pane);
  const int columnAt = row->indexOf(column);
  QVERIFY2(panelAt != -1, "the navigation panel must dock in the full-height row");
  QVERIFY2(columnAt != -1, "the toolbar/content column must stay in the full-height row");
  // Navigation sidebar outermost, then the details pane, then the column.
  QCOMPARE(panelAt, 0);
  QCOMPARE(paneAt, 1);
  QCOMPARE(columnAt, 2);
  QCOMPARE(row->count(), 3);
}

void TestCollectionTreePanel::bothFullHeightRight_stackColumnThenPaneThenNavOutermost() {
  // A real collection on disk with one playable file, so the window's own
  // start-up load can make it current (an empty collection stays in the root
  // view, index -1).
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    media.write("fake video bytes");
  }

  // Seeded tree width, distinct from the struct default, so the tree's
  // per-collection state is observable once applied.
  constexpr int kTreeWidth = 300;
  QVERIFY(kTreeWidth != CollectionTreeSettings{}.treeWidth);
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  // Both panels visible, fixed (docked into the layout), full-height, RIGHT.
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = DetailsPaneMode::Expand;
  cfg.sidebar.sidebarPosition = DetailsPanePosition::Right;
  cfg.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  cfg.collectionTree.treeVisible = true;
  cfg.collectionTree.treeMode = DetailsPaneMode::Expand;
  cfg.collectionTree.treePosition = DetailsPanePosition::Right;
  cfg.collectionTree.treeJustification = SidebarJustification::FullHeight;
  cfg.collectionTree.treeWidth = kTreeWidth;

  // Real fixture, real on-disk SQLite sandbox: the collection must be in the
  // sandbox INI before MainWindow loads it.
  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx; // saveCollections never reads ctx
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  DetailsPaneManager *paneMgr = win->getApplicationManager()->getDetailsPaneManager();
  QVERIFY(paneMgr);
  QHBoxLayout *row = win->m_sidebarRowLayout;
  QWidget *column = win->m_toolbarColumnWidget;
  QVERIFY(row);
  QVERIFY(column);
  QWidget *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  QVERIFY(panel);
  auto *pane = win->findChild<DetailsPane *>();
  QVERIFY(pane);

  // Loaded into the config, but not applied yet: start-up is queued on the
  // event loop, and the pane still sits in its root-view (non-row) layout.
  QCOMPARE(win->m_collections.size(), 1);
  QCOMPARE(win->m_collections[0].sidebar.sidebarJustification, SidebarJustification::FullHeight);
  QCOMPARE(win->m_collections[0].sidebar.sidebarPosition, DetailsPanePosition::Right);
  QCOMPARE(win->m_collections[0].sidebar.sidebarMode, DetailsPaneMode::Expand);
  QCOMPARE(win->m_collections[0].collectionTree.treeJustification,
           SidebarJustification::FullHeight);
  QCOMPARE(win->m_collections[0].collectionTree.treePosition, DetailsPanePosition::Right);
  QCOMPARE(win->m_collections[0].collectionTree.treeWidth, kTreeWidth);
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QCOMPARE(row->indexOf(pane), -1);

  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  // Ready: the window's own start-up made the seeded collection current and
  // the details pane manager applied its sidebar state.
  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex == 0 && paneMgr->isSidebarVisible() &&
                               row->indexOf(pane) != -1,
                           10000);
  // The tree's per-collection state was applied, not the root-view default
  // (left + full-height, i.e. before the column): its seeded width, and its
  // place on the column's right.
  QTRY_COMPARE_WITH_TIMEOUT(panel->maximumWidth(), kTreeWidth, 10000);
  QCOMPARE(panel->minimumWidth(), kTreeWidth);
  QTRY_VERIFY_WITH_TIMEOUT(row->indexOf(panel) > row->indexOf(column), 10000);
  QVERIFY(panel->isVisible());
  QVERIFY(pane->isVisible());

  // Neither panel is in the below-toolbar row; all three share the outer row.
  QCOMPARE(win->m_mainHorizontalLayout->indexOf(panel), -1);
  QCOMPARE(win->m_mainHorizontalLayout->indexOf(pane), -1);
  const int panelAt = row->indexOf(panel);
  const int paneAt = row->indexOf(pane);
  const int columnAt = row->indexOf(column);
  QVERIFY2(panelAt != -1, "the navigation panel must dock in the full-height row");
  QVERIFY2(paneAt != -1, "the details pane must dock in the full-height row");
  QVERIFY2(columnAt != -1, "the toolbar/content column must stay in the full-height row");
  // Column, then the details pane, then the navigation sidebar outermost.
  QVERIFY2(columnAt < paneAt, "the details pane must sit right of the toolbar/content column");
  QVERIFY2(paneAt < panelAt, "the navigation sidebar must sit outermost, right of the pane");
}

void TestCollectionTreePanel::bothFullHeightOppositeSides_flankToolbarColumn_data() {
  QTest::addColumn<DetailsPanePosition>("navSide");
  QTest::addColumn<DetailsPanePosition>("paneSide");
  QTest::newRow("navigation-left-details-right")
      << DetailsPanePosition::Left << DetailsPanePosition::Right;
  QTest::newRow("navigation-right-details-left")
      << DetailsPanePosition::Right << DetailsPanePosition::Left;
}

void TestCollectionTreePanel::bothFullHeightOppositeSides_flankToolbarColumn() {
  QFETCH(DetailsPanePosition, navSide);
  QFETCH(DetailsPanePosition, paneSide);

  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = DetailsPaneMode::Expand;
  cfg.sidebar.sidebarPosition = paneSide;
  cfg.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  cfg.collectionTree.treeVisible = true;
  cfg.collectionTree.treeMode = DetailsPaneMode::Expand;
  cfg.collectionTree.treePosition = navSide;
  cfg.collectionTree.treeJustification = SidebarJustification::FullHeight;

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    GeneralSettings settings;
    settings.startup.firstRunComplete = true;
    settings.startup.startupCollection = cfg.name;
    if (seedSettings.saveGeneralSettings(settings).isError() ||
        seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  auto *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  auto *pane = win->findChild<DetailsPane *>();
  const auto *fullHeightRow = win->m_sidebarRowLayout;
  const auto *belowToolbarRow = win->m_mainHorizontalLayout;
  const auto *column = win->m_toolbarColumnWidget;
  QVERIFY(panel);
  QVERIFY(pane);
  QVERIFY(fullHeightRow);
  QVERIFY(belowToolbarRow);
  QVERIFY(column);

  const auto activeName = [win]() {
    const int index = win->m_currentCollectionIndex;
    return index >= 0 && index < win->m_collections.size() ? win->m_collections.at(index).name
                                                           : QString{};
  };
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_COMPARE_WITH_TIMEOUT(activeName(), cfg.name, 10000);

  const bool navOnLeft = navSide == DetailsPanePosition::Left;
  const QWidget *leftDock = navOnLeft ? panel : pane;
  const QWidget *rightDock = navOnLeft ? pane : panel;
  QTRY_VERIFY_WITH_TIMEOUT(panel->isVisible() && pane->isVisible() &&
                               fullHeightRow->indexOf(leftDock) >= 0 &&
                               fullHeightRow->indexOf(column) > fullHeightRow->indexOf(leftDock) &&
                               fullHeightRow->indexOf(rightDock) > fullHeightRow->indexOf(column),
                           10000);
  QCOMPARE(belowToolbarRow->indexOf(panel), -1);
  QCOMPARE(belowToolbarRow->indexOf(pane), -1);

  const auto *topBar = win->findChild<QWidget *>(QStringLiteral("itemsTopBar"));
  QVERIFY(topBar);
  const auto *columnLayout = column->layout();
  QVERIFY(columnLayout);
  QVERIFY(columnLayout->indexOf(topBar) >= 0);
}

void TestCollectionTreePanel::mixedJustificationRight_paneFullHeightNavBelowToolbar() {
  // A real collection on disk with one playable file, so the window's own
  // start-up load can make it current (an empty collection stays in the root
  // view, index -1).
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    media.write("fake video bytes");
  }

  // Seeded tree width, distinct from the struct default, so the tree's
  // per-collection state is observable once applied.
  constexpr int kTreeWidth = 300;
  QVERIFY(kTreeWidth != CollectionTreeSettings{}.treeWidth);
  // The seeded justifications differ from each panel's struct default, so a
  // pass cannot come from defaults alone.
  QVERIFY(SidebarAppearance{}.sidebarJustification != SidebarJustification::FullHeight);
  QVERIFY(CollectionTreeSettings{}.treeJustification != SidebarJustification::BelowToolbar);
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  // Both panels visible, fixed (docked into the layout), RIGHT; the details
  // pane full-height, the navigation sidebar below the toolbar.
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = DetailsPaneMode::Expand;
  cfg.sidebar.sidebarPosition = DetailsPanePosition::Right;
  cfg.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  cfg.collectionTree.treeVisible = true;
  cfg.collectionTree.treeMode = DetailsPaneMode::Expand;
  cfg.collectionTree.treePosition = DetailsPanePosition::Right;
  cfg.collectionTree.treeJustification = SidebarJustification::BelowToolbar;
  cfg.collectionTree.treeWidth = kTreeWidth;

  // Real fixture, real on-disk SQLite sandbox: the collection must be in the
  // sandbox INI before MainWindow loads it.
  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx; // saveCollections never reads ctx
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  DetailsPaneManager *paneMgr = win->getApplicationManager()->getDetailsPaneManager();
  QVERIFY(paneMgr);
  QHBoxLayout *row = win->m_sidebarRowLayout;
  QHBoxLayout *contentRow = win->m_mainHorizontalLayout;
  QWidget *column = win->m_toolbarColumnWidget;
  QVERIFY(row);
  QVERIFY(contentRow);
  QVERIFY(column);
  QWidget *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  QVERIFY(panel);
  auto *pane = win->findChild<DetailsPane *>();
  QVERIFY(pane);

  // Loaded into the config, but not applied yet: start-up is queued on the
  // event loop, and the pane still sits in its root-view (non-row) layout.
  QCOMPARE(win->m_collections.size(), 1);
  QCOMPARE(win->m_collections[0].name, QStringLiteral("Clips"));
  QCOMPARE(win->m_collections[0].sidebar.sidebarJustification, SidebarJustification::FullHeight);
  QCOMPARE(win->m_collections[0].sidebar.sidebarPosition, DetailsPanePosition::Right);
  QCOMPARE(win->m_collections[0].sidebar.sidebarMode, DetailsPaneMode::Expand);
  QCOMPARE(win->m_collections[0].collectionTree.treeJustification,
           SidebarJustification::BelowToolbar);
  QCOMPARE(win->m_collections[0].collectionTree.treePosition, DetailsPanePosition::Right);
  QCOMPARE(win->m_collections[0].collectionTree.treeMode, DetailsPaneMode::Expand);
  QCOMPARE(win->m_collections[0].collectionTree.treeWidth, kTreeWidth);
  QCOMPARE(win->m_currentCollectionIndex, -1);
  QCOMPARE(row->indexOf(pane), -1);

  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));

  // Ready: the window's own start-up made the seeded collection current and
  // the details pane manager applied its full-height sidebar state.
  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex == 0 && paneMgr->isSidebarVisible() &&
                               row->indexOf(pane) != -1,
                           10000);
  QCOMPARE(win->m_collections[0].name, QStringLiteral("Clips"));
  // The tree's per-collection state was applied, not the root-view default
  // (left + full-height, i.e. in the outer row): its seeded width, and its
  // move into the below-toolbar row.
  QTRY_COMPARE_WITH_TIMEOUT(panel->maximumWidth(), kTreeWidth, 10000);
  QCOMPARE(panel->minimumWidth(), kTreeWidth);
  QTRY_VERIFY_WITH_TIMEOUT(contentRow->indexOf(panel) != -1, 10000);
  QVERIFY(panel->isVisible());
  QVERIFY(pane->isVisible());

  // The details pane shares the outer row with the toolbar/content column,
  // on its right, and is not in the below-toolbar row.
  const int paneAt = row->indexOf(pane);
  const int columnAt = row->indexOf(column);
  QVERIFY2(paneAt != -1, "the full-height details pane must dock in the outer row");
  QVERIFY2(columnAt != -1, "the toolbar/content column must stay in the outer row");
  QVERIFY2(columnAt < paneAt, "the details pane must sit right of the toolbar/content column");
  QCOMPARE(contentRow->indexOf(pane), -1);

  // The below-toolbar navigation sidebar is in the content row, not the
  // outer row.
  QVERIFY2(contentRow->indexOf(panel) != -1,
           "the below-toolbar navigation sidebar must dock in the content row");
  QCOMPARE(row->indexOf(panel), -1);
}

void TestCollectionTreePanel::navigationSide_isSharedBySidebarSettingsAndViewMenu() {
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  cfg.collectionTree.treeVisible = true;
  cfg.collectionTree.treeMode = DetailsPaneMode::Expand;
  cfg.collectionTree.treePosition = DetailsPanePosition::Right;
  cfg.collectionTree.treeJustification = SidebarJustification::FullHeight;

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  auto *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  const auto *row = win->m_sidebarRowLayout;
  const auto *column = win->m_toolbarColumnWidget;
  QVERIFY(panel);
  QVERIFY(row);
  QVERIFY(column);

  auto hasSide = [&](DetailsPanePosition side) {
    const int index = win->m_currentCollectionIndex;
    if (index < 0 || index >= win->m_collections.size() || !panel->isVisible()) {
      return false;
    }
    const auto &active = win->m_collections.at(index);
    const auto &tree = active.collectionTree;
    const int panelAt = row->indexOf(panel);
    const int columnAt = row->indexOf(column);
    return active.name == cfg.name && tree.treePosition == side &&
           tree.treeJustification == SidebarJustification::FullHeight && panelAt >= 0 &&
           columnAt >= 0 &&
           (side == DetailsPanePosition::Left ? panelAt < columnAt : panelAt > columnAt);
  };

  auto *settings = win->findChild<QAction *>(QStringLiteral("actionSettings"));
  auto *view = win->findChild<QMenu *>(QStringLiteral("menuView"));
  auto *showTree = win->findChild<QAction *>(QStringLiteral("actionShowCollectionTree"));
  QVERIFY(settings);
  QVERIFY(settings->isEnabled());
  QVERIFY(view);
  QVERIFY(showTree);
  QMenu *positionMenu = nullptr;
  for (QAction *action : view->actions()) {
    if (action->text() == QStringLiteral("Collection Tree Position")) {
      positionMenu = action->menu();
      break;
    }
  }
  QVERIFY(positionMenu);
  QAction *left = nullptr;
  QAction *right = nullptr;
  for (QAction *action : positionMenu->actions()) {
    if (action->text() == QStringLiteral("Left")) {
      left = action;
    } else if (action->text() == QStringLiteral("Right")) {
      right = action;
    }
  }
  QVERIFY(left);
  QVERIFY(right);

  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_VERIFY_WITH_TIMEOUT(hasSide(DetailsPanePosition::Right), 10000);
  QVERIFY(showTree->isChecked());

  auto verifyMenuSide = [&](DetailsPanePosition side) {
    // Showing the submenu refreshes its checkmarks for the active collection.
    positionMenu->popup(win->mapToGlobal(win->rect().center()));
    const auto hideMenu = qScopeGuard([positionMenu]() { positionMenu->hide(); });
    QVERIFY(positionMenu->isVisible());
    QCOMPARE(left->isChecked(), side == DetailsPanePosition::Left);
    QCOMPARE(right->isChecked(), side == DetailsPanePosition::Right);
  };
  verifyMenuSide(DetailsPanePosition::Right);

  auto useSidebarSettings = [&](bool changeToLeft) {
    bool interacted = false;
    // Run inside the modal Settings event loop opened by the action.
    QTimer interact;
    interact.setSingleShot(true);
    connect(&interact, &QTimer::timeout, win, [&]() {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      QVERIFY(dialog);
      // Close the dialog even if a widget assertion fails in this callback.
      const auto closeDialog = qScopeGuard([dialog]() {
        if (dialog->isVisible()) {
          dialog->done(QDialog::Rejected);
        }
      });
      auto *categories = dialog->findChild<QListWidget *>(QStringLiteral("categoryList"));
      QVERIFY(categories);
      const auto sidebar = categories->findItems(QStringLiteral("Sidebar"), Qt::MatchExactly);
      QCOMPARE(sidebar.size(), 1);
      categories->setCurrentItem(sidebar.constFirst());
      auto *side = dialog->findChild<QComboBox *>(QStringLiteral("treeSideComboBox"));
      QVERIFY(side);
      QVERIFY(side->isVisible());
      QCOMPARE(side->currentText(), QStringLiteral("Right"));
      if (changeToLeft) {
        const int leftIndex = side->findText(QStringLiteral("Left"));
        QVERIFY(leftIndex >= 0);
        QVERIFY(side->isEnabled());
        side->setCurrentIndex(leftIndex);
        auto *buttons = dialog->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
        QVERIFY(buttons);
        auto *ok = buttons->button(QDialogButtonBox::Ok);
        QVERIFY(ok);
        QVERIFY(ok->isEnabled());
        QTest::mouseClick(ok, Qt::LeftButton);
        QCOMPARE(dialog->result(), int(QDialog::Accepted));
      }
      interacted = true;
    });
    interact.start(0);
    settings->trigger();
    QVERIFY(interacted);
  };

  // Reload the sandbox INI independently at each step, including the baseline
  // so the first transition starts from a confirmed saved Right value.
  const auto savedSide = [name = cfg.name]() -> std::optional<DetailsPanePosition> {
    ApplicationContext readCtx;
    SettingsManager reader(&readCtx);
    QList<CollectionConfig> loaded;
    reader.loadCollections(loaded);
    for (const CollectionConfig &collection : loaded) {
      if (collection.name == name) {
        return collection.collectionTree.treePosition;
      }
    }
    return std::nullopt;
  };

  const auto initialSide = savedSide();
  QVERIFY(initialSide.has_value());
  QCOMPARE(*initialSide, DetailsPanePosition::Right);

  useSidebarSettings(true);
  QTRY_VERIFY(hasSide(DetailsPanePosition::Left));
  QVERIFY(showTree->isChecked());
  const auto savedLeft = savedSide();
  QVERIFY(savedLeft.has_value());
  QCOMPARE(*savedLeft, DetailsPanePosition::Left);

  verifyMenuSide(DetailsPanePosition::Left);
  QVERIFY(right->isEnabled());
  right->trigger();
  QTRY_VERIFY(hasSide(DetailsPanePosition::Right));
  QVERIFY(showTree->isChecked());
  // View-menu changes debounce the INI write after updating the live layout.
  QTRY_VERIFY(savedSide() == DetailsPanePosition::Right);
  useSidebarSettings(false);
}

void TestCollectionTreePanel::detailsPaneSide_isSharedBySidebarSettingsControls() {
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = DetailsPaneMode::Expand;
  cfg.sidebar.sidebarPosition = DetailsPanePosition::Right;
  cfg.sidebar.sidebarJustification = SidebarJustification::BelowToolbar;
  cfg.collectionTree.treeVisible = false;

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  auto *pane = win->findChild<DetailsPane *>(QStringLiteral("detailsPaneWidget"));
  auto *gridScroll = win->findChild<QWidget *>(QStringLiteral("itemScrollArea"));
  auto *settings = win->findChild<QAction *>(QStringLiteral("actionSettings"));
  const auto *contentRow = win->m_mainHorizontalLayout;
  QVERIFY(pane);
  QVERIFY(gridScroll);
  QVERIFY(settings);
  QVERIFY(contentRow);
  QVERIFY(win->m_sidebarRowLayout);

  auto hasDock = [&](DetailsPanePosition side) {
    const int index = win->m_currentCollectionIndex;
    if (index < 0 || index >= win->m_collections.size()) {
      return false;
    }
    const auto &active = win->m_collections.at(index);
    const int paneAt = contentRow->indexOf(pane);
    const int gridAt = contentRow->indexOf(gridScroll);
    return active.name == cfg.name && active.sidebar.sidebarPosition == side &&
           active.sidebar.sidebarMode == DetailsPaneMode::Expand &&
           active.sidebar.sidebarJustification == cfg.sidebar.sidebarJustification &&
           pane->isVisible() && paneAt >= 0 && gridAt >= 0 &&
           win->m_sidebarRowLayout->indexOf(pane) == -1 &&
           (side == DetailsPanePosition::Left ? paneAt < gridAt : paneAt > gridAt);
  };

  auto useSidebarSettings = [&](DetailsPanePosition from, DetailsPanePosition to,
                                const QString &controlId) {
    bool completed = false;
    // Interact once the Settings action enters its modal event loop.
    QTimer interact;
    interact.setSingleShot(true);
    connect(&interact, &QTimer::timeout, win, [&]() {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      const auto closeDialog = qScopeGuard([dialog]() {
        if (dialog && dialog->isVisible()) {
          dialog->done(QDialog::Rejected);
        }
      });
      QVERIFY(dialog);
      QCOMPARE(dialog->objectName(), QStringLiteral("SettingsDialog"));
      auto *categories = dialog->findChild<QListWidget *>(QStringLiteral("categoryList"));
      QVERIFY(categories);
      const auto sidebar = categories->findItems(
          QCoreApplication::translate("SettingsDialog", "Sidebar"), Qt::MatchExactly);
      QCOMPARE(sidebar.size(), 1);
      categories->setCurrentItem(sidebar.constFirst());

      for (const auto &id :
           {QStringLiteral("paneSideComboBox"), QStringLiteral("sidebarPositionComboBox")}) {
        auto *combo = dialog->findChild<QComboBox *>(id);
        QVERIFY(combo);
        QVERIFY(combo->isVisible());
        QVERIFY(combo->isEnabled());
        // Both controls use DetailsPanePosition ordinals as indexes.
        QCOMPARE(combo->currentIndex(), static_cast<int>(from));
      }
      if (from == to) {
        completed = true;
        return;
      }

      auto *combo = dialog->findChild<QComboBox *>(controlId);
      QVERIFY(combo);
      QTest::keyClick(combo, to == DetailsPanePosition::Left ? Qt::Key_Down : Qt::Key_Up);
      QCOMPARE(combo->currentIndex(), static_cast<int>(to));
      auto *buttons = dialog->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
      QVERIFY(buttons);
      auto *ok = buttons->button(QDialogButtonBox::Ok);
      QVERIFY(ok);
      QVERIFY(ok->isEnabled());
      QTest::mouseClick(ok, Qt::LeftButton);
      completed = dialog->result() == QDialog::Accepted;
    });
    interact.start(0);
    settings->trigger();
    return completed;
  };

  // Each check reloads the sandbox INI through an independent settings manager.
  const auto savedSide = [&cfg]() -> std::optional<DetailsPanePosition> {
    ApplicationContext readCtx;
    SettingsManager reader(&readCtx);
    QList<CollectionConfig> loaded;
    reader.loadCollections(loaded);
    for (const CollectionConfig &collection : loaded) {
      if (collection.name == cfg.name) {
        return collection.sidebar.sidebarPosition;
      }
    }
    return std::nullopt;
  };

  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_VERIFY_WITH_TIMEOUT(hasDock(DetailsPanePosition::Right), 10000);
  QTRY_VERIFY(settings->isEnabled());

  QVERIFY(useSidebarSettings(DetailsPanePosition::Right, DetailsPanePosition::Left,
                             QStringLiteral("paneSideComboBox")));
  QTRY_VERIFY(hasDock(DetailsPanePosition::Left));
  const auto savedLeft = savedSide();
  QVERIFY(savedLeft.has_value());
  QCOMPARE(*savedLeft, DetailsPanePosition::Left);

  QVERIFY(useSidebarSettings(DetailsPanePosition::Left, DetailsPanePosition::Right,
                             QStringLiteral("sidebarPositionComboBox")));
  QTRY_VERIFY(hasDock(DetailsPanePosition::Right));
  const auto savedRight = savedSide();
  QVERIFY(savedRight.has_value());
  QCOMPARE(*savedRight, DetailsPanePosition::Right);
  QVERIFY(useSidebarSettings(DetailsPanePosition::Right, DetailsPanePosition::Right, QString{}));
}

namespace {

/// One collection with its details pane docked Right, the starting point for
/// the Side/Position tests. Puts a video in @p mediaDir, since the window opens
/// only a collection that has something to show.
CollectionConfig rightDockedCollection(const QTemporaryDir &mediaDir) {
  QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
  if (!media.open(QIODevice::WriteOnly) || media.write("fake video bytes") != 16) {
    qFatal("failed to write the sample video");
  }
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = DetailsPaneMode::Expand;
  cfg.sidebar.sidebarPosition = DetailsPanePosition::Right;
  return cfg;
}

/// Opens Settings through its action, shows the page holding Side and Position
/// and runs @p interact inside the dialog's modal loop. A dialog that
/// @p interact leaves open is closed without saving. Returns false when the
/// dialog or its page did not appear.
bool useSidebarPage(MainWindow *win, const std::function<void(SettingsDialog *)> &interact) {
  auto *settings = win->findChild<QAction *>(QStringLiteral("actionSettings"));
  if (!settings) return false;
  bool shown = false;
  QTimer::singleShot(0, win, [&]() {
    auto *dialog = qobject_cast<SettingsDialog *>(QApplication::activeModalWidget());
    if (!dialog) return;
    const auto closeDialog = qScopeGuard([dialog]() {
      if (dialog->isVisible()) {
        dialog->done(QDialog::Rejected);
      }
    });
    const auto *pages = dialog->findChild<QStackedWidget *>(QStringLiteral("pageStack"));
    auto *page = dialog->findChild<QWidget *>(QStringLiteral("detailsPanePage"));
    auto *categories = dialog->findChild<QListWidget *>(QStringLiteral("categoryList"));
    if (!pages || !page || !categories) return;
    // A category row stores the index of the page it opens in Qt::UserRole.
    for (int row = 0; row < categories->count(); ++row) {
      if (categories->item(row)->data(Qt::UserRole).toInt() == pages->indexOf(page)) {
        categories->setCurrentRow(row);
      }
    }
    if (!page->isVisible()) return;
    shown = true;
    interact(dialog);
  });
  settings->trigger();
  return shown;
}

} // namespace

void TestCollectionTreePanel::detailsPaneSideControls_mirrorEachOtherWhileSettingsIsOpen() {
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  const CollectionConfig cfg = rightDockedCollection(mediaDir);
  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex >= 0, 10000);

  bool completed = false;
  QVERIFY(useSidebarPage(win, [&completed](SettingsDialog *dialog) {
    auto *side = dialog->findChild<QComboBox *>(QStringLiteral("paneSideComboBox"));
    auto *position = dialog->findChild<QComboBox *>(QStringLiteral("sidebarPositionComboBox"));
    auto *save = dialog->findChild<QPushButton *>(QStringLiteral("saveButton"));
    auto *widthLabel = dialog->findChild<QWidget *>(QStringLiteral("label_sidebarWidth"));
    auto *width = dialog->findChild<QWidget *>(QStringLiteral("sidebarWidthSpinBox"));
    auto *heightLabel = dialog->findChild<QWidget *>(QStringLiteral("label_sidebarHeight"));
    auto *height = dialog->findChild<QWidget *>(QStringLiteral("sidebarHeightSpinBox"));
    QVERIFY(side && position && save && widthLabel && width && heightLabel && height);
    QCOMPARE(side->currentIndex(), static_cast<int>(DetailsPanePosition::Right));
    QCOMPARE(position->currentIndex(), static_cast<int>(DetailsPanePosition::Right));
    QVERIFY(!save->isEnabled());

    QSignalSpy sideChanges(side, &QComboBox::currentIndexChanged);
    QSignalSpy positionChanges(position, &QComboBox::currentIndexChanged);
    for (QComboBox *edited : {side, position}) {
      const QComboBox *mirror = edited == side ? position : side;
      for (const auto value : {DetailsPanePosition::Left, DetailsPanePosition::Top,
                               DetailsPanePosition::Bottom, DetailsPanePosition::Right}) {
        sideChanges.clear();
        positionChanges.clear();
        edited->setCurrentIndex(static_cast<int>(value));
        QCOMPARE(mirror->currentIndex(), static_cast<int>(value));
        QCOMPARE(edited->currentIndex(), static_cast<int>(value));
        // One change each: the mirrored edit does not bounce back.
        QCOMPARE(sideChanges.count(), 1);
        QCOMPARE(positionChanges.count(), 1);

        const bool usesHeight =
            value == DetailsPanePosition::Top || value == DetailsPanePosition::Bottom;
        QCOMPARE(widthLabel->isVisible(), !usesHeight);
        QCOMPARE(width->isVisible(), !usesHeight);
        QCOMPARE(heightLabel->isVisible(), usesHeight);
        QCOMPARE(height->isVisible(), usesHeight);

        // Right is the loaded value, so only the others are unsaved changes.
        const bool edits = value != DetailsPanePosition::Right;
        QCOMPARE(dialog->hasUnsavedChanges(), edits);
        QCOMPARE(save->isEnabled(), edits);
      }
    }
    completed = true;
  }));
  QVERIFY(completed);
}

void TestCollectionTreePanel::detailsPaneSideControls_saveTheLastEdit_data() {
  QTest::addColumn<QString>("firstControl");
  QTest::addColumn<QString>("lastControl");
  QTest::addColumn<DetailsPanePosition>("saved");
  const QString side = QStringLiteral("paneSideComboBox");
  const QString position = QStringLiteral("sidebarPositionComboBox");
  QTest::newRow("side-then-position") << side << position << DetailsPanePosition::Bottom;
  QTest::newRow("position-then-side") << position << side << DetailsPanePosition::Top;
}

void TestCollectionTreePanel::detailsPaneSideControls_saveTheLastEdit() {
  QFETCH(QString, firstControl);
  QFETCH(QString, lastControl);
  QFETCH(DetailsPanePosition, saved);

  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  const CollectionConfig cfg = rightDockedCollection(mediaDir);
  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex >= 0, 10000);

  bool accepted = false;
  QVERIFY(useSidebarPage(win, [&](SettingsDialog *dialog) {
    auto *first = dialog->findChild<QComboBox *>(firstControl);
    auto *last = dialog->findChild<QComboBox *>(lastControl);
    auto *buttons = dialog->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
    QVERIFY(first && last && buttons);
    first->setCurrentIndex(static_cast<int>(DetailsPanePosition::Left));
    last->setCurrentIndex(static_cast<int>(saved));
    QTest::mouseClick(buttons->button(QDialogButtonBox::Ok), Qt::LeftButton);
    accepted = dialog->result() == QDialog::Accepted;
  }));
  QVERIFY(accepted);

  // Reload the sandbox INI through an independent settings manager.
  ApplicationContext readCtx;
  SettingsManager reader(&readCtx);
  QList<CollectionConfig> loaded;
  reader.loadCollections(loaded);
  QCOMPARE(loaded.size(), 1);
  QCOMPARE(loaded.constFirst().name, cfg.name);
  QCOMPARE(loaded.constFirst().sidebar.sidebarPosition, saved);
}

void TestCollectionTreePanel::detailsPaneFullHeight_preservesTopBottomAndOverlayPlacement_data() {
  QTest::addColumn<DetailsPanePosition>("position");
  QTest::addColumn<DetailsPaneMode>("mode");
  QTest::newRow("top-expand") << DetailsPanePosition::Top << DetailsPaneMode::Expand;
  QTest::newRow("bottom-expand") << DetailsPanePosition::Bottom << DetailsPaneMode::Expand;
  QTest::newRow("right-overlay") << DetailsPanePosition::Right << DetailsPaneMode::Overlay;
}

void TestCollectionTreePanel::detailsPaneFullHeight_preservesTopBottomAndOverlayPlacement() {
  QFETCH(DetailsPanePosition, position);
  QFETCH(DetailsPaneMode, mode);

  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  QVERIFY(SidebarAppearance{}.sidebarJustification != SidebarJustification::FullHeight);
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = mode;
  cfg.sidebar.sidebarPosition = position;
  cfg.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  cfg.collectionTree.treeVisible = false;

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  win->show();
  auto *pane = win->findChild<DetailsPane *>(QStringLiteral("detailsPaneWidget"));
  const auto *column = win->m_toolbarColumnLayout;
  const auto *contentRow = win->m_mainHorizontalLayout;
  const auto *outerRow = win->m_sidebarRowLayout;
  QVERIFY(pane);
  QVERIFY(column);
  QVERIFY(contentRow);
  QVERIFY(outerRow);
  QVERIFY(win->m_mainContentWidget);
  QVERIFY(win->m_itemsPage);

  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex >= 0 &&
                               win->m_currentCollectionIndex < win->m_collections.size() &&
                               win->m_itemsPage->isVisible() && pane->isVisible(),
                           10000);
  const auto &active = win->m_collections.at(win->m_currentCollectionIndex);
  QCOMPARE(active.name, cfg.name);
  QCOMPARE(active.sidebar.sidebarVisible, true);
  QCOMPARE(active.sidebar.sidebarMode, mode);
  QCOMPARE(active.sidebar.sidebarPosition, position);
  QCOMPARE(active.sidebar.sidebarJustification, SidebarJustification::FullHeight);

  QCOMPARE(outerRow->indexOf(pane), -1);
  QCOMPARE(contentRow->indexOf(pane), -1);
  const int paneAt = column->indexOf(pane);
  if (mode == DetailsPaneMode::Overlay) {
    QCOMPARE(pane->parentWidget(), win->m_itemsPage);
    QCOMPARE(paneAt, -1);
  } else {
    const int contentAt = column->indexOf(win->m_mainContentWidget);
    QVERIFY(contentAt >= 0);
    QVERIFY(paneAt >= 0);
    if (position == DetailsPanePosition::Top) {
      QVERIFY(paneAt < contentAt);
    } else {
      QVERIFY(paneAt > contentAt);
    }
  }
}

void TestCollectionTreePanel::detailsPaneJustification_movesBetweenRowsThroughSidebarSettings() {
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  cfg.sidebar.sidebarVisible = true;
  cfg.sidebar.sidebarMode = DetailsPaneMode::Expand;
  cfg.sidebar.sidebarPosition = DetailsPanePosition::Right;
  cfg.sidebar.sidebarJustification = SidebarJustification::BelowToolbar;
  cfg.collectionTree.treeVisible = false;

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  auto *pane = win->findChild<DetailsPane *>(QStringLiteral("detailsPaneWidget"));
  auto *gridScroll = win->findChild<QWidget *>(QStringLiteral("itemScrollArea"));
  auto *settings = win->findChild<QAction *>(QStringLiteral("actionSettings"));
  const auto *outerRow = win->m_sidebarRowLayout;
  const auto *contentRow = win->m_mainHorizontalLayout;
  const auto *column = win->m_toolbarColumnWidget;
  QVERIFY(pane);
  QVERIFY(gridScroll);
  QVERIFY(settings);
  QVERIFY(outerRow);
  QVERIFY(contentRow);
  QVERIFY(column);

  auto verifyDock = [&](SidebarJustification justification) {
    const bool fullHeight = justification == SidebarJustification::FullHeight;
    const auto *dockRow = fullHeight ? outerRow : contentRow;
    const auto *otherRow = fullHeight ? contentRow : outerRow;
    const QWidget *neighbor = fullHeight ? column : gridScroll;
    QTRY_VERIFY_WITH_TIMEOUT(pane->isVisible() && dockRow->indexOf(pane) >= 0, 10000);
    const int index = win->m_currentCollectionIndex;
    QVERIFY(index >= 0 && index < win->m_collections.size());
    const auto &active = win->m_collections.at(index);
    QCOMPARE(active.name, cfg.name);
    QCOMPARE(active.sidebar.sidebarJustification, justification);
    QCOMPARE(active.sidebar.sidebarPosition, cfg.sidebar.sidebarPosition);
    QVERIFY(dockRow->indexOf(neighbor) >= 0);
    QVERIFY(dockRow->indexOf(pane) > dockRow->indexOf(neighbor));
    QCOMPARE(otherRow->indexOf(pane), -1);
  };

  auto applyJustification = [&](SidebarJustification from, SidebarJustification to) {
    bool accepted = false;
    // Run the interaction in the modal event loop opened by the Settings action.
    QTimer interact;
    interact.setSingleShot(true);
    connect(&interact, &QTimer::timeout, win, [&]() {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      const auto closeDialog = qScopeGuard([dialog]() {
        if (dialog && dialog->isVisible()) {
          dialog->done(QDialog::Rejected);
        }
      });
      QVERIFY(dialog);
      QCOMPARE(dialog->objectName(), QStringLiteral("SettingsDialog"));
      auto *categories = dialog->findChild<QListWidget *>(QStringLiteral("categoryList"));
      QVERIFY(categories);
      const auto sidebar = categories->findItems(
          QCoreApplication::translate("SettingsDialog", "Sidebar"), Qt::MatchExactly);
      QCOMPARE(sidebar.size(), 1);
      categories->setCurrentItem(sidebar.constFirst());
      auto *combo = dialog->findChild<QComboBox *>(QStringLiteral("paneJustificationComboBox"));
      QVERIFY(combo);
      QVERIFY(combo->isVisible());
      QVERIFY(combo->isEnabled());
      // The control uses enum ordinals as indexes and has no item data.
      QCOMPARE(combo->currentIndex(), static_cast<int>(from));
      QVERIFY(static_cast<int>(to) < combo->count());
      combo->setCurrentIndex(static_cast<int>(to));
      auto *buttons = dialog->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
      QVERIFY(buttons);
      auto *ok = buttons->button(QDialogButtonBox::Ok);
      QVERIFY(ok);
      QVERIFY(ok->isEnabled());
      QTest::mouseClick(ok, Qt::LeftButton);
      accepted = dialog->result() == QDialog::Accepted;
    });
    interact.start(0);
    settings->trigger();
    return accepted;
  };

  // Reload the sandbox INI independently of the window after each save.
  const auto savedJustification = [name = cfg.name]() -> std::optional<SidebarJustification> {
    ApplicationContext readCtx;
    SettingsManager reader(&readCtx);
    QList<CollectionConfig> loaded;
    reader.loadCollections(loaded);
    for (const CollectionConfig &collection : loaded) {
      if (collection.name == name) {
        return collection.sidebar.sidebarJustification;
      }
    }
    return std::nullopt;
  };

  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_VERIFY_WITH_TIMEOUT(win->m_currentCollectionIndex >= 0, 10000);
  QTRY_VERIFY(settings->isEnabled());
  verifyDock(SidebarJustification::BelowToolbar);
  const auto savedBaseline = savedJustification();
  QVERIFY(savedBaseline.has_value());
  QCOMPARE(*savedBaseline, SidebarJustification::BelowToolbar);

  QVERIFY(applyJustification(SidebarJustification::BelowToolbar, SidebarJustification::FullHeight));
  verifyDock(SidebarJustification::FullHeight);
  const auto savedFullHeight = savedJustification();
  QVERIFY(savedFullHeight.has_value());
  QCOMPARE(*savedFullHeight, SidebarJustification::FullHeight);

  QVERIFY(applyJustification(SidebarJustification::FullHeight, SidebarJustification::BelowToolbar));
  verifyDock(SidebarJustification::BelowToolbar);
  const auto savedBelowToolbar = savedJustification();
  QVERIFY(savedBelowToolbar.has_value());
  QVERIFY(*savedBelowToolbar != SidebarJustification::FullHeight);
  QCOMPARE(*savedBelowToolbar, SidebarJustification::BelowToolbar);
}

void TestCollectionTreePanel::navigationJustification_movesBetweenRowsThroughSidebarSettings() {
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  {
    QFile media(QDir(mediaDir.path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Clips");
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("mp4")};
  cfg.collectionTree.treeVisible = true;
  cfg.collectionTree.treeMode = DetailsPaneMode::Expand;
  cfg.collectionTree.treePosition = DetailsPanePosition::Right;
  cfg.collectionTree.treeJustification = SidebarJustification::BelowToolbar;

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  auto *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  auto *gridScroll = win->findChild<QWidget *>(QStringLiteral("itemScrollArea"));
  auto *settings = win->findChild<QAction *>(QStringLiteral("actionSettings"));
  auto *showTree = win->findChild<QAction *>(QStringLiteral("actionShowCollectionTree"));
  const auto *outerRow = win->m_sidebarRowLayout;
  const auto *contentRow = win->m_mainHorizontalLayout;
  const auto *column = win->m_toolbarColumnWidget;
  QVERIFY(panel);
  QVERIFY(gridScroll);
  QVERIFY(settings);
  QVERIFY(showTree);
  QVERIFY(outerRow);
  QVERIFY(contentRow);
  QVERIFY(column);

  auto hasDock = [&](SidebarJustification justification) {
    const int index = win->m_currentCollectionIndex;
    if (index < 0 || index >= win->m_collections.size() || !panel->isVisible()) {
      return false;
    }
    const auto &active = win->m_collections.at(index);
    const auto &tree = active.collectionTree;
    const bool fullHeight = justification == SidebarJustification::FullHeight;
    const auto *dockRow = fullHeight ? outerRow : contentRow;
    const auto *otherRow = fullHeight ? contentRow : outerRow;
    const int neighborAt = dockRow->indexOf(fullHeight ? column : gridScroll);
    return active.name == cfg.name && tree.treeJustification == justification &&
           tree.treePosition == cfg.collectionTree.treePosition && neighborAt >= 0 &&
           dockRow->indexOf(panel) > neighborAt && otherRow->indexOf(panel) == -1;
  };

  auto applyJustification = [&](SidebarJustification from, SidebarJustification to) {
    bool accepted = false;
    // Interact inside the modal event loop started by the Settings action.
    QTimer interact;
    interact.setSingleShot(true);
    connect(&interact, &QTimer::timeout, win, [&]() {
      auto *modal = QApplication::activeModalWidget();
      auto *dialog = qobject_cast<QDialog *>(modal);
      const auto closeDialog = qScopeGuard([modal, dialog]() {
        if (modal && modal->isVisible()) {
          if (dialog) {
            dialog->done(QDialog::Rejected);
          } else {
            modal->close();
          }
        }
      });
      QVERIFY(dialog);
      QCOMPARE(dialog->objectName(), QStringLiteral("SettingsDialog"));
      auto *categories = dialog->findChild<QListWidget *>(QStringLiteral("categoryList"));
      QVERIFY(categories);
      const auto sidebar = categories->findItems(
          QCoreApplication::translate("SettingsDialog", "Sidebar"), Qt::MatchExactly);
      QCOMPARE(sidebar.size(), 1);
      categories->setCurrentItem(sidebar.constFirst());
      auto *combo = dialog->findChild<QComboBox *>(QStringLiteral("treeJustificationComboBox"));
      QVERIFY(combo);
      QVERIFY(combo->isVisible());
      QVERIFY(combo->isEnabled());
      // The UI stores justification as enum ordinals in the combo box indexes.
      QCOMPARE(combo->currentIndex(), static_cast<int>(from));
      QVERIFY(static_cast<int>(to) < combo->count());
      combo->setCurrentIndex(static_cast<int>(to));
      auto *buttons = dialog->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
      QVERIFY(buttons);
      auto *ok = buttons->button(QDialogButtonBox::Ok);
      QVERIFY(ok);
      QVERIFY(ok->isEnabled());
      QTest::mouseClick(ok, Qt::LeftButton);
      accepted = dialog->result() == QDialog::Accepted;
    });
    interact.start(0);
    settings->trigger();
    return accepted;
  };

  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_VERIFY_WITH_TIMEOUT(hasDock(SidebarJustification::BelowToolbar), 10000);
  QTRY_VERIFY(settings->isEnabled());

  const QString iniPath = QDir(fixture.sandboxConfigPath()).filePath("kartend/kartend.cfg");
  const auto verifySavedJustification = [&](const QString &expected) {
    // Parse a fresh disk snapshot to bypass QSettings' cache for the live path.
    const QFileInfo ini(iniPath);
    QVERIFY(ini.isFile());
    QVERIFY(!ini.isSymLink());
    QTemporaryDir snapshot;
    QVERIFY(snapshot.isValid());
    const QString snapshotPath = QDir(snapshot.path()).filePath("kartend.cfg");
    QVERIFY(QFile::copy(iniPath, snapshotPath));
    QSettings saved(snapshotPath, SettingsUtils::getFormat());
    saved.beginGroup(cfg.name);
    const auto *key = kartend::settings::keys::kCollectionTreeJustification;
    QVERIFY(saved.contains(key));
    QCOMPARE(saved.status(), QSettings::NoError);
    QCOMPARE(saved.value(key).toString(), expected);
  };

  QVERIFY(applyJustification(SidebarJustification::BelowToolbar, SidebarJustification::FullHeight));
  QTRY_VERIFY(hasDock(SidebarJustification::FullHeight));
  QVERIFY(showTree->isChecked());
  verifySavedJustification(QStringLiteral("full-height"));
  if (QTest::currentTestFailed()) return;

  QVERIFY(applyJustification(SidebarJustification::FullHeight, SidebarJustification::BelowToolbar));
  QTRY_VERIFY(hasDock(SidebarJustification::BelowToolbar));
  QVERIFY(showTree->isChecked());
  verifySavedJustification(QStringLiteral("below-toolbar"));
}

void TestCollectionTreePanel::justification_roundTripsPerCollectionThroughIni() {
  // Two collections with distinct names and media directories, so each owns
  // its own INI group.
  QTemporaryDir paneFullDir;
  QTemporaryDir navFullDir;
  QVERIFY(paneFullDir.isValid());
  QVERIFY(navFullDir.isValid());
  const QString paneFullName = QStringLiteral("Pane Full Height");
  const QString navFullName = QStringLiteral("Nav Full Height");

  // "Pane Full Height" seeds BOTH panels away from their struct defaults
  // (pane default below-toolbar, tree default full-height), so a reader that
  // ignored the keys and fell back to defaults fails on it. "Nav Full Height"
  // carries the opposite pair, so one collection's values leaking into or
  // overwriting the other's fails on one of the two.
  QVERIFY(SidebarAppearance{}.sidebarJustification != SidebarJustification::FullHeight);
  QVERIFY(CollectionTreeSettings{}.treeJustification != SidebarJustification::BelowToolbar);

  CollectionConfig paneFull;
  paneFull.name = paneFullName;
  paneFull.type = QStringLiteral("video");
  paneFull.mediaDirectory = paneFullDir.path();
  paneFull.extensions = QStringList{QStringLiteral("mp4")};
  paneFull.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  paneFull.collectionTree.treeJustification = SidebarJustification::BelowToolbar;

  CollectionConfig navFull;
  navFull.name = navFullName;
  navFull.type = QStringLiteral("video");
  navFull.mediaDirectory = navFullDir.path();
  navFull.extensions = QStringList{QStringLiteral("mp4")};
  navFull.sidebar.sidebarJustification = SidebarJustification::BelowToolbar;
  navFull.collectionTree.treeJustification = SidebarJustification::FullHeight;

  // Both saved together through the real saveCollections path into the
  // fixture's sandbox INI (real on-disk SQLite sandbox, never the user's).
  KartendTest::MainWindowFixture fixture([&paneFull, &navFull]() {
    ApplicationContext seedCtx; // saveCollections never reads ctx
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({paneFull, navFull}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  QVERIFY(fixture.window());

  // Read back from disk through a fresh production reader: neither the
  // source objects nor the seeding or window's SettingsManager instance.
  ApplicationContext readCtx;
  SettingsManager reader(&readCtx);
  QList<CollectionConfig> loaded;
  reader.loadCollections(loaded);
  QCOMPARE(loaded.size(), 2);

  // Looked up by name: the order collections load in is not part of this.
  const auto findByName = [&loaded](const QString &name) -> const CollectionConfig * {
    for (const CollectionConfig &c : loaded) {
      if (c.name == name) return &c;
    }
    return nullptr;
  };
  const CollectionConfig *loadedPaneFull = findByName(paneFullName);
  const CollectionConfig *loadedNavFull = findByName(navFullName);
  QVERIFY2(loadedPaneFull, "the first collection must load back under its own name");
  QVERIFY2(loadedNavFull, "the second collection must load back under its own name");

  QCOMPARE(loadedPaneFull->sidebar.sidebarJustification, SidebarJustification::FullHeight);
  QCOMPARE(loadedPaneFull->collectionTree.treeJustification, SidebarJustification::BelowToolbar);
  QCOMPARE(loadedNavFull->sidebar.sidebarJustification, SidebarJustification::BelowToolbar);
  QCOMPARE(loadedNavFull->collectionTree.treeJustification, SidebarJustification::FullHeight);
}

void TestCollectionTreePanel::justification_switchingCollectionsRestoresPanelRows() {
  QTemporaryDir paneFullDir;
  QTemporaryDir navFullDir;
  QVERIFY(paneFullDir.isValid());
  QVERIFY(navFullDir.isValid());
  for (const auto *dir : {&paneFullDir, &navFullDir}) {
    QFile media(QDir(dir->path()).filePath(QStringLiteral("clip.mp4")));
    QVERIFY(media.open(QIODevice::WriteOnly));
    QCOMPARE(media.write("fake video bytes"), 16);
  }

  CollectionConfig paneFull;
  paneFull.name = QStringLiteral("Pane Full Height");
  paneFull.type = QStringLiteral("video");
  paneFull.mediaDirectory = paneFullDir.path();
  paneFull.extensions = QStringList{QStringLiteral("mp4")};
  paneFull.sidebar.sidebarVisible = true;
  paneFull.sidebar.sidebarMode = DetailsPaneMode::Expand;
  paneFull.sidebar.sidebarPosition = DetailsPanePosition::Right;
  paneFull.sidebar.sidebarJustification = SidebarJustification::FullHeight;
  paneFull.collectionTree.treeVisible = true;
  paneFull.collectionTree.treeMode = DetailsPaneMode::Expand;
  paneFull.collectionTree.treePosition = DetailsPanePosition::Right;
  paneFull.collectionTree.treeJustification = SidebarJustification::BelowToolbar;

  CollectionConfig navFull = paneFull;
  navFull.name = QStringLiteral("Navigation Full Height");
  navFull.mediaDirectory = navFullDir.path();
  navFull.sidebar.sidebarJustification = SidebarJustification::BelowToolbar;
  navFull.collectionTree.treeJustification = SidebarJustification::FullHeight;

  KartendTest::MainWindowFixture fixture([&]() {
    ApplicationContext seedCtx;
    SettingsManager seedSettings(&seedCtx);
    // Start in B so every activation in A → B → A changes collections.
    GeneralSettings settings;
    settings.startup.firstRunComplete = true;
    settings.startup.startupCollection = navFull.name;
    if (seedSettings.saveGeneralSettings(settings).isError() ||
        seedSettings.saveCollections({paneFull, navFull}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  QVERIFY(win);
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  auto *panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
  auto *pane = win->findChild<DetailsPane *>();
  const auto *outerRow = win->m_sidebarRowLayout;
  const auto *contentRow = win->m_mainHorizontalLayout;
  QVERIFY(tree);
  QVERIFY(panel);
  QVERIFY(pane);
  QVERIFY(outerRow);
  QVERIFY(contentRow);

  const auto activeName = [win]() {
    const int index = win->m_currentCollectionIndex;
    return index >= 0 && index < win->m_collections.size() ? win->m_collections.at(index).name
                                                           : QString{};
  };
  win->show();
  QVERIFY(QTest::qWaitForWindowExposed(win));
  QTRY_COMPARE_WITH_TIMEOUT(activeName(), navFull.name, 10000);

  for (const auto *expected : {&paneFull, &navFull, &paneFull}) {
    const auto findItems = [&]() { return tree->findItems(expected->name, Qt::MatchExactly); };
    QTRY_COMPARE(findItems().size(), 1);
    tree->itemActivated(findItems().constFirst(), 0);
    QTRY_COMPARE(activeName(), expected->name);

    const bool paneFullHeight =
        expected->sidebar.sidebarJustification == SidebarJustification::FullHeight;
    const auto *paneRow = paneFullHeight ? outerRow : contentRow;
    const auto *navRow = paneFullHeight ? contentRow : outerRow;
    QTRY_VERIFY(pane->isVisible() && panel->isVisible() && paneRow->indexOf(pane) >= 0 &&
                navRow->indexOf(panel) >= 0 && paneRow->indexOf(panel) == -1 &&
                navRow->indexOf(pane) == -1);
  }
}

namespace {
const QString kFirst = QStringLiteral("First");
const QString kSecond = QStringLiteral("Second");
const QString kThird = QStringLiteral("Third");
const QString kPlaylists = QStringLiteral("Playlists");

/// Kartend-jdu7f: a real window, open on "First", whose three collections all
/// have different sidebar widths. The pinned header covers the row of "First",
/// so the tests press beside "Second" and click "Third". Mouse events go to the
/// tree's viewport, which is where Qt delivers them.
class SidebarEdgeWindow {
public:
  using Adjust = std::function<void(QList<CollectionConfig> &)>;

  /// @p adjust may edit the collections before they are saved.
  explicit SidebarEdgeWindow(const Adjust &adjust = {}) {
    QList<CollectionConfig> seeded;
    int width = 220;
    for (const QString &name : {kFirst, kSecond, kThird}) {
      QDir(m_media.path()).mkdir(name);
      CollectionConfig cfg;
      cfg.name = name;
      cfg.type = QStringLiteral("video");
      cfg.mediaDirectory = QDir(m_media.path()).filePath(name);
      cfg.extensions = QStringList{QStringLiteral("mp4")};
      QFile clip(QDir(cfg.mediaDirectory).filePath(QStringLiteral("clip.mp4")));
      if (!clip.open(QIODevice::WriteOnly) || clip.write("fake video bytes") != 16) {
        qFatal("failed to write the sample media");
      }
      cfg.collectionTree.treeVisible = true;
      cfg.collectionTree.treeWidth = width;
      width += 40;
      seeded.append(cfg);
    }
    if (adjust) adjust(seeded);
    m_fixture = std::make_unique<KartendTest::MainWindowFixture>([&seeded]() {
      ApplicationContext seedCtx;
      SettingsManager seedSettings(&seedCtx);
      GeneralSettings settings;
      settings.startup.firstRunComplete = true;
      settings.startup.startupCollection = kFirst;
      if (seedSettings.saveGeneralSettings(settings).isError() ||
          seedSettings.saveCollections(seeded).isError()) {
        qFatal("failed to seed the sandbox collection INI");
      }
    });
  }

  /// Shows the window and waits for "First", every row and the final layout.
  [[nodiscard]] bool open() {
    win = m_fixture->window();
    if (!win) return false;
    controller = win->findChild<CollectionTreeController *>();
    panel = win->findChild<QWidget *>(QStringLiteral("collectionTreePanel"));
    tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
    if (!controller || !panel || !tree) return false;
    // The window's own wiring, plus a count of the save requests.
    CollectionTreeControllerSetup setup;
    setup.ctx = &win->getAppContext();
    setup.mainLayout = win->m_mainHorizontalLayout;
    setup.panelParent = win->m_mainContentWidget;
    setup.fullHeightLayout = win->m_sidebarRowLayout;
    setup.toolbarColumnWidget = win->m_toolbarColumnWidget;
    setup.persistCollections = [this]() {
      ++saves;
      win->requestDebouncedCollectionsSave();
    };
    controller->setupReferences(setup);

    win->show();
    if (!QTest::qWaitForWindowExposed(win)) return false;
    return QTest::qWaitFor(
        [this]() {
          return activeName() == kFirst && row(kSecond) && row(kThird) && row(kPlaylists) &&
                 panel->isVisible() && panel->width() == widths().value(kFirst) &&
                 tree->width() == panel->width() && usable(besideRow(kSecond)) &&
                 usable(onRow(kThird));
        },
        10000);
  }

  [[nodiscard]] QString activeName() const {
    const int index = win->m_currentCollectionIndex;
    return index >= 0 && index < win->m_collections.size() ? win->m_collections.at(index).name
                                                           : QString{};
  }
  [[nodiscard]] bool waitForActive(const QString &name) const {
    return QTest::qWaitFor([&]() { return activeName() == name; }, 10000);
  }
  [[nodiscard]] QMap<QString, int> widths() const {
    QMap<QString, int> result;
    for (const CollectionConfig &cfg : win->m_collections) {
      result[cfg.name] = cfg.collectionTree.treeWidth;
    }
    return result;
  }
  [[nodiscard]] int indexOf(const QString &name) const {
    for (int i = 0; i < win->m_collections.size(); ++i) {
      if (win->m_collections.at(i).name == name) return i;
    }
    return -1;
  }

  [[nodiscard]] QTreeWidgetItem *row(const QString &name) const {
    const QList<QTreeWidgetItem *> found = tree->findItems(name, Qt::MatchExactly);
    return found.size() == 1 ? found.constFirst() : nullptr;
  }
  [[nodiscard]] QPoint onRow(const QString &name) const {
    return {tree->viewport()->width() / 2, tree->visualItemRect(row(name)).center().y()};
  }
  /// In the drag zone, level with the row @p name.
  [[nodiscard]] QPoint besideRow(const QString &name) const { return inZone(onRow(name).y()); }
  [[nodiscard]] QPoint inZone(int y) const {
    const bool right = controller->activeDockPosition() == DetailsPanePosition::Right;
    return {right ? 3 : tree->viewport()->width() - 3, y};
  }
  /// On screen, and not under the pinned header.
  [[nodiscard]] bool usable(const QPoint &pos) const {
    return tree->viewport()->rect().contains(pos) && !tree->viewport()->childAt(pos);
  }

  void send(QEvent::Type type, const QPoint &pos, Qt::MouseButton button, Qt::MouseButtons held,
            QWidget *target = nullptr) const {
    QWidget *receiver = target ? target : tree->viewport();
    QMouseEvent event(type, QPointF(pos), QPointF(receiver->mapToGlobal(pos)), button, held,
                      Qt::NoModifier);
    QApplication::sendEvent(receiver, &event);
  }
  void press(const QPoint &pos, Qt::MouseButton button = Qt::LeftButton) const {
    send(QEvent::MouseButtonPress, pos, button, button);
  }
  void release(const QPoint &pos, Qt::MouseButton button = Qt::LeftButton) const {
    send(QEvent::MouseButtonRelease, pos, button, Qt::NoButton);
  }
  void doubleClick(const QPoint &pos) const {
    send(QEvent::MouseButtonDblClick, pos, Qt::LeftButton, Qt::LeftButton);
  }
  void dragTo(const QPoint &pos) const {
    send(QEvent::MouseMove, pos, Qt::NoButton, Qt::LeftButton);
  }
  void click(const QPoint &pos) const {
    press(pos);
    release(pos);
  }

  MainWindow *win = nullptr;
  CollectionTreeController *controller = nullptr;
  QWidget *panel = nullptr;
  QTreeWidget *tree = nullptr;
  int saves = 0;

private:
  QTemporaryDir m_media;
  std::unique_ptr<KartendTest::MainWindowFixture> m_fixture;
};
} // namespace

void TestCollectionTreePanel::sidebarEdge_rightPressLeavesTheNextRowClickAlone() {
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  const QMap<QString, int> before = edge.widths();
  QVERIFY(before.value(kFirst) != before.value(kThird));

  const QPoint pos = edge.besideRow(kSecond);
  edge.press(pos, Qt::RightButton);
  // The platform follows a right press with a context menu event. The menu runs
  // its own event loop and takes the release, so close it from a timer.
  bool menuOpened = false;
  QTimer closer;
  connect(&closer, &QTimer::timeout, &closer, [&]() {
    if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
      menuOpened = true;
      menu->close();
    }
  });
  closer.start(10);
  QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, pos,
                              edge.tree->viewport()->mapToGlobal(pos));
  QApplication::sendEvent(edge.tree->viewport(), &menuEvent);
  closer.stop();
  QVERIFY2(menuOpened, "a right press beside a row must still open the row's menu");

  edge.click(edge.onRow(kThird));
  QVERIFY2(edge.waitForActive(kThird), "the click after the right press must open its row");
  QCOMPARE(edge.widths(), before);
  QCOMPARE(edge.saves, 0);
}

void TestCollectionTreePanel::sidebarEdge_rightClickWithoutMenuSavesNothing_data() {
  QTest::addColumn<bool>("overHeading");
  QTest::newRow("Playlists heading") << true;
  QTest::newRow("empty area") << false;
}

void TestCollectionTreePanel::sidebarEdge_rightClickWithoutMenuSavesNothing() {
  QFETCH(bool, overHeading);
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  const QMap<QString, int> before = edge.widths();

  const QPoint pos =
      overHeading ? edge.besideRow(kPlaylists) : edge.inZone(edge.tree->viewport()->height() - 5);
  QVERIFY(edge.usable(pos));
  QCOMPARE(edge.tree->itemAt(pos), overHeading ? edge.row(kPlaylists) : nullptr);
  edge.press(pos, Qt::RightButton);
  edge.release(pos, Qt::RightButton);

  QCOMPARE(edge.widths(), before);
  QCOMPARE(edge.saves, 0);
  QCOMPARE(edge.panel->width(), before.value(kFirst));
}

void TestCollectionTreePanel::sidebarEdge_togglingThePanelMidDragDropsTheDrag() {
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  const QMap<QString, int> before = edge.widths();

  const QPoint start = edge.besideRow(kSecond);
  edge.press(start);
  edge.dragTo(start + QPoint(30, 0));
  QCOMPARE(edge.panel->width(), before.value(kFirst) + 30);
  edge.controller->toggleVisible();
  QVERIFY(!edge.panel->isVisible());
  edge.controller->toggleVisible();
  QVERIFY(edge.panel->isVisible());

  edge.click(edge.onRow(kThird));
  QVERIFY2(edge.waitForActive(kThird), "the click after the interrupted drag must open its row");
  QCOMPARE(edge.widths(), before);
}

void TestCollectionTreePanel::sidebarEdge_doubleClickDragsInsteadOfOpeningTheRow() {
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  // Every way a row opens starts with one of these two signals.
  const QSignalSpy clicked(edge.tree, &QTreeWidget::itemClicked);
  const QSignalSpy activated(edge.tree, &QTreeWidget::itemActivated);
  const int startWidth = edge.panel->width();
  const QPoint pos = edge.besideRow(kSecond);

  edge.click(pos);
  edge.doubleClick(pos);
  edge.release(pos);
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(activated.count(), 0);
  QCOMPARE(edge.activeName(), kFirst);
  QCOMPARE(edge.panel->width(), startWidth);

  edge.click(pos);
  edge.doubleClick(pos);
  edge.dragTo(pos + QPoint(40, 0));
  QCOMPARE(edge.panel->width(), startWidth + 40);
  edge.release(pos + QPoint(40, 0));
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(activated.count(), 0);
  QCOMPARE(edge.activeName(), kFirst);
  QCOMPARE(edge.widths().value(kThird), startWidth + 40);
}

void TestCollectionTreePanel::sidebarEdge_leftDragResizesAndSavesEveryCollection_data() {
  QTest::addColumn<DetailsPanePosition>("side");
  QTest::newRow("left") << DetailsPanePosition::Left;
  QTest::newRow("right") << DetailsPanePosition::Right;
}

void TestCollectionTreePanel::sidebarEdge_leftDragResizesAndSavesEveryCollection() {
  QFETCH(DetailsPanePosition, side);
  SidebarEdgeWindow edge([side](QList<CollectionConfig> &collections) {
    for (CollectionConfig &cfg : collections) {
      cfg.collectionTree.treePosition = side;
    }
  });
  QVERIFY(edge.open());
  const int settled = edge.panel->width() + 50;
  const QPoint start = edge.besideRow(kSecond);
  const QPoint end = start + QPoint(side == DetailsPanePosition::Right ? -50 : 50, 0);

  edge.press(start);
  edge.dragTo(end);
  QCOMPARE(edge.panel->width(), settled);
  QCOMPARE(edge.saves, 0);
  edge.release(end);
  QCOMPARE(edge.panel->width(), settled);
  QCOMPARE(edge.saves, 1);
  const QMap<QString, int> live = edge.widths();
  for (const QString &name : {kFirst, kSecond, kThird}) {
    QCOMPARE(live.value(name), settled);
  }

  // The debounced save reaches the INI for all three.
  QTRY_VERIFY_WITH_TIMEOUT(([settled]() {
                             ApplicationContext readCtx;
                             SettingsManager reader(&readCtx);
                             QList<CollectionConfig> saved;
                             reader.loadCollections(saved);
                             return saved.size() == 3 &&
                                    std::all_of(saved.cbegin(), saved.cend(),
                                                [settled](const CollectionConfig &cfg) {
                                                  return cfg.collectionTree.treeWidth == settled;
                                                });
                           }()),
                           10000);

  // The drag is over: a click opens its row.
  edge.click(edge.onRow(kThird));
  QVERIFY(edge.waitForActive(kThird));
}

void TestCollectionTreePanel::sidebarEdge_onlyTheLeftReleaseEndsTheDrag() {
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  const QMap<QString, int> before = edge.widths();
  const QPoint start = edge.besideRow(kSecond);

  edge.press(start);
  edge.dragTo(start + QPoint(20, 0));
  edge.send(QEvent::MouseButtonRelease, start + QPoint(20, 0), Qt::RightButton, Qt::LeftButton);
  QCOMPARE(edge.widths(), before);
  QCOMPARE(edge.saves, 0);
  edge.dragTo(start + QPoint(35, 0));
  QCOMPARE(edge.panel->width(), before.value(kFirst) + 35);
  edge.release(start + QPoint(35, 0));
  QCOMPARE(edge.widths().value(kThird), before.value(kFirst) + 35);
  QCOMPARE(edge.saves, 1);
}

void TestCollectionTreePanel::sidebarEdge_otherPressMidDragDropsTheDrag_data() {
  QTest::addColumn<QEvent::Type>("type");
  QTest::addColumn<Qt::MouseButton>("button");
  QTest::addColumn<QString>("where");
  QTest::newRow("left press on a row")
      << QEvent::MouseButtonPress << Qt::LeftButton << QStringLiteral("row");
  QTest::newRow("right press on a row")
      << QEvent::MouseButtonPress << Qt::RightButton << QStringLiteral("row");
  QTest::newRow("middle press in the zone")
      << QEvent::MouseButtonPress << Qt::MiddleButton << QStringLiteral("zone");
  QTest::newRow("right double click in the zone")
      << QEvent::MouseButtonDblClick << Qt::RightButton << QStringLiteral("zone");
  QTest::newRow("left double click on a row")
      << QEvent::MouseButtonDblClick << Qt::LeftButton << QStringLiteral("row");
  QTest::newRow("left press on the pinned header")
      << QEvent::MouseButtonPress << Qt::LeftButton << QStringLiteral("header");
}

void TestCollectionTreePanel::sidebarEdge_otherPressMidDragDropsTheDrag() {
  QFETCH(QEvent::Type, type);
  QFETCH(Qt::MouseButton, button);
  QFETCH(QString, where);
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  const QMap<QString, int> before = edge.widths();

  const QPoint start = edge.besideRow(kSecond);
  edge.press(start);
  edge.dragTo(start + QPoint(30, 0));
  const int dragged = edge.panel->width();
  QCOMPARE(dragged, before.value(kFirst) + 30);

  const QSignalSpy clicked(edge.tree, &QTreeWidget::itemClicked);
  QWidget *header = nullptr;
  QPoint pos = where == QLatin1String("zone") ? start : edge.onRow(kSecond);
  if (where == QLatin1String("header")) {
    pos = QPoint(20, 5);
    header = edge.tree->viewport()->childAt(pos);
    QVERIFY(header);
  }
  edge.send(type, pos, button, button, header);
  edge.send(QEvent::MouseMove, pos + QPoint(9, 0), Qt::NoButton, Qt::LeftButton, header);
  QCOMPARE(edge.panel->width(), dragged);
  edge.send(QEvent::MouseButtonRelease, pos, Qt::LeftButton, Qt::NoButton, header);
  QCOMPARE(edge.widths(), before);
  QCOMPARE(edge.saves, 0);
  // With another button, that release is still the drag's own: no row opens.
  if (button != Qt::LeftButton) QCOMPARE(clicked.count(), 0);
}

void TestCollectionTreePanel::sidebarEdge_hidingOrMovingThePanelDropsTheDrag_data() {
  QTest::addColumn<QString>("interruption");
  QTest::newRow("collection without a sidebar") << QStringLiteral("switch");
  QTest::newRow("panel hidden directly") << QStringLiteral("hide");
  QTest::newRow("window hidden") << QStringLiteral("window");
  QTest::newRow("dock side changed") << QStringLiteral("dock");
}

void TestCollectionTreePanel::sidebarEdge_hidingOrMovingThePanelDropsTheDrag() {
  QFETCH(QString, interruption);
  SidebarEdgeWindow edge([](QList<CollectionConfig> &collections) {
    collections[1].collectionTree.treeVisible = false;
  });
  QVERIFY(edge.open());
  const QMap<QString, int> before = edge.widths();

  const QPoint start = edge.besideRow(kSecond);
  edge.press(start);
  edge.dragTo(start + QPoint(30, 0));
  QCOMPARE(edge.panel->width(), before.value(kFirst) + 30);

  if (interruption == QLatin1String("switch")) {
    auto *nav = edge.win->getApplicationManager()->getNavigationManager();
    QVERIFY(nav);
    QVERIFY(nav->showCollectionItems(edge.indexOf(kSecond)));
    QVERIFY(edge.waitForActive(kSecond));
    QTRY_VERIFY(!edge.panel->isVisible());
    QVERIFY(nav->showCollectionItems(edge.indexOf(kFirst)));
    QVERIFY(edge.waitForActive(kFirst));
    QTRY_VERIFY(edge.panel->isVisible());
  } else if (interruption == QLatin1String("hide")) {
    edge.panel->hide();
    edge.panel->show();
  } else if (interruption == QLatin1String("window")) {
    edge.win->hide();
    edge.win->show();
    QVERIFY(QTest::qWaitForWindowExposed(edge.win));
  } else {
    edge.controller->setDockPosition(DetailsPanePosition::Right);
  }

  // The button is still down, but the drag is over.
  const int panelWidth = edge.panel->width();
  edge.dragTo(edge.onRow(kSecond));
  QCOMPARE(edge.panel->width(), panelWidth);
  edge.click(edge.onRow(kThird));
  QVERIFY2(edge.waitForActive(kThird), "the click after the interrupted drag must open its row");
  QCOMPARE(edge.widths(), before);
}

void TestCollectionTreePanel::sidebarEdge_droppedDragNeverReachesTheRows() {
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  // The tree remembers the row it was last pressed on. A dropped drag's release
  // beside that row must not count as a click on it.
  edge.click(edge.onRow(kSecond));
  QVERIFY(edge.waitForActive(kSecond));
  QTRY_COMPARE(edge.tree->currentItem(), edge.row(kSecond));
  const QMap<QString, int> before = edge.widths();
  const QSignalSpy clicked(edge.tree, &QTreeWidget::itemClicked);

  edge.press(edge.besideRow(kSecond));
  edge.controller->toggleVisible();
  edge.controller->toggleVisible();
  edge.dragTo(edge.onRow(kThird));
  QCOMPARE(edge.tree->currentItem(), edge.row(kSecond));
  edge.release(edge.besideRow(kSecond));
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(edge.widths(), before);

  // Only that one release is dropped: the next click opens its row.
  edge.click(edge.onRow(kThird));
  QVERIFY(edge.waitForActive(kThird));
}

void TestCollectionTreePanel::sidebarEdge_applyingTheCollectionMidDragKeepsTheWidth_data() {
  QTest::addColumn<bool>("rebuild");
  QTest::newRow("collection loaded") << false;
  QTest::newRow("tree rebuilt") << true;
}

void TestCollectionTreePanel::sidebarEdge_applyingTheCollectionMidDragKeepsTheWidth() {
  QFETCH(bool, rebuild);
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  const int first = edge.indexOf(kFirst);
  const int dragged = edge.widths().value(kFirst) + 45;
  const QPoint start = edge.besideRow(kSecond);
  const QPoint end = start + QPoint(45, 0);

  edge.press(start);
  edge.dragTo(end);
  QCOMPARE(edge.panel->width(), dragged);

  // The connector lines are applied along with the width, so they show that the
  // collection really was applied while the button was down.
  QVERIFY(!edge.tree->property("kartendShowLines").toBool());
  edge.win->m_collections[first].collectionTree.treeShowLines = true;
  if (rebuild) {
    // A new row, because a tree whose rows did not change may only be restyled.
    CollectionConfig added;
    added.name = QStringLiteral("Fourth");
    edge.win->m_collections.append(added);
    edge.win->rebuildHierarchyCache();
    QVERIFY(edge.row(added.name));
  } else {
    edge.controller->onCollectionSwitched(first);
  }
  QVERIFY(edge.tree->property("kartendShowLines").toBool());
  QCOMPARE(edge.panel->width(), dragged);
  QCOMPARE(edge.saves, 0);

  // No further move: the release alone saves what the user dragged to.
  edge.release(end);
  QCOMPARE(edge.panel->width(), dragged);
  QCOMPARE(edge.saves, 1);
  const QMap<QString, int> saved = edge.widths();
  for (const QString &name : {kFirst, kSecond, kThird}) {
    QCOMPARE(saved.value(name), dragged);
  }

  // The drag is over, so a collection's own width counts again.
  const int other = dragged + 70;
  edge.win->m_collections[edge.indexOf(kThird)].collectionTree.treeWidth = other;
  edge.click(edge.onRow(kThird));
  QVERIFY(edge.waitForActive(kThird));
  QTRY_COMPARE(edge.panel->width(), other);
}

void TestCollectionTreePanel::sidebarEdge_applyingADropMidDragRestoresTheSavedWidth_data() {
  QTest::addColumn<QString>("change");
  QTest::newRow("sidebar hidden") << QStringLiteral("hidden");
  QTest::newRow("dock side changed") << QStringLiteral("side");
  QTest::newRow("overlay mode") << QStringLiteral("overlay");
}

void TestCollectionTreePanel::sidebarEdge_applyingADropMidDragRestoresTheSavedWidth() {
  QFETCH(QString, change);
  SidebarEdgeWindow edge;
  QVERIFY(edge.open());
  const QMap<QString, int> before = edge.widths();
  const int first = edge.indexOf(kFirst);
  const QPoint start = edge.besideRow(kSecond);

  edge.press(start);
  edge.dragTo(start + QPoint(45, 0));
  QCOMPARE(edge.panel->width(), before.value(kFirst) + 45);

  // Each of these ends the drag without saving it, so its width must not stay.
  CollectionTreeSettings &tree = edge.win->m_collections[first].collectionTree;
  if (change == QLatin1String("hidden")) {
    tree.treeVisible = false;
  } else if (change == QLatin1String("side")) {
    tree.treePosition = DetailsPanePosition::Right;
  } else {
    tree.treeMode = DetailsPaneMode::Overlay;
  }
  edge.controller->onCollectionSwitched(first);
  if (change == QLatin1String("hidden")) {
    QVERIFY(!edge.panel->isVisible());
    // Showing the panel again does not go through a collection switch.
    edge.controller->toggleVisible();
  }
  QVERIFY(edge.panel->isVisible());
  QCOMPARE(edge.panel->width(), before.value(kFirst));

  edge.release(start);
  QCOMPARE(edge.widths(), before);
  edge.click(edge.onRow(kThird));
  QVERIFY(edge.waitForActive(kThird));
  QTRY_COMPARE(edge.panel->width(), before.value(kThird));
}
