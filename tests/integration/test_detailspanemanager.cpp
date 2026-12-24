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
// The collection-row CPU test and the artwork-links tests below read
// entity_metadata and item_artwork, so they run on the real sandboxed on-disk
// SQLite database instead.
#include "../support/inspectordb.h"
#include "applicationcontext.h"
#include "collection/typehelpers.h"
#include "entitymetadata.h"
#include "idatabasemanager.h"
#include "itemartwork.h"
#include "itemmetadata.h"
#include "mainwindowfixture.h"
#include "pathutils.h"
#include "settingsmanager.h"

#include <memory>
#include <optional>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSqlQuery>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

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
const QString kFront = QStringLiteral("front");
const QString kBox = QStringLiteral("box");
const QString kScreenshot = QStringLiteral("screenshot");
const QString kLogo = QStringLiteral("logo");

/// A pane and a manager of their own on the fixture's real on-disk database,
/// with the artwork-links dialog replaced by a closure the test supplies. The
/// closure stands in for whatever happens while the modal dialog is open.
struct ArtworkLinksHarness {
  using Links = QHash<QString, QString>; // artworkType -> manualPath

  QTemporaryDir root;
  QString base;
  QList<CollectionConfig> collections; // 0 = parent, 1 = its subcollection
  QString parentUuid;
  QString childUuid;
  QString itemA;     // in the parent
  QString itemB;     // in the parent
  QString childItem; // in the subcollection
  // Declared before the pane and the manager, so it outlives both.
  std::unique_ptr<KartendTest::MainWindowFixture> fixture;
  IDatabaseManager *db = nullptr;
  DetailsPane pane;
  DetailsPaneManager manager;
  ItemArtworkLinksDialogRunner dialog;
  int dialogRuns = 0;

  bool init() {
    if (!root.isValid()) return false;
    base = QFileInfo(root.path()).canonicalFilePath();
    itemA = base + QStringLiteral("/media/alpha.rom");
    itemB = base + QStringLiteral("/media/beta.rom");
    childItem = base + QStringLiteral("/media/child/gamma.rom");
    for (const QString &file : {itemA, itemB, childItem, artFile(QStringLiteral("alpha")),
                                artFile(QStringLiteral("beta"))}) {
      if (!writeFile(file)) return false;
    }

    CollectionConfig parent;
    parent.name = QStringLiteral("Links Parent");
    parent.mediaDirectory = base + QStringLiteral("/media");
    parent.artworkDirectory = base + QStringLiteral("/artwork");
    parent.extensions = QStringList{QStringLiteral("rom")};
    CollectionConfig child;
    child.name = QStringLiteral("Links Child");
    child.mediaDirectory = base + QStringLiteral("/media/child");
    child.extensions = parent.extensions;
    child.isSubcollection = true;
    child.parentCollectionIndex = 0;
    collections = {parent, child};
    parentUuid = uuidOf(parent);
    childUuid = uuidOf(child);

    fixture = std::make_unique<KartendTest::MainWindowFixture>([this]() {
      ApplicationContext seedCtx; // saveCollections never reads ctx
      SettingsManager seedSettings(&seedCtx);
      if (seedSettings.saveCollections(collections).isError()) {
        qFatal("failed to seed the sandbox collection INI");
      }
    });
    db = fixture->window()->getApplicationManager()->getDatabaseManager();
    if (!db || !QFileInfo::exists(db->databaseFilePath())) return false;

    DetailsPaneManagerSetup setup;
    setup.ctx = &fixture->window()->getAppContext();
    setup.sidebar = &pane;
    setup.collections = &collections;
    setup.runArtworkLinksDialog = [this](const ItemArtworkLinksInput &in) -> std::optional<Links> {
      ++dialogRuns;
      return dialog(in);
    };
    manager.setupReferences(setup);
    manager.applySidebarStateForCollection(0);
    return true;
  }

  static QString uuidOf(const CollectionConfig &cfg) {
    return CollectionUtils::computeCollectionUuid(
        cfg.name, PathUtils::validateAndExpandPath(cfg.mediaDirectory, cfg.name));
  }

  /// The auto-discovered screenshot of an item in the parent collection.
  [[nodiscard]] QString artFile(const QString &baseName) const {
    return base + QStringLiteral("/artwork/screenshot/") + baseName + QStringLiteral(".png");
  }

  /// Creates an image a link can point at; empty when it could not be written.
  [[nodiscard]] QString makeLinkTarget(const QString &name) const {
    const QString path = base + QStringLiteral("/links/") + name + QStringLiteral(".png");
    return writeFile(path) ? path : QString();
  }

  static bool writeFile(const QString &path) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    if (path.endsWith(QLatin1String(".png"))) {
      QImage image(4, 4, QImage::Format_RGB32);
      image.fill(Qt::red);
      return image.save(path, "PNG");
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write("x") == 1;
  }

  bool addLink(const QString &uuid, const QString &path, const QString &type,
               const QString &target) {
    ItemArtworkStore::ItemArtwork row;
    row.collectionUuid = uuid;
    row.path = path;
    row.artworkType = type;
    row.manualPath = target;
    return !target.isEmpty() && db->saveItemArtwork(row);
  }

  [[nodiscard]] Links links(const QString &uuid, const QString &path) const {
    Links out;
    for (const auto &row : db->loadItemArtwork(uuid, path)) out[row.artworkType] = row.manualPath;
    return out;
  }

  /// Displays an item the way a finished reload does, without the debounce.
  void select(const QString &path) {
    manager.updateSidebarMetadata(path, QFileInfo(path).completeBaseName());
    manager.refreshSidebarMetadataImmediate();
  }

  /// Opens the dialog through the signal the pane's edit button sends.
  void openDialog() { emit pane.editArtworkRequested(); }

  [[nodiscard]] QStringList galleryPaths() const {
    QStringList paths;
    for (const auto &entry : pane.currentGalleryEntries()) paths.append(entry.path);
    return paths;
  }

  /// Counts item_artwork rows in the database file over a second connection,
  /// so rows no item lookup would find are seen too. -1 on any failure.
  [[nodiscard]] int countRows(const QString &where) const {
    KartendTest::InspectorDb inspector(db->databaseFilePath(), QStringLiteral("artwork-links"));
    if (!inspector.isOpen()) return -1;
    QSqlQuery query(inspector.db());
    if (!query.exec(QStringLiteral("SELECT COUNT(*) FROM item_artwork WHERE ") + where) ||
        !query.next()) {
      return -1;
    }
    return query.value(0).toInt();
  }
};
} // namespace

void TestDetailsPaneManager::testArtworkLinksSaveToEditedItemWhenSelectionChanges() {
  ArtworkLinksHarness h;
  QVERIFY(h.init());
  const QString link = h.makeLinkTarget(QStringLiteral("alpha-logo"));
  QVERIFY(!link.isEmpty());
  h.select(h.itemA);
  QCOMPARE(h.manager.currentItemContext().filePath, h.itemA);
  QCOMPARE(h.manager.currentItemContext().uuid, h.parentUuid);

  // A scrape ends while the dialog is open and the reload puts another item at
  // the selected index.
  QStringList galleryOfB;
  h.dialog = [&](const ItemArtworkLinksInput &in) {
    h.select(h.itemB);
    galleryOfB = h.galleryPaths();
    ArtworkLinksHarness::Links edited = in.overrides;
    edited[kLogo] = link;
    return edited;
  };
  h.openDialog();

  QCOMPARE(h.dialogRuns, 1);
  QCOMPARE(h.links(h.parentUuid, h.itemA), (ArtworkLinksHarness::Links{{kLogo, link}}));
  QVERIFY(h.links(h.parentUuid, h.itemB).isEmpty());
  QCOMPARE(h.countRows(QStringLiteral("1")), 1);
  // B is the displayed item now, so its gallery stays as it was.
  QCOMPARE(h.manager.currentItemContext().filePath, h.itemB);
  QVERIFY(galleryOfB.contains(h.artFile(QStringLiteral("beta"))));
  QCOMPARE(h.galleryPaths(), galleryOfB);
}

void TestDetailsPaneManager::testArtworkLinksRemoveFromEditedItemWhenSelectionChanges() {
  ArtworkLinksHarness h;
  QVERIFY(h.init());
  const QString frontOfA = h.makeLinkTarget(QStringLiteral("alpha-front"));
  const QString boxOfA = h.makeLinkTarget(QStringLiteral("alpha-box"));
  const QString newBoxOfA = h.makeLinkTarget(QStringLiteral("alpha-box-new"));
  const QString frontOfB = h.makeLinkTarget(QStringLiteral("beta-front"));
  const QString frontOfChild = h.makeLinkTarget(QStringLiteral("gamma-front"));
  QVERIFY(!newBoxOfA.isEmpty());
  // B shares A's collection. The child item has another collection uuid, which
  // is what an aggregated view puts next to A.
  const ArtworkLinksHarness::Links ownB{{kFront, frontOfB}, {kBox, frontOfB}};
  const ArtworkLinksHarness::Links ownChild{{kFront, frontOfChild}, {kBox, frontOfChild}};

  const QList<QPair<QString, QString>> others{{h.parentUuid, h.itemB}, {h.childUuid, h.childItem}};
  for (const auto &other : others) {
    QVERIFY(h.addLink(h.parentUuid, h.itemA, kFront, frontOfA));
    QVERIFY(h.addLink(h.parentUuid, h.itemA, kBox, boxOfA));
    for (const QString &type : {kFront, kBox}) {
      QVERIFY(h.addLink(h.parentUuid, h.itemB, type, frontOfB));
      QVERIFY(h.addLink(h.childUuid, h.childItem, type, frontOfChild));
    }
    h.select(h.itemA);

    QStringList galleryOfOther;
    h.dialog = [&](const ItemArtworkLinksInput &in) {
      h.select(other.second);
      galleryOfOther = h.galleryPaths();
      ArtworkLinksHarness::Links edited = in.overrides;
      edited.remove(kFront);
      edited[kBox] = newBoxOfA;
      return edited;
    };
    h.openDialog();

    QCOMPARE(h.manager.currentItemContext().filePath, other.second);
    QCOMPARE(h.manager.currentItemContext().uuid, other.first);
    // One link removed and one replaced, both for A and for nobody else.
    QCOMPARE(h.links(h.parentUuid, h.itemA), (ArtworkLinksHarness::Links{{kBox, newBoxOfA}}));
    QCOMPARE(h.links(h.parentUuid, h.itemB), ownB);
    QCOMPARE(h.links(h.childUuid, h.childItem), ownChild);
    QCOMPARE(h.countRows(QStringLiteral("1")), 5);
    QCOMPARE(h.galleryPaths(), galleryOfOther);
  }
  QCOMPARE(h.dialogRuns, 2);
}

void TestDetailsPaneManager::testArtworkLinksSaveToEditedItemWhenSubcollectionSelected() {
  ArtworkLinksHarness h;
  QVERIFY(h.init());
  const QString front = h.makeLinkTarget(QStringLiteral("alpha-front"));
  const QString logo = h.makeLinkTarget(QStringLiteral("alpha-logo"));
  QVERIFY(h.addLink(h.parentUuid, h.itemA, kFront, front));
  QVERIFY(!logo.isEmpty());
  h.select(h.itemA);

  // The reload puts a subcollection tile at the selected index.
  QStringList galleryOfTile;
  h.dialog = [&](const ItemArtworkLinksInput &in) {
    h.manager.showSubcollectionSummary(1);
    galleryOfTile = h.galleryPaths();
    ArtworkLinksHarness::Links edited = in.overrides;
    edited.remove(kFront);
    edited[kLogo] = logo;
    return edited;
  };
  h.openDialog();

  QCOMPARE(h.dialogRuns, 1);
  QCOMPARE(h.links(h.parentUuid, h.itemA), (ArtworkLinksHarness::Links{{kLogo, logo}}));
  QCOMPARE(h.countRows(QStringLiteral("path IS NULL OR path = ''")), 0);
  QCOMPARE(h.countRows(QStringLiteral("1")), 1);
  // No item is displayed, so the item's gallery must not come back.
  QVERIFY(h.manager.currentItemContext().filePath.isEmpty());
  QCOMPARE(h.galleryPaths(), galleryOfTile);
}

void TestDetailsPaneManager::testArtworkLinksSaveToEditedItemWhenDeselected() {
  ArtworkLinksHarness h;
  QVERIFY(h.init());
  const QString link = h.makeLinkTarget(QStringLiteral("alpha-logo"));
  QVERIFY(!link.isEmpty());
  h.select(h.itemA);

  // The end of a scrape clears the pane when the selected tile has no widget.
  QStringList galleryAfterClear;
  h.dialog = [&](const ItemArtworkLinksInput &in) {
    h.manager.updateSidebarMetadata(QString(), QString());
    galleryAfterClear = h.galleryPaths();
    ArtworkLinksHarness::Links edited = in.overrides;
    edited[kLogo] = link;
    return edited;
  };
  h.openDialog();

  QCOMPARE(h.dialogRuns, 1);
  QCOMPARE(h.links(h.parentUuid, h.itemA), (ArtworkLinksHarness::Links{{kLogo, link}}));
  QCOMPARE(h.countRows(QStringLiteral("1")), 1);
  QVERIFY(!galleryAfterClear.contains(link));
  QCOMPARE(h.galleryPaths(), galleryAfterClear);
}

void TestDetailsPaneManager::testArtworkLinksCancelledAfterSelectionChangeWritesNothing() {
  ArtworkLinksHarness h;
  QVERIFY(h.init());
  const QString front = h.makeLinkTarget(QStringLiteral("alpha-front"));
  QVERIFY(h.addLink(h.parentUuid, h.itemA, kFront, front));
  h.select(h.itemA);

  QStringList galleryOfB;
  h.dialog = [&](const ItemArtworkLinksInput &) -> std::optional<ArtworkLinksHarness::Links> {
    h.select(h.itemB);
    galleryOfB = h.galleryPaths();
    return std::nullopt;
  };
  h.openDialog();

  QCOMPARE(h.dialogRuns, 1);
  QCOMPARE(h.links(h.parentUuid, h.itemA), (ArtworkLinksHarness::Links{{kFront, front}}));
  QCOMPARE(h.countRows(QStringLiteral("1")), 1);
  QCOMPARE(h.galleryPaths(), galleryOfB);
}

void TestDetailsPaneManager::testArtworkLinksRefreshGalleryWhenItemUnchanged() {
  ArtworkLinksHarness h;
  QVERIFY(h.init());
  const QString front = h.makeLinkTarget(QStringLiteral("alpha-front"));
  const QString logo = h.makeLinkTarget(QStringLiteral("alpha-logo"));
  QVERIFY(!front.isEmpty() && !logo.isEmpty());

  // Nothing happens behind the dialog: the new link shows at once.
  h.select(h.itemA);
  h.dialog = [&](const ItemArtworkLinksInput &in) {
    ArtworkLinksHarness::Links edited = in.overrides;
    edited[kFront] = front;
    return edited;
  };
  h.openDialog();
  QCOMPARE(h.links(h.parentUuid, h.itemA), (ArtworkLinksHarness::Links{{kFront, front}}));
  QStringList gallery = h.galleryPaths();
  QVERIFY(gallery.contains(front));
  QVERIFY(gallery.contains(h.artFile(QStringLiteral("alpha"))));

  // A first scrape creates the artwork folder behind the dialog, and the reload
  // displays the same item again. The refresh must show what the scrape found,
  // although the folder was not there when the dialog opened.
  const QString scraped = h.base + QStringLiteral("/scraped");
  const QString scrapedShot = scraped + QStringLiteral("/screenshot/alpha.png");
  h.collections[0].artworkDirectory = scraped;
  h.select(h.itemA);
  QVERIFY(h.manager.currentItemContext().artworkDir.isEmpty());
  bool scrapeWritten = false;
  h.dialog = [&](const ItemArtworkLinksInput &in) {
    scrapeWritten = ArtworkLinksHarness::writeFile(scrapedShot);
    h.select(h.itemA);
    ArtworkLinksHarness::Links edited = in.overrides;
    edited[kLogo] = logo;
    return edited;
  };
  h.openDialog();
  QCOMPARE(h.dialogRuns, 2);
  QVERIFY(scrapeWritten);
  QCOMPARE(h.links(h.parentUuid, h.itemA),
           (ArtworkLinksHarness::Links{{kFront, front}, {kLogo, logo}}));
  gallery = h.galleryPaths();
  QVERIFY(gallery.contains(front));
  QVERIFY(gallery.contains(scrapedShot));
  QVERIFY(gallery.contains(logo));
}

void TestDetailsPaneManager::testArtworkLinksKeepVideoAndSharedArtworkTiles() {
  ArtworkLinksHarness h;
  QVERIFY(h.init());
  const QString front = h.makeLinkTarget(QStringLiteral("alpha-front"));
  QVERIFY(!front.isEmpty());

  // Two tiles the dialog has no row for: the video is found by its file name,
  // the publisher's wheel through the company id in the item's metadata.
  const QString video = h.base + QStringLiteral("/artwork/video/alpha.mp4");
  const QString wheel = h.base + QStringLiteral("/artwork/_shared/company-wheel/company_42.png");
  QVERIFY(ArtworkLinksHarness::writeFile(video));
  QVERIFY(ArtworkLinksHarness::writeFile(wheel));
  ItemMetadataStore::ItemMetadata metadata;
  metadata.collectionUuid = h.parentUuid;
  metadata.path = h.itemA;
  metadata.customFields = ItemMetadataStore::serializeCustomFields(
      {{QStringLiteral("screenscraper_companyid"), QStringLiteral("42")}});
  QVERIFY(h.db->saveItemMetadata(metadata));

  h.select(h.itemA);
  const QStringList before = h.galleryPaths();
  QCOMPARE(before.value(0), video);
  QVERIFY(h.pane.currentGalleryEntries().constFirst().isVideo);
  QVERIFY(before.contains(wheel));
  QVERIFY(!before.contains(front));

  h.dialog = [&](const ItemArtworkLinksInput &in) {
    ArtworkLinksHarness::Links edited = in.overrides;
    edited[kFront] = front;
    return edited;
  };
  h.openDialog();
  QCOMPARE(h.dialogRuns, 1);
  QCOMPARE(h.links(h.parentUuid, h.itemA), (ArtworkLinksHarness::Links{{kFront, front}}));
  const QStringList afterLink = h.galleryPaths();
  QCOMPARE(afterLink.value(0), video);
  QVERIFY(h.pane.currentGalleryEntries().constFirst().isVideo);
  QVERIFY(afterLink.contains(wheel));
  QVERIFY(afterLink.contains(front));

  // Clearing the link again takes away its own tile and no other.
  h.dialog = [&](const ItemArtworkLinksInput &in) {
    ArtworkLinksHarness::Links edited = in.overrides;
    edited.remove(kFront);
    return edited;
  };
  h.openDialog();
  QCOMPARE(h.dialogRuns, 2);
  QVERIFY(h.links(h.parentUuid, h.itemA).isEmpty());
  QCOMPARE(h.galleryPaths(), before);
}
