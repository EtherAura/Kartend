#include "test_detailpagemanager.h"

#include "applicationcontext.h"
#include "applicationmanager.h"
#include "detailpagemanager.h"
#include "detailpageoverlay.h"
#include "idetailpageoverlay.h"
#include "idetailspanemanager.h"
#include "itemdetaildata.h"
#include "mainwindow.h"
// Kartend-xrj9r: this suite asserts only on in-memory coordinator state
// (never on persisted rows/INI), so it runs against the mocked fixture —
// no SQLite/QSettings setup per slot.
#include "mocks/mockdatabasemanager.h"
#include "mocks/mockedmainwindowfixture.h"

#include <QFile>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

namespace {

/// Records the calls DetailPageManager makes through the IDetailPageOverlay
/// role so tests can assert on forwarder behaviour without instantiating
/// the concrete DetailPageOverlay widget (the testRealOverlay* cases show the
/// real one). Mirrors the contract documented in IDetailPageOverlay.
class StubDetailPageOverlay : public IDetailPageOverlay {
public:
  void showWith(const Payload &payload) override {
    ++showCount;
    lastPayload = payload;
    active = true;
  }
  void hideOverlay() override {
    ++hideCount;
    active = false;
  }
  [[nodiscard]] bool isActive() const override { return active; }

  int showCount = 0;
  int hideCount = 0;
  bool active = false;
  Payload lastPayload;
};

/// Minimal IDetailsPaneManager that hands back a caller-set ItemContext. Only
/// currentItemContext() matters for DetailPageManager; the rest are no-ops.
class StubDetailsPaneManager : public IDetailsPaneManager {
public:
  void toggleSidebar() override {}
  void updateSidebarMetadata(ItemWidget *) override {}
  void updateSidebarMetadata(const QString &, const QString &) override {}
  void refreshSidebarMetadataImmediate() override {}
  void applySidebarStateForCollection(int, bool) override {}
  void updateSidebarLayout(int) override {}
  [[nodiscard]] bool isSidebarVisible() const override { return false; }
  [[nodiscard]] IDetailsPane *sidebarWidget() const override { return nullptr; }
  [[nodiscard]] const ItemContext &currentItemContext() const override { return ctx; }

  ItemContext ctx;
};

/// Capturing DatabaseManager double: records the async detail request and lets
/// the test emit the result on demand (the inherited itemDetailLoaded signal),
/// so the orchestration can be driven deterministically without a worker
/// thread. No own Q_OBJECT needed — it only emits a base-class signal.
class CapturingDetailDb : public KartendTest::MockDatabaseManager {
public:
  void loadItemDetailAsync(int token, const QString &, const QString &filePath, const QString &,
                           const QString &, const QString &) override {
    ++requestCount;
    lastToken = token;
    lastFilePath = filePath;
  }
  void emitDetailLoaded(const ItemDetailData &data, int token) {
    emit itemDetailLoaded(data, token);
  }

  int requestCount = 0;
  int lastToken = -1;
  QString lastFilePath;
};

/// The label of a real overlay that reads exactly @p text, or nullptr.
const QLabel *findLabel(const DetailPageOverlay &overlay, const QString &text) {
  const auto labels = overlay.findChildren<QLabel *>();
  for (const QLabel *label : labels) {
    if (label->text() == text) {
      return label;
    }
  }
  return nullptr;
}

/// The value label beside @p rowLabel in the metadata grid, or nullptr.
const QLabel *valueLabelBeside(const QLabel *rowLabel) {
  const auto *grid = qobject_cast<QGridLayout *>(rowLabel->parentWidget()->layout());
  const int index = grid ? grid->indexOf(rowLabel) : -1;
  if (index < 0) {
    return nullptr;
  }
  int row = 0;
  int column = 0;
  int rowSpan = 0;
  int columnSpan = 0;
  grid->getItemPosition(index, &row, &column, &rowSpan, &columnSpan);
  const QLayoutItem *item = grid->itemAtPosition(row, column + 1);
  return item ? qobject_cast<QLabel *>(item->widget()) : nullptr;
}

/// A manager wired to a real overlay in a shown parent window that is large
/// enough to leave a margin around the card. The constructor opens the page;
/// its load stays pending until the test calls emitLoaded().
struct OpenedRealPage {
  OpenedRealPage() {
    pane.ctx.filePath = QStringLiteral("/games/sonic.bin");
    pane.ctx.itemName = QStringLiteral("Sonic");
    pane.ctx.uuid = QStringLiteral("uuid-1");
    ctx.managers.detailsPaneManager = &pane;
    ctx.managers.databaseManager = &db;
    window.resize(1000, 700);
    window.show();

    DetailPageManagerSetup setup;
    setup.ctx = &ctx;
    setup.overlay = &overlay;
    mgr.setupReferences(setup);
    mgr.showForCurrentSelection();
  }

  void emitLoaded(const QString &title, int token) {
    ItemDetailData data;
    data.valid = true;
    data.metadata.title = title;
    db.emitDetailLoaded(data, token);
  }

  [[nodiscard]] bool isOpen() const { return overlay.isActive() && overlay.isVisible(); }
  [[nodiscard]] bool isClosed() const { return !overlay.isActive() && !overlay.isVisible(); }

  [[nodiscard]] QPushButton *closeButton() const {
    const auto buttons = overlay.findChildren<QPushButton *>();
    for (QPushButton *button : buttons) {
      if (button->text() == QStringLiteral("✕")) {
        return button;
      }
    }
    return nullptr;
  }

  StubDetailsPaneManager pane;
  CapturingDetailDb db;
  ApplicationContext ctx;
  QWidget window;
  DetailPageOverlay overlay{&window};
  DetailPageManager mgr;
};

/// Writes a small one-coloured PNG to @p path.
bool writePng(const QString &path) {
  QImage image(16, 16, QImage::Format_RGB32);
  image.fill(Qt::red);
  return image.save(path, "PNG");
}

/// The payload of an item whose only artwork is the image file @p coverPath.
IDetailPageOverlay::Payload payloadWithCover(const QString &coverPath) {
  IDetailPageOverlay::Payload payload;
  payload.filePath = QStringLiteral("/games/sonic.bin");
  payload.itemName = QStringLiteral("Sonic");
  payload.artwork.append({QStringLiteral("Front"), coverPath, /*isVideo=*/false});
  return payload;
}

/// True until the overlay has handled the end of every cover decode it started:
/// the finished handler is what deletes the decode's watcher.
bool isDecodingCover(const DetailPageOverlay &overlay) {
  return overlay.findChild<QFutureWatcherBase *>() != nullptr;
}

/// The label of a real overlay that shows a picture, or nullptr.
const QLabel *findLabelWithPixmap(const DetailPageOverlay &overlay) {
  const auto labels = overlay.findChildren<QLabel *>();
  for (const QLabel *label : labels) {
    if (!label->pixmap().isNull()) {
      return label;
    }
  }
  return nullptr;
}

} // namespace

void TestDetailPageManager::testConstructionInitialDefaults() {
  DetailPageManager mgr;
  // Before setupReferences, the manager has no overlay pointer. isOverlayActive
  // must short-circuit to false — otherwise navigation events that consult
  // this flag to decide whether to dismiss the page would crash on a null
  // overlay dereference.
  QVERIFY(!mgr.isOverlayActive());
}

void TestDetailPageManager::testHideOverlayWithoutOverlayIsNoOp() {
  DetailPageManager mgr;
  // hideOverlay is wired to navigation events (collection change, search,
  // etc.). It runs before setupReferences during certain teardown paths,
  // so the null-guard inside the implementation is the only thing keeping
  // those paths from crashing. Verify the call survives.
  mgr.hideOverlay();
  QVERIFY(!mgr.isOverlayActive());
}

void TestDetailPageManager::testShowForCurrentSelectionWithoutOverlayIsNoOp() {
  DetailPageManager mgr;
  // The "show details" keyboard shortcut routes here. Without an overlay
  // wired, the call must early-return before the 4 DB queries inside —
  // a regression that issued those queries against a null DatabaseManager
  // would crash here.
  mgr.showForCurrentSelection();
  QVERIFY(!mgr.isOverlayActive());
}

void TestDetailPageManager::testIsOverlayActiveDelegatesToOverlay() {
  DetailPageManager mgr;
  StubDetailPageOverlay overlay;
  DetailPageManagerSetup setup;
  setup.overlay = &overlay;
  mgr.setupReferences(setup);

  // isOverlayActive is a pure pass-through (m_overlay && m_overlay->isActive()).
  // Both branches of the boolean AND matter: a regression that returned a
  // cached snapshot would lag behind the live overlay state.
  overlay.active = false;
  QVERIFY(!mgr.isOverlayActive());

  overlay.active = true;
  QVERIFY(mgr.isOverlayActive());

  overlay.active = false;
  QVERIFY(!mgr.isOverlayActive());
}

void TestDetailPageManager::testHideOverlayDelegatesToOverlay() {
  DetailPageManager mgr;
  StubDetailPageOverlay overlay;
  DetailPageManagerSetup setup;
  setup.overlay = &overlay;
  mgr.setupReferences(setup);

  // Every hideOverlay call must reach the overlay — this is the navigation
  // dismissal contract. A regression that conditioned the forward on
  // m_overlay->isActive() would silently drop the call when the overlay
  // had already lowered itself between request and dispatch.
  QCOMPARE(overlay.hideCount, 0);
  mgr.hideOverlay();
  QCOMPARE(overlay.hideCount, 1);
  mgr.hideOverlay();
  QCOMPARE(overlay.hideCount, 2);
}

void TestDetailPageManager::testShowForCurrentSelectionWithoutContextIsNoOp() {
  DetailPageManager mgr;
  StubDetailPageOverlay overlay;
  DetailPageManagerSetup setup;
  // ctx left null — the production setupReferences in the live wiring
  // always passes ctx, but ApplicationManager teardown can race with a
  // pending "show details" key press. The null-ctx guard must short-circuit
  // before reaching m_ctx->detailsPaneManager().
  setup.ctx = nullptr;
  setup.overlay = &overlay;
  mgr.setupReferences(setup);

  mgr.showForCurrentSelection();

  // Overlay must not have been driven — without ctx, the manager has no
  // way to compute a payload.
  QCOMPARE(overlay.showCount, 0);
}

void TestDetailPageManager::testFixtureExposesDetailPageManagerViaApplicationManager() {
  KartendTest::MockedMainWindowFixture fixture;
  MainWindow *win = fixture.window();
  auto *detailPage = win->getApplicationManager()->getDetailPageManager();

  // The live wiring constructs DetailPageManager during ApplicationManager
  // init and feeds it the real DetailPageOverlay via setupReferences. After
  // fixture construction it must be reachable and inactive (no item has
  // been resolved by the sidebar yet, so even a forced show would no-op
  // on the invalid item context).
  QVERIFY(detailPage != nullptr);
  QVERIFY(!detailPage->isOverlayActive());
}

void TestDetailPageManager::testShowForCurrentSelectionShowsCheapOverlayThenRequestsLoad() {
  StubDetailsPaneManager pane;
  pane.ctx.filePath = QStringLiteral("/games/sonic.bin");
  pane.ctx.itemName = QStringLiteral("Sonic");
  pane.ctx.uuid = QStringLiteral("uuid-1");

  CapturingDetailDb db;
  StubDetailPageOverlay overlay;
  ApplicationContext ctx;
  ctx.managers.detailsPaneManager = &pane;
  ctx.managers.databaseManager = &db;

  DetailPageManager mgr;
  DetailPageManagerSetup setup;
  setup.ctx = &ctx;
  setup.overlay = &overlay;
  mgr.setupReferences(setup);

  mgr.showForCurrentSelection();

  // Kartend-4p8o: the overlay is shown immediately with the cheap fields and
  // no artwork (that comes from the async load), so the open never blocks on
  // the DB / filesystem.
  QCOMPARE(overlay.showCount, 1);
  QCOMPARE(overlay.lastPayload.filePath, QStringLiteral("/games/sonic.bin"));
  QCOMPARE(overlay.lastPayload.itemName, QStringLiteral("Sonic"));
  QVERIFY(overlay.lastPayload.artwork.isEmpty());

  // The detail load was dispatched for that file with a fresh (positive) token.
  QCOMPARE(db.requestCount, 1);
  QCOMPARE(db.lastFilePath, QStringLiteral("/games/sonic.bin"));
  QVERIFY(db.lastToken > 0);
}

void TestDetailPageManager::testItemDetailLoadedPopulatesOverlay() {
  StubDetailsPaneManager pane;
  pane.ctx.filePath = QStringLiteral("/games/sonic.bin");
  pane.ctx.itemName = QStringLiteral("Sonic");
  pane.ctx.uuid = QStringLiteral("uuid-1");

  CapturingDetailDb db;
  StubDetailPageOverlay overlay;
  ApplicationContext ctx;
  ctx.managers.detailsPaneManager = &pane;
  ctx.managers.databaseManager = &db;

  DetailPageManager mgr;
  DetailPageManagerSetup setup;
  setup.ctx = &ctx;
  setup.overlay = &overlay;
  mgr.setupReferences(setup);

  mgr.showForCurrentSelection();
  QCOMPARE(overlay.showCount, 1);

  ItemDetailData data;
  data.valid = true;
  data.metadata.title = QStringLiteral("Sonic the Hedgehog"); // wins over the file stem
  data.manualPath = QStringLiteral("/manuals/sonic.pdf");
  data.typedArtwork.append({QStringLiteral("front"), QStringLiteral("/art/front/sonic.png")});
  data.videoPath = QStringLiteral("/video/sonic.mp4");
  data.fileSize = 4096;
  data.fileExtension = QStringLiteral(".bin");
  db.emitDetailLoaded(data, db.lastToken);

  // The overlay was refreshed with the loaded payload.
  QCOMPARE(overlay.showCount, 2);
  QCOMPARE(overlay.lastPayload.itemName, QStringLiteral("Sonic the Hedgehog"));
  QCOMPARE(overlay.lastPayload.manualPath, QStringLiteral("/manuals/sonic.pdf"));
  QCOMPARE(overlay.lastPayload.fileSize, qint64(4096));
  // Gallery order: video tile first, then the typed 'front' tile.
  QCOMPARE(overlay.lastPayload.artwork.size(), 2);
  QVERIFY(overlay.lastPayload.artwork.first().isVideo);
  QCOMPARE(overlay.lastPayload.artwork.first().path, QStringLiteral("/video/sonic.mp4"));
  QCOMPARE(overlay.lastPayload.artwork.at(1).path, QStringLiteral("/art/front/sonic.png"));
}

void TestDetailPageManager::testStaleItemDetailResultIsIgnored() {
  StubDetailsPaneManager pane;
  pane.ctx.filePath = QStringLiteral("/a");
  pane.ctx.itemName = QStringLiteral("A");
  pane.ctx.uuid = QStringLiteral("uuid-a");

  CapturingDetailDb db;
  StubDetailPageOverlay overlay;
  ApplicationContext ctx;
  ctx.managers.detailsPaneManager = &pane;
  ctx.managers.databaseManager = &db;

  DetailPageManager mgr;
  DetailPageManagerSetup setup;
  setup.ctx = &ctx;
  setup.overlay = &overlay;
  mgr.setupReferences(setup);

  mgr.showForCurrentSelection(); // token for item A
  const int staleToken = db.lastToken;

  // The user opens item B before A's load returns.
  pane.ctx.filePath = QStringLiteral("/b");
  pane.ctx.itemName = QStringLiteral("B");
  pane.ctx.uuid = QStringLiteral("uuid-b");
  mgr.showForCurrentSelection(); // cheap show for B
  QCOMPARE(overlay.showCount, 2);

  // A's (now stale) result arrives — must be dropped, not painted over B.
  ItemDetailData stale;
  stale.valid = true;
  stale.metadata.title = QStringLiteral("A-details");
  db.emitDetailLoaded(stale, staleToken);
  QCOMPARE(overlay.showCount, 2); // unchanged

  // B's current result is applied.
  ItemDetailData fresh;
  fresh.valid = true;
  fresh.metadata.title = QStringLiteral("B-details");
  db.emitDetailLoaded(fresh, db.lastToken);
  QCOMPARE(overlay.showCount, 3);
  QCOMPARE(overlay.lastPayload.itemName, QStringLiteral("B-details"));
}

void TestDetailPageManager::testLateResultAfterHideDoesNotReshowOverlay() {
  StubDetailsPaneManager pane;
  pane.ctx.filePath = QStringLiteral("/library/track.flac");
  pane.ctx.itemName = QStringLiteral("Track");
  pane.ctx.uuid = QStringLiteral("uuid-track");

  CapturingDetailDb db;
  StubDetailPageOverlay overlay;
  ApplicationContext ctx;
  ctx.managers.detailsPaneManager = &pane;
  ctx.managers.databaseManager = &db;

  DetailPageManager mgr;
  DetailPageManagerSetup setup;
  setup.ctx = &ctx;
  setup.overlay = &overlay;
  mgr.setupReferences(setup);

  mgr.showForCurrentSelection(); // cheap show + async request dispatched
  QCOMPARE(overlay.showCount, 1);
  const int dismissedToken = db.lastToken;

  // The user dismisses the page before the worker result lands. hideOverlay
  // must invalidate the in-flight token, not just lower the overlay.
  mgr.hideOverlay();
  QCOMPARE(overlay.hideCount, 1);

  // The late result arrives — it must be dropped, not resurrect the overlay
  // the user just closed.
  ItemDetailData late;
  late.valid = true;
  late.metadata.title = QStringLiteral("Track-details");
  db.emitDetailLoaded(late, dismissedToken);
  QCOMPARE(overlay.showCount, 1); // unchanged: no re-show after dismissal
}

void TestDetailPageManager::testRealOverlayShowsSizeRowOnlyForKnownFileSize() {
  IDetailPageOverlay::Payload payload;
  payload.filePath = QStringLiteral("/games/sonic.bin");
  payload.itemName = QStringLiteral("Sonic");
  payload.fileSize = 1536;

  DetailPageOverlay known;
  known.showWith(payload);
  const QLabel *sizeLabel = findLabel(known, QStringLiteral("Size:"));
  QVERIFY(sizeLabel != nullptr);
  const QLabel *sizeValue = valueLabelBeside(sizeLabel);
  QVERIFY(sizeValue != nullptr);
  // The literal text, not a call to the formatter, so a wrong format fails here.
  QCOMPARE(sizeValue->text(), QStringLiteral("1.50 KB"));

  // A negative size means "unknown" and gets no row. This needs a fresh overlay:
  // a reused one drops its old labels with deleteLater(), so they could still
  // be found here.
  payload.fileSize = -1;
  DetailPageOverlay unknown;
  unknown.showWith(payload);
  QVERIFY(findLabel(unknown, QStringLiteral("File:")) != nullptr); // the grid was built
  QVERIFY(findLabel(unknown, QStringLiteral("Size:")) == nullptr);
}

// Kartend-b2ty6: the close button hides the overlay without telling the
// manager, so the pending load still has the current token when it lands.
void TestDetailPageManager::testRealOverlayStaysClosedAfterCloseButton() {
  OpenedRealPage page;
  QVERIFY(page.isOpen());
  QCOMPARE(page.db.requestCount, 1);

  QPushButton *closeButton = page.closeButton();
  QVERIFY(closeButton != nullptr);
  QVERIFY(closeButton->isVisible());
  QTest::mouseClick(closeButton, Qt::LeftButton);
  QVERIFY(page.isClosed());

  page.emitLoaded(QStringLiteral("Sonic the Hedgehog"), page.db.lastToken);
  QVERIFY(!page.overlay.isActive());
  QVERIFY(!page.overlay.isVisible());
}

// Kartend-b2ty6: the same for a click on the backdrop around the card.
void TestDetailPageManager::testRealOverlayStaysClosedAfterClickOutsideCard() {
  OpenedRealPage page;
  QVERIFY(page.isOpen());
  QCOMPARE(page.db.requestCount, 1);

  const auto *card = page.overlay.findChild<QWidget *>(QStringLiteral("detailPageCard"));
  QVERIFY(card != nullptr);
  const QPoint outsideCard(10, 10);
  QVERIFY(page.overlay.rect().contains(outsideCard));
  QVERIFY(!card->geometry().contains(outsideCard));
  QTest::mouseClick(&page.overlay, Qt::LeftButton, Qt::NoModifier, outsideCard);
  QVERIFY(page.isClosed());

  page.emitLoaded(QStringLiteral("Sonic the Hedgehog"), page.db.lastToken);
  QVERIFY(!page.overlay.isActive());
  QVERIFY(!page.overlay.isVisible());
}

// Control for the two cases above: a page that is still open takes the result.
void TestDetailPageManager::testRealOverlayShowsLoadedTitleWhileOpen() {
  OpenedRealPage page;
  QVERIFY(page.isOpen());
  QVERIFY(findLabel(page.overlay, QStringLiteral("Sonic the Hedgehog")) == nullptr);

  page.emitLoaded(QStringLiteral("Sonic the Hedgehog"), page.db.lastToken);
  QVERIFY(page.isOpen());
  const QLabel *title = findLabel(page.overlay, QStringLiteral("Sonic the Hedgehog"));
  QVERIFY(title != nullptr);
  QVERIFY(title->isVisible());
}

// Reopening the same item after a mouse close starts a new load. Only that
// load's result may fill the page, not the one from before the close.
void TestDetailPageManager::testRealOverlayReopenedAfterCloseTakesNewResult() {
  OpenedRealPage page;
  const int closedToken = page.db.lastToken;
  QPushButton *closeButton = page.closeButton();
  QVERIFY(closeButton != nullptr);
  QTest::mouseClick(closeButton, Qt::LeftButton);
  QVERIFY(page.isClosed());

  page.mgr.showForCurrentSelection();
  QVERIFY(page.isOpen());
  QCOMPARE(page.db.requestCount, 2);

  page.emitLoaded(QStringLiteral("Before the close"), closedToken);
  QVERIFY(findLabel(page.overlay, QStringLiteral("Before the close")) == nullptr);

  page.emitLoaded(QStringLiteral("Sonic the Hedgehog"), page.db.lastToken);
  QVERIFY(page.isOpen());
  QVERIFY(findLabel(page.overlay, QStringLiteral("Sonic the Hedgehog")) != nullptr);
}

void TestDetailPageManager::testRealOverlayDropsLateCoverForItemWithoutArtwork_data() {
  QTest::addColumn<bool>("fileIsPng");
  QTest::addColumn<bool>("closeInBetween");

  QTest::newRow("cover decodes late") << true << false;
  QTest::newRow("page closed in between") << true << true;
  QTest::newRow("cover fails to decode late") << false << false;
}

// Kartend-j88pm: a cover still being decoded for the previous item must not
// reach the page of an item without artwork, nor may its error text.
void TestDetailPageManager::testRealOverlayDropsLateCoverForItemWithoutArtwork() {
  QFETCH(bool, fileIsPng);
  QFETCH(bool, closeInBetween);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString coverPath = dir.filePath(QStringLiteral("cover.png"));
  if (fileIsPng) {
    QVERIFY(writePng(coverPath));
  } else {
    QFile file(coverPath);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write("not a picture") > 0);
  }

  IDetailPageOverlay::Payload withoutArtwork;
  withoutArtwork.filePath = QStringLiteral("/games/tails.bin");
  withoutArtwork.itemName = QStringLiteral("Tails");

  // No events are processed up to the QTRY_ below, so the end of the decode
  // cannot be handled before the second item is shown, however fast it is.
  DetailPageOverlay overlay;
  overlay.showWith(payloadWithCover(coverPath));
  if (closeInBetween) {
    overlay.hideOverlay();
  }
  overlay.showWith(withoutArtwork);
  QVERIFY(isDecodingCover(overlay));
  const QLabel *hero = findLabel(overlay, QStringLiteral("No artwork"));
  QVERIFY(hero != nullptr);

  QTRY_VERIFY_WITH_TIMEOUT(!isDecodingCover(overlay), 15000);
  QCOMPARE(hero->text(), QStringLiteral("No artwork"));
  QVERIFY(hero->pixmap().isNull());
}

// Control for the case above: without a second item the same cover is shown.
void TestDetailPageManager::testRealOverlayShowsDecodedCover() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString coverPath = dir.filePath(QStringLiteral("cover.png"));
  QVERIFY(writePng(coverPath));

  DetailPageOverlay overlay;
  overlay.showWith(payloadWithCover(coverPath));
  QVERIFY(isDecodingCover(overlay));
  QVERIFY(findLabelWithPixmap(overlay) == nullptr);

  QTRY_VERIFY_WITH_TIMEOUT(!isDecodingCover(overlay), 15000);
  const QLabel *hero = findLabelWithPixmap(overlay);
  QVERIFY(hero != nullptr);

  // An item without artwork puts its text there, so this is the hero label.
  overlay.showWith(IDetailPageOverlay::Payload());
  QCOMPARE(hero->text(), QStringLiteral("No artwork"));
  QVERIFY(hero->pixmap().isNull());
}
