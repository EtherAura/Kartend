#include "test_launchericon_sidebar.h"

#include "collection/collectionconfig.h"
#include "collectiontreecontroller.h"
#include "launchericon.h"
#include "launcherimportservice.h"
#include "mainwindow.h"
#include "mocks/mockedmainwindowfixture.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

namespace {

constexpr int kGlyphSize = 16;

// Two channels high and one low: no palette colour in play looks like either,
// the selection highlight included.
bool isMagenta(const QColor &c) {
  return c.red() > 200 && c.blue() > 200 && c.green() < 60;
}
bool isYellow(const QColor &c) {
  return c.red() > 200 && c.green() > 200 && c.blue() < 60;
}

// The grey corner makes it coloured art. A flat fill is a silhouette, which
// the sidebar recolours to the label's ink.
[[nodiscard]] bool writeArt(const QString &path, const QColor &fill) {
  QImage art(64, 64, QImage::Format_ARGB32);
  art.fill(fill);
  QPainter painter(&art);
  painter.fillRect(QRect(0, 0, 20, 20), QColor(90, 90, 90));
  painter.end();
  return QDir().mkpath(QFileInfo(path).absolutePath()) && art.save(path);
}

// Sets one environment variable and puts the previous state back at the end.
class ScopedEnv {
public:
  ScopedEnv(const char *name, const QByteArray &value)
      : m_name(name), m_wasSet(qEnvironmentVariableIsSet(name)), m_previous(qgetenv(name)) {
    qputenv(name, value);
  }
  ~ScopedEnv() {
    if (m_wasSet) {
      qputenv(m_name, m_previous);
    } else {
      qunsetenv(m_name);
    }
  }
  Q_DISABLE_COPY_MOVE(ScopedEnv)

private:
  const char *m_name;
  bool m_wasSet;
  QByteArray m_previous;
};

// The only share roots there are while this object lives, but for a system-wide
// Flatpak installation. Declare it before the Sidebar, so the window is gone
// before the environment is restored.
struct StagedShareRoots {
  QTemporaryDir home;
  QTemporaryDir dataHome;
  QTemporaryDir dataDir;
  ScopedEnv homeEnv{"HOME", home.path().toLocal8Bit()};
  ScopedEnv dataHomeEnv{"XDG_DATA_HOME", dataHome.path().toLocal8Bit()};
  ScopedEnv dataDirsEnv{"XDG_DATA_DIRS", dataDir.path().toLocal8Bit()};

  [[nodiscard]] QString steamIcon() const {
    return dataDir.filePath(QStringLiteral("icons/hicolor/64x64/apps/steam.png"));
  }
  [[nodiscard]] bool installSteamIcon() const {
    return dataHome.isValid() && dataDir.isValid() && writeArt(steamIcon(), QColor(255, 0, 255));
  }
  // Steam as `flatpak install --user` leaves it: neither XDG variable names the
  // export folder.
  [[nodiscard]] bool installFlatpakSteamIcon() const {
    const QString exports = home.filePath(QStringLiteral(".local/share/flatpak/exports/share"));
    return home.isValid() && QDir().mkpath(exports + QStringLiteral("/applications")) &&
           writeArt(exports +
                        QStringLiteral("/icons/hicolor/64x64/apps/com.valvesoftware.Steam.png"),
                    QColor(255, 0, 255));
  }
};

CollectionConfig importedFrom(const char *source) {
  CollectionConfig config;
  config.name = QStringLiteral("Steam");
  config.importSource = QString::fromLatin1(source);
  config.systemIcon.enabled = true;
  config.systemIcon.useCollectionArtwork = true;
  config.systemIcon.iconSize = kGlyphSize;
  return config;
}

// The real main window on one collection, and what its sidebar draws.
class Sidebar {
public:
  explicit Sidebar(const CollectionConfig &config) : m_fixture({config}) {}

  [[nodiscard]] MainWindow *window() { return m_fixture.window(); }

  [[nodiscard]] bool open() {
    MainWindow *win = window();
    if (!win) return false;
    win->show();
    if (!QTest::qWaitForWindowExposed(win)) return false;
    m_controller = win->findChild<CollectionTreeController *>();
    m_tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
    if (!m_controller || !m_tree || !m_tree->viewport()) return false;
    settle();
    return m_tree->topLevelItemCount() > 0;
  }

  // Edits the collection and bakes the rows again. The size changes with every
  // edit because a switch rebakes only when the icon settings differ.
  template <typename Edit> void change(Edit edit) {
    auto &config = const_cast<QList<CollectionConfig> &>(window()->collections())[0];
    edit(config);
    ++config.systemIcon.iconSize;
    settle();
  }

  // Bounds, in logical pixels, of what the tree draws in a colour; empty for none.
  [[nodiscard]] QRectF drawn(bool (*matches)(const QColor &)) const {
    const QPixmap grabbed = m_tree->viewport()->grab();
    const QImage frame = grabbed.toImage();
    QRect bounds;
    for (int y = 0; y < frame.height(); ++y) {
      for (int x = 0; x < frame.width(); ++x) {
        if (matches(frame.pixelColor(x, y))) bounds |= QRect(x, y, 1, 1);
      }
    }
    const qreal dpr = grabbed.devicePixelRatio() > 0 ? grabbed.devicePixelRatio() : 1.0;
    return {bounds.x() / dpr, bounds.y() / dpr, bounds.width() / dpr, bounds.height() / dpr};
  }

private:
  void settle() {
    m_controller->onCollectionSwitched(0);
    QTest::qWait(80);
  }

  KartendTest::MockedMainWindowFixture m_fixture;
  CollectionTreeController *m_controller = nullptr;
  QTreeWidget *m_tree = nullptr;
};

} // namespace

void TestLauncherIconSidebar::initTestCase() {
#ifdef Q_OS_WIN
  QSKIP("Installed icons are looked up in the XDG share roots, and "
        "LauncherIcon::defaultShareRoots() reports none on Windows");
#endif
}

void TestLauncherIconSidebar::steamImport_drawsTheInstalledIconAtTheConfiguredSize() {
  const StagedShareRoots roots;
  QVERIFY(roots.installSteamIcon());
  Sidebar sidebar(importedFrom(LauncherImportService::kSourceSteam));
  QVERIFY(sidebar.open());

  const QRectF icon = sidebar.drawn(isMagenta);
  QVERIFY2(!icon.isEmpty(), "a Steam import with no artwork must draw the installed Steam icon");
  // The tolerance covers the smooth scaling of the 64 px source.
  QVERIFY2(qAbs(icon.height() - kGlyphSize) <= 2,
           qPrintable(QStringLiteral("icon height %1px should be about the configured %2px")
                          .arg(icon.height())
                          .arg(kGlyphSize)));
}

void TestLauncherIconSidebar::steamImport_drawsTheIconOfAFlatpakOnlyInstall() {
  const StagedShareRoots roots;
  // Nothing is staged yet, so an icon found now is a system-wide Flatpak's. That
  // folder comes before the user's, and its Steam would be drawn instead.
  if (!LauncherIcon::findInstalled(QString::fromLatin1(LauncherImportService::kSourceSteam),
                                   LauncherIcon::defaultShareRoots())
           .isEmpty()) {
    QSKIP("Steam is installed as a system-wide Flatpak on this machine");
  }
  QVERIFY(roots.installFlatpakSteamIcon());
  Sidebar sidebar(importedFrom(LauncherImportService::kSourceSteam));
  QVERIFY(sidebar.open());
  QVERIFY2(!sidebar.drawn(isMagenta).isEmpty(),
           "a Steam import must draw the icon of a Steam installed only as a Flatpak");
}

void TestLauncherIconSidebar::ownArtwork_winsOverTheInstalledIcon() {
  const StagedShareRoots roots;
  QVERIFY(roots.installSteamIcon());
  const QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  CollectionConfig config = importedFrom(LauncherImportService::kSourceSteam);
  config.collectionIcon = artDir.filePath(QStringLiteral("own.png"));
  QVERIFY(writeArt(config.collectionIcon, QColor(255, 255, 0)));
  Sidebar sidebar(config);
  QVERIFY(sidebar.open());

  QVERIFY(!sidebar.drawn(isYellow).isEmpty());
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());
}

void TestLauncherIconSidebar::retroArchSystem_winsOverTheInstalledIcon() {
  const StagedShareRoots roots;
  QVERIFY(roots.installSteamIcon());
  const QTemporaryDir raDir;
  QVERIFY(raDir.isValid());
  const QString system = QStringLiteral("Nintendo - Game Boy");
  const QString png = raDir.filePath(QStringLiteral("assets/xmb/monochrome/png/") + system);
  QVERIFY(writeArt(png + QStringLiteral(".png"), QColor(255, 255, 0)));
  QVERIFY(writeArt(png + QStringLiteral("-content.png"), QColor(255, 255, 0)));
  CollectionConfig config = importedFrom(LauncherImportService::kSourceSteam);
  config.systemIcon.systemName = system;
  config.systemIcon.packOverride = QStringLiteral("monochrome");
  Sidebar sidebar(config);
  QVERIFY(sidebar.window());
  sidebar.window()->generalSettings().launchers.retroarchConfigPath =
      raDir.filePath(QStringLiteral("assets"));
  QVERIFY(sidebar.open());

  QVERIFY(!sidebar.drawn(isYellow).isEmpty());
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());
}

void TestLauncherIconSidebar::rowSetToNone_staysBare() {
  const StagedShareRoots roots;
  QVERIFY(roots.installSteamIcon());
  CollectionConfig config = importedFrom(LauncherImportService::kSourceSteam);
  config.systemIcon.useCollectionArtwork = false;
  Sidebar sidebar(config);
  QVERIFY(sidebar.open());
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());

  sidebar.change([](CollectionConfig &c) { c.systemIcon.useCollectionArtwork = true; });
  QVERIFY(!sidebar.drawn(isMagenta).isEmpty());
}

void TestLauncherIconSidebar::switchedOffIcon_staysBare() {
  const StagedShareRoots roots;
  QVERIFY(roots.installSteamIcon());
  CollectionConfig config = importedFrom(LauncherImportService::kSourceSteam);
  config.systemIcon.enabled = false;
  Sidebar sidebar(config);
  QVERIFY(sidebar.open());
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());

  sidebar.change([](CollectionConfig &c) { c.systemIcon.enabled = true; });
  QVERIFY(!sidebar.drawn(isMagenta).isEmpty());
}

void TestLauncherIconSidebar::ordinaryCollectionNamedSteam_staysBare() {
  const StagedShareRoots roots;
  QVERIFY(roots.installSteamIcon());
  Sidebar sidebar(importedFrom(""));
  QVERIFY(sidebar.open());
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());

  sidebar.change([](CollectionConfig &c) {
    c.importSource = QString::fromLatin1(LauncherImportService::kSourceSteam);
  });
  QVERIFY(!sidebar.drawn(isMagenta).isEmpty());
}

void TestLauncherIconSidebar::importFromAnotherLauncher_staysBare() {
  const StagedShareRoots roots;
  QVERIFY(roots.installSteamIcon());
  Sidebar sidebar(importedFrom(LauncherImportService::kSourceLutris));
  QVERIFY(sidebar.open());
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());

  sidebar.change([](CollectionConfig &c) {
    c.importSource = QString::fromLatin1(LauncherImportService::kSourceSteam);
  });
  QVERIFY(!sidebar.drawn(isMagenta).isEmpty());
}

void TestLauncherIconSidebar::missingIcon_staysBareUntilItIsInstalled() {
  const StagedShareRoots roots;
  Sidebar sidebar(importedFrom(LauncherImportService::kSourceSteam));
  QVERIFY(sidebar.open());
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());

  QVERIFY(roots.installSteamIcon());
  sidebar.change([](CollectionConfig &) {});
  QVERIFY(!sidebar.drawn(isMagenta).isEmpty());

  QVERIFY(QFile::remove(roots.steamIcon()));
  sidebar.change([](CollectionConfig &) {});
  QVERIFY(sidebar.drawn(isMagenta).isEmpty());
}
