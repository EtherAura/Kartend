#ifndef TOUCHBROWSER_H
#define TOUCHBROWSER_H

#include <QElapsedTimer>
#include <QPointer>
#include <QPointF>
#include <QTimer>
#include <QWidget>

// The library handles clicks on press. Wait until a finger lifts before
// delivering a tap, so the beginning of a scroll never selects or launches.
class TouchBrowser final : public QObject {
public:
  TouchBrowser(QWidget *viewport, bool library);
  void setEnabled(bool enabled);

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

private:
  QWidget *targetAt(const QPoint &point) const;
  void cancel();
  void click(Qt::MouseButton button);

  QPointer<QWidget> m_viewport;
  QPointer<QWidget> m_target;
  QPointer<QWidget> m_previous;
  QPointF m_start;
  QPointF m_lastTap;
  QTimer m_hold;
  QElapsedTimer m_sinceTap;
  const bool m_library;
  bool m_enabled = false;
  bool m_dragging = false;
  bool m_wasAccepting = false;
};

#endif
