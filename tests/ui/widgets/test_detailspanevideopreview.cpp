// When DetailsPane may start an item's preview video.
//
// Hidden pane (Kartend-dtffi): Cover Flow and F9 hide the pane, but the
// selection is still pushed to it for the info page. The clip must not start
// (with sound) behind the hidden pane; the start waits until the pane is shown.
//
// Top and Bottom dock (Kartend-dfkr7): laying out the clip's tile must not start
// the clip. As in the side docks, the start waits for the delay and for the end
// of a scroll, and it does not happen at all under an artwork overlay or a
// launched program.
//
// No case here lets a clip start: the scroll-idle predicate either is never
// asked or answers "still scrolling", so QtMultimedia is not brought up on CI
// runners without an audio device. The predicate's call count is what shows
// that a start is pending.
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QObject>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include "collectiontypes.h"
#include "detailspane.h"
#include "uiconstants/detailspaneconstants.h"
#include "videopreviewwidget.h"
#include "videoutils.h"

class TestDetailsPaneVideoPreview : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void hiddenPaneLoadsNoClip();
  void hiddenPaneInBottomDockLoadsNoClip();
  void pendingStartWaitsForShow_data();
  void pendingStartWaitsForShow();
  void hidingThePaneStopsAndShowingRearms();
  void hiddenParentCountsAsHidden();
  void overlayPauseOutlivesShow();
  void nothingPendingMeansNothingOnShow_data();
  void nothingPendingMeansNothingOnShow();
  void clipTileDoesNotLeakIntoSideDock();
  void horizontalDockWaitsForScrollIdle_data() { addHorizontalDockRows(); }
  void horizontalDockWaitsForScrollIdle();
  void horizontalDockResizesDoNotPutOffStart_data() { addHorizontalDockRows(); }
  void horizontalDockResizesDoNotPutOffStart();
  void horizontalDockResizeKeepsHeldStart_data() { addHorizontalDockRows(); }
  void horizontalDockResizeKeepsHeldStart();
  void horizontalDockLateCoverKeepsHeldStart_data() { addHorizontalDockRows(); }
  void horizontalDockLateCoverKeepsHeldStart();
  void horizontalDockItemTabRearmsStart_data() { addHorizontalDockRows(); }
  void horizontalDockItemTabRearmsStart();

private:
  // Comfortably past the start debounce.
  static constexpr int SETTLE_MS = 500;
  static_assert(SETTLE_MS > 2 * UIConstants::DetailsPane::VIDEO_PREVIEW_DEBOUNCE_MS);

  QTemporaryDir m_dir;
  QString m_videoDir;
  QString m_itemPath;
  QString m_plainItemPath;

  static bool writeFile(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write("x") == 1;
  }

  static CollectionConfig docked(DetailsPanePosition position) {
    CollectionConfig config;
    config.sidebar.sidebarPosition = position;
    return config;
  }

  static VideoPreviewWidget *preview(const DetailsPane &pane) {
    return pane.findChild<VideoPreviewWidget *>();
  }

  void selectItemWithVideo(DetailsPane &pane) const {
    pane.setMetadata(m_itemPath, QStringLiteral("A Game"), QString(), m_videoDir);
  }

  // Counts how often the start timer asks whether scrolling is idle, and
  // always answers "no" so the clip itself never starts.
  static void countStartAttempts(DetailsPane &pane, int &attempts) {
    pane.setScrollIdlePredicate([&attempts]() {
      ++attempts;
      return false;
    });
  }

  static void addHorizontalDockRows() {
    QTest::addColumn<DetailsPanePosition>("position");
    QTest::newRow("top") << DetailsPanePosition::Top;
    QTest::newRow("bottom") << DetailsPanePosition::Bottom;
  }

  // The thumbnail of the item's own cover, which the pane adds once the cover
  // has been loaded.
  static bool coverThumbShown(const DetailsPane &pane) {
    const auto buttons = pane.findChildren<QToolButton *>();
    for (const QToolButton *button : buttons) {
      if (button->accessibleName() == QLatin1String("Artwork") && button->isVisible()) return true;
    }
    return false;
  }
};

void TestDetailsPaneVideoPreview::initTestCase() {
  QVERIFY(m_dir.isValid());
  m_videoDir = m_dir.filePath(QStringLiteral("video"));
  QVERIFY(QDir().mkpath(m_videoDir));
  m_itemPath = m_dir.filePath(QStringLiteral("game.rom"));
  m_plainItemPath = m_dir.filePath(QStringLiteral("other.rom"));
  const QString clip = QDir(m_videoDir).filePath(QStringLiteral("game.mp4"));
  QVERIFY(writeFile(m_itemPath));
  QVERIFY(writeFile(m_plainItemPath));
  QVERIFY(writeFile(clip));

  // The same lookup the pane runs. Without a hit every "no clip was loaded"
  // check below would pass for the wrong reason.
  QCOMPARE(VideoUtils::findVideoForFile(m_itemPath, m_videoDir), clip);
  QVERIFY(VideoUtils::findVideoForFile(m_plainItemPath, m_videoDir).isEmpty());
}

void TestDetailsPaneVideoPreview::hiddenPaneLoadsNoClip() {
  DetailsPane pane;
  QCOMPARE(pane.activeTab(), DetailsPaneTab::Item);
  selectItemWithVideo(pane);
  QTest::qWait(SETTLE_MS);

  QVERIFY(preview(pane));
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
  // The item itself still reaches the hidden pane.
  const auto *name = pane.findChild<QLabel *>(QStringLiteral("itemNameValue"));
  QVERIFY(name);
  QCOMPARE(name->text(), QStringLiteral("A Game"));
}

void TestDetailsPaneVideoPreview::hiddenPaneInBottomDockLoadsNoClip() {
  DetailsPane pane;
  pane.applyAppearance(docked(DetailsPanePosition::Bottom));
  QCOMPARE(pane.activeTab(), DetailsPaneTab::Item);
  selectItemWithVideo(pane);
  QTest::qWait(SETTLE_MS);

  QVERIFY(preview(pane));
  // The horizontal view did lay out the clip's tile for this item.
  QVERIFY(preview(pane)->isVisibleTo(&pane));
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
}

void TestDetailsPaneVideoPreview::pendingStartWaitsForShow_data() {
  QTest::addColumn<DetailsPanePosition>("position");
  QTest::newRow("right") << DetailsPanePosition::Right;
  QTest::newRow("bottom") << DetailsPanePosition::Bottom;
}

void TestDetailsPaneVideoPreview::pendingStartWaitsForShow() {
  QFETCH(DetailsPanePosition, position);

  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  pane.applyAppearance(docked(position));
  selectItemWithVideo(pane);
  QTest::qWait(SETTLE_MS);
  QCOMPARE(attempts, 0);

  pane.show();
  // A resize right after the show must not start the clip past the timer.
  pane.resize(pane.width() + 40, pane.height() + 40);
  QTRY_VERIFY(attempts > 0);
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
}

void TestDetailsPaneVideoPreview::hidingThePaneStopsAndShowingRearms() {
  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  pane.show();

  // Closed again before the debounce has run out.
  selectItemWithVideo(pane);
  pane.hide();
  QTest::qWait(SETTLE_MS);
  QCOMPARE(attempts, 0);
  QCOMPARE(preview(pane)->currentVideoPath(), QString());

  pane.show();
  QTRY_VERIFY(attempts > 0);

  // Closed while the start was being put off for a scroll: no polling.
  pane.hide();
  const int attemptsWhenHidden = attempts;
  QTest::qWait(SETTLE_MS);
  QCOMPARE(attempts, attemptsWhenHidden);

  pane.show();
  QTRY_VERIFY(attempts > attemptsWhenHidden);
}

void TestDetailsPaneVideoPreview::hiddenParentCountsAsHidden() {
  int attempts = 0;
  QWidget page;
  auto *pane = new DetailsPane(&page);
  countStartAttempts(*pane, attempts);
  pane->show(); // shown inside a page that is not
  selectItemWithVideo(*pane);
  QTest::qWait(SETTLE_MS);
  QCOMPARE(attempts, 0);

  page.show();
  QTRY_VERIFY(attempts > 0);
}

void TestDetailsPaneVideoPreview::overlayPauseOutlivesShow() {
  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  selectItemWithVideo(pane);

  // The artwork overlay opens, then the pane is shown underneath it.
  pane.pausePreviewVideo();
  pane.show();
  QTest::qWait(SETTLE_MS);
  QCOMPARE(attempts, 0);

  pane.resumePreviewVideo();
  QTRY_VERIFY(attempts > 0);
}

void TestDetailsPaneVideoPreview::nothingPendingMeansNothingOnShow_data() {
  QTest::addColumn<bool>("selectPlainItem");
  QTest::newRow("selection-cleared") << false;
  QTest::newRow("item-without-video") << true;
}

void TestDetailsPaneVideoPreview::nothingPendingMeansNothingOnShow() {
  QFETCH(bool, selectPlainItem);

  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  selectItemWithVideo(pane);
  if (selectPlainItem) {
    pane.setMetadata(m_plainItemPath, QStringLiteral("Other"), QString(), m_videoDir);
  } else {
    pane.clearMetadata();
  }

  pane.show();
  QTest::qWait(SETTLE_MS);
  QCOMPARE(attempts, 0);
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
}

void TestDetailsPaneVideoPreview::clipTileDoesNotLeakIntoSideDock() {
  // The bottom dock lays out the clip's tile while the pane is hidden, now
  // without a loaded clip. Moving on to an item without a video in a
  // side-docked collection must not leave that empty tile next to the artwork.
  DetailsPane pane;
  pane.applyAppearance(docked(DetailsPanePosition::Bottom));
  selectItemWithVideo(pane);
  pane.applyAppearance(docked(DetailsPanePosition::Right));
  pane.setMetadata(m_plainItemPath, QStringLiteral("Other"), QString(), m_videoDir);

  pane.show();
  QVERIFY(!preview(pane)->isVisible());
}

void TestDetailsPaneVideoPreview::horizontalDockWaitsForScrollIdle() {
  QFETCH(const DetailsPanePosition, position);

  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  pane.applyAppearance(docked(position));
  pane.show();

  selectItemWithVideo(pane);
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
  // The tile is there from the start, so the thumbnails do not move later.
  QVERIFY(preview(pane)->isVisible());

  QTest::qWait(SETTLE_MS);
  QVERIFY(attempts > 0);
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
}

void TestDetailsPaneVideoPreview::horizontalDockResizesDoNotPutOffStart() {
  QFETCH(const DetailsPanePosition, position);

  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  pane.applyAppearance(docked(position));
  pane.show();
  selectItemWithVideo(pane);

  // A drag of the window's edge: resizes that follow each other faster than the
  // start delay, for longer than that delay.
  constexpr int STEP_MS = 50;
  static_assert(2 * STEP_MS < UIConstants::DetailsPane::VIDEO_PREVIEW_DEBOUNCE_MS);
  for (int waited = 0; waited < SETTLE_MS; waited += STEP_MS) {
    pane.resize(pane.width(), pane.height() + 1);
    QTest::qWait(STEP_MS);
  }
  QVERIFY(attempts > 0);
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
}

void TestDetailsPaneVideoPreview::horizontalDockResizeKeepsHeldStart() {
  QFETCH(const DetailsPanePosition, position);

  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  pane.applyAppearance(docked(position));
  pane.show();
  selectItemWithVideo(pane);
  QTRY_VERIFY(attempts > 0);

  // An artwork overlay opens or the item is launched, then the window changes
  // its size.
  pane.pausePreviewVideo();
  const int attemptsWhenHeld = attempts;
  const QSize tileSize = preview(pane)->size();
  pane.resize(pane.width() + 40, pane.height() + 40);
  QVERIFY(preview(pane)->size() != tileSize); // the resize did reach the tile
  QVERIFY(!preview(pane)->isVisible());
  QTest::qWait(SETTLE_MS);
  QVERIFY(!preview(pane)->isVisible());
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
  QCOMPARE(attempts, attemptsWhenHeld);
  // Resuming a loaded clip only shows the tile, so what holds the tile has to
  // stay visible.
  QVERIFY(preview(pane)->parentWidget()->isVisible());

  pane.resumePreviewVideo();
  QTRY_VERIFY(attempts > attemptsWhenHeld);
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
}

void TestDetailsPaneVideoPreview::horizontalDockLateCoverKeepsHeldStart() {
  QFETCH(const DetailsPanePosition, position);

  // A folder of its own for each row: the pane adds the cover's thumbnail by
  // itself only for a folder it has not looked into before.
  const QString coverDir =
      m_dir.filePath(QStringLiteral("covers-") + QLatin1String(QTest::currentDataTag()));
  QVERIFY(QDir().mkpath(coverDir));
  QImage cover(8, 8, QImage::Format_RGB32);
  cover.fill(Qt::red);
  QVERIFY(cover.save(QDir(coverDir).filePath(QStringLiteral("game.png")), "PNG"));

  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  pane.applyAppearance(docked(position));
  pane.show();
  pane.setMetadata(m_itemPath, QStringLiteral("A Game"), coverDir, m_videoDir);

  // Launched before the cover has been loaded; no event has run since.
  pane.pausePreviewVideo();
  QVERIFY(!coverThumbShown(pane));
  QTRY_VERIFY(coverThumbShown(pane));
  QVERIFY(!preview(pane)->isVisible());
  QTest::qWait(SETTLE_MS);
  QVERIFY(!preview(pane)->isVisible());
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
  QCOMPARE(attempts, 0);
}

void TestDetailsPaneVideoPreview::horizontalDockItemTabRearmsStart() {
  QFETCH(const DetailsPanePosition, position);

  int attempts = 0;
  DetailsPane pane;
  countStartAttempts(pane, attempts);
  pane.applyAppearance(docked(position));
  pane.show();
  selectItemWithVideo(pane);
  QTRY_VERIFY(attempts > 0);

  // Long enough for the pending timer to run out on the File tab.
  pane.setActiveTab(DetailsPaneTab::File);
  const int attemptsOnFileTab = attempts;
  QTest::qWait(SETTLE_MS);
  QCOMPARE(attempts, attemptsOnFileTab);
  QVERIFY(!preview(pane)->isVisible());

  pane.setActiveTab(DetailsPaneTab::Item);
  QTRY_VERIFY(attempts > attemptsOnFileTab);
  QVERIFY(preview(pane)->isVisible());
  QCOMPARE(preview(pane)->currentVideoPath(), QString());
}

QTEST_MAIN(TestDetailsPaneVideoPreview)
#include "test_detailspanevideopreview.moc"
