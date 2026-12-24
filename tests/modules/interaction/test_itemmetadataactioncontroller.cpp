// Unit coverage for ItemMetadataActionController — the user-curation mutation
// surface reachable from the right-click context menu (pin / hide / continue-
// later toggles, manual-path + launcher-override setters, the edit-metadata
// dialog round-trip). The controller issues no SQL of its own; it orchestrates
// IDatabaseManager + IDetailsPaneManager, so it is exercised against a
// capturing IDatabaseManager double (the established pattern, cf.
// test_scrapepersistence) plus a spy IDetailsPaneManager — no real SQLite
// needed for these orchestration assertions. (Kartend audit T-01.)
#include <functional>
#include <optional>

#include <QDir>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTest>

#include "../../integration/mocks/mockdatabasemanager.h"
#include "applicationcontext.h"
#include "collection/collectionconfig.h"
#include "collection/typehelpers.h"
#include "idetailspanemanager.h"
#include "itemmetadata.h"
#include "itemmetadataactioncontroller.h"
#include "pathutils.h"

namespace {

/// Records refreshSidebarMetadataImmediate() calls; every other
/// IDetailsPaneManager method is an inert stub.
class SpyDetailsPane : public IDetailsPaneManager {
public:
  void toggleSidebar() override {}
  void updateSidebarMetadata(ItemWidget *) override {}
  void updateSidebarMetadata(const QString &, const QString &) override {}
  void refreshSidebarMetadataImmediate() override { ++refreshCount; }
  void applySidebarStateForCollection(int, bool) override {}
  void updateSidebarLayout(int) override {}
  [[nodiscard]] bool isSidebarVisible() const override { return false; }
  [[nodiscard]] IDetailsPane *sidebarWidget() const override { return nullptr; }
  [[nodiscard]] const ItemContext &currentItemContext() const override { return m_ctx; }

  ItemContext m_ctx;
  int refreshCount = 0;
};

/// In-memory item_metadata store: loadItemMetadata replays previously-saved
/// rows (so toggle-flips and merge-with-existing work), saveItemMetadata
/// captures, and getCollectionIndexForFile is caller-controllable so both the
/// owning-collection and the current-collection fallback can be driven. It has
/// no cache, so loads and cache invalidations are recorded in call order for
/// the tests that need the invalidation to come before a reload.
class FakeMetadataDb : public KartendTest::MockDatabaseManager {
public:
  [[nodiscard]] int getCollectionIndexForFile(const QString &filePath) const override {
    return forcedIndex.value(filePath, -1);
  }
  [[nodiscard]] ItemMetadataStore::ItemMetadata
  loadItemMetadata(const QString &uuid, const QString &path) const override {
    cacheCalls.append(loadCall(uuid, path));
    return rows.value(rowKey(uuid, path));
  }
  void invalidateMetadataCacheItem(const QString &uuid, const QString &path) override {
    cacheCalls.append(invalidateCall(uuid, path));
  }
  bool saveItemMetadata(const ItemMetadataStore::ItemMetadata &md) override {
    rows.insert(rowKey(md.collectionUuid, md.path), md);
    saves.append(md);
    return saveResult;
  }

  static QString rowKey(const QString &uuid, const QString &path) {
    return uuid + QLatin1Char('\x1f') + path;
  }
  static QString loadCall(const QString &uuid, const QString &path) {
    return QStringLiteral("load ") + rowKey(uuid, path);
  }
  static QString invalidateCall(const QString &uuid, const QString &path) {
    return QStringLiteral("invalidate ") + rowKey(uuid, path);
  }

  QHash<QString, ItemMetadataStore::ItemMetadata> rows;
  QHash<QString, int> forcedIndex; // filePath -> owning collection index
  QList<ItemMetadataStore::ItemMetadata> saves;
  mutable QStringList cacheCalls; // loadCall / invalidateCall entries, in order
  bool saveResult = true;
};

/// One fully-wired controller + its borrowed collaborators, alive for the
/// duration of a single test slot.
struct Harness {
  FakeMetadataDb db;
  SpyDetailsPane pane;
  ApplicationContext ctx;
  QList<CollectionConfig> collections;
  int currentIndex = 0;
  ItemMetadataActionControllerSetup setup;
  ItemMetadataActionController controller;

  using DialogRunner = std::function<std::optional<EditMetadataPayload>(
      const QString &, const EditMetadataPayload &)>;

  Harness(DialogRunner dialog = {}, int launcherCount = 1) {
    CollectionConfig c;
    c.name = QStringLiteral("Coll");
    c.mediaDirectory = QDir::tempPath() + QStringLiteral("/kart_t01_media");
    // launcherCount() always counts the primary slot (>= 1); append additional
    // launchers so the override-clamp upper bound is exercised.
    for (int i = 1; i < launcherCount; ++i) {
      c.launcher.additionalLaunchers.append(LauncherConfig{});
    }
    collections.append(c);

    ctx.managers.databaseManager = &db;
    ctx.managers.detailsPaneManager = &pane;

    setup.ctx = &ctx;
    setup.collections = &collections;
    setup.currentCollectionIndex = &currentIndex;
    setDialog(std::move(dialog));
  }

  /// For a dialog closure that uses the harness itself. MSVC rejects a lambda
  /// that names `h` inside `h`'s own initializer (C2326), so such a test makes
  /// the harness first.
  void setDialog(DialogRunner dialog) {
    setup.runEditMetadataDialog = std::move(dialog);
    controller.setupReferences(setup);
  }

  [[nodiscard]] QString uuidFor(int index) const {
    const CollectionConfig &c = collections[index];
    return CollectionUtils::computeCollectionUuid(
        c.name, PathUtils::validateAndExpandPath(c.mediaDirectory, c.name));
  }
  [[nodiscard]] QString currentUuid() const { return uuidFor(currentIndex); }

  /// The stored row of `path` in the current collection, created with its keys
  /// when missing. Writing through it stands in for the scraper's own
  /// connection: it changes the row without counting as a controller save.
  ItemMetadataStore::ItemMetadata &storedRow(const QString &path) {
    ItemMetadataStore::ItemMetadata &row = db.rows[FakeMetadataDb::rowKey(currentUuid(), path)];
    row.collectionUuid = currentUuid();
    row.path = path;
    return row;
  }

  /// Appends a second collection with `launcherCount` launchers and makes it
  /// the owner of `path`; the displayed collection stays the first one.
  /// Returns the new collection's index.
  int addOwningCollection(const QString &path, int launcherCount) {
    CollectionConfig c;
    c.name = QStringLiteral("Owner");
    c.mediaDirectory = QDir::tempPath() + QStringLiteral("/kart_t01_owner");
    for (int i = 1; i < launcherCount; ++i) {
      c.launcher.additionalLaunchers.append(LauncherConfig{});
    }
    collections.append(c);
    const int index = static_cast<int>(collections.size()) - 1;
    db.forcedIndex[path] = index;
    return index;
  }
};

/// Gives every field except the two keys a distinct non-default value, so a
/// field the controller drops or mixes up shows in a comparison.
void fillEveryField(ItemMetadataStore::ItemMetadata &row) {
  row.title = QStringLiteral("Stored title");
  row.description = QStringLiteral("Stored description");
  row.genre = QStringLiteral("Stored genre");
  row.developer = QStringLiteral("Stored developer");
  row.publisher = QStringLiteral("Stored publisher");
  row.releaseDate = QStringLiteral("1994-03-19");
  row.contentRating = QStringLiteral("Stored content rating");
  row.players = QStringLiteral("1-2");
  row.runtimeSeconds = 5400;
  row.tags = QStringLiteral(R"(["co-op","arcade"])");
  row.customFields = QStringLiteral(R"({"Edition":"Deluxe","Region":"EU"})");
  row.notes = QStringLiteral("Stored notes");
  row.sourceUrl = QStringLiteral("https://example.com/stored");
  row.rating = 7;
  row.isPinned = true;
  row.isHidden = true;
  row.continueLater = true;
  row.manualPath = QStringLiteral("/docs/stored.pdf");
  row.launcherIndex = 2;
  row.source = QStringLiteral("screenscraper");
  row.updatedAt = QStringLiteral("2026-01-02T03:04:05Z");
  row.mediaAbsent = {QStringLiteral("video"), QStringLiteral("manual")};
}

} // namespace

class TestItemMetadataActionController : public QObject {
  Q_OBJECT
private slots:
  void togglePinnedFlipsAndStampsUser();
  void toggleHiddenFlipsBackOnSecondCall();
  void toggleContinueLaterFlips();
  void setManualPathPersistsAndStampsUser();
  void launcherOverrideClampsAboveRange();
  void launcherOverrideNegativeClears();
  void resolvesOwningCollectionUuidWhenFileResolves();
  void fallsBackToCurrentCollectionWhenFileUnknown();
  void editMetadataAppliesDialogPayloadAndStampsUser();
  void editMetadataCancelledLeavesNoSaveAndNoRefresh();
  void editMetadataKeepsFieldsScrapedWhileDialogOpen();
  void editMetadataKeepsUntouchedTagsAndCustomFieldsScrapedWhileDialogOpen();
  void editMetadataUserTagsWinOverTagsStoredWhileDialogOpen();
  void editMetadataSavesToOriginalPathWhenCallerStringChanges();
  void editMetadataCancelledAfterRowChangedSavesNothing();
  void editMetadataClearedFieldsWinOverValuesStoredWhileDialogOpen();
  void editMetadataBlankCustomFieldRowIsNotAnEdit();
  void editMetadataFailedReloadKeepsRowLoadedBeforeDialog();
  void saveFailureSkipsSidebarRefresh();
  void noOpWhenResolvedCollectionIndexInvalid();
  void editMetadataSeedsDialogFromStoredRow();
  void editMetadataSavesEveryEditAndKeepsOtherStoredFields();
  void togglePinnedKeepsOtherStoredFields();
  void editMetadataSaveFailureSkipsSidebarRefresh();
  void editMetadataWithoutDialogRunnerDoesNothing();
  void launcherOverrideAllowsOwningCollectionsLaunchers();
  void launcherOverrideClampsToOwningCollectionsLaunchers();
};

void TestItemMetadataActionController::togglePinnedFlipsAndStampsUser() {
  Harness h;
  const QString file = QStringLiteral("/media/game.rom");

  h.controller.toggleItemPinned(file);

  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QVERIFY(saved.isPinned);
  QCOMPARE(saved.source, QStringLiteral("user"));
  QCOMPARE(saved.collectionUuid, h.currentUuid());
  QCOMPARE(saved.path, file);
  QCOMPARE(h.pane.refreshCount, 1); // sidebar refreshed on a successful save
}

void TestItemMetadataActionController::toggleHiddenFlipsBackOnSecondCall() {
  Harness h;
  const QString file = QStringLiteral("/media/game.rom");

  h.controller.toggleItemHidden(file);
  QVERIFY(h.db.saves.last().isHidden); // false -> true
  h.controller.toggleItemHidden(file);
  QVERIFY(!h.db.saves.last().isHidden); // reloads the saved row, true -> false
  QCOMPARE(h.db.saves.size(), 2);
}

void TestItemMetadataActionController::toggleContinueLaterFlips() {
  Harness h;
  h.controller.toggleItemContinueLater(QStringLiteral("/media/game.rom"));
  QVERIFY(h.db.saves.last().continueLater);
  QCOMPARE(h.db.saves.last().source, QStringLiteral("user"));
}

void TestItemMetadataActionController::setManualPathPersistsAndStampsUser() {
  Harness h;
  h.controller.setItemManualPath(QStringLiteral("/media/game.rom"),
                                 QStringLiteral("/docs/manual.pdf"));
  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().manualPath, QStringLiteral("/docs/manual.pdf"));
  QCOMPARE(h.db.saves.last().source, QStringLiteral("user"));
}

void TestItemMetadataActionController::launcherOverrideClampsAboveRange() {
  Harness h({}, /*launcherCount=*/2);
  const int maxIndex = h.collections[0].launcher.launcherCount() - 1;
  QVERIFY(maxIndex >= 1); // sanity: two launchers configured

  h.controller.setItemLauncherOverride(QStringLiteral("/media/game.rom"), maxIndex + 9);

  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().launcherIndex, maxIndex); // clamped, not pinned past the end
}

void TestItemMetadataActionController::launcherOverrideNegativeClears() {
  Harness h;
  h.controller.setItemLauncherOverride(QStringLiteral("/media/game.rom"), -3);
  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().launcherIndex, -1); // negative => clear the override
}

void TestItemMetadataActionController::resolvesOwningCollectionUuidWhenFileResolves() {
  Harness h;
  // A second collection owns the file; getCollectionIndexForFile points at it,
  // so the metadata row must be keyed by the OWNING collection's uuid (not the
  // displayed/current one) — the showAllSubcollectionItems correctness path.
  CollectionConfig other;
  other.name = QStringLiteral("Other");
  other.mediaDirectory = QDir::tempPath() + QStringLiteral("/kart_t01_other");
  h.collections.append(other);
  const QString file = QStringLiteral("/other/game.rom");
  h.db.forcedIndex[file] = 1;

  h.controller.toggleItemPinned(file);

  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().collectionUuid, h.uuidFor(1));
  QVERIFY(h.db.saves.last().collectionUuid != h.uuidFor(0));
}

void TestItemMetadataActionController::fallsBackToCurrentCollectionWhenFileUnknown() {
  Harness h;
  // getCollectionIndexForFile returns -1 (unknown file) -> fall back to the
  // current collection index.
  h.controller.toggleItemPinned(QStringLiteral("/unknown/file.rom"));
  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().collectionUuid, h.currentUuid());
}

void TestItemMetadataActionController::editMetadataAppliesDialogPayloadAndStampsUser() {
  EditMetadataPayload returned;
  returned.notes = QStringLiteral("hand-written notes");
  returned.tags = {QStringLiteral("rpg"), QStringLiteral("favourite")};
  returned.rating = 4;
  returned.sourceUrl = QStringLiteral("https://example.com/game");

  QString seenTitle;
  Harness h(
      [&](const QString &title, const EditMetadataPayload &) -> std::optional<EditMetadataPayload> {
        seenTitle = title;
        return returned;
      });

  h.controller.editItemMetadata(QStringLiteral("/media/game.rom"), QStringLiteral("Great Game"));

  QCOMPARE(seenTitle, QStringLiteral("Great Game"));
  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(saved.notes, QStringLiteral("hand-written notes"));
  QCOMPARE(ItemMetadataStore::parseTags(saved.tags),
           QStringList({QStringLiteral("rpg"), QStringLiteral("favourite")}));
  QCOMPARE(saved.rating, 4);
  QCOMPARE(saved.sourceUrl, QStringLiteral("https://example.com/game"));
  QCOMPARE(saved.source, QStringLiteral("user"));
  QCOMPARE(h.pane.refreshCount, 1);
}

void TestItemMetadataActionController::editMetadataCancelledLeavesNoSaveAndNoRefresh() {
  Harness h([](const QString &, const EditMetadataPayload &) -> std::optional<EditMetadataPayload> {
    return std::nullopt; // user dismissed the dialog
  });
  h.controller.editItemMetadata(QStringLiteral("/media/game.rom"), QStringLiteral("Game"));
  QCOMPARE(h.db.saves.size(), 0);
  QCOMPARE(h.pane.refreshCount, 0);
}

// The scraper keeps running behind the modal edit dialog and writes the same
// row through its own connection (Kartend-8h5xi). In the slots below the dialog
// closure plays both parts: it changes the stored row as the scraper would, then
// returns the initial payload with only the user's edits applied.

void TestItemMetadataActionController::editMetadataKeepsFieldsScrapedWhileDialogOpen() {
  const QString file = QStringLiteral("/media/game.rom");
  Harness h;
  h.setDialog([&](const QString &,
                  const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    auto &row = h.storedRow(file);
    row.title = QStringLiteral("Scraped title");
    row.description = QStringLiteral("Scraped description");
    row.mediaAbsent = {QStringLiteral("video")};
    row.source = QStringLiteral("screenscraper");
    EditMetadataPayload edited = initial;
    edited.notes = QStringLiteral("my notes");
    return edited;
  });
  auto &before = h.storedRow(file);
  before.title = QStringLiteral("Old title");
  before.notes = QStringLiteral("old notes");
  before.rating = 7;
  before.isPinned = true;

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(saved.title, QStringLiteral("Scraped title"));
  QCOMPARE(saved.description, QStringLiteral("Scraped description"));
  QCOMPARE(saved.mediaAbsent, QStringList({QStringLiteral("video")}));
  QCOMPARE(saved.notes, QStringLiteral("my notes"));
  QCOMPARE(saved.rating, 7);
  QVERIFY(saved.isPinned);
  QCOMPARE(saved.source, QStringLiteral("user"));
  QCOMPARE(saved.collectionUuid, h.currentUuid());
  QCOMPARE(saved.path, file);
  QCOMPARE(h.pane.refreshCount, 1);
  // The scraper bypasses the metadata cache, so the entry has to be dropped
  // before the reload or the real manager would answer with the old row.
  QCOMPARE(h.db.cacheCalls, QStringList({FakeMetadataDb::loadCall(h.currentUuid(), file),
                                         FakeMetadataDb::invalidateCall(h.currentUuid(), file),
                                         FakeMetadataDb::loadCall(h.currentUuid(), file)}));
}

void TestItemMetadataActionController::
    editMetadataKeepsUntouchedTagsAndCustomFieldsScrapedWhileDialogOpen() {
  const QString file = QStringLiteral("/media/game.rom");
  const QString scrapedTags = QStringLiteral(R"(["co-op","arcade"])");
  const QString scrapedFields = QStringLiteral(R"({"Region":"EU"})");
  Harness h;
  h.setDialog([&](const QString &,
                  const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    // First scrape of this item: there was no row when the dialog opened.
    auto &row = h.storedRow(file);
    row.tags = scrapedTags;
    row.customFields = scrapedFields;
    EditMetadataPayload edited = initial;
    edited.rating = 8;
    return edited;
  });

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(saved.tags, scrapedTags);
  QCOMPARE(saved.customFields, scrapedFields);
  QCOMPARE(saved.rating, 8);
  QCOMPARE(saved.source, QStringLiteral("user"));
}

void TestItemMetadataActionController::editMetadataUserTagsWinOverTagsStoredWhileDialogOpen() {
  const QString file = QStringLiteral("/media/game.rom");
  Harness h;
  h.setDialog([&](const QString &,
                  const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    auto &row = h.storedRow(file);
    row.title = QStringLiteral("Scraped title");
    row.tags = QStringLiteral(R"(["scraped"])");
    EditMetadataPayload edited = initial;
    edited.tags.append(QStringLiteral("mine"));
    return edited;
  });
  h.storedRow(file).tags = QStringLiteral(R"(["old"])");

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(ItemMetadataStore::parseTags(saved.tags),
           QStringList({QStringLiteral("old"), QStringLiteral("mine")}));
  QCOMPARE(saved.title, QStringLiteral("Scraped title"));
}

void TestItemMetadataActionController::editMetadataSavesToOriginalPathWhenCallerStringChanges() {
  // From the details pane, filePath is a reference to the pane's current-item
  // path, which follows the selection while the dialog is open.
  const QString original = QStringLiteral("/media/game.rom");
  const QString other = QStringLiteral("/media/other.rom");
  QString callerPath = original;
  Harness h([&](const QString &,
                const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    callerPath = other;
    EditMetadataPayload edited = initial;
    edited.notes = QStringLiteral("my notes");
    return edited;
  });
  h.storedRow(original).title = QStringLiteral("Original title");
  h.storedRow(other).title = QStringLiteral("Other title");

  h.controller.editItemMetadata(callerPath, QStringLiteral("Game"));

  QCOMPARE(callerPath, other); // sanity: the caller's string really changed
  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(saved.collectionUuid, h.currentUuid());
  QCOMPARE(saved.path, original);
  QCOMPARE(saved.title, QStringLiteral("Original title"));
  QCOMPARE(saved.notes, QStringLiteral("my notes"));
  QVERIFY(h.storedRow(other).notes.isEmpty());
  QCOMPARE(h.db.cacheCalls, QStringList({FakeMetadataDb::loadCall(h.currentUuid(), original),
                                         FakeMetadataDb::invalidateCall(h.currentUuid(), original),
                                         FakeMetadataDb::loadCall(h.currentUuid(), original)}));
}

void TestItemMetadataActionController::editMetadataCancelledAfterRowChangedSavesNothing() {
  const QString file = QStringLiteral("/media/game.rom");
  Harness h;
  h.setDialog(
      [&](const QString &, const EditMetadataPayload &) -> std::optional<EditMetadataPayload> {
        h.storedRow(file).title = QStringLiteral("Scraped title");
        return std::nullopt;
      });
  h.storedRow(file).title = QStringLiteral("Old title");

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 0);
  QCOMPARE(h.pane.refreshCount, 0);
  QCOMPARE(h.storedRow(file).title, QStringLiteral("Scraped title"));
}

void TestItemMetadataActionController::
    editMetadataClearedFieldsWinOverValuesStoredWhileDialogOpen() {
  const QString file = QStringLiteral("/media/game.rom");
  const auto fill = [](ItemMetadataStore::ItemMetadata &row, const QString &text, int rating) {
    row.notes = text;
    row.tags = ItemMetadataStore::serializeTags({text});
    row.rating = rating;
    row.sourceUrl = QStringLiteral("https://example.com/") + text;
    row.customFields = ItemMetadataStore::serializeCustomFields({{QStringLiteral("Key"), text}});
  };
  Harness h;
  h.setDialog(
      [&](const QString &, const EditMetadataPayload &) -> std::optional<EditMetadataPayload> {
        fill(h.storedRow(file), QStringLiteral("new"), 9);
        return EditMetadataPayload{}; // the user emptied every field
      });
  fill(h.storedRow(file), QStringLiteral("old"), 3);

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(saved.notes, QString());
  QCOMPARE(saved.tags, QString());
  QCOMPARE(saved.rating, -1);
  QCOMPARE(saved.sourceUrl, QString());
  QCOMPARE(saved.customFields, QString());
}

void TestItemMetadataActionController::editMetadataBlankCustomFieldRowIsNotAnEdit() {
  // "Add row" left blank comes back as an empty pair. It is never stored, so it
  // must not make the old custom fields replace the scraped ones.
  const QString file = QStringLiteral("/media/game.rom");
  const QString scrapedFields = QStringLiteral(R"({"Region":"EU"})");
  Harness h;
  h.setDialog([&](const QString &,
                  const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    h.storedRow(file).customFields = scrapedFields;
    EditMetadataPayload edited = initial;
    edited.customFields.append({QString(), QString()});
    return edited;
  });
  h.storedRow(file).customFields = QStringLiteral(R"({"Region":"US"})");

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().customFields, scrapedFields);
  QCOMPARE(h.db.saves.last().source, QStringLiteral("user"));
}

void TestItemMetadataActionController::editMetadataFailedReloadKeepsRowLoadedBeforeDialog() {
  // DatabaseManager::loadItemMetadata answers a failed read with an empty row,
  // the same as a missing one. Saving the edits on top of that would wipe the
  // item, so the row loaded before the dialog is used instead.
  const QString file = QStringLiteral("/media/game.rom");
  Harness h;
  h.setDialog([&](const QString &,
                  const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    h.db.rows.clear();
    EditMetadataPayload edited = initial;
    edited.notes = QStringLiteral("my notes");
    return edited;
  });
  auto &before = h.storedRow(file);
  before.title = QStringLiteral("Old title");
  before.tags = QStringLiteral(R"(["old"])");
  before.isHidden = true;

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(saved.title, QStringLiteral("Old title"));
  QCOMPARE(saved.tags, QStringLiteral(R"(["old"])"));
  QVERIFY(saved.isHidden);
  QCOMPARE(saved.notes, QStringLiteral("my notes"));
  QCOMPARE(saved.path, file);
}

void TestItemMetadataActionController::saveFailureSkipsSidebarRefresh() {
  Harness h;
  h.db.saveResult = false;
  h.controller.toggleItemPinned(QStringLiteral("/media/game.rom"));
  QCOMPARE(h.db.saves.size(), 1);   // a save was attempted
  QCOMPARE(h.pane.refreshCount, 0); // but the failed save must not refresh the sidebar
}

void TestItemMetadataActionController::noOpWhenResolvedCollectionIndexInvalid() {
  Harness h;
  h.currentIndex = 5; // out of range; unknown file -> fallback to 5 -> invalid -> empty uuid
  h.controller.toggleItemPinned(QStringLiteral("/media/game.rom"));
  QCOMPARE(h.db.saves.size(), 0); // resolveOwningUuid bails, no write
  QCOMPARE(h.pane.refreshCount, 0);
}

void TestItemMetadataActionController::editMetadataSeedsDialogFromStoredRow() {
  const QString file = QStringLiteral("/media/game.rom");
  int dialogRuns = 0;
  EditMetadataPayload seen;
  Harness h([&](const QString &,
                const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    ++dialogRuns;
    seen = initial;
    return std::nullopt;
  });
  fillEveryField(h.storedRow(file));

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  const QStringList storedTags{QStringLiteral("co-op"), QStringLiteral("arcade")};
  const ItemMetadataStore::CustomFieldList storedFields{
      {QStringLiteral("Edition"), QStringLiteral("Deluxe")},
      {QStringLiteral("Region"), QStringLiteral("EU")}};
  QCOMPARE(dialogRuns, 1);
  QCOMPARE(seen.notes, QStringLiteral("Stored notes"));
  QCOMPARE(seen.tags, storedTags);
  QCOMPARE(seen.rating, 7);
  QCOMPARE(seen.sourceUrl, QStringLiteral("https://example.com/stored"));
  QCOMPARE(seen.customFields, storedFields);
}

void TestItemMetadataActionController::editMetadataSavesEveryEditAndKeepsOtherStoredFields() {
  const QString file = QStringLiteral("/media/game.rom");
  EditMetadataPayload edited;
  edited.notes = QStringLiteral("My notes");
  edited.tags = {QStringLiteral("puzzle"), QStringLiteral("co-op")};
  edited.rating = 3;
  edited.sourceUrl = QStringLiteral("https://example.com/edited");
  // Against the stored row: "Edition" removed, "Region" changed, "Shelf" added.
  edited.customFields = {{QStringLiteral("Region"), QStringLiteral("JP")},
                         {QStringLiteral("Shelf"), QStringLiteral("B4")}};
  Harness h(
      [&](const QString &, const EditMetadataPayload &) -> std::optional<EditMetadataPayload> {
        return edited;
      });
  fillEveryField(h.storedRow(file));
  const ItemMetadataStore::ItemMetadata before = h.storedRow(file);

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1);
  const auto &saved = h.db.saves.last();
  QCOMPARE(saved.notes, edited.notes);
  QCOMPARE(ItemMetadataStore::parseTags(saved.tags), edited.tags);
  QCOMPARE(saved.rating, edited.rating);
  QCOMPARE(saved.sourceUrl, edited.sourceUrl);
  QCOMPARE(ItemMetadataStore::parseCustomFields(saved.customFields), edited.customFields);
  QCOMPARE(saved.source, QStringLiteral("user"));

  QCOMPARE(saved.title, before.title);
  QCOMPARE(saved.description, before.description);
  QCOMPARE(saved.manualPath, before.manualPath);
  QCOMPARE(saved.launcherIndex, before.launcherIndex);
  QCOMPARE(saved.isPinned, before.isPinned);
  QCOMPARE(saved.mediaAbsent, before.mediaAbsent);
  // The fields not named above: the whole row, less what was checked as edited.
  ItemMetadataStore::ItemMetadata expected = before;
  expected.notes = saved.notes;
  expected.tags = saved.tags;
  expected.rating = saved.rating;
  expected.sourceUrl = saved.sourceUrl;
  expected.customFields = saved.customFields;
  expected.source = saved.source;
  QCOMPARE(saved, expected);
}

void TestItemMetadataActionController::togglePinnedKeepsOtherStoredFields() {
  Harness h;
  const QString file = QStringLiteral("/media/game.rom");
  fillEveryField(h.storedRow(file));
  ItemMetadataStore::ItemMetadata expected = h.storedRow(file);
  QVERIFY(expected.isPinned); // sanity: the toggle has to clear a stored pin
  expected.isPinned = false;
  expected.source = QStringLiteral("user");

  h.controller.toggleItemPinned(file);

  QCOMPARE(h.db.saves.size(), 1);
  QVERIFY(!h.db.saves.last().isPinned);
  QCOMPARE(h.db.saves.last(), expected); // operator== covers every field
}

void TestItemMetadataActionController::editMetadataSaveFailureSkipsSidebarRefresh() {
  // editItemMetadata has its own save, apart from the one the toggles share.
  Harness h([](const QString &,
               const EditMetadataPayload &initial) -> std::optional<EditMetadataPayload> {
    EditMetadataPayload edited = initial;
    edited.notes = QStringLiteral("my notes");
    return edited;
  });
  h.db.saveResult = false;

  h.controller.editItemMetadata(QStringLiteral("/media/game.rom"), QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 1); // attempted once, not retried
  QCOMPARE(h.db.saves.last().notes, QStringLiteral("my notes"));
  QCOMPARE(h.pane.refreshCount, 0);
}

void TestItemMetadataActionController::editMetadataWithoutDialogRunnerDoesNothing() {
  Harness h; // headless: no dialog runner was supplied
  const QString file = QStringLiteral("/media/game.rom");
  fillEveryField(h.storedRow(file));

  h.controller.editItemMetadata(file, QStringLiteral("Game"));

  QCOMPARE(h.db.saves.size(), 0);
  QCOMPARE(h.pane.refreshCount, 0);
}

// The launcher index counts into the owning collection's launchers, which in
// showAllSubcollectionItems mode need not be the displayed collection's.

void TestItemMetadataActionController::launcherOverrideAllowsOwningCollectionsLaunchers() {
  Harness h({}, /*launcherCount=*/1);
  const QString file = QStringLiteral("/owner/game.rom");
  const int owner = h.addOwningCollection(file, /*launcherCount=*/3);

  h.controller.setItemLauncherOverride(file, 2);

  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().launcherIndex, 2);
  QCOMPARE(h.db.saves.last().collectionUuid, h.uuidFor(owner));
  QVERIFY(h.uuidFor(owner) != h.currentUuid());
}

void TestItemMetadataActionController::launcherOverrideClampsToOwningCollectionsLaunchers() {
  Harness h({}, /*launcherCount=*/3);
  const QString file = QStringLiteral("/owner/game.rom");
  const int owner = h.addOwningCollection(file, /*launcherCount=*/1);

  h.controller.setItemLauncherOverride(file, 2);

  QCOMPARE(h.db.saves.size(), 1);
  QCOMPARE(h.db.saves.last().launcherIndex, 0);
  QCOMPARE(h.db.saves.last().collectionUuid, h.uuidFor(owner));
  QVERIFY(h.uuidFor(owner) != h.currentUuid());
}

QTEST_GUILESS_MAIN(TestItemMetadataActionController)
#include "test_itemmetadataactioncontroller.moc"
