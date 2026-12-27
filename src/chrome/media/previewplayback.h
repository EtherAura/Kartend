#ifndef PREVIEWPLAYBACK_H
#define PREVIEWPLAYBACK_H

#include <QMediaPlayer>
#include <QPointer>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QWidget;
class QWindow;
QT_END_NAMESPACE

/// Looping local video. Keep the selected clip and playback intent even
/// when there is no decoder attached to the player.
class PreviewPlayback final : public QMediaPlayer {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(PreviewPlayback)
public:
  explicit PreviewPlayback(QWidget *surface);

  void setClip(const QString &path);
  void setUserPaused(bool paused);
  [[nodiscard]] bool userPaused() const { return m_userPaused; }

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

private:
  void watchWindow();
  [[nodiscard]] bool exposed() const;
  void syncPlayback();
  void suspend();
  void unload();

  QWidget *const m_surface;
  QPointer<QWindow> m_window;
  QTimer m_releaseTimer;
  QUrl m_clip;
  qint64 m_resumePosition = 0;
  bool m_userPaused = false;
};

#endif // PREVIEWPLAYBACK_H
