#include "test_detailspanemanager.h"

#include "applicationmanager.h"
#include "collection/collectionconfig.h"
#include "collection/launcherconfig.h"
#include "collection/launcherpreset.h"
#include "detailspane.h"
#include "detailspanemanager.h"
#include "mainwindow.h"
// Kartend-xrj9r: this suite asserts only on in-memory coordinator state
// (never on persisted rows/INI), so it runs against the mocked fixture —
// no SQLite/QSettings setup per slot.
#include "mocks/mockedmainwindowfixture.h"
// The collection-row CPU test and the Collection-tab gallery test below read
// the library database, so they run on the real sandboxed on-disk SQLite
// database instead.
#include "applicationcontext.h"
#include "collection/typehelpers.h"
#include "entitymetadata.h"
#include "idatabasemanager.h"
#include "mainwindowfixture.h"
#include "pathutils.h"
#include "settingsmanager.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QSignalSpy>
#include <QStringList>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QToolButton>

void TestDetailsPaneManager::testConstructionInitialDefaults() {
  DetailsPaneManager mgr;

  // The default state is "no sidebar yet, nothing externally hidden, no
  // overlay active, no current collection". applySidebarStateForCollection
  // and setupReferences both rely on this baseline; a drifted default
  // here would cascade into the sidebar appearing for a never-selected
  // collection on startup.
  QVERIFY(!mgr.isSidebarVisible());
  QVERIFY(!mgr.isExternallyHidden());
  QCOMPARE(mgr.currentCollectionIndex(), -1);
  QVERIFY(mgr.sidebarWidget() == nullptr);
}

void TestDetailsPaneManager::testToggleSidebarIsNoOpWithoutDetailsPane() {
  DetailsPaneManager mgr;
  // toggleSidebar early-returns when m_DetailsPane is null. This is the
  // contract that lets InteractionManager hand off the toggle action
  // before setupReferences has run during early startup wiring. State
  // must remain pristine and no signal must fire — a regression that
  // mutated m_sidebarVisible before the null guard would emit a spurious
  // visibility change for a sidebar that doesn't exist yet.
  QSignalSpy visibilitySpy(&mgr, &DetailsPaneManager::sidebarVisibilityChanged);

  mgr.toggleSidebar();

  QVERIFY(!mgr.isSidebarVisible());
  QCOMPARE(visibilitySpy.count(), 0);
}

void TestDetailsPaneManager::testSetExternallyHiddenTogglesAndEmits() {
  DetailsPaneManager mgr;
  // setExternallyHidden is the cover-flow escape hatch: it forces the
  // sidebar hidden without touching the per-collection persisted
  // preference. The emitted visibility is (sidebarVisible && !hidden) so
  // a freshly-constructed manager whose persisted state is also false
  // emits "false" — the spy must see exactly one emission and the
  // accessor must observe the new override.
  QSignalSpy spy(&mgr, &DetailsPaneManager::sidebarVisibilityChanged);

  mgr.setExternallyHidden(true);

  QVERIFY(mgr.isExternallyHidden());
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.takeFirst().at(0).toBool(), false);
}

void TestDetailsPaneManager::testSetExternallyHiddenIdempotentDoesNotEmit() {
  DetailsPaneManager mgr;
  mgr.setExternallyHidden(true);
  QSignalSpy spy(&mgr, &DetailsPaneManager::sidebarVisibilityChanged);

  // Calling with the same value must short-circuit — without the guard,
  // a window resize or cover-flow re-entry that re-asserts the same
  // "hidden" state would emit a redundant visibility change and force
  // the layout pass to re-run for no reason.
  mgr.setExternallyHidden(true);

  QCOMPARE(spy.count(), 0);
  QVERIFY(mgr.isExternallyHidden());
}

void TestDetailsPaneManager::testSetOverlayActiveDoesNotCrash() {
  DetailsPaneManager mgr;
  // setOverlayActive has no readback API — its effect is internal to
  // updateSidebarLayout (skipping raise() while an overlay is on top).
  // Verifying it doesn't crash on a bare manager (where updateSidebarLayout
  // early-returns) is enough; the layout-side behaviour is exercised
  // implicitly by the live fixture path.
  mgr.setOverlayActive(true);
  mgr.setOverlayActive(false);
  mgr.setOverlayActive(true);
  // No assertion needed beyond "did not crash" — survival is the contract.
  QVERIFY(true);
}

void TestDetailsPaneManager::testApplySidebarStateForCollectionInvalidIndexIsNoOp() {
  DetailsPaneManager mgr;
  // Without collections wired, every index is out of range. The method
  // must early-return; m_currentCollectionIndex must stay at its -1
  // sentinel so downstream code that reads it (e.g. updateSidebarLayout
  // via the toggle path) can still tell "no selection".
  mgr.applySidebarStateForCollection(0);
  mgr.applySidebarStateForCollection(-1);
  mgr.applySidebarStateForCollection(999);

  QCOMPARE(mgr.currentCollectionIndex(), -1);
}

void TestDetailsPaneManager::testRefreshCollectionSummaryEarlyReturnsWithoutDetailsPane() {
  DetailsPaneManager mgr;
  // refreshCollectionSummary is called from many places (collection switch,
  // scan completion, settings save). It must be safe to invoke before the
  // sidebar widget is wired — a missing early-return would dereference
  // m_DetailsPane and crash on cold startup if the call beat setupReferences.
  mgr.refreshCollectionSummary();
  QVERIFY(true);
}

void TestDetailsPaneManager::testSidebarWidgetReturnsNullBeforeSetup() {
  DetailsPaneManager mgr;
  // sidebarWidget() is the IDetailsPaneManager role accessor used by
  // sibling managers (e.g. EventManager) to reach the pane. Before
  // setupReferences resolves the dynamic_cast<DetailsPane*>(setup.sidebar),
  // it must return null so callers' null-checks succeed instead of
  // dereferencing a stale pointer.
  QVERIFY(mgr.sidebarWidget() == nullptr);
}

void TestDetailsPaneManager::testFixtureExposesDetailsPaneManagerViaApplicationManager() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  auto *details = win->getApplicationManager()->getDetailsPaneManager();

  // The live wiring constructs DetailsPaneManager during ApplicationManager
  // init and feeds it via setupReferences. After fixture construction it
  // must be reachable and exhibit the same default state contract the
  // bare-construction tests above lock in. A regression that left the
  // unique_ptr null after init would surface here as a null return.
  QVERIFY(details != nullptr);
  QVERIFY(!details->isExternallyHidden());
  // m_currentCollectionIndex stays at the -1 sentinel until the first
  // applySidebarStateForCollection call (which the fixture doesn't
  // trigger because no collections are configured).
  QCOMPARE(details->currentCollectionIndex(), -1);
}

void TestDetailsPaneManager::testCollectionSummaryUsesLaunchTimeLauncherVerdict() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  auto *details = win->getApplicationManager()->getDetailsPaneManager();
  QVERIFY(details);
  auto *pane = dynamic_cast<DetailsPane *>(details->sidebarWidget());
  QVERIFY2(pane, "the live fixture must wire a real DetailsPane");

  // A preset-backed slot whose inline fields are empty and whose preset's
  // stored path is broken: the raw 1-arg launcherPathIssues overload skipped
  // it as "unconfigured", so the sidebar showed no ⚠ Launcher path row even
  // though the launch was guaranteed to fail. refreshCollectionSummary must
  // now push the launch-time verdict (preset-resolved + %collection%-
  // expanded) — the same one the pre-launch gate and toolbar badge reach.
  LauncherPreset preset;
  preset.id = QStringLiteral("preset-player");
  preset.name = QStringLiteral("Cloud Player");
  preset.launcherPath = QStringLiteral("/nonexistent/preset/player");
  win->m_generalSettings.launchers.launcherPresets = {preset};

  CollectionConfig videos;
  videos.name = QStringLiteral("Videos");
  LauncherConfig entry;
  entry.presetId = preset.id; // inline path left empty — the preset supplies it
  videos.launcher.additionalLaunchers.append(entry);
  win->m_collections = {videos};

  // Sets m_currentCollectionIndex and refreshes the summary in one pass —
  // the same entry point a collection switch uses.
  details->applySidebarStateForCollection(0);

  const QStringList issues = pane->collectionSummaryForTesting().launcherPathIssues;
  QCOMPARE(issues.size(), 1);
  QVERIFY2(issues.first().contains(QStringLiteral("/nonexistent/preset/player")),
           "the issue line must name the preset's stored path (what would actually run)");
}

namespace {
QString customFieldsJson(const QList<QPair<QString, QString>> &fields) {
  QJsonObject obj;
  for (const auto &pair : fields) obj[pair.first] = pair.second;
  return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString specValue(const DetailsPane::CollectionSummary &summary, const QString &label) {
  for (const auto &row : summary.scrapedSpecs) {
    if (row.first == label) return row.second;
  }
  return {};
}
} // namespace

void TestDetailsPaneManager::testCollectionSummaryShowsCollectionRowCpu() {
  // Kartend-5b5r1: a CPU-only Wikidata scrape saves the CPU to the
  // collection's own entity_metadata row; loadForCollection passes over that
  // row for the richer platform row. The summary must still show the CPU
  // from the collection row, and everything else from the platform row.
  QTemporaryDir mediaDir;
  QVERIFY(mediaDir.isValid());
  CollectionConfig cfg;
  cfg.name = QStringLiteral("Mega Drive");
  cfg.type = QStringLiteral("games");
  cfg.mediaDirectory = mediaDir.path();
  cfg.extensions = QStringList{QStringLiteral("md")};

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx; // saveCollections never reads ctx
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  auto *appMgr = win->getApplicationManager();
  IDatabaseManager *db = appMgr->getDatabaseManager();
  QVERIFY(db);
  auto *details = appMgr->getDetailsPaneManager();
  QVERIFY(details);
  auto *pane = dynamic_cast<DetailsPane *>(details->sidebarWidget());
  QVERIFY2(pane, "the live fixture must wire a real DetailsPane");
  win->m_collections = {cfg};

  const QString uuid = CollectionUtils::computeCollectionUuid(
      cfg.name, PathUtils::validateAndExpandPath(cfg.mediaDirectory, cfg.name));
  const QString manufacturerKey = QLatin1String(EntityMetadataStore::kFieldManufacturer);
  const QString generationKey = QLatin1String(EntityMetadataStore::kFieldGeneration);
  const QString cpuKey = QLatin1String(EntityMetadataStore::kFieldCpu);

  EntityMetadataStore::EntityMetadata platform;
  platform.entityType = QLatin1String(EntityMetadataStore::kTypePlatform);
  platform.entityIdentity = QStringLiteral("1");
  platform.collectionUuid = uuid;
  platform.title = QStringLiteral("Mega Drive");
  platform.description = QStringLiteral("A 16-bit home console.");
  platform.customFields = customFieldsJson(
      {{manufacturerKey, QStringLiteral("Sega")}, {generationKey, QStringLiteral("Fourth")}});
  platform.source = QStringLiteral("screenscraper");
  QVERIFY(db->saveEntityMetadata(platform));

  EntityMetadataStore::EntityMetadata collectionRow;
  collectionRow.entityType = QLatin1String(EntityMetadataStore::kTypeCollection);
  collectionRow.entityIdentity = uuid;
  collectionRow.collectionUuid = uuid;
  collectionRow.customFields = customFieldsJson({{cpuKey, QStringLiteral("Motorola 68000")}});
  collectionRow.source = QStringLiteral("wikidata");
  QVERIFY(db->saveEntityMetadata(collectionRow));
  // The platform row still supplies the summary (unchanged selection).
  QCOMPARE(db->loadEntityMetadataForCollection(uuid).entityType,
           QLatin1String(EntityMetadataStore::kTypePlatform));

  details->applySidebarStateForCollection(0);
  {
    const DetailsPane::CollectionSummary &summary = pane->collectionSummaryForTesting();
    QCOMPARE(specValue(summary, QStringLiteral("CPU")), QStringLiteral("Motorola 68000"));
    QCOMPARE(summary.scrapedDescription, QStringLiteral("A 16-bit home console."));
    QCOMPARE(summary.scrapedManufacturer, QStringLiteral("Sega"));
    QCOMPARE(specValue(summary, QStringLiteral("Generation")), QStringLiteral("Fourth"));
    // CPU keeps its registry place: before Generation.
    QCOMPARE(summary.scrapedSpecs.size(), 2);
    QCOMPARE(summary.scrapedSpecs.at(0).first, QStringLiteral("CPU"));
  }

  // When the platform row has a CPU of its own, that CPU is shown.
  platform.customFields = customFieldsJson({{manufacturerKey, QStringLiteral("Sega")},
                                            {generationKey, QStringLiteral("Fourth")},
                                            {cpuKey, QStringLiteral("Platform CPU")}});
  QVERIFY(db->saveEntityMetadata(platform));
  details->refreshCollectionSummary();
  {
    const DetailsPane::CollectionSummary &summary = pane->collectionSummaryForTesting();
    QCOMPARE(specValue(summary, QStringLiteral("CPU")), QStringLiteral("Platform CPU"));
    QCOMPARE(summary.scrapedDescription, QStringLiteral("A 16-bit home console."));
    QCOMPARE(summary.scrapedManufacturer, QStringLiteral("Sega"));
    QCOMPARE(specValue(summary, QStringLiteral("Generation")), QStringLiteral("Fourth"));
  }

  // Both rows are untouched by the summary path (nothing copied or written).
  const auto storedCollection =
      db->loadEntityMetadata(collectionRow.entityType, collectionRow.entityIdentity, uuid);
  QVERIFY(storedCollection.isOk());
  QCOMPARE(storedCollection.value().customFields, collectionRow.customFields);
}

namespace {
bool writeImage(const QString &path, const QColor &color) {
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
  QImage img(64, 64, QImage::Format_RGB32);
  img.fill(color);
  return img.save(path);
}

bool writeFile(const QString &path) {
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
  QFile f(path);
  return f.open(QIODevice::WriteOnly) && f.write(QByteArrayLiteral("x")) == 1;
}

QWidget *gallerySection(DetailsPane *pane) {
  return pane->findChild<QWidget *>(QStringLiteral("galleryBackdrop"));
}

QList<QToolButton *> galleryThumbs(DetailsPane *pane) {
  // Replaced thumbs stay QObject children until deleteLater runs.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QList<QToolButton *> thumbs;
  const auto buttons = gallerySection(pane)->findChildren<QToolButton *>();
  for (QToolButton *button : buttons) {
    if (button->property("kartendGalleryPath").isValid()) thumbs.append(button);
  }
  return thumbs;
}

QStringList galleryPaths(DetailsPane *pane) {
  QStringList paths;
  const auto thumbs = galleryThumbs(pane);
  for (const QToolButton *thumb : thumbs) {
    paths.append(thumb->property("kartendGalleryPath").toString());
  }
  return paths;
}

bool galleryEditShown(DetailsPane *pane) {
  const auto *button = gallerySection(pane)->findChild<QPushButton *>();
  return button && button->isVisibleTo(pane);
}

QColor previewColor(DetailsPane *pane) {
  const QImage img =
      pane->findChild<QLabel *>(QStringLiteral("artworkDisplay"))->pixmap().toImage();
  return img.isNull() ? QColor() : img.pixelColor(img.rect().center());
}

// Lets the pending decodes finish on the pool and deliver their results.
void finishImageLoads() {
  QThreadPool::globalInstance()->waitForDone(10000);
  QTest::qWait(100);
}
} // namespace

void TestDetailsPaneManager::testCollectionTabKeepsCollectionGallery() {
  // Kartend-5b5r1: opening the Collection tab re-pushes the selected item
  // (metadata, cover, gallery, edit permission). None of it may land on the
  // collection's gallery or preview.
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString mediaDir = root.filePath(QStringLiteral("media"));
  const QString artDir = root.filePath(QStringLiteral("art"));
  const QString alpha = mediaDir + QStringLiteral("/alpha.md");
  const QString beta = mediaDir + QStringLiteral("/beta.md");
  QVERIFY(writeFile(alpha) && writeFile(beta));
  const QString alphaFront = artDir + QStringLiteral("/front/alpha.png");
  const QString betaFront = artDir + QStringLiteral("/front/beta.png");
  QVERIFY(writeImage(alphaFront, Qt::red) && writeImage(betaFront, Qt::red));
  QVERIFY(writeImage(artDir + QStringLiteral("/alpha.png"), Qt::red));
  QVERIFY(writeImage(artDir + QStringLiteral("/beta.png"), Qt::red));
  const QString icon = root.filePath(QStringLiteral("icon.png"));
  QVERIFY(writeImage(icon, Qt::green));

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Mega Drive");
  cfg.type = QStringLiteral("games");
  cfg.mediaDirectory = mediaDir;
  cfg.artworkDirectory = artDir;
  cfg.collectionIcon = icon;
  cfg.extensions = QStringList{QStringLiteral("md")};
  cfg.sidebar.sidebarActiveTab = DetailsPaneTab::Item;
  const QString uuid = CollectionUtils::computeCollectionUuid(
      cfg.name, PathUtils::validateAndExpandPath(cfg.mediaDirectory, cfg.name));
  const QString photo =
      artDir + QStringLiteral("/_shared/photo/collection_") + uuid + QStringLiteral(".png");
  QVERIFY(writeImage(photo, Qt::blue));
  // Last-scanned stamps count whole seconds: a media folder written in the
  // same second as the scan counts as changed and is rescanned over and over,
  // each time refreshing the pane and re-pushing the grid's own selection.
  QTest::qWait(1100);

  KartendTest::MainWindowFixture fixture([&cfg]() {
    ApplicationContext seedCtx; // saveCollections never reads ctx
    SettingsManager seedSettings(&seedCtx);
    if (seedSettings.saveCollections({cfg}).isError()) {
      qFatal("failed to seed the sandbox collection INI");
    }
  });
  MainWindow *win = fixture.window();
  auto *details = win->getApplicationManager()->getDetailsPaneManager();
  QVERIFY(details);
  auto *pane = dynamic_cast<DetailsPane *>(details->sidebarWidget());
  QVERIFY2(pane, "the live fixture must wire a real DetailsPane");
  auto *tabBar = pane->findChild<QTabBar *>();
  QVERIFY(tabBar);
  IDatabaseManager *db = win->getApplicationManager()->getDatabaseManager();
  QVERIFY(db);
  QSignalSpy scans(db, &IDatabaseManager::collectionScanCompleted);
  win->m_collections = {cfg};
  details->applySidebarStateForCollection(0);
  // Let the start-up scan finish first: its own summary refresh and first
  // selection would otherwise land in the middle of the steps below.
  const auto scannedItems = [details, pane] {
    details->refreshCollectionSummary();
    return pane->collectionSummaryForTesting().itemCount;
  };
  QTRY_COMPARE_WITH_TIMEOUT(scannedItems(), qint64(2), 20000);
  qsizetype seenScans = -1;
  for (int i = 0; i < 20 && seenScans != scans.count(); ++i) {
    seenScans = scans.count();
    QTest::qWait(500);
  }
  QCOMPARE(qsizetype(scans.count()), seenScans);

  details->updateSidebarMetadata(alpha, QStringLiteral("Alpha"));
  details->refreshSidebarMetadataImmediate();
  QVERIFY(galleryPaths(pane).contains(alphaFront));
  QVERIFY(!galleryPaths(pane).contains(photo));
  QVERIFY(galleryEditShown(pane));

  // The user's click: the tab switch and the manager's re-push run at once,
  // with the item's cover still decoding.
  const QStringList collectionStrip{icon, photo};
  tabBar->setCurrentIndex(static_cast<int>(DetailsPaneTab::Collection));
  QCOMPARE(galleryPaths(pane), collectionStrip);
  QVERIFY(gallerySection(pane)->isVisibleTo(pane));
  QVERIFY(!galleryEditShown(pane));
  finishImageLoads();
  QCOMPARE(galleryPaths(pane), collectionStrip);
  QCOMPARE(previewColor(pane), QColor(Qt::green));

  // Clicking a collection thumb swaps the big preview, and it stays: the tab
  // switch above saves the settings a moment later, and that save both
  // refreshes the summary and re-applies the sidebar state.
  galleryThumbs(pane).last()->click();
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  details->refreshCollectionSummary();
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  details->applySidebarStateForCollection(0);
  QCOMPARE(previewColor(pane), QColor(Qt::blue));

  // Selecting another item of the collection changes neither, while the
  // expand-mode overlay still gets that item's artwork.
  details->updateSidebarMetadata(beta, QStringLiteral("Beta"));
  details->refreshSidebarMetadataImmediate();
  finishImageLoads();
  QCOMPARE(galleryPaths(pane), collectionStrip);
  QVERIFY(!galleryEditShown(pane));
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  QStringList overlayPaths;
  const auto overlayEntries = pane->currentGalleryEntries();
  for (const auto &entry : overlayEntries) overlayPaths.append(entry.path);
  QVERIFY(overlayPaths.contains(betaFront));
  QVERIFY(!overlayPaths.contains(photo));

  // Back on the Item tab: the item's gallery, edit button and cover. The
  // selection is pushed anew because the grid, which never selected beta, may
  // have queued its own item meanwhile, and the manager prefers a queued one.
  details->updateSidebarMetadata(beta, QStringLiteral("Beta"));
  tabBar->setCurrentIndex(static_cast<int>(DetailsPaneTab::Item));
  const QStringList itemStrip = galleryPaths(pane);
  QVERIFY2(itemStrip.contains(betaFront), qPrintable(itemStrip.join(QLatin1Char(' '))));
  QVERIFY(!itemStrip.contains(photo));
  QVERIFY(galleryEditShown(pane));
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::red));
}
