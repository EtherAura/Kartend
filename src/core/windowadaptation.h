#ifndef WINDOWADAPTATION_H
#define WINDOWADAPTATION_H

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QRect>

class QAction;
class QMainWindow;
class QScrollArea;
class TouchBrowser;
class QWidget;

// One policy for the library and all its dialogs, including ones opened at
// startup and dialogs created by helpers outside MainWindow.
class WindowAdaptation final : public QObject {
public:
  WindowAdaptation(QMainWindow *window, QAction *touchAction, QScrollArea *library);

  ~WindowAdaptation() override;

  // available is the work area in Qt logical pixels, including its screen origin.
  static void fit(QWidget *window, const QRect &available);

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

private:
  void setTouchMode(bool enabled);
  void updateWindow(QWidget *window);
  void adaptControl(QWidget *widget);

  QMainWindow *m_window;
  QPointer<QWidget> m_libraryViewport;
  QHash<QWidget *, TouchBrowser *> m_browsers;
  bool m_touch = false;
  bool m_fitting = false;
};

#endif
