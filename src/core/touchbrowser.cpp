#include "touchbrowser.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QScroller>
#include <QStyleHints>
#include <QTouchEvent>

TouchBrowser::TouchBrowser(QWidget *viewport, bool library)
    : QObject(viewport), m_viewport(viewport), m_library(library) {
  m_hold.setSingleShot(true);
  connect(&m_hold, &QTimer::timeout, this, [this]() { click(Qt::RightButton); });
}

void TouchBrowser::setEnabled(bool enabled) {
  if (enabled == m_enabled || !m_viewport) return;
  m_enabled = enabled;
  if (enabled) {
    m_wasAccepting = m_viewport->testAttribute(Qt::WA_AcceptTouchEvents);
    m_viewport->setAttribute(Qt::WA_AcceptTouchEvents);
    m_viewport->installEventFilter(this);
  } else {
    cancel();
    m_previous.clear();
    m_viewport->removeEventFilter(this);
    m_viewport->setAttribute(Qt::WA_AcceptTouchEvents, m_wasAccepting);
  }
}

void TouchBrowser::cancel() {
  m_hold.stop();
  m_target.clear();
  if (m_viewport && QScroller::hasScroller(m_viewport)) QScroller::scroller(m_viewport)->stop();
  m_dragging = false;
}

QWidget *TouchBrowser::targetAt(const QPoint &point) const {
  if (!m_viewport->rect().contains(point)) return nullptr;
  // Item views paint their own rows directly onto the viewport.
  if (auto *child = m_viewport->childAt(point)) return child;
  return m_viewport.data();
}

void TouchBrowser::click(Qt::MouseButton button) {
  m_hold.stop();
  QPointer<QWidget> target = m_target;
  m_target.clear();
  if (!target || !m_viewport || !target->isVisible() || targetAt(m_start.toPoint()) != target)
    return;
  const QPointF global = m_viewport->mapToGlobal(m_start);
  const QPointF local = target->mapFromGlobal(global);
  if (!m_library && button == Qt::RightButton) {
    m_previous.clear();
    QContextMenuEvent menu(QContextMenuEvent::Mouse, local.toPoint(), global.toPoint());
    QApplication::sendEvent(target, &menu);
    return;
  }
  const bool twice = (m_library || target == m_viewport) && button == Qt::LeftButton &&
                     target == m_previous && m_sinceTap.isValid() &&
                     m_sinceTap.elapsed() <= QApplication::doubleClickInterval() &&
                     (m_start - m_lastTap).manhattanLength() <= QApplication::startDragDistance();
  m_previous = twice || button == Qt::RightButton ? nullptr : target.data();
  m_lastTap = m_start;
  m_sinceTap.start();
  // Follow the same selection, double-click and context-menu routes as a mouse.
  // The press can synchronously open a menu or remove the item.
  QMouseEvent press(twice ? QEvent::MouseButtonDblClick : QEvent::MouseButtonPress, local, global,
                    button, button, Qt::NoModifier);
  QApplication::sendEvent(target, &press);
  if (target) {
    QMouseEvent release(QEvent::MouseButtonRelease, local, global, button, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(target, &release);
  }
}

bool TouchBrowser::eventFilter(QObject *watched, QEvent *event) {
  const auto type = event->type();
  if (watched != m_viewport || !m_enabled) return false;
  if (type == QEvent::Hide || type == QEvent::TouchCancel) {
    cancel();
    m_previous.clear();
    return false;
  }
  if (type != QEvent::TouchBegin && type != QEvent::TouchUpdate && type != QEvent::TouchEnd)
    return false;
  auto *touch = static_cast<QTouchEvent *>(event);
  touch->accept();
  if (touch->points().size() != 1) {
    cancel();
    m_previous.clear();
    return true;
  }
  const QPointF pos = touch->points().first().position();
  auto *scroller = QScroller::scroller(m_viewport);
  if (type == QEvent::TouchBegin) {
    const bool moving = scroller->state() != QScroller::Inactive;
    cancel();
    if (moving) {
      m_previous.clear();
      return true;
    }
    m_start = pos;
    m_target = targetAt(pos.toPoint());
    m_hold.start(QApplication::styleHints()->mousePressAndHoldInterval());
    return true;
  }
  if (!m_dragging && !m_hold.isActive()) return true;
  if (!m_dragging && (pos - m_start).manhattanLength() >= QApplication::startDragDistance()) {
    m_hold.stop();
    m_previous.clear();
    m_target.clear();
    m_dragging = true;
    scroller->handleInput(QScroller::InputPress, m_start);
  }
  if (m_dragging) {
    scroller->handleInput(type == QEvent::TouchEnd ? QScroller::InputRelease : QScroller::InputMove,
                          pos);
    if (type == QEvent::TouchEnd) m_dragging = false;
  } else if (type == QEvent::TouchEnd) {
    click(Qt::LeftButton);
  }
  return true;
}
