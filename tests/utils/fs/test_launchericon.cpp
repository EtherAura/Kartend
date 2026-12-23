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

QTEST_GUILESS_MAIN(TestLauncherIcon)
#include "test_launchericon.moc"
