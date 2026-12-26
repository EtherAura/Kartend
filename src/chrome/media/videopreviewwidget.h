#ifndef VIDEOPREVIEWWIDGET_H
#define VIDEOPREVIEWWIDGET_H

#include <functional>
#include <QImage>
#include <QList>
#include <QString>
#include <QWidget>
#include <utility>

class PreviewPlayback;

QT_BEGIN_NAMESPACE
class QAudioOutput;
class QLabel;
class QVideoFrame;
class QVideoSink;
QT_END_NAMESPACE

/**
 * @brief Widget that plays a single, looping preview video with audio.
 *
 * Owns a QMediaPlayer and a QVideoSink, then paints decoded frames into a
 * plain QLabel via QVideoSink::videoFrameChanged. Going through QLabel
 * (instead of QVideoWidget) avoids Qt6's native-window rendering quirks
 * inside a QScrollArea, where QVideoWidget often plays audio without ever
 * showing video on Wayland / certain GL drivers. Performance is more than
 * adequate for the small sidebar / overlay preview sizes we use.
 *
 * Audio plays at full volume — selection-change debouncing in callers
 * (DetailsPane uses 500ms) governs how often it kicks in. Hidden
 * previews release their decoder and remember their playback position.
 */
class VideoPreviewWidget : public QWidget {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(VideoPreviewWidget)
public:
  explicit VideoPreviewWidget(QWidget *parent = nullptr);
  ~VideoPreviewWidget() override;

  /**
   * @brief Set the global preview-audio volume.
   *
   * @p percent is clamped to [0, 100]. The value is applied to every live
   * VideoPreviewWidget immediately and stored as the default for any
   * subsequently constructed instances. This is the only audio knob that
   * matters in the app — only preview videos have audible output.
   */
  static void setGlobalVolume(int percent);

  /// Read the current global preview-audio volume as a 0-100 percent.
  [[nodiscard]] static int globalVolume() { return s_globalVolume; }

  /**
   * @brief Begin (or restart) playback of the video at @p filePath.
   *
   * The same path may be passed repeatedly; if it matches the currently
   * selected video the call keeps its position and manual pause.
   */
  void playVideo(const QString &filePath);

  /// Record playback requests on this widget without opening the system media
  /// backend. The widget still tracks the loaded source across hide/show.
  void setPlaybackStarterForTesting(std::function<void(const QString &)> start) {
    m_startPlaybackForTesting = std::move(start);
  }

  /**
   * @brief Stop playback and clear the current source.
   */
  void stop();

  /**
   * @brief Toggle between playing and paused states.
   *
   * No-op when no clip is selected. Playback resumes from the saved
   * position when visible. Returns the new paused
   * state (true = now paused, false = now playing).
   */
  bool togglePauseResume();

  /**
   * @brief Whether the user has paused the selected clip.
   */
  [[nodiscard]] bool isPaused() const;

  /**
   * @brief Whether a clip is selected, including while its decoder is unloaded.
   *
   * Lets callers decide whether a pause-toggle keystroke is meaningful
   * for this widget instance.
   */
  [[nodiscard]] bool hasLoadedSource() const { return !m_currentPath.isEmpty(); }

  /**
   * @brief The path of the selected video (empty if none).
   */
  [[nodiscard]] QString currentVideoPath() const { return m_currentPath; }

protected:
  void resizeEvent(QResizeEvent *event) override;

private:
  void renderFrame(const QVideoFrame &frame);
  void paintCurrentImageScaled();
  // Lazy-construct the QMediaPlayer/QAudioOutput/QVideoSink chain. Deferred
  // out of the constructor so widgets that are never asked to play (the
  // common case in DetailsPane / CoverflowWidget when the user has no
  // preview videos) don't spin up the QtMultimedia + PulseAudio backend
  // at all — saves threads, avoids a TSan-flagged libpulsecommon race in
  // tests, and dodges a Qt6 / gcc-Release SIGILL we hit on CI runners
  // without a real audio device.
  void ensureMediaPipeline();

  PreviewPlayback *m_player = nullptr;
  QAudioOutput *m_audioOutput = nullptr;
  QVideoSink *m_sink = nullptr;
  QLabel *m_imageLabel = nullptr;
  // Last decoded frame as a CPU image, kept so resizeEvent can re-scale
  // it without waiting for the next frame to arrive (otherwise the label
  // shows a stale, wrong-aspect-ratio scaled pixmap until playback
  // produces another frame).
  QImage m_currentImage;
  QString m_currentPath;
  std::function<void(const QString &)> m_startPlaybackForTesting;
  // Frame-drop coalescing: true while a singleShot(0) apply queued by
  // renderFrame() has not yet run. Further decoded frames arriving in that
  // window are dropped before their (expensive) toImage() conversion — at
  // preview frame rates the one-frame lag is invisible, and the GUI thread
  // stops paying toImage + fromImage + scaled per delivered frame when it
  // can't keep up.
  bool m_frameApplyPending = false;

  // shared volume state. Each instance pushes the current
  // s_globalVolume into its QAudioOutput at construction; setGlobalVolume()
  // walks s_instances to update every live widget when the toolbar slider
  // moves. The list is the only registry — there's no signal indirection.
  void applyGlobalVolume();
  static int s_globalVolume;
  static QList<VideoPreviewWidget *> s_instances;
};

#endif // VIDEOPREVIEWWIDGET_H
