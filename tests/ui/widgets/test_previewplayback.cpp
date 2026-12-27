#include "previewplayback.h"

#include <QDataStream>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVideoFrame>
#include <QVideoFrameFormat>
#include <QVideoSink>
#include <QWidget>
#include <QWindow>

class TestPreviewPlayback : public QObject {
  Q_OBJECT

public:
  static void initMain() {
#ifdef Q_OS_LINUX
    // CI's Qt 6.4 image lacks required GStreamer elements. Direct diagnostic
    // runs bypass CTest, so select the same plugin here before QApplication.
    qputenv("QT_MEDIA_BACKEND", "ffmpeg");
#endif
  }

private slots:
  void initTestCase();
  void hiddenRequestsReplaceOrCancel();
  void exposureAffectsOnlyTheOwningWindow();
  void manualPauseSurvivesUnloading();
  void briefHidePausesWithoutReloading();
  void resumesFromSavedPosition();

private:
  QTemporaryDir m_dir;
  QString m_first;
  QString m_second;
};

void TestPreviewPlayback::initTestCase() {
  QVERIFY(m_dir.isValid());
  m_first = m_dir.filePath(QStringLiteral("first.wav"));
  m_second = m_dir.filePath(QStringLiteral("second.wav"));

  // A local seekable timeline without a video codec, audio device or QAudioOutput.
  // Mono, 8-bit unsigned PCM at 8000 Hz. Unsigned silence is the midpoint.
  QFile file(m_first);
  QVERIFY(file.open(QIODevice::WriteOnly));
  constexpr quint32 rate = 8000;
  constexpr quint32 bytes = rate * 60;
  QDataStream out(&file);
  out.setByteOrder(QDataStream::LittleEndian);
  out.writeRawData("RIFF", 4);
  out << quint32(36 + bytes);
  out.writeRawData("WAVEfmt ", 8);
  out << quint32(16) << quint16(1) << quint16(1) << rate << rate << quint16(1) << quint16(8);
  out.writeRawData("data", 4);
  out << bytes;
  QCOMPARE(out.status(), QDataStream::Ok);
  QCOMPARE(file.write(QByteArray(bytes, char(0x80))), qint64(bytes));
  file.close();
  QVERIFY(QFile::copy(m_first, m_second));
}

void TestPreviewPlayback::hiddenRequestsReplaceOrCancel() {
  QWidget parent;
  QWidget surface(&parent);
  PreviewPlayback player(&surface);
  QSignalSpy changes(&player, &QMediaPlayer::sourceChanged);
  // A preview can be selected before its top-level has a native handle.
  player.setClip(m_first);
  player.setUserPaused(true);
  player.setClip(m_second);
  QVERIFY(!player.userPaused());
  QVERIFY(changes.isEmpty());
  parent.show();
  QVERIFY(QTest::qWaitForWindowExposed(&parent));
  QTRY_COMPARE(player.source(), QUrl::fromLocalFile(m_second));
  QCOMPARE(changes.size(), 1);

  surface.hide();
  player.setClip(m_first);
  QVERIFY(player.source().isEmpty());
  changes.clear();
  player.setClip({});
  surface.show();
  QCoreApplication::processEvents();
  QVERIFY(player.source().isEmpty());
  QVERIFY(changes.isEmpty());
}

void TestPreviewPlayback::exposureAffectsOnlyTheOwningWindow() {
  QWidget main;
  QWidget child(&main);
  QWidget marquee;
  QVideoSink sink;
  PreviewPlayback preview(&child);
  PreviewPlayback second(&marquee);
  preview.setVideoSink(&sink);
  main.show();
  QVERIFY(QTest::qWaitForWindowExposed(&main));
  marquee.show();
  QVERIFY(QTest::qWaitForWindowExposed(&marquee));
  preview.setClip(m_first);
  second.setClip(m_second);
  QCOMPARE(preview.source(), QUrl::fromLocalFile(m_first));
  QCOMPARE(second.source(), QUrl::fromLocalFile(m_second));

  // Briefly hiding the other surface must cancel its pending unload.
  QSignalSpy changes(&second, &QMediaPlayer::sourceChanged);
  marquee.hide();
  marquee.show();
  QVERIFY(QTest::qWaitForWindowExposed(&marquee));
  // Exercise the native window's exposure path, without hiding the child.
  main.windowHandle()->hide();
  QTRY_VERIFY(!main.windowHandle()->isExposed());
  QCOMPARE(preview.source(), QUrl::fromLocalFile(m_first));
  sink.setVideoFrame(
      QVideoFrame(QVideoFrameFormat(QSize(8, 8), QVideoFrameFormat::Format_BGRA8888)));
  QVERIFY(sink.videoFrame().isValid());
  QTRY_VERIFY(preview.source().isEmpty());
  QVERIFY(!sink.videoFrame().isValid());
  QVERIFY(changes.isEmpty());
  QCOMPARE(second.source(), QUrl::fromLocalFile(m_second));
  main.windowHandle()->show();
  QTRY_COMPARE(preview.source(), QUrl::fromLocalFile(m_first));
}

void TestPreviewPlayback::manualPauseSurvivesUnloading() {
  QWidget surface;
  PreviewPlayback player(&surface);
  surface.show();
  QVERIFY(QTest::qWaitForWindowExposed(&surface));
  player.setClip(m_first);
  player.setUserPaused(true);
  QVERIFY(!player.source().isEmpty());
  surface.hide();
  QTRY_VERIFY(player.source().isEmpty());

  surface.show();
  QVERIFY(QTest::qWaitForWindowExposed(&surface));
  player.setClip(m_first);
  QVERIFY(player.userPaused());
  QVERIFY(player.source().isEmpty());
  player.setUserPaused(false);
  QTRY_COMPARE(player.source(), QUrl::fromLocalFile(m_first));
  QVERIFY(!player.userPaused());
}

static bool waitForSeekable(const QMediaPlayer &player) {
  return QTest::qWaitFor(
             [&] {
               return player.isSeekable() || player.mediaStatus() == QMediaPlayer::InvalidMedia;
             },
             3000) &&
         player.isSeekable();
}

void TestPreviewPlayback::briefHidePausesWithoutReloading() {
  QWidget surface;
  PreviewPlayback player(&surface);
  surface.show();
  QVERIFY(QTest::qWaitForWindowExposed(&surface));
  player.setClip(m_first);
  if (!waitForSeekable(player)) {
    QSKIP("This backend cannot seek the local PCM fixture");
  }
  QTRY_COMPARE(player.playbackState(), QMediaPlayer::PlayingState);
  // A short interruption pauses immediately without releasing the decoder
  // or marking the preview as manually paused.
  QSignalSpy changes(&player, &QMediaPlayer::sourceChanged);
  surface.windowHandle()->hide();
  QTRY_COMPARE(player.playbackState(), QMediaPlayer::PausedState);
  QVERIFY(!player.userPaused());
  surface.windowHandle()->show();
  QTRY_COMPARE(player.playbackState(), QMediaPlayer::PlayingState);
  QVERIFY(changes.isEmpty());
}

void TestPreviewPlayback::resumesFromSavedPosition() {
#if defined(Q_OS_LINUX) && QT_VERSION < QT_VERSION_CHECK(6, 5, 0) &&                               \
    (defined(__SANITIZE_THREAD__) || __has_feature(thread_sanitizer))
  // A standalone QMediaPlayer reproduces the libavformat worker free vs
  // av_fast_realloc report on seek and unload. Keep all other real-media
  // tests instrumented and run this case on every other configuration.
  QSKIP("Qt 6.4 Linux FFmpeg teardown reports a race under TSan after seeking");
#endif
  QWidget surface;
  PreviewPlayback player(&surface);
  surface.show();
  QVERIFY(QTest::qWaitForWindowExposed(&surface));
  player.setClip(m_first);
  QCOMPARE(player.source(), QUrl::fromLocalFile(m_first));
  if (!waitForSeekable(player)) {
    QSKIP("This backend cannot seek the local PCM fixture");
  }
  QTRY_COMPARE(player.playbackState(), QMediaPlayer::PlayingState);
  player.setUserPaused(true);
  constexpr qint64 marker = 20000;
  player.setPosition(marker);
  QTRY_VERIFY(qAbs(player.position() - marker) < 500);
  surface.hide();
  QTRY_VERIFY(player.source().isEmpty());
  surface.show();
  QVERIFY(QTest::qWaitForWindowExposed(&surface));
  player.setUserPaused(false);
  QTRY_VERIFY(player.playbackState() == QMediaPlayer::PlayingState &&
              qAbs(player.position() - marker) < 2000);
}

QTEST_MAIN(TestPreviewPlayback)
#include "test_previewplayback.moc"
