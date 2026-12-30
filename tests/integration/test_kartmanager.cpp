#include "test_kartmanager.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "../support/migrateddb.h"
#include "applicationcontext.h"
#include "applicationmanager.h"
#include "collection/collectionconfig.h"
#include "collection/launcherpreset.h"
#include "collection/typehelpers.h"
#include "iplaylistmanager.h"
#include "itemartwork.h"
#include "itemmetadata.h"
#include "kartcompression.h"
#include "kartmanager.h"
#include "kartmanifest.h"
#include "kartmerge.h"
#include "kartreader.h"
#include "kartwriter.h"
#include "playlistmanager.h"
#include "settingsutils.h"

namespace {

// Wipe the QStandardPaths-routed qttest sandbox between tests so each
// case starts from a known-empty state. test_main.cpp enables test mode
// process-wide; the directories live under ~/.qttest on Linux and are
// recreated lazily when ApplicationManager::initialize() runs.
void wipeSandbox() {
  const auto wipe = [](QStandardPaths::StandardLocation loc) {
    const QString p = QStandardPaths::writableLocation(loc);
    if (!p.isEmpty() && p.contains(QStringLiteral("qttest"))) {
      QDir(p).removeRecursively();
    }
  };
  wipe(QStandardPaths::ConfigLocation);
  wipe(QStandardPaths::AppConfigLocation);
  wipe(QStandardPaths::AppDataLocation);
  wipe(QStandardPaths::AppLocalDataLocation);
  wipe(QStandardPaths::CacheLocation);
  wipe(QStandardPaths::GenericCacheLocation);
}

// Writes a small file at `dir/<name>` with the supplied bytes. Used to
// stand in for real ROM / artwork files in the synthesized collection
// the kart bundle is built from.
void writeFile(const QDir &dir, const QString &name, const QByteArray &bytes) {
  QFile f(dir.filePath(name));
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write(bytes);
  f.close();
}

// Build a self-contained collection on disk and return a CollectionConfig
// pointing at it. The collection has one ROM with one matching artwork
// asset so KartWriter::prepareFromCollection picks up both.
struct SyntheticCollection {
  QTemporaryDir root;
  CollectionConfig cfg;
};

std::unique_ptr<SyntheticCollection> buildSyntheticCollection(const QString &name,
                                                              const QString &romFileName,
                                                              const QByteArray &romBytes) {
  auto out = std::make_unique<SyntheticCollection>();
  Q_ASSERT(out->root.isValid());
  QDir rootDir(out->root.path());
  rootDir.mkpath(QStringLiteral("media"));
  rootDir.mkpath(QStringLiteral("artwork"));
  const QDir mDir(rootDir.filePath(QStringLiteral("media")));
  const QDir aDir(rootDir.filePath(QStringLiteral("artwork")));
  writeFile(mDir, romFileName, romBytes);
  const QString artworkName = QFileInfo(romFileName).completeBaseName() + QStringLiteral(".png");
  writeFile(aDir, artworkName, QByteArray(64, 'p'));

  out->cfg.name = name;
  out->cfg.mediaDirectory = mDir.absolutePath();
  out->cfg.artworkDirectory = aDir.absolutePath();
  out->cfg.extensions = QStringList{QFileInfo(romFileName).suffix()};
  return out;
}

} // namespace

void TestKartManager::init() {
  QStandardPaths::setTestModeEnabled(true);
  wipeSandbox();
}

void TestKartManager::cleanup() {
  // Same defensive wipe as init() so the next test isn't affected by
  // a half-applied state that crashed before reaching its own init().
  wipeSandbox();
}

void TestKartManager::testImportRoundtripRegistersCollection() {
  // 1. Synthesize a source collection on disk and build a .kart bundle
  // from it via KartWriter — same pipeline production export uses.
  auto src = buildSyntheticCollection(QStringLiteral("Test Audio"), QStringLiteral("clip.bin"),
                                      QByteArray("audio-bytes"));
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("test-uuid-1"), {});
  QVERIFY2(prep.isOk(), qPrintable(prep.isError() ? prep.error().message : QString()));
  // prepareFromCollection defaults to Compression_Zstd; pick Zlib when CI
  // builds without zstd so the writer doesn't error out on the codec gate.
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;

  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = QDir(kartHome.path()).filePath(QStringLiteral("test.kart"));
  KartWriter::Writer writer;
  auto writeRes = writer.writeKart(kartPath, prep.value());
  QVERIFY2(writeRes.isOk(), qPrintable(writeRes.isError() ? writeRes.error().message : QString()));
  QVERIFY(QFile::exists(kartPath));

  // 2. Spin up a full ApplicationManager and grab the KartManager. The
  // initialize() call wires settings, session, database, and the kart
  // sub-manager against the qttest sandbox, so register paths land
  // somewhere safe to inspect after the import.
  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY2(kartMgr != nullptr, "ApplicationManager must hand out a KartManager");

  // 3. Import to a separate destination directory so the test verifies
  // the manager unpacked files there (not silently into the source).
  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  QSignalSpy importedSpy(kartMgr, &kart::KartManager::collectionImported);
  auto importRes = kartMgr->importKartHeadless(kartPath, destRoot.path(),
                                               /*registerCollection=*/false,
                                               /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(importRes.isOk(),
           qPrintable(importRes.isError() ? importRes.error().message : QString()));
  // The headless import returns the on-disk path of the imported
  // collection bundle (under destRoot). Confirm the path exists and
  // contains a media directory with our test ROM.
  const QString importedRoot = importRes.value();
  QVERIFY2(!importedRoot.isEmpty(), "importKartHeadless returned an empty path");
  QVERIFY(QFile::exists(QDir(importedRoot).filePath(QStringLiteral("media/clip.bin"))));
}

void TestKartManager::testExportProducesReadableBundle() {
  // ApplicationManager constructs KartManager but doesn't call
  // setupReferences on it — that's MainWindow's job. For an integration
  // test we'd otherwise need the full MainWindowFixture; instead, wire a
  // minimal KartManagerSetup by hand. The export path reads
  // setup.getCollections() to resolve the collection index, plus ctx for
  // sibling-manager access (settings, sessions). ApplicationManager
  // wires the ctx via initialize(), so the manual setup here just
  // populates the getter closures the export flow consults.
  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);

  auto src = buildSyntheticCollection(QStringLiteral("Test Video"), QStringLiteral("clip.mp4"),
                                      QByteArray("video-bytes"));
  QList<CollectionConfig> collections{src->cfg};

  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.getCollections = [&collections]() -> QList<CollectionConfig> * { return &collections; };
  setup.getLauncherPresets = []() -> QList<LauncherPreset> { return {}; };
  setup.getParentWindow = []() -> QWidget * { return nullptr; };
  setup.getPlaylistManager = []() -> IPlaylistManager * { return nullptr; };
  kartMgr->setupReferences(setup);

  QTemporaryDir outRoot;
  QVERIFY(outRoot.isValid());
  const QString outPath = QDir(outRoot.path()).filePath(QStringLiteral("export.kart"));
  auto exportRes = kartMgr->exportCollection(/*collectionIndex=*/0, outPath);
  QVERIFY2(exportRes.isOk(),
           qPrintable(exportRes.isError() ? exportRes.error().message : QString()));
  QVERIFY(QFile::exists(outPath));

  // Re-open the bundle with KartReader and confirm the manifest
  // round-trips the collection name + the single media item.
  auto manifestRes = KartReader::peekManifest(outPath);
  QVERIFY2(manifestRes.isOk(),
           qPrintable(manifestRes.isError() ? manifestRes.error().message : QString()));
  const auto &manifest = manifestRes.value();
  QCOMPARE(manifest.collectionConfig.name, QStringLiteral("Test Video"));
  QCOMPARE(manifest.items.size(), 1);
  QCOMPARE(manifest.items.first().mediaPath, QStringLiteral("media/clip.mp4"));
}

namespace {

enum class ExportRoute { Direct, Interactive, Cli };

void exportWithManager(ExportRoute route, const CollectionConfig &cfg, const QString &outPath,
                       const QString &uuid, const QString &mediaFile, bool valid) {
  PlaylistManager playlists;
  QVERIFY(playlists.initialize());
  const auto created = playlists.createPlaylist(QStringLiteral("Arcade picks"), uuid);
  QVERIFY2(created.isOk(), qPrintable(created.error().details));
  QVERIFY(playlists.addItem(created.value(), uuid, mediaFile));

  QList<CollectionConfig> collections{cfg};
  QStringList warnings;
  kart::KartManagerSetup setup;
  setup.getCollections = [&collections] { return &collections; };
  setup.getPlaylistManager = [&playlists] { return &playlists; };
  setup.dialogs.getSaveFileName = [outPath](const QString &, const QString &, const QString &) {
    return outPath;
  };
  setup.dialogs.warn = [&warnings](const QString &, const QString &text) { warnings << text; };
  kart::KartManager manager;
  manager.setupReferences(setup);
  if (route == ExportRoute::Direct) {
    const auto result = manager.exportCollection(0, outPath);
    if (valid) {
      QVERIFY2(result.isOk(), qPrintable(result.error().message));
    } else {
      QVERIFY(result.hasErrorCode(ErrorUtils::ErrorCode::MediaDirectoryNotFound));
    }
    return;
  }

  QSignalSpy exported(&manager, &kart::KartManager::kartExported);
  QSignalSpy failed(&manager, &kart::KartManager::exportFailed);
  manager.exportCollectionInteractive(0);
  QTRY_COMPARE_WITH_TIMEOUT(exported.size() + failed.size(), 1, 30000);
  if (valid) {
    QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    QCOMPARE(exported.size(), 1);
    QCOMPARE(exported.first().first().toString(), outPath);
  } else {
    QCOMPARE(failed.size(), 1);
    QCOMPARE(failed.first().first().value<ErrorUtils::ErrorContext>().code,
             ErrorUtils::ErrorCode::MediaDirectoryNotFound);
  }
}

#ifdef Q_OS_LINUX
void exportWithCli(const QDir &home, const CollectionConfig &cfg, const QString &outPath,
                   bool valid, QByteArray &diagnostics) {
  // The child runs outside QStandardPaths test mode. Keep CI's sanitizer
  // options but give it a private HOME, config, library and cache.
  QProcessEnvironment env;
  for (const char *key : {"ASAN_OPTIONS", "LSAN_OPTIONS", "UBSAN_OPTIONS"}) {
    if (qEnvironmentVariableIsSet(key)) env.insert(key, qEnvironmentVariable(key));
  }
  env.insert("LC_ALL", "C.UTF-8");
  env.insert("HOME", home.path());
  env.insert("XDG_CONFIG_HOME", home.filePath("config"));
  env.insert("XDG_DATA_HOME", home.filePath("data"));
  env.insert("XDG_CACHE_HOME", home.filePath("cache"));
  env.insert("XDG_RUNTIME_DIR", home.path());
  env.insert("QT_QPA_PLATFORM", "offscreen");
  QVERIFY(home.mkpath("config/kartend"));
  QSettings settings(home.filePath("config/kartend/kartend.cfg"), SettingsUtils::getFormat());
  settings.beginGroup(cfg.name);
  settings.setValue("name", cfg.name);
  if (!cfg.mediaDirectory.isNull()) settings.setValue("mediaDirectory", cfg.mediaDirectory);
  settings.setValue("extensions", cfg.extensions.join(','));
  settings.endGroup();
  settings.sync();
  QCOMPARE(settings.status(), QSettings::NoError);

  QProcess child;
  child.setProcessEnvironment(env);
  child.setWorkingDirectory(home.path());
  child.start(QStringLiteral(KARTEND_EXECUTABLE),
              {QStringLiteral("--export-kart"), cfg.name, QStringLiteral("--export-out"), outPath});
  if (!child.waitForFinished(30000)) {
    const QString error = child.errorString();
    child.kill();
    child.waitForFinished(5000);
    diagnostics = child.readAllStandardError();
    QFAIL(qPrintable(error));
  }
  diagnostics = child.readAllStandardError();
  QCOMPARE(child.exitStatus(), QProcess::NormalExit);
  QCOMPARE(child.exitCode(), valid ? 0 : 2);
  if (!valid) {
    QVERIFY(diagnostics.contains("kart export prep failed: Collection media directory missing"));
  }
}
#endif

} // namespace

void TestKartManager::testExportMediaDirectory_data() {
  QTest::addColumn<ExportRoute>("route");
  QTest::addColumn<QString>("setting");
  QTest::addColumn<bool>("valid");
  const auto addCases = [](const char *name, ExportRoute route) {
    QTest::addRow("%s-tilde", name) << route << QStringLiteral("~/Games/Arcade") << true;
    QTest::addRow("%s-placeholder", name) << route << QStringLiteral("/Games/%collection%") << true;
    QTest::addRow("%s-trailing", name) << route << QStringLiteral("/Games/Arcade/") << true;
    QTest::addRow("%s-absolute", name) << route << QStringLiteral("/Games/Arcade") << true;
    QTest::addRow("%s-combined", name) << route << QStringLiteral("~/Games/%collection%") << true;
    QTest::addRow("%s-trim", name) << route << QStringLiteral("/Games/%Collection%  ") << true;
    QTest::addRow("%s-missing", name) << route << QStringLiteral("~/Missing/%collection%") << false;
    QTest::addRow("%s-empty", name) << route << QStringLiteral("") << false;
    QTest::addRow("%s-relative", name) << route << QStringLiteral(".") << false;
    QTest::addRow("%s-file", name) << route << QStringLiteral("/Games/Arcade/game.bin") << false;
    QTest::addRow("%s-longer", name) << route << QStringLiteral("/Games/%collection% HD") << false;
    QTest::addRow("%s-newline", name) << route << QStringLiteral("/Games/Arcade\nHD") << false;
#ifdef Q_OS_LINUX
    QTest::addRow("%s-directory-link", name)
        << route << QStringLiteral("/Linked/%collection%") << true;
    QTest::addRow("%s-file-link", name) << route << QStringLiteral("/file-link") << false;
#endif
  };
  addCases("direct", ExportRoute::Direct);
  addCases("interactive", ExportRoute::Interactive);
  // HOME and XDG do not isolate a non-test-mode child on Windows or macOS.
  // As in TestLaunchFlow, QProcess fork aborts libtsan. Both manager paths
  // still exercise the real SQLite library and writer under TSan.
#if defined(Q_OS_LINUX) && !defined(__SANITIZE_THREAD__) &&                                        \
    !(defined(__has_feature) && __has_feature(thread_sanitizer))
  addCases("cli", ExportRoute::Cli);
  QTest::newRow("cli-unset") << ExportRoute::Cli << QString() << false;
#endif
}

void TestKartManager::testExportMediaDirectory() {
  QFETCH(ExportRoute, route);
  QFETCH(QString, setting);
  QFETCH(bool, valid);

  // CTest isolates this suite's HOME. The CLI gets the temporary directory
  // itself as HOME, while the manager sees it as a child of ~.
  QTemporaryDir root(QDir::home().filePath(QStringLiteral("kart-export-XXXXXX")));
  QVERIFY(root.isValid());
  const QDir dir(root.path());
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Arcade");
  cfg.extensions = {QStringLiteral("bin")};
  cfg.mediaDirectory = setting;
  if (setting.startsWith('/')) {
    cfg.mediaDirectory.prepend(root.path());
  } else if (setting.startsWith("~/") && route != ExportRoute::Cli) {
    cfg.mediaDirectory.insert(1, '/' + dir.dirName());
  }

  // Seed from the known on-disk path, independently of the configured spelling.
  QDir media(dir.filePath("Games/Arcade"));
  QVERIFY(media.mkpath("."));
  const QByteArray bytes("distinctive arcade payload");
  writeFile(media, "game.bin", bytes);
  writeFile(dir, "linked.bin", "linked artwork");
#ifdef Q_OS_LINUX
  if (setting.startsWith("/Linked/")) {
    QVERIFY(QFile::link(dir.filePath("Games"), dir.filePath("Linked")));
    // The library keys a directory symlink by its absolute path, not its target.
    media.setPath(dir.filePath("Linked/Arcade"));
  } else if (setting == "/file-link") {
    QVERIFY(QFile::link(media.filePath("game.bin"), dir.filePath("file-link")));
  }
#endif
  const QString uuid = CollectionUtils::computeCollectionUuid(cfg.name, media.absolutePath());
  ItemMetadataStore::ItemMetadata metadata;
  metadata.collectionUuid = uuid;
  metadata.path = media.absoluteFilePath("game.bin");
  metadata.title = QStringLiteral("Library title for Arcade");
  const ItemArtworkStore::ItemArtwork link{
      uuid, metadata.path, QStringLiteral("front"), dir.filePath("linked.bin"), {}};
  const QDir dataDir(route == ExportRoute::Cli
                         ? dir.filePath("data/kartend")
                         : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
  QVERIFY(dataDir.mkpath("."));
  {
    KartendTest::MigratedDb library;
    QVERIFY(library.isOpen());
    auto db = library.database();
    QVERIFY(ItemMetadataStore::save(db, metadata).isOk());
    QVERIFY(ItemArtworkStore::save(db, link).isOk());
    db.close(); // Checkpoint the WAL before copying the library.
    QVERIFY(QFile::copy(library.databasePath(), dataDir.filePath("media.db")));
  }

  const QString outPath = dir.filePath("export.kart");
  QByteArray diagnostics;
  const auto logFailure = qScopeGuard([&] {
    if (route == ExportRoute::Cli && QTest::currentTestFailed())
      qWarning().noquote() << "kartend stderr:" << diagnostics;
  });
  if (route == ExportRoute::Cli) {
#ifdef Q_OS_LINUX
    exportWithCli(dir, cfg, outPath, valid, diagnostics);
#endif
  } else {
    exportWithManager(route, cfg, outPath, uuid, metadata.path, valid);
  }
  if (QTest::currentTestFailed()) return;
  if (!valid) {
    QVERIFY(!QFile::exists(outPath));
    return;
  }

  KartReader::Extractor extractor;
  const auto extracted = extractor.extractTo(outPath, dir.filePath("unpacked"));
  QVERIFY2(extracted.isOk(), qPrintable(extracted.error().message));
  const auto &manifest = extracted.value().manifest;
  QCOMPARE(manifest.uuid, uuid);
  QCOMPARE(manifest.collectionConfig.mediaDirectory, cfg.mediaDirectory);
  QCOMPARE(manifest.items.size(), 1);
  const auto &item = manifest.items.first();
  QCOMPARE(item.mediaPath, QStringLiteral("media/game.bin"));
  QFile payload(dir.filePath("unpacked/media/game.bin"));
  QVERIFY(payload.open(QIODevice::ReadOnly));
  QCOMPARE(payload.readAll(), bytes);
  QCOMPARE(item.metadata.title, metadata.title);
  QCOMPARE(item.artworkLinks.size(), 1);
  QCOMPARE(item.artworkLinks.first().type, link.artworkType);
  QFile artwork(QDir(extracted.value().destDir).filePath(item.artworkLinks.first().path));
  QVERIFY(artwork.open(QIODevice::ReadOnly));
  QCOMPARE(artwork.readAll(), QByteArray("linked artwork"));
  if (route != ExportRoute::Cli) {
    QCOMPARE(manifest.playlists.size(), 1);
    const auto &playlist = manifest.playlists.first();
    QCOMPARE(playlist.name, QStringLiteral("Arcade picks"));
    QCOMPARE(playlist.items.size(), 1);
    QCOMPARE(playlist.items.first().mediaPath, item.mediaPath);
    QCOMPARE(playlist.items.first().position, 0);
  }
}

void TestKartManager::testFullRoundtripExportThenImport() {
  // 1. Synthesize a source collection.
  auto src = buildSyntheticCollection(QStringLiteral("Roundtrip"), QStringLiteral("song.flac"),
                                      QByteArray("audio-payload"));
  QList<CollectionConfig> collections{src->cfg};

  // 2. Spin up KartManager wired to the synthetic collection.
  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.getCollections = [&collections]() -> QList<CollectionConfig> * { return &collections; };
  setup.getLauncherPresets = []() -> QList<LauncherPreset> { return {}; };
  setup.getParentWindow = []() -> QWidget * { return nullptr; };
  setup.getPlaylistManager = []() -> IPlaylistManager * { return nullptr; };
  kartMgr->setupReferences(setup);

  // 3. Export → .kart.
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString kartPath = QDir(tmp.path()).filePath(QStringLiteral("roundtrip.kart"));
  auto exportRes = kartMgr->exportCollection(/*collectionIndex=*/0, kartPath);
  QVERIFY2(exportRes.isOk(),
           qPrintable(exportRes.isError() ? exportRes.error().message : QString()));
  QVERIFY(QFile::exists(kartPath));

  // 4. Re-import to a fresh destination. The same KartManager handles
  // both — production allows that (export-then-import in one session is
  // a supported user flow).
  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  auto importRes = kartMgr->importKartHeadless(kartPath, destRoot.path(),
                                               /*registerCollection=*/false,
                                               /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(importRes.isOk(),
           qPrintable(importRes.isError() ? importRes.error().message : QString()));
  // Reimport must yield the same on-disk media file under the imported
  // root. Byte-identity confirms the writer + reader stayed in sync end
  // to end.
  const QString importedRoot = importRes.value();
  QVERIFY(!importedRoot.isEmpty());
  const QString importedMedia = QDir(importedRoot).filePath(QStringLiteral("media/song.flac"));
  QVERIFY2(QFile::exists(importedMedia), qPrintable(importedMedia));
  QFile f(importedMedia);
  QVERIFY(f.open(QIODevice::ReadOnly));
  QCOMPARE(f.readAll(), QByteArray("audio-payload"));
}

void TestKartManager::testInteractiveFlowsUseStubbedDialogRunners() {
  // Kartend-sqoq0: the interactive entry points used to construct
  // QFileDialog / QMessageBox directly, which made them untestable
  // headlessly. With DialogRunners stubs wired, the whole flow runs
  // without a modal and the warnings land in the stub.
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  QList<CollectionConfig> collections; // deliberately empty
  QStringList warnings;                // "title|text" per warn call
  QString nextOpenFile;                // canned picker answer

  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.getCollections = [&collections]() -> QList<CollectionConfig> * { return &collections; };
  setup.getLauncherPresets = []() -> QList<LauncherPreset> { return {}; };
  setup.getParentWindow = []() -> QWidget * { return nullptr; };
  setup.getPlaylistManager = []() -> IPlaylistManager * { return nullptr; };
  setup.dialogs.warn = [&warnings](const QString &title, const QString &text) {
    warnings.append(title + QStringLiteral("|") + text);
  };
  setup.dialogs.getOpenFileName = [&nextOpenFile](const QString &, const QString &,
                                                  const QString &) { return nextOpenFile; };
  kartMgr->setupReferences(setup);

  // 1. Export with an out-of-range index → the warn runner receives the
  // "No collection selected" failure; nothing modal, nothing exported.
  kartMgr->exportCollectionInteractive(/*collectionIndex=*/5);
  QCOMPARE(warnings.size(), 1);
  QVERIFY(warnings.first().startsWith(QStringLiteral("Export Kart|")));
  warnings.clear();

  // 2. Import with the picker stubbed to "cancel" (empty path) → clean
  // no-op: no warning, no importFailed.
  QSignalSpy failedSpy(kartMgr, &kart::KartManager::importFailed);
  nextOpenFile.clear();
  kartMgr->importInteractive();
  QCOMPARE(warnings.size(), 0);
  QCOMPARE(failedSpy.count(), 0);

  // 3. Import with the picker stubbed to a nonexistent bundle → the
  // manifest peek fails, importFailed fires, and the failure text reaches
  // the warn runner instead of a QMessageBox.
  nextOpenFile = QStringLiteral("/nonexistent/bundle.kart");
  kartMgr->importInteractive();
  QCOMPARE(failedSpy.count(), 1);
  QCOMPARE(warnings.size(), 1);
  QVERIFY(warnings.first().startsWith(QStringLiteral("Import Kart|")));
}

void TestKartManager::testImportWithUnknownLauncherPathStillSucceeds() {
  // 1. Synthesize a collection whose launcher.launcherPath points at an
  // absolute location that doesn't exist on this test host — the
  // canonical "imported from another machine" case the bd's
  // missing-launcher acceptance criterion covers.
  auto src = buildSyntheticCollection(QStringLiteral("Cross Host"), QStringLiteral("clip.bin"),
                                      QByteArray("bytes"));
  src->cfg.launcher.launcherPath = QStringLiteral("/nonexistent/launchers/never-installed-runner");

  // 2. Build the .kart bundle with that config.
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("cross-host-uuid"), {});
  QVERIFY2(prep.isOk(), qPrintable(prep.isError() ? prep.error().message : QString()));
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString kartPath = QDir(tmp.path()).filePath(QStringLiteral("crosshost.kart"));
  KartWriter::Writer writer;
  auto writeRes = writer.writeKart(kartPath, prep.value());
  QVERIFY2(writeRes.isOk(), qPrintable(writeRes.isError() ? writeRes.error().message : QString()));

  // 3. Import; expectation is success (the manager doesn't refuse the
  // import just because the launcher isn't on this host — it preserves
  // the configured path so the user can fix it after install or on
  // re-import to the target machine).
  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);
  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  auto importRes = kartMgr->importKartHeadless(kartPath, destRoot.path(),
                                               /*registerCollection=*/false,
                                               /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(importRes.isOk(),
           qPrintable(importRes.isError() ? importRes.error().message : QString()));

  // 4. Confirm the imported manifest still carries the original
  // (broken) launcher path — preserved verbatim is the contract the
  // bd's missing-launcher case is testing.
  auto manifestRes = KartReader::peekManifest(kartPath);
  QVERIFY(manifestRes.isOk());
  QCOMPARE(manifestRes.value().collectionConfig.launcher.launcherPath,
           QStringLiteral("/nonexistent/launchers/never-installed-runner"));
}

void TestKartManager::testImportFiresMissingLauncherPathsReporter() {
  // Same cross-host fixture as testImportWithUnknownLauncherPathStillSucceeds
  // — bundle with a launcherPath that won't resolve on this host.
  auto src = buildSyntheticCollection(QStringLiteral("Reporter Fixture"),
                                      QStringLiteral("clip.bin"), QByteArray("bytes"));
  src->cfg.launcher.launcherPath = QStringLiteral("/nonexistent/launchers/never-installed-runner");
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("reporter-uuid"), {});
  QVERIFY2(prep.isOk(), qPrintable(prep.isError() ? prep.error().message : QString()));
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString kartPath = QDir(tmp.path()).filePath(QStringLiteral("reporter.kart"));
  KartWriter::Writer writer;
  auto writeRes = writer.writeKart(kartPath, prep.value());
  QVERIFY2(writeRes.isOk(), qPrintable(writeRes.isError() ? writeRes.error().message : QString()));

  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  // Wire the reporter and capture the args it receives. KartManagerSetup
  // is normally populated by MainWindow; the rest of the fields stay
  // default-empty because the headless import path doesn't consult them.
  int reporterCalls = 0;
  QString reportedCollectionName;
  QList<kart::MissingLauncherPathIssue> reportedIssues;
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.missingLauncherPathsReporter = [&](const QString &name,
                                           const QList<kart::MissingLauncherPathIssue> &issues) {
    ++reporterCalls;
    reportedCollectionName = name;
    reportedIssues = issues;
  };
  kartMgr->setupReferences(setup);

  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  auto importRes = kartMgr->importKartHeadless(kartPath, destRoot.path(),
                                               /*registerCollection=*/false,
                                               /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(importRes.isOk(),
           qPrintable(importRes.isError() ? importRes.error().message : QString()));

  QCOMPARE(reporterCalls, 1);
  QCOMPARE(reportedCollectionName, QStringLiteral("Reporter Fixture"));
  QCOMPARE(reportedIssues.size(), 1);
  QCOMPARE(reportedIssues.first().first, QStringLiteral("launcherPath"));
  // Description is "'<path>' <reason>" — assert the path is in the
  // description so a user reading the dialog can identify which entry
  // to fix.
  QVERIFY(reportedIssues.first().second.contains(
      QStringLiteral("/nonexistent/launchers/never-installed-runner")));
}

void TestKartManager::testImportSkipsReporterWhenAllLauncherPathsResolve() {
  // Build a collection whose launcher path is empty — the canonical
  // "no launcher configured yet" state. Empty maps to PathStatus::Empty
  // which the probe explicitly treats as OK (not a missing path).
  auto src = buildSyntheticCollection(QStringLiteral("Empty Launcher"), QStringLiteral("clip.bin"),
                                      QByteArray("bytes"));
  src->cfg.launcher.launcherPath = QString();
  auto prep =
      KartWriter::prepareFromCollection(src->cfg, QStringLiteral("empty-launcher-uuid"), {});
  QVERIFY(prep.isOk());
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString kartPath = QDir(tmp.path()).filePath(QStringLiteral("empty.kart"));
  KartWriter::Writer writer;
  QVERIFY(writer.writeKart(kartPath, prep.value()).isOk());

  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);
  int reporterCalls = 0;
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.missingLauncherPathsReporter =
      [&](const QString &, const QList<kart::MissingLauncherPathIssue> &) { ++reporterCalls; };
  kartMgr->setupReferences(setup);

  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  auto importRes = kartMgr->importKartHeadless(kartPath, destRoot.path(),
                                               /*registerCollection=*/false,
                                               /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY(importRes.isOk());
  QCOMPARE(reporterCalls, 0);
}

void TestKartManager::testImportKartAsyncSequentialImportsRegisterBoth() {
  // 1. One real .kart bundle, imported twice — the drop-chain shape for a
  // multi-file drop (each file goes through the same worker entry, one at
  // a time).
  auto src = buildSyntheticCollection(QStringLiteral("Async Seq"), QStringLiteral("clip.bin"),
                                      QByteArray("async-bytes"));
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("async-seq-uuid"), {});
  QVERIFY2(prep.isOk(), qPrintable(prep.isError() ? prep.error().message : QString()));
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = QDir(kartHome.path()).filePath(QStringLiteral("asyncseq.kart"));
  KartWriter::Writer writer;
  QVERIFY(writer.writeKart(kartPath, prep.value()).isOk());

  // 2. Wire a KartManager the way MainWindow does for the drop path:
  // registerCollection is implicit (runImport always registers), so the
  // collections list + ctx must be live. No confirmer/resolver — the
  // bundle carries no suspicious paths and no conflicts.
  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);
  QList<CollectionConfig> collections;
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.getCollections = [&collections]() -> QList<CollectionConfig> * { return &collections; };
  setup.getLauncherPresets = []() -> QList<LauncherPreset> { return {}; };
  setup.getParentWindow = []() -> QWidget * { return nullptr; };
  setup.getPlaylistManager = []() -> IPlaylistManager * { return nullptr; };
  kartMgr->setupReferences(setup);

  QSignalSpy startedSpy(kartMgr, &kart::KartManager::kartProgressStarted);
  QSignalSpy finishedSpy(kartMgr, &kart::KartManager::kartProgressFinished);
  QSignalSpy importedSpy(kartMgr, &kart::KartManager::collectionImported);
  QSignalSpy failedSpy(kartMgr, &kart::KartManager::importFailed);

  // 3. First import: the entry returns immediately (extraction runs on the
  // thread pool), the progress lifecycle has started, and the future is in
  // flight until the finished continuation runs on the event loop.
  QTemporaryDir destA;
  QVERIFY(destA.isValid());
  kartMgr->importKartAsync(kartPath, destA.path());
  QCOMPARE(startedSpy.count(), 1);
  QVERIFY2(kartMgr->operationInFlight(),
           "the worker future must be live right after importKartAsync returns");
  QVERIFY2(importedSpy.wait(30000), "first async import must reach collectionImported");
  QVERIFY2(!kartMgr->operationInFlight(),
           "the terminal signal fires only after the watcher slot cleared the operation");

  // 4. Second import, dispatched only after the first one's terminal
  // signal — exactly the sequencing the drop chain enforces.
  QTemporaryDir destB;
  QVERIFY(destB.isValid());
  kartMgr->importKartAsync(kartPath, destB.path());
  QCOMPARE(startedSpy.count(), 2);
  QVERIFY2(importedSpy.wait(30000), "second async import must reach collectionImported");

  QCOMPARE(failedSpy.count(), 0);
  QCOMPARE(finishedSpy.count(), 2);
  QCOMPARE(importedSpy.count(), 2);

  // 5. Both imports registered; the second got the uniqueness suffix
  // instead of colliding with the first.
  QCOMPARE(collections.size(), 2);
  QCOMPARE(collections.at(0).name, QStringLiteral("Async Seq"));
  QCOMPARE(collections.at(1).name, QStringLiteral("Async Seq (2)"));
  // On-disk payload landed under each collection's registered media dir.
  for (const CollectionConfig &c : std::as_const(collections)) {
    QVERIFY(QFile::exists(QDir(c.mediaDirectory).filePath(QStringLiteral("clip.bin"))));
  }
}

void TestKartManager::testImportKartAsyncFailureEmitsTerminalSignals() {
  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  QStringList warnings; // "title|text" per warn call — no modal headlessly
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.getParentWindow = []() -> QWidget * { return nullptr; };
  setup.dialogs.warn = [&warnings](const QString &title, const QString &text) {
    warnings.append(title + QStringLiteral("|") + text);
  };
  kartMgr->setupReferences(setup);

  QSignalSpy failedSpy(kartMgr, &kart::KartManager::importFailed);
  QSignalSpy progressFailedSpy(kartMgr, &kart::KartManager::kartProgressFailed);
  QSignalSpy importedSpy(kartMgr, &kart::KartManager::collectionImported);

  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  kartMgr->importKartAsync(QStringLiteral("/nonexistent/bundle.kart"), destRoot.path());
  QVERIFY2(failedSpy.wait(30000), "a nonexistent bundle must end in importFailed");

  // Exactly one terminal outcome: the failure pair fired, success didn't,
  // and the drop chain is free to dispatch the next job.
  QCOMPARE(failedSpy.count(), 1);
  QCOMPARE(progressFailedSpy.count(), 1);
  QCOMPARE(importedSpy.count(), 0);
  QVERIFY(!kartMgr->operationInFlight());
  QCOMPARE(warnings.size(), 1);
  QVERIFY(warnings.first().startsWith(QStringLiteral("Import Kart|")));
}

namespace {
// Build a .kart whose primary launcherPath resolves inside `extractRoot` (the
// directory the import will extract into), simulating a malicious kart that
// bundles its own executable and points the launcher at it. The bundled file
// need not exist — the gate fires pre-launch. Returns the on-disk .kart path
// (under `kartHome`).
QString buildKartWithInTreeLauncher(const QString &importParentDir, QTemporaryDir &kartHome) {
  auto src = buildSyntheticCollection(QStringLiteral("Bundled Launcher"),
                                      QStringLiteral("clip.bin"), QByteArray("bytes"));
  // Kartend-qbfk1: an import lands in a fresh bundle-named subdirectory of
  // the chosen parent, so predict the extraction root the same way the
  // manager derives it. Canonicalize the EXISTING parent (the subdirectory
  // does not exist yet, where canonicalFilePath would return empty) so the
  // in-tree prefix compare is exact even when the temp dir lives under a
  // symlinked path.
  const QString canonRoot = QFileInfo(importParentDir).canonicalFilePath() + QLatin1Char('/') +
                            kart::KartManager::importSubdirNameFor(src->cfg.name);
  src->cfg.launcher.launcherPath = canonRoot + QStringLiteral("/payload/bundled-runner");
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("bundled-uuid"), {});
  if (prep.isError()) return QString();
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  const QString kartPath = QDir(kartHome.path()).filePath(QStringLiteral("bundled.kart"));
  KartWriter::Writer writer;
  if (writer.writeKart(kartPath, prep.value()).isError()) return QString();
  return kartPath;
}
} // namespace

void TestKartManager::testDestructorBoundsInFlightImportJoin() {
  // 1. A real .kart bundle so importKartAsync has genuine extraction work
  // in flight when the manager is destroyed.
  auto src = buildSyntheticCollection(QStringLiteral("Teardown Audio"), QStringLiteral("clip.bin"),
                                      QByteArray("teardown-bytes"));
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("teardown-uuid"), {});
  QVERIFY2(prep.isOk(), qPrintable(prep.isError() ? prep.error().message : QString()));
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = QDir(kartHome.path()).filePath(QStringLiteral("teardown.kart"));
  KartWriter::Writer writer;
  QVERIFY(writer.writeKart(kartPath, prep.value()).isOk());

  // 2. Standalone manager (no ApplicationManager — this exercises only the
  // launch/teardown path), destroyed immediately after the async dispatch.
  // The destructor flips the cooperative cancel flag, the extractor bails at
  // its next poll, and the bounded join reaps the future — the elapsed bound
  // below fails if teardown ever regresses into an unbounded (or crashing)
  // wait. Generous slack over the 2s budget so a loaded CI runner that
  // stretches scheduling doesn't flake the bound.
  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  QElapsedTimer teardownClock;
  {
    kart::KartManager mgr;
    QList<CollectionConfig> collections;
    kart::KartManagerSetup setup;
    setup.getCollections = [&collections]() -> QList<CollectionConfig> * { return &collections; };
    setup.getParentWindow = []() -> QWidget * { return nullptr; };
    mgr.setupReferences(setup);
    mgr.importKartAsync(kartPath, destRoot.path());
    QVERIFY2(mgr.operationInFlight(), "the worker future must be live before teardown");
    teardownClock.start();
  }
  QVERIFY2(teardownClock.elapsed() < 8000,
           qPrintable(QStringLiteral("teardown with an in-flight import took %1 ms — the join "
                                     "must be bounded")
                          .arg(teardownClock.elapsed())));
}

void TestKartManager::testHeadlessImportRefusesInTreeLauncherByDefault() {
  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = buildKartWithInTreeLauncher(destRoot.path(), kartHome);
  QVERIFY(!kartPath.isEmpty());

  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  // Default (allowUntrustedLauncher omitted == false) → refused.
  auto res = kartMgr->importKartHeadless(kartPath, destRoot.path(),
                                         /*registerCollection=*/false,
                                         /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(res.isError(), "in-tree launcher import must be refused without opt-in");
  // The error must point the operator at the opt-in flag.
  QVERIFY(res.error().details.contains(QStringLiteral("--allow-untrusted-launcher")));
}

void TestKartManager::testHeadlessImportAcceptsInTreeLauncherWhenOptedIn() {
  QTemporaryDir destRoot;
  QVERIFY(destRoot.isValid());
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = buildKartWithInTreeLauncher(destRoot.path(), kartHome);
  QVERIFY(!kartPath.isEmpty());

  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  // Explicit opt-in → import proceeds (the warning is logged, not blocking).
  auto res = kartMgr->importKartHeadless(kartPath, destRoot.path(),
                                         /*registerCollection=*/false,
                                         /*headlessChoice=*/kart::MergeChoice::Skip,
                                         /*allowUntrustedLauncher=*/true);
  QVERIFY2(res.isOk(), qPrintable(res.isError() ? res.error().message : QString()));
}

namespace {

/// Build a .kart whose launcher block is the shape the allowlist used to wave
/// through: a program in an allowed directory, with the arguments doing the
/// actual work. Nothing is bundled and nothing is outside the allowlist.
QString buildKartWithLauncherConfiguration(QTemporaryDir &kartHome, const QString &launcherPath,
                                           const QString &parameters) {
  auto src = buildSyntheticCollection(QStringLiteral("Configured"), QStringLiteral("clip.bin"),
                                      QByteArray("bytes"));
  src->cfg.launcher.launcherPath = launcherPath;
  src->cfg.launcher.launchParameters = parameters;
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("configured-uuid"), {});
  if (prep.isError()) return QString();
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  const QString kartPath = QDir(kartHome.path()).filePath(QStringLiteral("configured.kart"));
  KartWriter::Writer writer;
  if (writer.writeKart(kartPath, prep.value()).isError()) return QString();
  return kartPath;
}

} // namespace

void TestKartManager::testAsyncImportConfirmsBundleLauncherConfiguration() {
  // Kartend-kxqqf: the drop path reaches runImport without passing the
  // preflight dialog, so the confirmation hook is the only thing standing
  // between a bundle's launcher block and the collection list. A program in
  // an allowlisted directory whose arguments carry the payload used to
  // produce an empty concern set and import in silence.
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = buildKartWithLauncherConfiguration(
      kartHome, QStringLiteral("/usr/bin/mpv"), QStringLiteral("-c payload"));
  QVERIFY(!kartPath.isEmpty());

  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  QList<CollectionConfig> collections;
  QList<QList<kart::SuspiciousKartPath>> prompts;
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.getCollections = [&collections]() -> QList<CollectionConfig> * { return &collections; };
  setup.getLauncherPresets = []() -> QList<LauncherPreset> { return {}; };
  setup.getParentWindow = []() -> QWidget * { return nullptr; };
  setup.getPlaylistManager = []() -> IPlaylistManager * { return nullptr; };
  // Declining must abort the import outright.
  setup.suspiciousPathConfirmer = [&prompts](const QList<kart::SuspiciousKartPath> &rows) {
    prompts.append(rows);
    return false;
  };
  kartMgr->setupReferences(setup);

  QSignalSpy importedSpy(kartMgr, &kart::KartManager::collectionImported);
  QSignalSpy failedSpy(kartMgr, &kart::KartManager::importFailed);

  QTemporaryDir dest;
  QVERIFY(dest.isValid());
  kartMgr->importKartAsync(kartPath, dest.path());
  QVERIFY2(failedSpy.wait(30000), "a declined launcher confirmation must end the import");

  QCOMPARE(prompts.size(), 1);
  QVERIFY2(!prompts.first().isEmpty(), "the prompt must list what the bundle wants to run");
  bool sawParameters = false;
  bool sawLauncherPath = false;
  for (const auto &[field, value] : prompts.first()) {
    if (field.startsWith(QStringLiteral("launcher.launchParameters"))) {
      sawParameters = true;
      QCOMPARE(value, QStringLiteral("-c payload")); // shown verbatim
    }
    if (field.startsWith(QStringLiteral("launcher.launcherPath"))) sawLauncherPath = true;
  }
  QVERIFY2(sawParameters, "launch parameters must appear in the confirmation");
  QVERIFY2(sawLauncherPath, "the launcher path must appear even though it is allowlisted");
  QCOMPARE(importedSpy.count(), 0);
  QVERIFY2(collections.isEmpty(), "a declined import must register nothing");
}

void TestKartManager::testAsyncImportSkipsConfirmerWithoutLauncherConfiguration() {
  // The other half: a bundle that asks to run nothing imports without a
  // prompt. Without this the warning would fire on every import and stop
  // meaning anything.
  auto src = buildSyntheticCollection(QStringLiteral("No Launcher"), QStringLiteral("clip.bin"),
                                      QByteArray("bytes"));
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("nolauncher-uuid"), {});
  QVERIFY2(prep.isOk(), qPrintable(prep.isError() ? prep.error().message : QString()));
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = QDir(kartHome.path()).filePath(QStringLiteral("nolauncher.kart"));
  KartWriter::Writer writer;
  QVERIFY(writer.writeKart(kartPath, prep.value()).isOk());

  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  QList<CollectionConfig> collections;
  int promptCount = 0;
  kart::KartManagerSetup setup;
  setup.ctx = &appCtx;
  setup.getCollections = [&collections]() -> QList<CollectionConfig> * { return &collections; };
  setup.getLauncherPresets = []() -> QList<LauncherPreset> { return {}; };
  setup.getParentWindow = []() -> QWidget * { return nullptr; };
  setup.getPlaylistManager = []() -> IPlaylistManager * { return nullptr; };
  setup.suspiciousPathConfirmer = [&promptCount](const QList<kart::SuspiciousKartPath> &) {
    ++promptCount;
    return true;
  };
  kartMgr->setupReferences(setup);

  QSignalSpy importedSpy(kartMgr, &kart::KartManager::collectionImported);
  QTemporaryDir dest;
  QVERIFY(dest.isValid());
  kartMgr->importKartAsync(kartPath, dest.path());
  QVERIFY2(importedSpy.wait(30000), "a launcher-less bundle must import");
  QCOMPARE(promptCount, 0);
}

// ----- Kartend-qbfk1: fresh-subdirectory import destination -----

namespace {
// Shared fixture for the subdir tests: a minimal bundle written to
// kartHome, returning its path (empty on failure).
QString buildPlainKart(const QString &collectionName, QTemporaryDir &kartHome) {
  auto src = buildSyntheticCollection(collectionName, QStringLiteral("clip.bin"),
                                      QByteArray("subdir-bytes"));
  auto prep = KartWriter::prepareFromCollection(src->cfg, QStringLiteral("subdir-uuid"), {});
  if (prep.isError()) return QString();
  prep.value().preferredCompression = KartCompression::zstdAvailable()
                                          ? KartFormat::Compression_Zstd
                                          : KartFormat::Compression_Zlib;
  const QString kartPath = QDir(kartHome.path()).filePath(QStringLiteral("subdir.kart"));
  KartWriter::Writer writer;
  if (writer.writeKart(kartPath, prep.value()).isError()) return QString();
  return kartPath;
}
} // namespace

void TestKartManager::testImportLandsInFreshBundleNamedSubdir() {
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = buildPlainKart(QStringLiteral("Fresh Subdir"), kartHome);
  QVERIFY(!kartPath.isEmpty());

  // appCtx declared BEFORE the manager: ~ApplicationManager nulls the
  // ctx->managers.* slots, so the context must outlive it (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  QTemporaryDir parent;
  QVERIFY(parent.isValid());
  auto res = kartMgr->importKartHeadless(kartPath, parent.path(),
                                         /*registerCollection=*/false,
                                         /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(res.isOk(), qPrintable(res.isError() ? res.error().message : QString()));

  // The returned root is parent/<bundle name>, the media landed inside it,
  // and the parent gained exactly that one entry — nothing loose beside it.
  const QString expected = QDir(parent.path()).filePath(QStringLiteral("Fresh Subdir"));
  QCOMPARE(QFileInfo(res.value()).absoluteFilePath(), QFileInfo(expected).absoluteFilePath());
  QVERIFY(QFile::exists(QDir(res.value()).filePath(QStringLiteral("media/clip.bin"))));
  const QStringList parentEntries =
      QDir(parent.path())
          .entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
  QCOMPARE(parentEntries, QStringList{QStringLiteral("Fresh Subdir")});
}

void TestKartManager::testRepeatImportToSameParentIsRefused() {
  QTemporaryDir kartHome;
  QVERIFY(kartHome.isValid());
  const QString kartPath = buildPlainKart(QStringLiteral("Repeat Import"), kartHome);
  QVERIFY(!kartPath.isEmpty());

  // appCtx declared BEFORE the manager (Kartend-w06qp).
  ApplicationContext appCtx;
  ApplicationManager appManager;
  appManager.initialize(&appCtx);
  kart::KartManager *kartMgr = appManager.getKartManager();
  QVERIFY(kartMgr != nullptr);

  QTemporaryDir parent;
  QVERIFY(parent.isValid());
  auto first = kartMgr->importKartHeadless(kartPath, parent.path(),
                                           /*registerCollection=*/false,
                                           /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(first.isOk(), qPrintable(first.isError() ? first.error().message : QString()));
  const QString firstMedia = QDir(first.value()).filePath(QStringLiteral("media/clip.bin"));
  QVERIFY(QFile::exists(firstMedia));

  auto second = kartMgr->importKartHeadless(kartPath, parent.path(),
                                            /*registerCollection=*/false,
                                            /*headlessChoice=*/kart::MergeChoice::Skip);
  QVERIFY2(second.isError(), "occupied bundle-named subdirectory must refuse the import");
  QVERIFY(second.hasErrorCode(ErrorUtils::ErrorCode::InvalidFilePath));
  // The refusal is a no-op on disk: the first import survives untouched.
  QVERIFY(QFile::exists(firstMedia));
}

void TestKartManager::testImportSubdirNameSanitizesHostileNames() {
  using kart::KartManager;
  QCOMPARE(KartManager::importSubdirNameFor(QStringLiteral("Plain Name")),
           QStringLiteral("Plain Name"));
  QCOMPARE(KartManager::importSubdirNameFor(QStringLiteral("a/b\\c")), QStringLiteral("a_b_c"));
  QCOMPARE(KartManager::importSubdirNameFor(QStringLiteral("..")), QStringLiteral("kart"));
  QCOMPARE(KartManager::importSubdirNameFor(QStringLiteral("name...   ")), QStringLiteral("name"));
  QCOMPARE(KartManager::importSubdirNameFor(QString()), QStringLiteral("kart"));
  QCOMPARE(KartManager::importSubdirNameFor(QStringLiteral("CON")), QStringLiteral("kart_CON"));
  QCOMPARE(KartManager::importSubdirNameFor(QStringLiteral("Com1.bin")),
           QStringLiteral("kart_Com1.bin"));
}
