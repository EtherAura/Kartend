#include "previewplayback.h"

#include <utility>

#include <QEvent>
#include <QVideoFrame>
#include <QVideoSink>
#include <QWidget>
#include <QWindow>

namespace {
// Wayland may briefly withdraw exposure during resize or a missed frame.
// Keep the decoder warm across those gaps and quick desktop switches.
constexpr int kReleaseDelayMs = 750;
} // namespace

PreviewPlayback::PreviewPlayback(QWidget *surface) : QMediaPlayer(surface), m_surface(surface) {
  setLoops(QMediaPlayer::Infinite);
  m_releaseTimer.setSingleShot(true);
  m_releaseTimer.setInterval(kReleaseDelayMs);
  connect(&m_releaseTimer, &QTimer::timeout, this, [this] {
    if (!exposed() && !source().isEmpty()) {
      // A second hide while reloading must not replace the saved position with zero.
      if (m_resumePosition == 0) {
        m_resumePosition = position();
      }
      unload();
    }
  });
  connect(
      this, &QMediaPlayer::mediaStatusChanged, this,
      [this](MediaStatus status) {
        // FFmpeg ignores seeks during LoadingMedia. Start only after the seek,
        // so a restored preview never plays the start of its audio first.
        if (status == LoadedMedia && source() == m_clip && !m_clip.isEmpty()) {
          syncPlayback();
        }
      },
      Qt::QueuedConnection);
  surface->installEventFilter(this);
  watchWindow();
}

void PreviewPlayback::watchWindow() {
  // A child widget need not be native. Its top-level handle can be created
  // on first show or change when a panel moves to a different window.
  QWindow *window = m_surface->window()->windowHandle();
  if (m_window == window) {
    return;
  }
  if (m_window) {
    m_window->removeEventFilter(this);
  }
  m_window = window;
  if (m_window) {
    m_window->installEventFilter(this);
  }
}

bool PreviewPlayback::exposed() const {
  return m_surface->isVisible() && !m_surface->window()->isMinimized() && m_window &&
         m_window->isExposed();
}

bool PreviewPlayback::eventFilter(QObject *watched, QEvent *event) {
  if (watched == m_surface) {
    switch (event->type()) {
    case QEvent::Show:
    case QEvent::ParentChange:
    case QEvent::WinIdChange:
      watchWindow();
      syncPlayback();
      break;
    case QEvent::Hide:
      // Spontaneous hides can arrive while isVisible() is still true.
      suspend();
      break;
    default:
      break;
    }
  } else if (watched == m_window &&
             (event->type() == QEvent::Expose || event->type() == QEvent::WindowStateChange)) {
    // Desktop/Activity changes can unexpose a window without hiding the widget.
    syncPlayback();
  }
  return QMediaPlayer::eventFilter(watched, event);
}

void PreviewPlayback::suspend() {
  // Silence audio immediately. Only tearing down the decoder is deferred.
  if (playbackState() == PlayingState) {
    pause();
  }
  if (!source().isEmpty() && !m_releaseTimer.isActive()) {
    m_releaseTimer.start();
  }
}

void PreviewPlayback::unload() {
  setSource(QUrl());
  // A sink can own a hardware frame even after the decoder is closed.
  if (auto *sink = videoSink()) {
    sink->setVideoFrame(QVideoFrame());
  }
}

void PreviewPlayback::setClip(const QString &path) {
  const QUrl clip = path.isEmpty() ? QUrl() : QUrl::fromLocalFile(path);
  if (clip != m_clip) {
    m_releaseTimer.stop();
    m_clip = clip;
    m_resumePosition = 0;
    m_userPaused = false;
    if (!source().isEmpty()) {
      unload();
    }
  }
  watchWindow();
  syncPlayback();
}

void PreviewPlayback::setUserPaused(bool paused) {
  if (!m_clip.isEmpty()) {
    m_userPaused = paused;
    syncPlayback();
  }
}

void PreviewPlayback::syncPlayback() {
  if (m_clip.isEmpty()) {
    return;
  }
  if (!exposed()) {
    suspend();
    return;
  }
  m_releaseTimer.stop();
  if (m_userPaused) {
    if (playbackState() == PlayingState) {
      pause();
    }
    return;
  }
  if (source().isEmpty()) {
    setSource(m_clip);
    return;
  }
  if (mediaStatus() == LoadingMedia || mediaStatus() == InvalidMedia || mediaStatus() == NoMedia) {
    return;
  }
  if (m_resumePosition > 0) {
    setPosition(std::exchange(m_resumePosition, 0));
  }
  if (playbackState() != PlayingState) {
    play();
  }
}
