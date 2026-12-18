#include "windowadaptation.h"

#include "touchbrowser.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QScopedValueRollback>
#include <QScreen>
#include <QScrollArea>
#include <QScroller>
#include <QVBoxLayout>
#include <QWindow>
#include <QWizard>
#include <utility>

namespace {
constexpr int kTouchSize = 44;
constexpr auto kOldMinimum = "_kartendOldMinimum";
constexpr auto kOldMaximum = "_kartendOldMaximum";
constexpr auto kWrapped = "_kartendOverflow";
constexpr auto kWatching = "_kartendScreenWatch";

const QString kTouchStyle =
    QStringLiteral("\nQMenu::item { padding: 10px 24px; } QMenuBar::item { padding: 10px 8px; }"
                   " QTabBar::tab { min-height: 36px; }"
                   " QListView::item, QTreeView::item { min-height: 40px; }");

// Only a form that cannot shrink needs an extra viewport. Move its existing
// layout intact so dynamic rows, buddies and signal connections keep working.
void scrollForm(QWidget *form, const QSize &room) {
  QLayout *layout = form->layout();
  if (!layout || form->property(kWrapped).toBool() ||
      layout->minimumSize().boundedTo(room) == layout->minimumSize()) {
    return;
  }
  form->setProperty(kWrapped, true);
  QWidget *footer = nullptr;
  if (auto *column = qobject_cast<QVBoxLayout *>(layout); column && column->count()) {
    auto *last = column->itemAt(column->count() - 1)->widget();
    if (qobject_cast<QDialogButtonBox *>(last) && last->minimumSizeHint().width() <= room.width()) {
      footer = last;
      column->removeWidget(last);
    }
  }
  auto *scroll = new QScrollArea(form);
  scroll->setObjectName(QStringLiteral("windowOverflow"));
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  auto *body = new QWidget;
  body->setLayout(layout);
  scroll->setWidget(body);
  auto *shell = new QVBoxLayout(form);
  shell->setContentsMargins(0, 0, 0, 0);
  shell->addWidget(scroll, 1);
  if (footer) shell->addWidget(footer);
  shell->activate();
  scroll->show();
}

// Both side panels can have fixed widths saved on a larger desktop.
// Reserve up to 320 logical pixels for the library on narrow screens. Remember a
// temporary cap separately so a monitor change restores the original
// width, and a later manual resize or a change of orientation wins.
void fitPanel(QWidget *panel, const QSize &room) {
  if (!panel || !panel->isVisible()) return;
  constexpr auto preferredKey = "_kartendPanelPreferred";
  constexpr auto appliedKey = "_kartendPanelApplied";
  const QSize current = panel->maximumSize();
  const bool horizontal = panel->minimumWidth() == current.width();
  const bool vertical = panel->minimumHeight() == current.height();
  if (!horizontal && !vertical) return;
  const QSize preferred = panel->property(appliedKey).toSize() == current
                              ? panel->property(preferredKey).toSize()
                              : current;
  const int wanted = horizontal ? preferred.width() : preferred.height();
  const int limit = horizontal ? qMax(room.width() / 3, (room.width() - 320) / 2)
                               : qMax(room.height() / 2, room.height() - 320);
  const int size = qMin(wanted, limit);
  if (size == (horizontal ? current.width() : current.height())) return;
  if (horizontal)
    panel->setFixedWidth(size);
  else
    panel->setFixedHeight(size);
  panel->setProperty(preferredKey, preferred);
  panel->setProperty(appliedKey, panel->maximumSize());
}

void fitToScreen(QWidget *window) {
  if (auto *screen = window->screen()) {
    WindowAdaptation::fit(window, screen->availableGeometry());
  }
}
} // namespace

WindowAdaptation::WindowAdaptation(QMainWindow *window, QAction *touchAction, QScrollArea *library)
    : QObject(window), m_window(window), m_libraryViewport(library->viewport()) {
  qApp->installEventFilter(this);
  connect(touchAction, &QAction::toggled, this, &WindowAdaptation::setTouchMode);
  setTouchMode(touchAction->isChecked());
  const auto watchScreen = [this](QScreen *screen) {
    connect(screen, &QScreen::availableGeometryChanged, this, [this, screen]() {
      for (auto *top : QApplication::topLevelWidgets()) {
        if (top->isVisible() && top->screen() == screen) updateWindow(top);
      }
    });
  };
  for (auto *screen : QApplication::screens()) watchScreen(screen);
  connect(qApp, &QGuiApplication::screenAdded, this, watchScreen);
}

WindowAdaptation::~WindowAdaptation() {
  if (!qApp || QApplication::closingDown()) return;
  qApp->removeEventFilter(this);
  m_fitting = true;
  setTouchMode(false);
}

void WindowAdaptation::fit(QWidget *window, const QRect &available) {
  if (!available.isValid() || !window->isWindow() || window->isMinimized()) {
    return;
  }
  const QRect frame = window->frameGeometry();
  const QRect client = window->geometry();
  const QMargins borders(qMax(0, client.left() - frame.left()), qMax(0, client.top() - frame.top()),
                         qMax(0, frame.right() - client.right()),
                         qMax(0, frame.bottom() - client.bottom()));
  const QSize room = available.marginsRemoved(borders).size();
  if (room.isEmpty()) return;

  if (qobject_cast<QMainWindow *>(window)) {
    fitPanel(window->findChild<QWidget *>(QStringLiteral("collectionTreePanel")), room);
    fitPanel(window->findChild<QWidget *>(QStringLiteral("detailsPaneWidget")), room);
    window->layout()->activate();
  }
  if (auto *dialog = qobject_cast<QDialog *>(window)) {
    // Qt owns the wizard shell and navigation. Scroll only the current page.
    if (auto *wizard = qobject_cast<QWizard *>(dialog)) {
      if (auto *page = wizard->currentPage()) {
        const QSize chrome = wizard->minimumSize() - page->minimumSizeHint();
        scrollForm(page, room - chrome.expandedTo(QSize(0, 0)));
      }
    } else if (!qobject_cast<QFileDialog *>(dialog) && !qobject_cast<QMessageBox *>(dialog)) {
      scrollForm(dialog, room);
    }
    // Some dialogs request a desktop minimum even though the layout can
    // already scroll. Relax only the dimensions the display cannot provide.
    if (dialog->minimumSize().boundedTo(room) != dialog->minimumSize()) {
      dialog->setMinimumSize(dialog->minimumSize().boundedTo(room));
    }
  }
  if (window->isFullScreen() || window->isMaximized()) return;
  const QSize size = window->size().boundedTo(room);
  if (size != window->size()) window->resize(size);
  const QSize outer = window->size().grownBy(borders);
  const int x = qBound(available.left(), frame.left(),
                       qMax(available.left(), available.right() - outer.width() + 1));
  const int y = qBound(available.top(), frame.top(),
                       qMax(available.top(), available.bottom() - outer.height() + 1));
  if (QPoint(x, y) != frame.topLeft()) window->move(x, y);
}

void WindowAdaptation::updateWindow(QWidget *window) {
  if (m_fitting || !window->isWindow() ||
      (window != m_window && !qobject_cast<QDialog *>(window))) {
    return;
  }
  QScopedValueRollback<bool> guard(m_fitting, true);
  if (auto *handle = window->windowHandle(); handle && !handle->property(kWatching).toBool()) {
    handle->setProperty(kWatching, true);
    connect(handle, &QWindow::screenChanged, window, [window]() { fitToScreen(window); });
  }
  fitToScreen(window);
}

void WindowAdaptation::setTouchMode(bool enabled) {
  if (m_touch == enabled) return;
  m_touch = enabled;
  if (!enabled) {
    for (auto *browser : std::as_const(m_browsers)) browser->setEnabled(false);
  }
  QString style = qApp->styleSheet();
  if (enabled) {
    style += kTouchStyle;
  } else {
    style.remove(kTouchStyle);
  }
  qApp->setStyleSheet(style);
  for (auto *widget : QApplication::allWidgets()) adaptControl(widget);
  for (auto *top : QApplication::topLevelWidgets()) {
    if (top->isVisible()) updateWindow(top);
  }
}

void WindowAdaptation::adaptControl(QWidget *widget) {
  if (auto *area = qobject_cast<QAbstractScrollArea *>(widget)) {
    QWidget *viewport = area->viewport();
    if (!m_touch || !viewport) return;
    auto *browser = m_browsers.value(viewport);
    if (!browser) {
      // Leave explicitly registered gestures alone. Forward touch directly
      // to QScroller so toggling does not register global recognizers.
      if (QScroller::hasScroller(viewport)) {
        const auto gesture = QScroller::grabbedGesture(viewport);
        if (gesture != Qt::CustomGesture && gesture != Qt::GestureType(0)) return;
      }
      browser = new TouchBrowser(viewport, viewport == m_libraryViewport);
      m_browsers.insert(viewport, browser);
      connect(viewport, &QObject::destroyed, this,
              [this, viewport]() { m_browsers.remove(viewport); });
    }
    browser->setEnabled(true);
    return;
  }
  if (!m_touch) {
    const QVariant old = widget->property(kOldMinimum);
    if (old.isValid()) {
      widget->setMinimumSize(old.toSize());
      widget->setMaximumSize(widget->property(kOldMaximum).toSize());
      widget->setProperty(kOldMinimum, {});
      widget->setProperty(kOldMaximum, {});
    }
    return;
  }
  const bool button = qobject_cast<QAbstractButton *>(widget);
  if (!button && !qobject_cast<QDialogButtonBox *>(widget) && !qobject_cast<QComboBox *>(widget) &&
      !qobject_cast<QAbstractSpinBox *>(widget) && !qobject_cast<QLineEdit *>(widget)) {
    return;
  }
  // Internal arrow/clear buttons belong to their parent editor, not the form.
  if (qobject_cast<QComboBox *>(widget->parentWidget()) ||
      qobject_cast<QAbstractSpinBox *>(widget->parentWidget()) ||
      qobject_cast<QLineEdit *>(widget->parentWidget()) ||
      widget->property(kOldMinimum).isValid()) {
    return;
  }
  const QSize target(button ? kTouchSize : 0, kTouchSize);
  widget->setProperty(kOldMinimum, widget->minimumSize());
  widget->setProperty(kOldMaximum, widget->maximumSize());
  widget->setMaximumSize(widget->maximumSize().expandedTo(target));
  widget->setMinimumSize(widget->minimumSize().expandedTo(target));
}

bool WindowAdaptation::eventFilter(QObject *watched, QEvent *event) {
  const auto type = event->type();
  if (type != QEvent::Show && type != QEvent::LayoutRequest && type != QEvent::FocusIn &&
      type != QEvent::Resize)
    return false;
  auto *widget = qobject_cast<QWidget *>(watched);
  if (!widget) return false;
  if (type == QEvent::Show && m_touch) adaptControl(widget);
  // QFormLayout can publish a larger minimum after its children have
  // been shown and polished. Recheck when the dialog grows as a result.
  if (widget->isWindow() &&
      (type == QEvent::Show ||
       (widget->isVisible() && (type == QEvent::LayoutRequest ||
                                (type == QEvent::Resize && qobject_cast<QDialog *>(widget)))))) {
    updateWindow(widget);
  } else if (type == QEvent::FocusIn) {
    for (auto *parent = widget->parentWidget(); parent; parent = parent->parentWidget()) {
      if (auto *scroll = qobject_cast<QScrollArea *>(parent);
          scroll && scroll->objectName() == QStringLiteral("windowOverflow")) {
        scroll->ensureWidgetVisible(widget);
      }
    }
  }
  return false;
}
