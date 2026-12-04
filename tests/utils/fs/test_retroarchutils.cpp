// Tests for RetroArchUtils — retroarch.cfg parsing, core-directory
// resolution, and core enumeration. The standard-location probe in
// defaultConfigPaths() is OS-specific and filesystem-dependent, so the
// tests drive the override paths instead, which exercise the same
// parse + discovery code.

#include "retroarchutils.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QScopeGuard>
#include <QString>
#include <QTemporaryDir>
#include <QTest>

class TestRetroArchUtils : public QObject {
  Q_OBJECT
private slots:
  void parsesCoreDirectoryFromConfig();
  void expandsTildeInLibretroDirectory();
  void resolvesRelativeLibretroDirectoryAgainstConfigDir();
  void configDefaultSentinelReturnsEmpty();
  void configWithUnsafeLibretroDirectoryReturnsEmpty();
  void configWithoutKeyReturnsEmpty();
  void resolveCoreDirectory_dirOverrideUsedAsIs();
  void resolveCoreDirectory_cfgOverrideIsParsed();
  void resolveCoreDirectory_missingOverrideFallsThrough();
  void discoverCores_listsAndNamesLibretroFiles();
  void discoverCores_emptyForMissingDirectory();
  void assetsDirectoryFromConfig_readsTheKey();
  void assetsDirectoryFromConfig_isNotFooledByANeighbouringKey();
  void assetsDirectoryFromConfig_fallsBackToASiblingAssetsTree();
  void resolveAssetsDirectory_acceptsTheTreeItselfAsAnOverride();
  void resolveAssetsDirectory_readsTheKeyFromACfgOverride();
  void discoverCachedIconPacks_validCache();
  void discoverCachedIconPacks_mixedCache();
  void discoverCachedIconPacks_unusableCache_data();
  void discoverCachedIconPacks_unusableCache();
  void discoverCachedIconPacks_rejectsRelativeBase();

private:
  QTemporaryDir m_dir;
  static void writeFile(const QString &path, const QByteArray &bytes);
  static void writeGameBoyIcons(const QDir &png);
};

void TestRetroArchUtils::writeFile(const QString &path, const QByteArray &bytes) {
  QFile f(path);
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write(bytes);
  f.close();
}

void TestRetroArchUtils::parsesCoreDirectoryFromConfig() {
  const QString coreDir = m_dir.filePath(QStringLiteral("cores"));
  QVERIFY(QDir().mkpath(coreDir));
  const QString cfg = m_dir.filePath(QStringLiteral("retroarch.cfg"));
  writeFile(cfg, QStringLiteral("video_driver = \"gl\"\n"
                                "libretro_directory = \"%1\"\n"
                                "audio_enable = \"true\"\n")
                     .arg(coreDir)
                     .toUtf8());
  QCOMPARE(RetroArchUtils::coreDirectoryFromConfig(cfg), QDir::cleanPath(coreDir));
}

void TestRetroArchUtils::expandsTildeInLibretroDirectory() {
  // retroarch.cfg routinely stores the core dir home-relative with a
  // leading `~`; it must expand to the real home directory.
  const QString cfg = m_dir.filePath(QStringLiteral("tilde.cfg"));
  writeFile(cfg, QByteArrayLiteral("libretro_directory = \"~/.config/retroarch/cores\"\n"));
  QCOMPARE(RetroArchUtils::coreDirectoryFromConfig(cfg),
           QDir(QDir::homePath()).filePath(QStringLiteral(".config/retroarch/cores")));
}

void TestRetroArchUtils::resolvesRelativeLibretroDirectoryAgainstConfigDir() {
  // A relative core dir resolves against the config file's directory.
  const QString cfg = m_dir.filePath(QStringLiteral("relative.cfg"));
  writeFile(cfg, QByteArrayLiteral("libretro_directory = \"cores\"\n"));
  QCOMPARE(RetroArchUtils::coreDirectoryFromConfig(cfg),
           QDir(QFileInfo(cfg).absolutePath()).filePath(QStringLiteral("cores")));
}

void TestRetroArchUtils::configDefaultSentinelReturnsEmpty() {
  // RetroArch writes "default" when the core dir hasn't been set —
  // that is not a real path.
  const QString cfg = m_dir.filePath(QStringLiteral("default.cfg"));
  writeFile(cfg, QByteArrayLiteral("libretro_directory = \"default\"\n"));
  QVERIFY(RetroArchUtils::coreDirectoryFromConfig(cfg).isEmpty());
}

void TestRetroArchUtils::configWithUnsafeLibretroDirectoryReturnsEmpty() {
  // Kartend-b2hi9: a libretro_directory carrying shell metachars (e.g. from a
  // third-party retroarch.cfg) is rejected by validatePathSecurity and treated
  // as unset, so it never drives core discovery / the -L launch argument.
  const QString cfg = m_dir.filePath(QStringLiteral("unsafe.cfg"));
  writeFile(cfg, QByteArrayLiteral("libretro_directory = \"/cores; rm -rf /\"\n"));
  QVERIFY(RetroArchUtils::coreDirectoryFromConfig(cfg).isEmpty());
}

void TestRetroArchUtils::configWithoutKeyReturnsEmpty() {
  const QString cfg = m_dir.filePath(QStringLiteral("nokey.cfg"));
  writeFile(cfg, QByteArrayLiteral("video_driver = \"gl\"\n"));
  QVERIFY(RetroArchUtils::coreDirectoryFromConfig(cfg).isEmpty());
}

void TestRetroArchUtils::resolveCoreDirectory_dirOverrideUsedAsIs() {
  const QString coreDir = m_dir.filePath(QStringLiteral("direct-cores"));
  QVERIFY(QDir().mkpath(coreDir));
  QCOMPARE(RetroArchUtils::resolveCoreDirectory(coreDir), QDir::cleanPath(coreDir));
}

void TestRetroArchUtils::resolveCoreDirectory_cfgOverrideIsParsed() {
  const QString coreDir = m_dir.filePath(QStringLiteral("cfg-cores"));
  QVERIFY(QDir().mkpath(coreDir));
  const QString cfg = m_dir.filePath(QStringLiteral("override.cfg"));
  writeFile(cfg, QStringLiteral("libretro_directory = \"%1\"\n").arg(coreDir).toUtf8());
  QCOMPARE(RetroArchUtils::resolveCoreDirectory(cfg), QDir::cleanPath(coreDir));
}

void TestRetroArchUtils::resolveCoreDirectory_missingOverrideFallsThrough() {
  // A non-existent override path is treated as "unset" — the result
  // is whatever the standard probe finds (often empty in CI), but it
  // must not echo the dead override back.
  const QString missing = m_dir.filePath(QStringLiteral("does-not-exist.cfg"));
  QVERIFY(RetroArchUtils::resolveCoreDirectory(missing) != missing);
}

void TestRetroArchUtils::discoverCores_listsAndNamesLibretroFiles() {
  const QString coreDir = m_dir.filePath(QStringLiteral("enum-cores"));
  QVERIFY(QDir().mkpath(coreDir));
  writeFile(QDir(coreDir).filePath(QStringLiteral("snes9x_libretro.so")), QByteArrayLiteral("x"));
  writeFile(QDir(coreDir).filePath(QStringLiteral("mgba_libretro.so")), QByteArrayLiteral("x"));
  // A non-core file must be ignored.
  writeFile(QDir(coreDir).filePath(QStringLiteral("readme.txt")), QByteArrayLiteral("x"));

  const auto cores = RetroArchUtils::discoverCores(coreDir);
  QCOMPARE(cores.size(), 2);
  // Sorted by display name; the `_libretro` tag + extension are stripped.
  QCOMPARE(cores.at(0).displayName, QStringLiteral("mgba"));
  QCOMPARE(cores.at(1).displayName, QStringLiteral("snes9x"));
  QCOMPARE(cores.at(1).path, QDir(coreDir).filePath(QStringLiteral("snes9x_libretro.so")));
}

void TestRetroArchUtils::discoverCores_emptyForMissingDirectory() {
  QVERIFY(RetroArchUtils::discoverCores(m_dir.filePath(QStringLiteral("absent"))).isEmpty());
  QVERIFY(RetroArchUtils::discoverCores(QString()).isEmpty());
}

void TestRetroArchUtils::assetsDirectoryFromConfig_readsTheKey() {
  const QString assets = m_dir.filePath(QStringLiteral("ra-assets"));
  QVERIFY(QDir().mkpath(assets + QStringLiteral("/xmb")));
  const QString cfg = m_dir.filePath(QStringLiteral("assets.cfg"));
  writeFile(cfg, QStringLiteral("libretro_directory = \"/tmp/cores\"\n"
                                "assets_directory = \"%1\"\n")
                     .arg(assets)
                     .toUtf8());
  QCOMPARE(RetroArchUtils::assetsDirectoryFromConfig(cfg), QDir::cleanPath(assets));
}

void TestRetroArchUtils::assetsDirectoryFromConfig_isNotFooledByANeighbouringKey() {
  // retroarch.cfg really does ship `core_assets_directory` (the downloads
  // folder) alongside `assets_directory`, and it sorts FIRST. Matching on a
  // prefix would hand back the wrong tree.
  const QString assets = m_dir.filePath(QStringLiteral("real-assets"));
  const QString downloads = m_dir.filePath(QStringLiteral("downloads"));
  QVERIFY(QDir().mkpath(assets + QStringLiteral("/xmb")));
  QVERIFY(QDir().mkpath(downloads));
  const QString cfg = m_dir.filePath(QStringLiteral("neighbour.cfg"));
  writeFile(cfg, QStringLiteral("core_assets_directory = \"%1\"\n"
                                "assets_directory = \"%2\"\n")
                     .arg(downloads, assets)
                     .toUtf8());
  QCOMPARE(RetroArchUtils::assetsDirectoryFromConfig(cfg), QDir::cleanPath(assets));
}

void TestRetroArchUtils::assetsDirectoryFromConfig_fallsBackToASiblingAssetsTree() {
  // RetroArch only writes assets_directory once the path has been resolved.
  // A config without it still sits beside the assets it uses.
  const QString home = m_dir.filePath(QStringLiteral("ra-home"));
  QVERIFY(QDir().mkpath(home + QStringLiteral("/assets/xmb")));
  const QString cfg = QDir(home).filePath(QStringLiteral("retroarch.cfg"));
  writeFile(cfg, QByteArrayLiteral("video_driver = \"gl\"\n"));
  QCOMPARE(RetroArchUtils::assetsDirectoryFromConfig(cfg),
           QDir::cleanPath(home + QStringLiteral("/assets")));

  // But only when it LOOKS like an assets tree — an unrelated directory that
  // happens to be called `assets` is not one.
  const QString bogus = m_dir.filePath(QStringLiteral("not-ra"));
  QVERIFY(QDir().mkpath(bogus + QStringLiteral("/assets")));
  const QString bogusCfg = QDir(bogus).filePath(QStringLiteral("retroarch.cfg"));
  writeFile(bogusCfg, QByteArrayLiteral("video_driver = \"gl\"\n"));
  QVERIFY(RetroArchUtils::assetsDirectoryFromConfig(bogusCfg).isEmpty());
}

void TestRetroArchUtils::resolveAssetsDirectory_acceptsTheTreeItselfAsAnOverride() {
  // The same setting is documented as "your RetroArch install", so a user may
  // well point it straight at the assets tree.
  const QString assets = m_dir.filePath(QStringLiteral("override-assets"));
  QVERIFY(QDir().mkpath(assets + QStringLiteral("/ozone")));
  QCOMPARE(RetroArchUtils::resolveAssetsDirectory(assets), QDir::cleanPath(assets));
}

void TestRetroArchUtils::resolveAssetsDirectory_readsTheKeyFromACfgOverride() {
  const QString assets = m_dir.filePath(QStringLiteral("cfg-assets"));
  QVERIFY(QDir().mkpath(assets + QStringLiteral("/xmb")));
  const QString cfg = m_dir.filePath(QStringLiteral("assets-override.cfg"));
  writeFile(cfg, QStringLiteral("assets_directory = \"%1\"\n").arg(assets).toUtf8());
  QCOMPARE(RetroArchUtils::resolveAssetsDirectory(cfg), QDir::cleanPath(assets));
}

void TestRetroArchUtils::writeGameBoyIcons(const QDir &png) {
  QVERIFY(QDir().mkpath(png.path()));
  writeFile(png.filePath(QStringLiteral("Nintendo - Game Boy.png")), "fixture");
  writeFile(png.filePath(QStringLiteral("Nintendo - Game Boy-content.png")), "fixture");
}

void TestRetroArchUtils::discoverCachedIconPacks_validCache() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
#ifdef Q_OS_UNIX
  const QDir cache(dir.filePath(QStringLiteral("cache\nwith spaces")));
#else
  const QDir cache(dir.filePath(QStringLiteral("cache with spaces")));
#endif
  const QDir assets(cache.filePath(QStringLiteral("libretro-assets")));
  writeGameBoyIcons(QDir(assets.filePath(QStringLiteral("xmb/flatui/png"))));
  writeGameBoyIcons(QDir(assets.filePath(QStringLiteral("xmb-extra/other/png"))));

  const auto result = RetroArchUtils::discoverCachedIconPacks(cache.path());
  QCOMPARE(result.assetsRoot, assets.path());
  QCOMPARE(result.packs.size(), 1);
  QCOMPARE(result.packs.first().id, QStringLiteral("flatui"));
  QCOMPARE(result.packs.first().systemCount, 1);
}

void TestRetroArchUtils::discoverCachedIconPacks_mixedCache() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir assets(dir.filePath(QStringLiteral("libretro-assets")));
  writeGameBoyIcons(QDir(assets.filePath(QStringLiteral("xmb/flatui/png"))));
  const QDir incomplete(assets.filePath(QStringLiteral("xmb/incomplete/png")));
  QVERIFY(QDir().mkpath(incomplete.path()));
  writeFile(incomplete.filePath(QStringLiteral("Nintendo - Game Boy.png")), "fixture");
  writeFile(incomplete.filePath(QStringLiteral("Nintendo - Game Boy-content.png.txt")), "fixture");
  writeFile(incomplete.filePath(QStringLiteral("Other-content.png")), "fixture");

  const auto result = RetroArchUtils::discoverCachedIconPacks(dir.path());
  QCOMPARE(result.assetsRoot, assets.path());
  QStringList packIds;
  for (const auto &pack : result.packs) {
    packIds.append(pack.id);
  }
  QCOMPARE(packIds, QStringList{QStringLiteral("flatui")});
}

void TestRetroArchUtils::discoverCachedIconPacks_unusableCache_data() {
  QTest::addColumn<QString>("base");
  QTest::addColumn<QString>("directory");
  QTest::addColumn<QString>("file");
  QTest::newRow("missing-base") << QStringLiteral("absent") << QString() << QString();
  QTest::newRow("base-is-file") << QStringLiteral("file") << QString() << QStringLiteral("file");
  QTest::newRow("missing-mirror") << QString() << QString() << QString();
  QTest::newRow("mirror-is-file") << QString() << QString() << QStringLiteral("libretro-assets");
#ifdef Q_OS_UNIX
  QTest::newRow("mirror-is-symlink-to-file")
      << QString() << QString() << QStringLiteral("symlink-target");
#endif
  QTest::newRow("empty-mirror") << QString() << QStringLiteral("libretro-assets") << QString();
  QTest::newRow("xmb-is-file") << QString() << QStringLiteral("libretro-assets")
                               << QStringLiteral("libretro-assets/xmb");
  QTest::newRow("empty-xmb") << QString() << QStringLiteral("libretro-assets/xmb") << QString();
  QTest::newRow("empty-pack") << QString() << QStringLiteral("libretro-assets/xmb/flatui/png")
                              << QString();
  QTest::newRow("unpaired-system")
      << QString() << QStringLiteral("libretro-assets/xmb/flatui/png")
      << QStringLiteral("libretro-assets/xmb/flatui/png/Nintendo - Game Boy.png");
}

void TestRetroArchUtils::discoverCachedIconPacks_unusableCache() {
  QFETCH(QString, base);
  QFETCH(QString, directory);
  QFETCH(QString, file);
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  if (!directory.isEmpty()) {
    QVERIFY(QDir().mkpath(dir.filePath(directory)));
  }
  if (!file.isEmpty()) {
    writeFile(dir.filePath(file), "fixture");
  }
  if (file == QStringLiteral("symlink-target")) {
    QVERIFY(QFile::link(dir.filePath(file), dir.filePath(QStringLiteral("libretro-assets"))));
  }

  const auto result =
      RetroArchUtils::discoverCachedIconPacks(base.isEmpty() ? dir.path() : dir.filePath(base));
  QVERIFY(result.assetsRoot.isEmpty());
  QVERIFY(result.packs.isEmpty());
}

void TestRetroArchUtils::discoverCachedIconPacks_rejectsRelativeBase() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  writeGameBoyIcons(QDir(dir.filePath(QStringLiteral("libretro-assets/xmb/flatui/png"))));
  writeGameBoyIcons(QDir(dir.filePath(QStringLiteral("relative/libretro-assets/xmb/flatui/png"))));
  const QString original = QDir::currentPath();
  QVERIFY(QDir::setCurrent(dir.path()));
  const auto restoreWorkingDirectory = qScopeGuard([&original] { QDir::setCurrent(original); });

  for (const QString &base :
       {QString(), QStringLiteral("."), QStringLiteral("relative"), QStringLiteral(":/cache")}) {
    const auto result = RetroArchUtils::discoverCachedIconPacks(base);
    QVERIFY(result.assetsRoot.isEmpty());
    QVERIFY(result.packs.isEmpty());
  }
}

QTEST_MAIN(TestRetroArchUtils)
#include "test_retroarchutils.moc"
