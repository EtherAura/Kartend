#include "windowadaptation.h"

#include <memory>
#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScroller>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTest>
#include <QToolButton>
#include <QVBoxLayout>

class TestWindowAdaptation : public QObject {
  Q_OBJECT
  std::unique_ptr<QPointingDevice> m_screen{QTest::createTouchDevice()};
private slots:
  void restoredWindow_data();
  void restoredWindow();
  void desktopGeometryAndFullscreenStayAlone();
  void shortFormScrollsWithVisibleActions();
  void temporaryPanelLimit();
  void touchModeIsReversible();
  void libraryTapHoldAndSwipe();
};

void TestWindowAdaptation::restoredWindow_data() {
  QTest::addColumn<QRect>("available");
  QTest::newRow("small") << QRect(0, 0, 800, 480);
  QTest::newRow("handheld") << QRect(0, 0, 1280, 752);
  QTest::newRow("secondary") << QRect(-1024, 24, 1024, 552);
  QTest::newRow("scaled") << QRect(1920, 30, 853, 450);
}

void TestWindowAdaptation::restoredWindow() {
  QFETCH(QRect, available);
  QDialog dialog;
  dialog.setMinimumSize(880, 600);
  dialog.setGeometry(2050, 970, 1400, 900);
  dialog.show();
  WindowAdaptation::fit(&dialog, available);
  QVERIFY(available.contains(dialog.frameGeometry()));
  QCOMPARE(dialog.font(), QApplication::font(&dialog));
}

void TestWindowAdaptation::desktopGeometryAndFullscreenStayAlone() {
  QMainWindow window;
  window.setGeometry(130, 100, 900, 720);
  const auto before = window.geometry();
  WindowAdaptation::fit(&window, QRect(0, 0, 1920, 1080));
  QCOMPARE(window.geometry(), before);
  window.setWindowState(Qt::WindowFullScreen);
  WindowAdaptation::fit(&window, QRect(0, 0, 800, 480));
  QCOMPARE(window.geometry(), before);
  QVERIFY(window.isFullScreen());
}

void TestWindowAdaptation::temporaryPanelLimit() {
  QMainWindow window;
  QWidget pane(&window);
  pane.setObjectName(QStringLiteral("detailsPaneWidget"));
  pane.setFixedWidth(750);
  window.show();
  const QRect desktop(0, 0, 1920, 1080);
  const QRect compact(0, 0, 800, 480);
  WindowAdaptation::fit(&window, compact);
  QVERIFY(pane.width() < 300);
  WindowAdaptation::fit(&window, desktop);
  QCOMPARE(pane.width(), 750);
  WindowAdaptation::fit(&window, compact);
  pane.setFixedWidth(190);
  WindowAdaptation::fit(&window, desktop);
  QCOMPARE(pane.width(), 190);
}

void TestWindowAdaptation::shortFormScrollsWithVisibleActions() {
  QDialog dialog;
  auto *layout = new QVBoxLayout(&dialog);
  auto *top = new QLabel(QStringLiteral("First"), &dialog);
  top->setMinimumSize(940, 650);
  layout->addWidget(top);
  auto *last = new QPushButton(QStringLiteral("Last"), &dialog);
  layout->addWidget(last);
  auto *actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  connect(actions, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  layout->addWidget(actions);
  dialog.show();
  const QRect available(0, 0, 800, 480);
  for (int i = 0; i < 3; ++i) WindowAdaptation::fit(&dialog, available);
  QCoreApplication::processEvents();
  const auto areas = dialog.findChildren<QScrollArea *>();
  QCOMPARE(areas.size(), 1);
  auto *area = areas.first();
  QVERIFY(available.contains(dialog.frameGeometry()));
  QVERIFY(area->verticalScrollBar()->maximum() > 0);
  QVERIFY(area->horizontalScrollBar()->maximum() > 0);
  QVERIFY(actions->isVisibleTo(&dialog));
  QVERIFY(dialog.rect().contains(actions->geometry()));
  area->ensureWidgetVisible(last);
  QVERIFY(area->verticalScrollBar()->value() > 0);
  QTest::mouseClick(actions->button(QDialogButtonBox::Ok), Qt::LeftButton);
  QCOMPARE(dialog.result(), int(QDialog::Accepted));
}

void TestWindowAdaptation::touchModeIsReversible() {
  QMainWindow window;
  QScrollArea library(&window);
  QAction toggle;
  toggle.setCheckable(true);
  WindowAdaptation policy(&window, &toggle, &library);
  QToolButton button(&window);
  button.setFixedSize(34, 30);
  QScrollArea scroll(&window);
  const auto style = qApp->styleSheet();
  auto *contents = new QWidget;
  contents->setMinimumSize(100, 1200);
  auto *action = new QPushButton(QStringLiteral("Test"), contents);
  action->setGeometry(0, 10, 95, 55);
  QSignalSpy taps(action, &QPushButton::clicked);
  scroll.setWidget(contents);
  scroll.resize(240, 300);
  window.resize(300, 340);
  scroll.raise();
  window.show();
  QCoreApplication::processEvents();
  auto *view = scroll.viewport();
  auto *screen = m_screen.get();
  const auto swipe = [&]() {
    QTest::touchEvent(view, screen).press(0, QPoint(80, 200), view);
    QTest::touchEvent(view, screen).move(0, QPoint(80, 120), view);
    QTest::qWait(35);
    QTest::touchEvent(view, screen).move(0, QPoint(80, 55), view);
    QTest::qWait(35);
    QTest::touchEvent(view, screen).release(0, QPoint(80, 35), view);
  };
  const bool initialTouch = library.viewport()->testAttribute(Qt::WA_AcceptTouchEvents);
  for (int i = 0; i < 2; ++i) {
    toggle.setChecked(true);
    QCOMPARE(button.minimumSize(), QSize(44, 44));
    QVERIFY(library.viewport()->testAttribute(Qt::WA_AcceptTouchEvents));
    for (int tap = 0; tap < 2; ++tap) {
      const QPoint p(45, 28);
      QTest::touchEvent(view, screen).press(0, p, view);
      QTest::touchEvent(view, screen).release(0, p, view);
    }
    QCOMPARE(taps.size(), 2 * (i + 1));
    swipe();
    QTRY_VERIFY_WITH_TIMEOUT(scroll.verticalScrollBar()->value() > 0, 1000);
    QDialog dialog(&window);
    QPushButton later(QStringLiteral("Action"), &dialog);
    dialog.show();
    QVERIFY(later.minimumHeight() >= 44);
    toggle.setChecked(false);
    QCOMPARE(button.maximumSize(), QSize(34, 30));
    QCOMPARE(button.minimumSize(), QSize(34, 30));
    QCOMPARE(later.minimumHeight(), 0);
    QCOMPARE(qApp->styleSheet(), style);
    QCOMPARE(library.viewport()->testAttribute(Qt::WA_AcceptTouchEvents), initialTouch);
    dialog.hide();
    scroll.verticalScrollBar()->setValue(0);
    swipe();
    QCOMPARE(scroll.verticalScrollBar()->value(), 0);
  }
}

void TestWindowAdaptation::libraryTapHoldAndSwipe() {
  QMainWindow window;
  auto *library = new QScrollArea;
  window.setCentralWidget(library);
  struct Item : QPushButton {
    int rightClicks = 0;
    int doubleClicks = 0;
    void mousePressEvent(QMouseEvent *event) override {
      if (event->button() == Qt::RightButton) ++rightClicks;
      QPushButton::mousePressEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent *) override { ++doubleClicks; }
  };
  auto *target = new Item;
  target->setFixedSize(260, 1400);
  library->setWidget(target);
  window.resize(350, 300);
  QAction toggle;
  toggle.setCheckable(true);
  WindowAdaptation policy(&window, &toggle, library);
  window.show();
  toggle.setChecked(true);
  QCoreApplication::processEvents();
  QSignalSpy clicks(target, &QPushButton::clicked);
  auto *screen = m_screen.get();
  auto *view = library->viewport();
  const QPoint p(80, 190);
  QTest::touchEvent(view, screen).press(0, p, view);
  QCOMPARE(clicks.size(), 0);
  QTest::touchEvent(view, screen).release(0, p, view);
  QCOMPARE(clicks.size(), 1);
  QTest::touchEvent(view, screen).press(0, p, view);
  QTest::touchEvent(view, screen).release(0, p, view);
  QCOMPARE(target->doubleClicks, 1);
  QTest::touchEvent(view, screen).press(0, p, view);
  QTest::touchEvent(view, screen).move(0, QPoint(80, 110), view);
  QTest::qWait(35);
  QTest::touchEvent(view, screen).move(0, QPoint(80, 40), view);
  QTest::qWait(35);
  QTest::touchEvent(view, screen).release(0, QPoint(80, 30), view);
  QTRY_VERIFY(library->verticalScrollBar()->value() > 0);
  QCOMPARE(clicks.size(), 1);
  QScroller::scroller(view)->stop();
  QTest::touchEvent(view, screen).press(0, p, view);
  QTRY_COMPARE(target->rightClicks, 1);
  QTest::touchEvent(view, screen).release(0, p, view);
  QCOMPARE(clicks.size(), 1);
  toggle.setChecked(false);
  QTest::mouseClick(target, Qt::LeftButton, {}, p);
  QCOMPARE(clicks.size(), 2);
}

QTEST_MAIN(TestWindowAdaptation)
#include "test_windowadaptation.moc"
