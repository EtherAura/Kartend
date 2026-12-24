// LauncherIcon — the installed launcher's own icon for an import source id
// (Kartend-lthng). Every case stages its own share roots, so nothing depends on
// what this machine has installed.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QObject>
#include <QTemporaryDir>
#include <QTest>

#include "desktopentry.h"
#include "launchericon.h"
#include "launcherimportservice.h"

namespace {

QString appIcon(const QTemporaryDir &root, const QString &iconName,
                const QString &size = QStringLiteral("64x64")) {
  return root.filePath(QStringLiteral("icons/hicolor/%1/apps/%2.png").arg(size, iconName));
}

[[nodiscard]] bool writePng(const QString &path) {
  QImage image(8, 8, QImage::Format_ARGB32);
  image.fill(Qt::magenta);
  return QDir().mkpath(QFileInfo(path).absolutePath()) && image.save(path);
}

// Sets one environment variable and puts the previous state back at the end.
class ScopedEnv {
public:
  ScopedEnv(const char *name, const QString &value)
      : m_name(name), m_wasSet(qEnvironmentVariableIsSet(name)), m_previous(qgetenv(name)) {
    set(value);
  }
  ~ScopedEnv() {
    if (m_wasSet) {
      qputenv(m_name, m_previous);
    } else {
      qunsetenv(m_name);
    }
  }
  void set(const QString &value) const { qputenv(m_name, QFile::encodeName(value)); }
  Q_DISABLE_COPY_MOVE(ScopedEnv)

private:
  const char *m_name;
  bool m_wasSet;
  QByteArray m_previous;
};

// The session LauncherIcon::defaultShareRoots() sees while this object lives.
// /var/lib/flatpak has a fixed path, so its export folder may be listed as well.
struct StagedSession {
  QTemporaryDir home;
  QTemporaryDir dataHome;
  QTemporaryDir dataDir;
  ScopedEnv homeEnv{"HOME", home.path()};
  ScopedEnv dataHomeEnv{"XDG_DATA_HOME", dataHome.path()};
  ScopedEnv dataDirsEnv{"XDG_DATA_DIRS", dataDir.path()};

  [[nodiscard]] bool isValid() const {
    return home.isValid() && dataHome.isValid() && dataDir.isValid();
  }
  // The user's Flatpak export folder. It counts once it has `applications`.
  [[nodiscard]] QString flatpakExports() const {
    return home.filePath(QStringLiteral(".local/share/flatpak/exports/share"));
  }
  [[nodiscard]] QString flatpakApplications() const {
    return flatpakExports() + QStringLiteral("/applications");
  }
};

} // namespace

class TestLauncherIcon : public QObject {
  Q_OBJECT

private slots:
  void findsEachLaunchersIcon_data();
  void findsEachLaunchersIcon();
  void prefersTheNativeName();
  void absentIconGivesNothing();
  void otherIdsGiveNothing_data();
  void otherIdsGiveNothing();
  void similarIconNamesAreNotTaken();
  void earlierShareRootWins();
  void directoryInPlaceOfTheIconIsSkipped();
  void brokenLinkIsSkipped();
  void shareRootsEndWithTheUsersFlatpakExports();
  void shareRootsListFlatpakExportsOnce_data();
  void shareRootsListFlatpakExportsOnce();
  void shareRootsNeedAFlatpakApplicationsFolder();
};

void TestLauncherIcon::findsEachLaunchersIcon_data() {
  QTest::addColumn<QString>("source");
  QTest::addColumn<QString>("iconName");
  const auto add = [](const char *source, const char *iconName) {
    QTest::addRow("%s: %s", source, iconName)
        << QString::fromLatin1(source) << QString::fromLatin1(iconName);
  };
  add(LauncherImportService::kSourceSteam, "steam");
  add(LauncherImportService::kSourceSteam, "com.valvesoftware.Steam");
  add(LauncherImportService::kSourceLutris, "lutris");
  add(LauncherImportService::kSourceLutris, "net.lutris.Lutris");
  add(LauncherImportService::kSourceHeroic, "heroic");
  add(LauncherImportService::kSourceHeroic, "com.heroicgameslauncher.hgl");
  add(LauncherImportService::kSourceItch, "itch");
  add(LauncherImportService::kSourceItch, "io.itch.itch");
  add(LauncherImportService::kSourceBottles, "bottles");
  add(LauncherImportService::kSourceBottles, "com.usebottles.bottles");
  add(LauncherImportService::kSourceFlatpak, "flatpak");
}

void TestLauncherIcon::findsEachLaunchersIcon() {
  QFETCH(QString, source);
  QFETCH(QString, iconName);
  const QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString icon = appIcon(root, iconName);
  QVERIFY(writePng(icon));

  const QString found = LauncherIcon::findInstalled(source, {root.path()});
  QCOMPARE(found, icon);
  QVERIFY(!QImage(found).isNull());
  // Settings files are hand-editable, so stray blanks around the id are ignored.
  QCOMPARE(LauncherIcon::findInstalled(QStringLiteral(" %1\n").arg(source), {root.path()}), icon);
}

void TestLauncherIcon::prefersTheNativeName() {
  const QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString native = appIcon(root, QStringLiteral("steam"));
  QVERIFY(writePng(native));
  QVERIFY(writePng(appIcon(root, QStringLiteral("com.valvesoftware.Steam"))));
  QCOMPARE(LauncherIcon::findInstalled(QStringLiteral("steam"), {root.path()}), native);
}

void TestLauncherIcon::absentIconGivesNothing() {
  const QTemporaryDir root;
  QVERIFY(root.isValid());
  // Another launcher's icon is no answer either.
  QVERIFY(writePng(appIcon(root, QStringLiteral("lutris"))));
  const QString steam = QStringLiteral("steam");
  QCOMPARE(LauncherIcon::findInstalled(steam, {root.path()}), QString());
  QCOMPARE(LauncherIcon::findInstalled(steam, {root.filePath(QStringLiteral("gone"))}), QString());
  QCOMPARE(LauncherIcon::findInstalled(steam, {}), QString());
}

void TestLauncherIcon::otherIdsGiveNothing_data() {
  QTest::addColumn<QString>("source");
  QTest::newRow("xdg") << QString::fromLatin1(LauncherImportService::kSourceXdg);
  QTest::newRow("esde") << QString::fromLatin1(LauncherImportService::kSourceEsde);
  QTest::newRow("esfolder") << QString::fromLatin1(LauncherImportService::kSourceEsFolder);
  QTest::newRow("empty") << QString();
  QTest::newRow("blank") << QStringLiteral("  ");
  QTest::newRow("unknown") << QStringLiteral("gog");
  QTest::newRow("longer id") << QStringLiteral("steamdeck");
  QTest::newRow("two ids") << QStringLiteral("steam\nlutris");
  QTest::newRow("path") << QStringLiteral("../apps/steam");
}

void TestLauncherIcon::otherIdsGiveNothing() {
  QFETCH(QString, source);
  const QTemporaryDir root;
  QVERIFY(root.isValid());
  // An icon IS there under each id's own name: the id must still give nothing.
  for (const char *name : {"steam", "lutris", "xdg", "esde", "esfolder", "gog", "steamdeck"}) {
    QVERIFY(writePng(appIcon(root, QString::fromLatin1(name))));
  }
  QCOMPARE(LauncherIcon::findInstalled(source, {root.path()}), QString());
}

void TestLauncherIcon::similarIconNamesAreNotTaken() {
  const QTemporaryDir root;
  QVERIFY(root.isValid());
  for (const char *name : {"steam-runtime", "steam_icon_620", "com.usebottles.bottles-program",
                           "flatpak-discover", "folder", "package-x-generic"}) {
    QVERIFY(writePng(appIcon(root, QString::fromLatin1(name))));
  }
  for (const char *source :
       {LauncherImportService::kSourceSteam, LauncherImportService::kSourceBottles,
        LauncherImportService::kSourceFlatpak}) {
    QCOMPARE(LauncherIcon::findInstalled(QString::fromLatin1(source), {root.path()}), QString());
  }
}

void TestLauncherIcon::earlierShareRootWins() {
  const QTemporaryDir user;
  const QTemporaryDir system;
  QVERIFY(user.isValid());
  QVERIFY(system.isValid());
  const QString steam = QStringLiteral("steam");
  const QString userIcon = appIcon(user, steam);
  const QString systemIcon = appIcon(system, steam, QStringLiteral("256x256"));
  QVERIFY(writePng(userIcon));
  QVERIFY(writePng(systemIcon));
  // The first root wins although the second one has the larger icon.
  QCOMPARE(LauncherIcon::findInstalled(steam, {user.path(), system.path()}), userIcon);
  QCOMPARE(LauncherIcon::findInstalled(steam, {system.path(), user.path()}), systemIcon);
}

void TestLauncherIcon::directoryInPlaceOfTheIconIsSkipped() {
  const QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString steam = QStringLiteral("steam");
  QVERIFY(QDir().mkpath(appIcon(root, steam)));
  QCOMPARE(LauncherIcon::findInstalled(steam, {root.path()}), QString());

  const QString flatpakIcon = appIcon(root, QStringLiteral("com.valvesoftware.Steam"));
  QVERIFY(writePng(flatpakIcon));
  QCOMPARE(LauncherIcon::findInstalled(steam, {root.path()}), flatpakIcon);
}

void TestLauncherIcon::brokenLinkIsSkipped() {
#ifdef Q_OS_WIN
  QSKIP("QFile::link() creates a .lnk shortcut on Windows, not a symbolic link");
#else
  const QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString steam = QStringLiteral("steam");
  const QString linked = appIcon(root, steam, QStringLiteral("256x256"));
  const QString target = root.filePath(QStringLiteral("real.png"));
  QVERIFY(QDir().mkpath(QFileInfo(linked).absolutePath()));
  QVERIFY(QFile::link(target, linked));
  QCOMPARE(LauncherIcon::findInstalled(steam, {root.path()}), QString());

  const QString smaller = appIcon(root, steam);
  QVERIFY(writePng(smaller));
  QCOMPARE(LauncherIcon::findInstalled(steam, {root.path()}), smaller);

  // Flatpak exports are links; one with a live target is the icon.
  QVERIFY(writePng(target));
  QCOMPARE(LauncherIcon::findInstalled(steam, {root.path()}), linked);
#endif
}

void TestLauncherIcon::shareRootsEndWithTheUsersFlatpakExports() {
  const StagedSession session;
  QVERIFY(session.isValid());
  QVERIFY(QDir().mkpath(session.flatpakApplications()));
#ifdef Q_OS_WIN
  QCOMPARE(LauncherIcon::defaultShareRoots(), QStringList());
#else
  const QStringList environment{session.dataHome.path(), session.dataDir.path()};
  const auto check = [&session](const QStringList &environmentRoots) {
    const QStringList roots = LauncherIcon::defaultShareRoots();
    QCOMPARE(roots.mid(0, environmentRoots.size()), environmentRoots);
    QCOMPARE(roots.last(), session.flatpakExports());
    QCOMPARE(roots.count(session.flatpakExports()), 1);
  };
  check(environment);

  // A folder whose longer name begins with the export folder's is another folder.
  const QString longer = session.flatpakExports() + QStringLiteral("-old");
  QVERIFY(QDir().mkpath(longer));
  session.dataDirsEnv.set(longer);
  check({session.dataHome.path(), longer});
  session.dataDirsEnv.set(session.dataDir.path());

  session.homeEnv.set(session.home.path() + QLatin1Char('/'));
  check(environment);

  // Both variables empty: the defaults of the XDG specification come first.
  session.dataHomeEnv.set(QString());
  session.dataDirsEnv.set(QString());
  check(DesktopEntryFile::defaultShareRoots());

  // A home folder may have any name.
  const QString oddHome = session.home.filePath(QStringLiteral("two\nlines"));
  const QString oddExports = oddHome + QStringLiteral("/.local/share/flatpak/exports/share");
  QVERIFY(QDir().mkpath(oddExports + QStringLiteral("/applications")));
  session.homeEnv.set(oddHome);
  QCOMPARE(LauncherIcon::defaultShareRoots().last(), oddExports);
#endif
}

void TestLauncherIcon::shareRootsListFlatpakExportsOnce_data() {
  QTest::addColumn<QString>("suffix");
  QTest::newRow("as it is") << QString();
  QTest::newRow("trailing slash") << QStringLiteral("/");
  QTest::newRow("two trailing slashes") << QStringLiteral("//");
  QTest::newRow("dot") << QStringLiteral("/.");
}

void TestLauncherIcon::shareRootsListFlatpakExportsOnce() {
#ifdef Q_OS_WIN
  QSKIP("LauncherIcon::defaultShareRoots() reports no roots on Windows");
#else
  QFETCH(QString, suffix);
  const StagedSession session;
  QVERIFY(session.isValid());
  QVERIFY(QDir().mkpath(session.flatpakApplications()));
  session.dataDirsEnv.set(session.flatpakExports() + suffix + QLatin1Char(':') +
                          session.dataDir.path());

  // It keeps the place the environment gives it.
  const QStringList expected{session.dataHome.path(), session.flatpakExports(),
                             session.dataDir.path()};
  const QStringList roots = LauncherIcon::defaultShareRoots();
  QCOMPARE(roots.mid(0, expected.size()), expected);
  QCOMPARE(roots.count(session.flatpakExports()), 1);
#endif
}

void TestLauncherIcon::shareRootsNeedAFlatpakApplicationsFolder() {
#ifdef Q_OS_WIN
  QSKIP("LauncherIcon::defaultShareRoots() reports no roots on Windows");
#else
  const StagedSession session;
  QVERIFY(session.isValid());
  const QString exports = session.flatpakExports();
  const QString applications = session.flatpakApplications();
  QVERIFY(!LauncherIcon::defaultShareRoots().contains(exports));

  QVERIFY(QDir().mkpath(exports));
  QVERIFY(!LauncherIcon::defaultShareRoots().contains(exports));

  // A file, and a link to nothing, in the folder's place.
  QVERIFY(writePng(session.home.filePath(QStringLiteral("file.png"))));
  QVERIFY(QFile::rename(session.home.filePath(QStringLiteral("file.png")), applications));
  QVERIFY(!LauncherIcon::defaultShareRoots().contains(exports));
  QVERIFY(QFile::remove(applications));

  const QString target = session.home.filePath(QStringLiteral("elsewhere"));
  QVERIFY(QFile::link(target, applications));
  QVERIFY(!LauncherIcon::defaultShareRoots().contains(exports));

  // The same link once it leads to a folder.
  QVERIFY(QDir().mkpath(target));
  QCOMPARE(LauncherIcon::defaultShareRoots().last(), exports);
#endif
}

QTEST_GUILESS_MAIN(TestLauncherIcon)
#include "test_launchericon.moc"
