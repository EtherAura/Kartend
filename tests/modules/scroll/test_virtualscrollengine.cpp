// VirtualScrollEngine's visible-range math and pre-search viewport restoration.
//
// virtualscrollengine.cpp drives every large-collection scroll but had zero
// tests — its visible-range math, recycle decisions, and edge clamping were
// unguarded. The engine itself needs a live ScrollManager + widget viewport,
// so the pure arithmetic was extracted into VirtualScrollMath::neededIndexBand
// (overscan + clamp -> the index band of widgets to materialize). The
// scroll-offset -> visible-row mapping it consumes already lives in the pure,
// tested GridLayoutCalculator::getVisibleRowRange; the cases the issue called
// out (item taller than the viewport, fractional scroll offsets) are exercised
// against it here too.
#include <memory>
#include <utility>

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "../../support/machomesandbox.h"
#include "../../support/testsandbox.h"
#include "applicationcontext.h"
#include "artworkutils.h"
#include "databasemanager.h"
#include "gridlayoutcalculator.h"
#include "itemwidget.h"
#include "presearchstatemanager.h"
#include "scrollmanager.h"
#include "uiconstants/database.h"
#include "virtualscrollmath.h"

using VirtualScrollMath::IndexBand;
using VirtualScrollMath::neededIndexBand;

class TestVirtualScrollEngine : public QObject {
  Q_OBJECT
public:
  // Foundation must see the temporary home before QApplication starts.
  static void initMain() { KartendTest::installMacHomeSandbox(); }

private slots:
  void initTestCase();
  void savePreSearchState_unmapsSavedWidgets();
  void savePreSearchState_rejectedSaveKeepsCurrentMappings();
  void restorePreSearchState_indexesOnlyRestoredWidgets();
  void scroll_unmapsEvictedWidgets();
  void scroll_reusedWidgetHasNewIndex();
  void emptyRange_retriesStationaryPlaceholders();
  void emptyRange_stopsAfterThreeRepliesUntilFreshView();
  void emptyRange_defersOffscreenChunkUntilNeeded();
  void emptyRange_handlesDirectRepliesToPartialChunk();
  void emptyRange_usesFilteredUnifiedMediaIndex();
  void countShrink_reissuesDiscardedRange_data();
  void countShrink_reissuesDiscardedRange();
  void countShrink_resetsDiscardedRangeRetries();
  void countShrink_keepsInFlightRange_data();
  void countShrink_keepsInFlightRange();
  void restorePreSearchState_distantViewportHasPathsBeforeNextReply();
  void restorePreSearchState_usesFilteredUnifiedMediaIndex();
  void restorePreSearchState_respectsNewDataAndSmallerStore();
  void clearFilter_keepsLoadedRowsAndWidgets();
  void preSearchState_nextSaveForgetsOldRows_data();
  void preSearchState_nextSaveForgetsOldRows();

  // neededIndexBand — band/overscan/clamp arithmetic.
  void neededIndexBand_zeroItems_isEmpty();
  void neededIndexBand_zeroColumns_isEmpty();
  void neededIndexBand_singleItem_isLoneIndex();
  void neededIndexBand_partialFinalRow_clampsToLastItem();
  void neededIndexBand_overscanClampedAtTopRow();
  void neededIndexBand_visibleRangePastCollection_isEmpty();
  void neededIndexBand_fullSpan_coversEveryItem();

  // getVisibleRowRange — scroll-offset -> visible-row mapping.
  void getVisibleRowRange_fractionalOffset_floorsToRow();
  void getVisibleRowRange_itemTallerThanViewport_showsOneRow();

private:
#ifndef Q_OS_MACOS
  QTemporaryDir m_home;
#endif
  std::unique_ptr<DatabaseManager> m_db;
};

void TestVirtualScrollEngine::initTestCase() {
#ifndef Q_OS_MACOS
  QVERIFY(m_home.isValid());
  QVERIFY(qputenv("HOME", m_home.path().toUtf8()));
#endif
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-virtualscrollengine"));
  const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
#ifndef Q_OS_WIN
  QVERIFY(dataDir.startsWith(QDir::homePath() + '/'));
#endif
  QVERIFY(dataDir.contains(QStringLiteral("qttest")));
  m_db = std::make_unique<DatabaseManager>(nullptr);
  const auto db = QSqlDatabase::database(m_db->connectionName(), /*open=*/false);
  QVERIFY(db.isOpen());
  QVERIFY(db.tables().contains(QStringLiteral("items")));
  QVERIFY(QFileInfo(db.databaseName()).isFile());
  QCOMPARE(QFileInfo(db.databaseName()).absolutePath(), dataDir);
}

namespace {
constexpr int chunkSize = UIConstants::Database::RANGE_CHUNK_SIZE_DEFAULT;

struct ScrollHarness {
  explicit ScrollHarness(DatabaseManager *db, QList<CollectionConfig> *collections = nullptr) {
    area.resize(800, 600);
    area.setWidget(new QWidget);
    ctx.ui.itemScrollArea = &area;
    ctx.ui.gridContainer = area.widget();
    ctx.collection.collections = collections;
    ctx.managers.seedDatabaseRoles(db);
    ctx.managers.seedScrollRoles(&scroll);
    scroll.setupReferences(ScrollManagerSetup{.ctx = &ctx});
  }

  void setupLargeGrid(int initialIndex, int total = 1000) {
    CollectionContext view;
    view.config.gridLayout.gridWidth = 2;
    scroll.setInitialScrollIndex(initialIndex);
    scroll.setupVirtualScrolling(total, view);
  }

  QScrollArea area;
  ApplicationContext ctx;
  ScrollManager scroll;
};
} // namespace

void TestVirtualScrollEngine::savePreSearchState_unmapsSavedWidgets() {
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  scroll.setupVirtualScrolling(3, {});
  const auto saved = scroll.getActiveWidgets();
  QCOMPARE(saved.size(), 3);
  for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
    QCOMPARE(scroll.indexForWidget(it.value()), it.key());
  }

  scroll.savePreSearchState();
  QVERIFY(scroll.hasPreSearchState());
  QVERIFY(scroll.getActiveWidgets().isEmpty());
  for (auto *widget : saved) {
    QCOMPARE(scroll.indexForWidget(widget), -1);
  }
}

void TestVirtualScrollEngine::savePreSearchState_rejectedSaveKeepsCurrentMappings() {
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  scroll.setupVirtualScrolling(3, {});
  scroll.savePreSearchState();
  QVERIFY(scroll.hasPreSearchState());
  scroll.setupVirtualScrolling(2, {});
  const auto results = scroll.getActiveWidgets();
  QCOMPARE(results.size(), 2);

  scroll.savePreSearchState();
  QCOMPARE(scroll.getActiveWidgets(), results);
  for (auto it = results.cbegin(); it != results.cend(); ++it) {
    QCOMPARE(scroll.indexForWidget(it.value()), it.key());
  }
}

void TestVirtualScrollEngine::restorePreSearchState_indexesOnlyRestoredWidgets() {
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  constexpr int visual = 500;
  h.setupLargeGrid(visual);
  const auto saved = scroll.getActiveWidgets();
  QVERIFY(saved.value(visual));
  scroll.savePreSearchState();
  QVERIFY(scroll.hasPreSearchState());
  scroll.setupVirtualScrolling(1, {}); // search result
  h.setupLargeGrid(0);                 // collection rebuilt at the top
  QPointer<ItemWidget> top = scroll.getActiveWidgets().value(0);
  QVERIFY(top);

  // The scrollbar can materialize a temporary band before the cache installs
  // the saved widgets at the very same indices.
  QPointer<ItemWidget> temporary;
  const auto connection =
      connect(h.area.verticalScrollBar(), &QScrollBar::valueChanged, &scroll, [&] {
        scroll.updateVirtualView();
        temporary = scroll.getActiveWidgets().value(visual);
      });
  scroll.restorePreSearchState();
  disconnect(connection);
  QVERIFY(top.isNull());
  QVERIFY(temporary);
  QVERIFY(temporary != saved.value(visual));
  QCOMPARE(scroll.getActiveWidgets(), saved);
  for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
    QCOMPARE(scroll.indexForWidget(it.value()), it.key());
  }
  QCOMPARE(scroll.indexForWidget(temporary), -1);
}

void TestVirtualScrollEngine::scroll_unmapsEvictedWidgets() {
  ScrollHarness h(m_db.get());
  h.setupLargeGrid(0);
  auto &scroll = h.scroll;
  const auto top = scroll.getActiveWidgets();
  QVERIFY(top.value(0));
  auto *bar = h.area.verticalScrollBar();
  bar->setValue(bar->maximum() / 2);
  scroll.updateVirtualView();
  const auto &active = scroll.getActiveWidgets();
  QVERIFY(!active.isEmpty());
  for (auto it = top.cbegin(); it != top.cend(); ++it) {
    QVERIFY(!active.contains(it.key()));
    QCOMPARE(active.key(it.value(), -1), -1);
    QCOMPARE(scroll.indexForWidget(it.value()), -1);
  }
}

void TestVirtualScrollEngine::scroll_reusedWidgetHasNewIndex() {
  ScrollHarness h(m_db.get());
  h.setupLargeGrid(0);
  auto &scroll = h.scroll;
  QPointer<ItemWidget> tile = scroll.getActiveWidgets().value(0);
  QVERIFY(tile);
  QCOMPARE(scroll.indexForWidget(tile), 0);
  auto *bar = h.area.verticalScrollBar();
  bar->setValue(bar->maximum() / 3);
  scroll.updateVirtualView();
  QCOMPARE(scroll.getActiveWidgets().key(tile.data(), -1), -1);

  // The first jump fills the new band before releasing the old one. A second
  // disjoint band can now acquire those widgets from the pool.
  bar->setValue(2 * bar->maximum() / 3);
  scroll.updateVirtualView();
  QVERIFY(tile);
  const int newIndex = scroll.getActiveWidgets().key(tile.data(), -1);
  QVERIFY(newIndex > 0);
  QCOMPARE(scroll.indexForWidget(tile), newIndex);
}

void TestVirtualScrollEngine::emptyRange_retriesStationaryPlaceholders() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  h.setupLargeGrid(0, chunkSize);
  // Let the scrollbar settle the viewport size before the reply. Growing the
  // band would create a new widget and accidentally trigger a request.
  scroll.updateVirtualView();
  const auto &active = scroll.getActiveWidgets();
  const auto slotsBefore = active.keys();
  QVERIFY(slotsBefore.size() > 1 && slotsBefore.size() < chunkSize);
  for (int index : slotsBefore) {
    QVERIFY(active.value(index));
    QVERIFY(active.value(index)->getFilePath().isEmpty());
  }
  const QVariantList expected{0, chunkSize};
  QCOMPARE(requests.size(), 1);
  QCOMPARE(requests.at(0), expected);

  scroll.receiveItemsRange(0, {}, {}, {});
  QCOMPARE(requests.size(), 2);
  QCOMPARE(requests.at(1), expected);
  for (int i = 0; i < 5; ++i) {
    scroll.updateVirtualView();
  }
  QCOMPARE(requests.size(), 2);

  QStringList paths;
  QHash<QString, QString> names;
  for (int i = 0; i < chunkSize; ++i) {
    const QString path = media.filePath(QStringLiteral("game%1.rom").arg(i));
    paths.append(path);
    names[path] = QStringLiteral("Game\n%1").arg(i);
  }
  scroll.receiveItemsRange(0, paths, names, {});
  QCOMPARE(requests.size(), 2);
  for (int index : slotsBefore) {
    QVERIFY(active.value(index));
    QCOMPARE(active.value(index)->getFilePath(), paths.at(index));
    QCOMPARE(active.value(index)->getItemName(), names.value(paths.at(index)));
  }
}

void TestVirtualScrollEngine::emptyRange_stopsAfterThreeRepliesUntilFreshView() {
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  for (int view = 0; view < 2; ++view) {
    requests.clear();
    h.setupLargeGrid(0, chunkSize);
    scroll.updateVirtualView();
    for (int attempt = 1; attempt <= 3; ++attempt) {
      QCOMPARE(requests.size(), attempt);
      QCOMPARE(requests.at(attempt - 1), QVariantList({0, chunkSize}));
      scroll.receiveItemsRange(0, {}, {}, {});
    }
    QCOMPARE(requests.size(), 3);
    for (int i = 0; i < 5; ++i) {
      scroll.updateVirtualView();
    }
    QCOMPARE(requests.size(), 3);
  }
}

void TestVirtualScrollEngine::emptyRange_defersOffscreenChunkUntilNeeded() {
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  h.setupLargeGrid(0, 2 * chunkSize);
  QCOMPARE(requests.size(), 2);
  QCOMPARE(requests.at(0), QVariantList({0, chunkSize}));
  QCOMPARE(requests.at(1), QVariantList({chunkSize, chunkSize}));
  scroll.receiveItemsRange(chunkSize, {}, {}, {});
  scroll.updateVirtualView();
  QCOMPARE(requests.size(), 2);

  // Retrying the visible chunk must leave its neighbour deferred. When that
  // neighbour comes into view, its prefetch must see the retry in flight.
  scroll.receiveItemsRange(0, {}, {}, {});
  QCOMPARE(requests.size(), 3);
  QCOMPARE(requests.at(2), QVariantList({0, chunkSize}));
  auto *bar = h.area.verticalScrollBar();
  bar->setValue(bar->maximum());
  scroll.updateVirtualView();
  QCOMPARE(requests.size(), 4);
  QCOMPARE(requests.at(3), QVariantList({chunkSize, chunkSize}));
  scroll.receiveItemsRange(chunkSize, {}, {}, {});
  QCOMPARE(requests.size(), 5);
  QCOMPARE(requests.at(4), QVariantList({chunkSize, chunkSize}));
}

void TestVirtualScrollEngine::emptyRange_handlesDirectRepliesToPartialChunk() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString first = media.filePath(QStringLiteral("game.rom"));
  const QString second = media.filePath(QStringLiteral("game.rom.backup"));
  CollectionContext view;
  view.excludeSubfoldersFromSort = true;
  view.filePaths = {first, QString()};
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  scroll.setupVirtualScrolling(2, view);
  const auto &active = scroll.getActiveWidgets();
  QVERIFY(active.value(0) && active.value(1));
  QCOMPARE(active.value(0)->getFilePath(), first);
  QVERIFY(active.value(1)->getFilePath().isEmpty());
  QCOMPARE(requests.size(), 1);

  // One more empty reply, then replace both widgets inside the retry signal.
  connect(
      &scroll, &ScrollManager::requestItemsRange, &scroll,
      [&](int offset, int) {
        if (requests.size() == 2) {
          scroll.receiveItemsRange(offset, {}, {}, {});
        } else {
          scroll.receiveItemsRange(
              offset, {first, second},
              {{first, QStringLiteral("First")}, {second, QStringLiteral("Second")}}, {});
        }
      },
      Qt::DirectConnection);
  scroll.receiveItemsRange(0, {}, {}, {});
  QCOMPARE(requests.size(), 3);
  for (const auto &request : requests) {
    QCOMPARE(request, QVariantList({0, chunkSize}));
  }
  QVERIFY(active.value(0) && active.value(1));
  QCOMPARE(active.value(0)->getFilePath(), first);
  QCOMPARE(active.value(1)->getFilePath(), second);
  QCOMPARE(active.value(1)->getItemName(), QStringLiteral("Second"));
}

void TestVirtualScrollEngine::emptyRange_usesFilteredUnifiedMediaIndex() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  QVERIFY(QDir(media.path()).mkdir(QStringLiteral("Folder")));
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(media.path()));
  QList<CollectionConfig> collections(2);
  collections[1].name = QStringLiteral("Child");
  CollectionContext view;
  view.currentIndex = 0;
  view.hasSubcollectionOverride = true;
  view.subcollectionOverride = {1};
  view.config.mediaDirectory = media.path();
  view.config.folderBrowsing.includeContentSubfolders = true;
  view.config.folderBrowsing.showAllSubfolderItems = false;
  view.config.hideMissingArtwork = true;
  view.config.artworkDirectory = media.path();
  view.config.showAllSubcollectionItems = true;
  view.excludeSubfoldersFromSort = false;
  view.sortMode = SortMode::NameDescending;
  constexpr int totalMedia = UIConstants::Database::RANGE_CHUNK_LARGE_THRESHOLD + 1;
  constexpr int largeChunk = UIConstants::Database::RANGE_CHUNK_SIZE_LARGE;
  for (int i = 0; i < totalMedia; ++i) {
    view.filePaths.append(media.filePath(QStringLiteral("Game%1.rom").arg(i)));
  }
  // The artwork filter keeps the two folders and the one unknown row.
  // That row sorts last, but belongs at the end of the second large chunk.
  view.filePaths[2 * largeChunk - 1].clear();
  ScrollHarness h(m_db.get(), &collections);
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  scroll.setupVirtualScrolling(totalMedia + 2, view);
  QCOMPARE(scroll.getSubcollectionCount(), 1);
  QCOMPARE(scroll.getVirtualFolderCount(), 1);
  QCOMPARE(scroll.getTotalItems(), 3);
  QCOMPARE(scroll.getFilteredIndex(2), totalMedia + 1);
  QVERIFY(scroll.getActiveWidgets().value(2));
  QCOMPARE(requests.size(), 1);
  QCOMPARE(requests.at(0), QVariantList({largeChunk, largeChunk}));
  scroll.receiveItemsRange(largeChunk, {}, {}, {});
  QCOMPARE(requests.size(), 2);
  QCOMPARE(requests.at(1), QVariantList({largeChunk, largeChunk}));
}

void TestVirtualScrollEngine::countShrink_reissuesDiscardedRange_data() {
  QTest::addColumn<QStringList>("discardedPaths");
  QTest::newRow("empty") << QStringList{};
  QTest::newRow("nonempty") << QStringList{QStringLiteral("old.rom")};
}

void TestVirtualScrollEngine::countShrink_reissuesDiscardedRange() {
  QFETCH(QStringList, discardedPaths);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString folderName = QStringLiteral("Folder");
  QVERIFY(QDir(media.path()).mkdir(folderName));
  CollectionContext view;
  view.config.mediaDirectory = media.path();
  view.config.folderBrowsing.includeContentSubfolders = true;
  view.config.folderBrowsing.showAllSubfolderItems = false;
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  scroll.setupVirtualScrolling(2, view);
  const auto &active = scroll.getActiveWidgets();
  QPointer<ItemWidget> folder = active.value(0);
  const auto folderIntact = [&] {
    return scroll.getVirtualFolderCount() == 1 && folder && active.value(0) == folder.data() &&
           folder->isVirtualFolder() && folder->virtualFolderPath() == folderName;
  };
  QVERIFY(folderIntact());
  QVERIFY(active.value(1) && active.value(1)->getFilePath().isEmpty());
  const QVariantList expected{0, chunkSize};
  QCOMPARE(requests.size(), 1);
  QCOMPARE(requests.at(0), expected);

  scroll.updateMediaItemCount(0);
  QCOMPARE(requests.size(), 1);
  QCOMPARE(scroll.getTotalItems(), 1);
  QVERIFY(folderIntact());
  QVERIFY(!active.contains(1));

  scroll.receiveItemsRange(0, discardedPaths, {}, {});
  QCOMPARE(requests.size(), 1);
  QVERIFY(scroll.getFilePaths().isEmpty());
  QVERIFY(folderIntact());

  // The folder keeps the total high enough for another in-place refresh.
  scroll.updateMediaItemCount(1);
  QVERIFY(folderIntact());
  QVERIFY(active.value(1) && active.value(1)->getFilePath().isEmpty());
  QCOMPARE(requests.size(), 2);
  QCOMPARE(requests.at(1), expected);

  const QString fresh = media.filePath(QStringLiteral("fresh.rom"));
  scroll.receiveItemsRange(0, {fresh}, {{fresh, QStringLiteral("Fresh")}}, {});
  QVERIFY(folderIntact());
  QVERIFY(active.value(1));
  QCOMPARE(active.value(1)->getFilePath(), fresh);
  QCOMPARE(requests.size(), 2);
}

void TestVirtualScrollEngine::countShrink_resetsDiscardedRangeRetries() {
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  scroll.setupVirtualScrolling(1, {});
  scroll.receiveItemsRange(0, {}, {}, {});
  scroll.receiveItemsRange(0, {}, {}, {});
  QCOMPARE(requests.size(), 3);

  // The last attempt lands outside storage. The returning row gets a full budget.
  scroll.updateMediaItemCount(0);
  scroll.receiveItemsRange(0, {}, {}, {});
  QCOMPARE(requests.size(), 3);
  requests.clear();
  scroll.updateMediaItemCount(1);
  for (int attempt = 1; attempt <= 3; ++attempt) {
    QCOMPARE(requests.size(), attempt);
    QCOMPARE(requests.last(), QVariantList({0, chunkSize}));
    scroll.receiveItemsRange(0, {}, {}, {});
  }
  QCOMPARE(requests.size(), 3);
}

void TestVirtualScrollEngine::countShrink_keepsInFlightRange_data() {
  QTest::addColumn<int>("remaining");
  QTest::newRow("offset stays in storage") << 1;
  QTest::newRow("offset returns before reply") << 0;
}

void TestVirtualScrollEngine::countShrink_keepsInFlightRange() {
  QFETCH(int, remaining);
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  h.setupLargeGrid(0, chunkSize + 1);
  QCOMPARE(requests.size(), 2);
  QCOMPARE(requests.at(0), QVariantList({0, chunkSize}));
  QCOMPARE(requests.at(1), QVariantList({chunkSize, chunkSize}));

  scroll.updateMediaItemCount(remaining);
  QVERIFY(!scroll.getActiveWidgets().contains(1));
  scroll.receiveItemsRange(chunkSize, {}, {}, {});
  QCOMPARE(requests.size(), 2);

  // Creating a new placeholder must still see the first chunk in flight.
  scroll.updateMediaItemCount(2);
  QVERIFY(scroll.getActiveWidgets().value(1));
  QCOMPARE(requests.size(), 2);
  for (int i = 0; i < 5; ++i) {
    scroll.updateVirtualView();
  }
  QCOMPARE(requests.size(), 2);

  scroll.receiveItemsRange(0, {}, {}, {});
  QCOMPARE(requests.size(), 3);
  QCOMPARE(requests.last(), QVariantList({0, chunkSize}));
}

void TestVirtualScrollEngine::restorePreSearchState_distantViewportHasPathsBeforeNextReply() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  QVERIFY(QDir(media.path()).mkdir(QStringLiteral("Folder")));
  CollectionContext view;
  view.config.gridLayout.gridWidth = 2; // fits before and after the scrollbar appears
  view.config.mediaDirectory = media.path();
  view.config.folderBrowsing.includeContentSubfolders = true;
  view.config.folderBrowsing.showAllSubfolderItems = false;
  view.excludeSubfoldersFromSort = true;
  constexpr int total = 2001;
  constexpr int first = 1500;
  constexpr int visual = first + 1; // one virtual folder before the media
  const QString absolute = media.filePath(QStringLiteral("game.rom"));
  const QString relative = QStringLiteral("game.rom.backup");
  const QHash<QString, QString> names{{absolute, QStringLiteral("Custom\nTitle")},
                                      {relative, QStringLiteral("game.rom")}};
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  scroll.setInitialScrollIndex(visual);
  scroll.setupVirtualScrolling(total, view);
  QCOMPARE(scroll.getVirtualFolderCount(), 1);
  scroll.receiveItemsRange(first, {absolute, relative}, names, {});
  const auto saved = scroll.getActiveWidgets();
  QVERIFY(saved.value(visual));
  QVERIFY(saved.value(visual + 1));
  QVERIFY(saved.value(visual + 2)); // still a placeholder
  QVERIFY(scroll.getFilePaths().at(first + 2).isEmpty());
  QCOMPARE(saved.value(visual)->getFilePath(), absolute);
  QCOMPARE(saved.value(visual)->getItemName(), names.value(absolute));
  QCOMPARE(saved.value(visual + 1)->getFilePath(), media.filePath(relative));
  QCOMPARE(saved.value(visual + 1)->getItemName(), names.value(relative));
  const int position = h.area.verticalScrollBar()->value();
  QVERIFY(position > 0);
  scroll.savePreSearchState();
  QVERIFY(scroll.hasPreSearchState());
  QVERIFY(scroll.getActiveWidgets().isEmpty());

  CollectionContext search = view;
  search.suppressVirtualFolders = true;
  const QString result = media.filePath(QStringLiteral("result.rom"));
  const QString resultName = QStringLiteral("Search only");
  scroll.setupVirtualScrolling(1, search);
  scroll.receiveItemsRange(0, {result}, {{result, resultName}}, {});
  QCOMPARE(scroll.filePathForVisualIndex(0), result);
  QCOMPARE(scroll.getFileNames().value(result), resultName);
  QVERIFY(scroll.getActiveWidgets().value(0));
  scroll.savePreSearchState(); // refused, even though there are new active widgets
  QVERIFY(scroll.getActiveWidgets().value(0));

  // As in CurrentCollection search, rebuild from the count at the top. No
  // range deliveries are connected, so the next lookup must use saved data.
  QSignalSpy requests(&scroll, &ScrollManager::requestItemsRange);
  scroll.setInitialScrollIndex(0);
  scroll.setupVirtualScrolling(total, view);
  QVERIFY(!requests.isEmpty());
  for (const auto &request : requests) {
    QVERIFY(request.at(0).toInt() + request.at(1).toInt() <= first);
  }
  QVERIFY(scroll.getFilePaths().at(first).isEmpty());
  QVERIFY(scroll.getFileNames().isEmpty());
  QString pathAtScroll;
  const auto connection = connect(h.area.verticalScrollBar(), &QScrollBar::valueChanged, &scroll,
                                  [&] { pathAtScroll = scroll.filePathForVisualIndex(visual); });
  scroll.restorePreSearchState();
  disconnect(connection);
  QVERIFY(!scroll.hasPreSearchState());
  QCOMPARE(h.area.verticalScrollBar()->value(), position);
  QCOMPARE(scroll.getActiveWidgets(), saved);
  QCOMPARE(scroll.getFilePaths().at(first), absolute);
  QCOMPARE(scroll.getFilePaths().at(first + 1), relative);
  QCOMPARE(pathAtScroll, absolute);
  QCOMPARE(scroll.getFileNames(), names);
  QCOMPARE(saved.value(visual)->getItemName(), scroll.getFileNames().value(absolute));
  QCOMPARE(saved.value(visual + 1)->getItemName(), scroll.getFileNames().value(relative));
  QCOMPARE(scroll.filePathForVisualIndex(visual), saved.value(visual)->getFilePath());
  QCOMPARE(scroll.filePathForVisualIndex(visual + 1), saved.value(visual + 1)->getFilePath());
  QVERIFY(scroll.getFilePaths().at(first + 2).isEmpty());
  QVERIFY(scroll.filePathForVisualIndex(visual + 2).isEmpty());
  QVERIFY(!scroll.getFilePaths().contains(result));
  QVERIFY(!scroll.getFileNames().values().contains(resultName));

  // Normal range delivery can replace a restored row and fill the hole.
  const QString updated = media.filePath(QStringLiteral("updated.rom"));
  const QString late = media.filePath(QStringLiteral("late.rom"));
  scroll.receiveItemsRange(first + 1, {updated, late},
                           {{updated, QStringLiteral("Updated")}, {late, QStringLiteral("Late")}},
                           {});
  QCOMPARE(scroll.getFileNames().value(updated), QStringLiteral("Updated"));
  QCOMPARE(scroll.filePathForVisualIndex(visual + 1), updated);
  QVERIFY(scroll.getActiveWidgets().value(visual + 1));
  QCOMPARE(scroll.getActiveWidgets().value(visual + 1)->getItemName(), QStringLiteral("Updated"));
  QCOMPARE(scroll.filePathForVisualIndex(visual + 2), late);
  QVERIFY(scroll.getActiveWidgets().value(visual + 2));
  QCOMPARE(scroll.getActiveWidgets().value(visual + 2)->getItemName(), QStringLiteral("Late"));
}

void TestVirtualScrollEngine::restorePreSearchState_usesFilteredUnifiedMediaIndex() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  CollectionContext view;
  view.config.mediaDirectory = media.path();
  view.excludeSubfoldersFromSort = false;
  view.sortMode = SortMode::NameAscending;
  const QString match = media.filePath(QStringLiteral("game.rom"));
  view.filePaths = {media.filePath(QStringLiteral("Zulu.rom")),
                    media.filePath(QStringLiteral("Alpha.rom")), match};
  view.fileNames[match] = QStringLiteral("Middle");
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  scroll.setupVirtualScrolling(3, view);
  scroll.applyFilter(QStringLiteral("Middle"));
  QCOMPARE(scroll.getTotalItems(), 1);
  QCOMPARE(scroll.getFilteredIndex(0), 1); // visual 0 -> sorted 1 -> media 2
  QCOMPARE(scroll.filePathForVisualIndex(0), match);
  QVERIFY(scroll.getActiveWidgets().value(0));
  scroll.savePreSearchState();

  // The rebuilt placeholder store has neither the filter nor the permutation.
  scroll.setupVirtualScrolling(3, {});
  scroll.restorePreSearchState();
  QCOMPARE(scroll.getFilePaths(), QStringList({QString(), QString(), match}));
  QCOMPARE(scroll.getFileNames(), view.fileNames);
  QCOMPARE(scroll.filePathForVisualIndex(2), match);
}

void TestVirtualScrollEngine::restorePreSearchState_respectsNewDataAndSmallerStore() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString old = media.filePath(QStringLiteral("old.rom"));
  const QString renamed = media.filePath(QStringLiteral("renamed.rom"));
  const QString unnamed = media.filePath(QStringLiteral("unnamed.rom"));
  const QString blank = media.filePath(QStringLiteral("blank.rom"));
  const QString trimmed = media.filePath(QStringLiteral("trimmed.rom"));
  const QString fresh = media.filePath(QStringLiteral("fresh.rom"));
  CollectionContext view;
  view.excludeSubfoldersFromSort = true;
  view.filePaths = {old, renamed, unnamed, blank, trimmed};
  view.fileNames = {{old, QStringLiteral("Old")},
                    {renamed, QStringLiteral("Original")},
                    {blank, QString()},
                    {trimmed, QStringLiteral("Removed")}};
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  scroll.setupVirtualScrolling(5, view);
  QCOMPARE(scroll.getActiveWidgets().size(), 5);
  scroll.savePreSearchState();
  scroll.setupVirtualScrolling(4, {});
  scroll.receiveItemsRange(0, {fresh, renamed},
                           {{fresh, QStringLiteral("New")}, {renamed, QStringLiteral("Edited")}},
                           {});
  scroll.restorePreSearchState();
  QCOMPARE(scroll.getFilePaths(), QStringList({fresh, renamed, unnamed, blank}));
  QCOMPARE(scroll.getFileNames().value(fresh), QStringLiteral("New"));
  QCOMPARE(scroll.getFileNames().value(renamed), QStringLiteral("Edited"));
  QCOMPARE(scroll.getFileNames().value(unnamed), QStringLiteral("unnamed"));
  QVERIFY(scroll.getFileNames().contains(blank));
  QVERIFY(scroll.getFileNames().value(blank).isEmpty());
  QVERIFY(!scroll.getFileNames().contains(old));
  QVERIFY(!scroll.getFileNames().contains(trimmed));
}

void TestVirtualScrollEngine::clearFilter_keepsLoadedRowsAndWidgets() {
  QTemporaryDir media;
  QVERIFY(media.isValid());
  CollectionContext view;
  view.config.mediaDirectory = media.path();
  view.filePaths = {media.filePath(QStringLiteral("Alpha.rom")),
                    media.filePath(QStringLiteral("Beta.rom"))};
  view.fileNames = {{view.filePaths.at(0), QStringLiteral("Alpha")},
                    {view.filePaths.at(1), QStringLiteral("Beta")}};
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  scroll.setupVirtualScrolling(2, view);
  const auto saved = scroll.getActiveWidgets();
  QCOMPARE(saved.size(), 2);
  scroll.savePreSearchState();
  scroll.applyFilter(QStringLiteral("Beta"));
  QCOMPARE(scroll.filePathForVisualIndex(0), view.filePaths.at(1));
  scroll.clearFilter();
  QVERIFY(!scroll.hasPreSearchState());
  QCOMPARE(scroll.getActiveWidgets(), saved);
  QCOMPARE(scroll.getFilePaths(), view.filePaths);
  QCOMPARE(scroll.getFileNames(), view.fileNames);
  QCOMPARE(scroll.filePathForVisualIndex(0), view.filePaths.at(0));
}

void TestVirtualScrollEngine::preSearchState_nextSaveForgetsOldRows_data() {
  QTest::addColumn<bool>("discard");
  QTest::newRow("after restore") << false;
  QTest::newRow("after discard") << true;
}

void TestVirtualScrollEngine::preSearchState_nextSaveForgetsOldRows() {
  QFETCH(bool, discard);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  ScrollHarness h(m_db.get());
  auto &scroll = h.scroll;
  const QString path = media.filePath(QStringLiteral("old.rom"));
  scroll.setupVirtualScrolling(1, {});
  scroll.receiveItemsRange(0, {path}, {{path, QStringLiteral("Old")}}, {});
  QVERIFY(scroll.getActiveWidgets().value(0));
  scroll.savePreSearchState();
  QVERIFY(scroll.hasPreSearchState());
  if (discard) {
    auto *cache = scroll.findChild<PreSearchStateCache *>();
    QVERIFY(cache);
    cache->discardSavedState();
  } else {
    scroll.restorePreSearchState();
  }
  QVERIFY(!scroll.hasPreSearchState());

  scroll.setupVirtualScrolling(1, {});
  scroll.savePreSearchState(); // only a placeholder this time
  QVERIFY(scroll.hasPreSearchState());
  scroll.setupVirtualScrolling(1, {});
  scroll.restorePreSearchState();
  QVERIFY(scroll.getFilePaths().at(0).isEmpty());
  QVERIFY(scroll.getFileNames().isEmpty());
}

void TestVirtualScrollEngine::neededIndexBand_zeroItems_isEmpty() {
  const IndexBand band = neededIndexBand(/*firstVisibleRow=*/0, /*lastVisibleRow=*/5,
                                         /*itemsPerRow=*/4, /*totalItems=*/0);
  QVERIFY(band.isEmpty());
  QCOMPARE(band.size(), 0);
}

void TestVirtualScrollEngine::neededIndexBand_zeroColumns_isEmpty() {
  // itemsPerRow <= 0 can happen mid-relayout before metrics are computed.
  const IndexBand band = neededIndexBand(0, 5, /*itemsPerRow=*/0, /*totalItems=*/10);
  QVERIFY(band.isEmpty());
}

void TestVirtualScrollEngine::neededIndexBand_singleItem_isLoneIndex() {
  const IndexBand band = neededIndexBand(0, 0, /*itemsPerRow=*/1, /*totalItems=*/1);
  QCOMPARE(band.firstIndex, 0);
  QCOMPARE(band.lastIndex, 0);
  QCOMPARE(band.size(), 1);
  QVERIFY(band.contains(0));
  QVERIFY(!band.contains(1));
}

void TestVirtualScrollEngine::neededIndexBand_partialFinalRow_clampsToLastItem() {
  // 10 items, 4 per row -> rows {0:0-3, 1:4-7, 2:8-9} (last row half full).
  // Only row 2 visible, no overscan: the band must stop at index 9, not 11.
  const IndexBand band = neededIndexBand(/*firstVisibleRow=*/2, /*lastVisibleRow=*/2,
                                         /*itemsPerRow=*/4, /*totalItems=*/10, /*overscanRows=*/0);
  QCOMPARE(band.firstIndex, 8);
  QCOMPARE(band.lastIndex, 9);
  QCOMPARE(band.size(), 2);
}

void TestVirtualScrollEngine::neededIndexBand_overscanClampedAtTopRow() {
  // firstVisibleRow 0 with overscan 1 must not produce a negative start row.
  const IndexBand band = neededIndexBand(/*firstVisibleRow=*/0, /*lastVisibleRow=*/1,
                                         /*itemsPerRow=*/4, /*totalItems=*/100, /*overscanRows=*/1);
  QCOMPARE(band.firstIndex, 0); // startRow clamped to 0, not -1
  QCOMPARE(band.lastIndex, 11); // rows 0..2 (1 + overscan) -> indices 0..11
}

void TestVirtualScrollEngine::neededIndexBand_visibleRangePastCollection_isEmpty() {
  // 12 items, 4 per row -> max row 2. A viewport scrolled to rows 5..100 lands
  // entirely past the collection, so nothing needs materializing.
  const IndexBand band = neededIndexBand(/*firstVisibleRow=*/5, /*lastVisibleRow=*/100,
                                         /*itemsPerRow=*/4, /*totalItems=*/12, /*overscanRows=*/1);
  QVERIFY(band.isEmpty());
}

void TestVirtualScrollEngine::neededIndexBand_fullSpan_coversEveryItem() {
  // A viewport covering every row clamps to the real last index (11), not the
  // padded row's nominal end.
  const IndexBand band = neededIndexBand(/*firstVisibleRow=*/0, /*lastVisibleRow=*/100,
                                         /*itemsPerRow=*/4, /*totalItems=*/12, /*overscanRows=*/0);
  QCOMPARE(band.firstIndex, 0);
  QCOMPARE(band.lastIndex, 11);
  QCOMPARE(band.size(), 12);
}

void TestVirtualScrollEngine::getVisibleRowRange_fractionalOffset_floorsToRow() {
  // Row stride 100px; scroll to 250px (2.5 rows down). The first visible row is
  // the one containing the offset — floor(250/100) == 2 — not 3.
  GridMetrics metrics;
  metrics.itemHeight = 100;
  metrics.verticalSpacing = 0;
  metrics.itemsPerRow = 1;
  metrics.totalRows = 10;

  const auto [first, last] = GridLayoutCalculator::getVisibleRowRange(
      /*scrollPos=*/250, /*viewportSize=*/100, metrics, /*bufferRows=*/0);
  QCOMPARE(first, 2);
  QVERIFY(last >= first);
  QVERIFY(last <= metrics.totalRows - 1);
}

void TestVirtualScrollEngine::getVisibleRowRange_itemTallerThanViewport_showsOneRow() {
  // A single item taller (1000px) than the viewport (300px) must still resolve
  // to exactly one visible row, never an empty range.
  GridMetrics metrics;
  metrics.itemHeight = 1000;
  metrics.verticalSpacing = 0;
  metrics.itemsPerRow = 1;
  metrics.totalRows = 5;

  const auto [first, last] = GridLayoutCalculator::getVisibleRowRange(
      /*scrollPos=*/0, /*viewportSize=*/300, metrics, /*bufferRows=*/0);
  QCOMPARE(first, 0);
  QCOMPARE(last, 0);
}

QTEST_MAIN(TestVirtualScrollEngine)
#include "test_virtualscrollengine.moc"
