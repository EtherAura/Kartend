// SettingsDialogController post-dialog reconciliation: the dialog's
// persistent Save button, tree drag-drop reparent and recursive import
// persist collections mid-session through the collectionSaved callback. A
// later Cancel/Esc used to early-return before the reconciliation block, so
// a SAVED rename left its database rows stranded under the old uuid
// (uuid = hash(name, mediaDirectory)) and orphan rows unpurged. The
// controller must run uuid migration + orphan purge whenever the session
// persisted anything — accepted or not — and still skip everything when a
// cancelled session saved nothing. Driven through the createSettingsDialog
// factory seam with a fake ISettingsDialog; no widgets are shown.

#include "applicationcontext.h"
#include "collection/collectionconfig.h"
#include "collection/collectioncontext.h"
#include "collection/generalsettings.h"
#include "collection/typehelpers.h"
#include "databasemanager.h"
#include "isettingsdialog.h"
#include "pathutils.h"
#include "scrollmanager.h"
#include "sessionmanager.h"
#include "settingsdialogcontroller.h"

#include "../../integration/mocks/mockdatabasemanager.h"
#include "../../integration/mocks/mocksettingsmanager.h"
#include "../../support/testsandbox.h"

#include <functional>
#include <memory>
#include <QDebug>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPair>
#include <QScrollArea>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QVariant>
#include <QWidget>

namespace {

/// Records the DB-consistency calls the reconciliation block must issue.
class RecordingDatabaseManager : public KartendTest::MockDatabaseManager {
public:
  using KartendTest::MockDatabaseManager::MockDatabaseManager;

  QList<QPair<QString, QString>> migrations;
  int purgeCount = 0;
  QList<CollectionConfig> lastPurgeList;

  void migrateCollectionUuid(const QString &oldUuid, const QString &newUuid) override {
    migrations.append({oldUuid, newUuid});
  }
  void purgeOrphanCollectionData(const QList<CollectionConfig> &liveCollections) override {
    ++purgeCount;
    lastPurgeList = liveCollections;
  }
};

/// Scripted stand-in for the modal dialog: exec() optionally fires the
/// controller's onCollectionSaved callback (a mid-session save) and returns
/// the scripted dialog code.
class FakeSettingsDialog : public ISettingsDialog {
public:
  QList<CollectionConfig> collections;
  std::function<void()> onExec;
  int execResult = QDialog::Rejected;

  int exec() override {
    if (onExec) {
      onExec();
    }
    return execResult;
  }
  [[nodiscard]] const QList<CollectionConfig> &getCollections() const override {
    return collections;
  }
  void setInitialPage(SettingsPage) override {}
};

struct Harness {
  QList<CollectionConfig> collections;
  int currentIndex = 0;
  RecordingDatabaseManager db;
  KartendTest::MockSettingsManager sm;
  ApplicationContext ctx;
  SettingsDialogController controller{&ctx};

  Harness() {
    ctx.managers.settingsManager = &sm;
    CollectionConfig c;
    c.name = QStringLiteral("Old");
    c.mediaDirectory = QStringLiteral("/tmp/kartend-test-media");
    collections = {c};
  }

  /// Context wired for a headless run: no widgets, no managers beyond the
  /// database double the reconciliation block needs.
  SettingsDialogContext makeContext(bool saveDuringExec, int execResult) {
    SettingsDialogContext context;
    context.collections = &collections;
    context.currentCollectionIndex = &currentIndex;
    context.databaseManager = &db;
    context.createSettingsDialog =
        [saveDuringExec,
         execResult](QWidget *, const QList<CollectionConfig> &initialCollections, int,
                     std::function<void(const QList<CollectionConfig> &)> onCollectionSaved,
                     std::function<void(int)>) -> std::unique_ptr<ISettingsDialog> {
      auto dlg = std::make_unique<FakeSettingsDialog>();
      QList<CollectionConfig> renamed = initialCollections;
      renamed[0].name = QStringLiteral("New");
      dlg->collections = renamed;
      dlg->execResult = execResult;
      if (saveDuringExec) {
        dlg->onExec = [onCollectionSaved, renamed]() { onCollectionSaved(renamed); };
      }
      return dlg;
    };
    return context;
  }

  /// Like makeContext, but the accepted dialog returns the initial list
  /// transformed by @p mutate — for driving the uuid-migration pairing with
  /// arbitrary edit sessions (multi-rename, shared directories, rename+move).
  SettingsDialogContext makeMutatedContext(std::function<void(QList<CollectionConfig> &)> mutate) {
    SettingsDialogContext context;
    context.collections = &collections;
    context.currentCollectionIndex = &currentIndex;
    context.databaseManager = &db;
    context.createSettingsDialog =
        [mutate = std::move(mutate)](QWidget *, const QList<CollectionConfig> &initialCollections,
                                     int, std::function<void(const QList<CollectionConfig> &)>,
                                     std::function<void(int)>) -> std::unique_ptr<ISettingsDialog> {
      auto dlg = std::make_unique<FakeSettingsDialog>();
      QList<CollectionConfig> edited = initialCollections;
      mutate(edited);
      dlg->collections = edited;
      dlg->execResult = QDialog::Accepted;
      return dlg;
    };
    return context;
  }
};

CollectionConfig makeCollection(const QString &name, const QString &mediaDir) {
  CollectionConfig c;
  c.name = name;
  c.mediaDirectory = mediaDir;
  return c;
}

/// Settings double that mirrors the real SettingsManager::saveCollections
/// hot-reload contract: every save diffs each collection's GridLayoutPreferences
/// against the previous save and emits gridLayoutChanged for the ones that
/// moved. That emission is what reaches ScrollManager::onGridLayoutChanged
/// when the dialog's persistent Save button fires mid-session.
class GridDiffingSettingsManager : public KartendTest::MockSettingsManager {
public:
  using KartendTest::MockSettingsManager::MockSettingsManager;

  QList<CollectionConfig> lastSaved;

  ErrorUtils::Result<void> saveCollections(const QList<CollectionConfig> &collections) override {
    for (int i = 0; i < collections.size(); ++i) {
      if (i >= lastSaved.size() || lastSaved[i].gridLayout != collections[i].gridLayout) {
        emit gridLayoutChanged(i, collections[i].gridLayout);
      }
    }
    lastSaved = collections;
    return KartendTest::MockSettingsManager::saveCollections(collections);
  }
};

/// Real ScrollManager over a headless grid container + scroll area, viewing
/// one Expand-mode collection (primary width 4). No database manager: the
/// Settings apply path under test never touches it.
struct GridHarness {
  QList<CollectionConfig> collections;
  int currentIndex = 0;
  GeneralSettings general;
  GridDiffingSettingsManager sm;
  QScrollArea scrollArea;
  QWidget *gridContainer = new QWidget;
  ApplicationContext ctx;
  ScrollManager scroll;
  SettingsDialogController controller{&ctx};

  explicit GridHarness(int hiddenWidth, bool paneHidden,
                       const std::function<void(CollectionConfig &)> &configure = {}) {
    CollectionConfig c = makeCollection(QStringLiteral("Grid"), QString());
    c.gridLayout.gridWidth = 4;
    c.gridLayout.gridWidthSidebarHidden = hiddenWidth;
    c.sidebar.sidebarMode = DetailsPaneMode::Expand;
    c.sidebar.sidebarVisible = !paneHidden;
    if (configure) {
      configure(c);
    }
    collections = {c};
    sm.lastSaved = collections;

    // Keep the full six-column and five-row alternatives visible. This
    // fixture checks saved preferences independently of compact reflow.
    scrollArea.resize(1600, 1400);
    scrollArea.setWidget(gridContainer);
    ctx.collection.collections = &collections;
    ctx.collection.currentCollectionIndex = &currentIndex;
    ctx.collection.generalSettings = &general;
    ctx.ui.itemScrollArea = &scrollArea;
    ctx.ui.gridContainer = gridContainer;
    ctx.managers.settingsManager = &sm;
    ctx.managers.seedScrollRoles(&scroll);
    scroll.setupReferences(ScrollManagerSetup{.ctx = &ctx});
    // The production wiring (MainWindow::connectManagers) for the same edge.
    QObject::connect(&sm, &ISettingsManager::gridLayoutChanged, &scroll,
                     &ScrollManager::onGridLayoutChanged);

    CollectionContext view;
    view.currentIndex = 0;
    view.config = c;
    // MainWindow::updateScrollManagerSidebarShrinking: Expand mode + hidden
    // pane (left/right dock, grid view) => the hidden override is live.
    scroll.setSidebarShrinkingActive(paneHidden);
    scroll.setupVirtualScrolling(40, view);
  }

  /// Accepted dialog whose session presses Save once after @p edit, then OK.
  /// @p atSave runs right after the mid-session Save returned, before OK.
  SettingsDialogContext makeContext(std::function<void(CollectionConfig &)> edit,
                                    std::function<void()> atSave) {
    SettingsDialogContext context;
    context.collections = &collections;
    context.currentCollectionIndex = &currentIndex;
    context.scrollManager = &scroll;
    context.createSettingsDialog =
        [edit = std::move(edit), atSave = std::move(atSave)](
            QWidget *, const QList<CollectionConfig> &initialCollections, int,
            std::function<void(const QList<CollectionConfig> &)> onCollectionSaved,
            std::function<void(int)>) -> std::unique_ptr<ISettingsDialog> {
      auto dlg = std::make_unique<FakeSettingsDialog>();
      QList<CollectionConfig> edited = initialCollections;
      edit(edited[0]);
      dlg->collections = edited;
      dlg->execResult = QDialog::Accepted;
      dlg->onExec = [onCollectionSaved, edited, atSave]() {
        onCollectionSaved(edited);
        atSave();
      };
      return dlg;
    };
    return context;
  }

  [[nodiscard]] int appliedColumns() const { return scroll.getMetrics().itemsPerRow; }
};

using Migrations = QList<QPair<QString, QString>>;

QString uuidOf(const QString &name, const QString &mediaDir) {
  return CollectionUtils::computeCollectionUuid(name, mediaDir);
}

/// A clean absolute path on every platform. Nothing is created there.
QString cleanAbsoluteBase() {
  return QDir(QDir::tempPath()).absolutePath() + QStringLiteral("/kartend-test-base");
}

void renameFirstToNew(QList<CollectionConfig> &list) {
  list[0].name = QStringLiteral("New");
}

/// Second connection to the manager's media.db, to seed and read rows.
QSqlDatabase openInspector(const QString &dbPath) {
  const QString conn = QStringLiteral("test_settingsdialogcontroller_inspect");
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase::removeDatabase(conn);
  }
  QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
  db.setDatabaseName(dbPath);
  if (db.open()) {
    // Reads overlap the worker's commits; wait instead of failing at once.
    QSqlQuery pragma(db);
    pragma.exec(QStringLiteral("PRAGMA busy_timeout = 5000"));
  }
  return db;
}

bool runSql(QSqlDatabase &db, const QString &sql) {
  QSqlQuery q(db);
  if (!q.exec(sql)) {
    qWarning() << "runSql failed:" << q.lastError().text() << "sql:" << sql.left(120);
    return false;
  }
  return true;
}

/// First column of the first row, or -1 when there is none.
QVariant scalar(QSqlDatabase &db, const QString &sql) {
  QSqlQuery q(db);
  return (q.exec(sql) && q.next()) ? q.value(0) : QVariant(-1);
}

/// The sandbox database survives a re-run: drop its rows and the purge's
/// "nothing changed since the last purge" stamp.
bool clearTables(QSqlDatabase &db) {
  for (const char *table : {"playlist_items", "playlists", "launch_history", "item_artwork",
                            "item_metadata", "items", "collections"}) {
    if (!runSql(db, QStringLiteral("DELETE FROM %1").arg(QLatin1String(table)))) {
      return false;
    }
  }
  return runSql(db, "DELETE FROM meta WHERE key='orphan_purge_uuid_set_hash'");
}

/// One collection holding @p path with a play count, metadata and history.
bool seedItem(QSqlDatabase &db, int id, const QString &uuid, int playCount, const QString &title,
              const QString &path = QStringLiteral("/m/a.bin")) {
  return runSql(db, QStringLiteral("INSERT INTO collections (id, name, last_scanned, uuid) "
                                   "VALUES (%1, 'C', 'x', '%2')")
                        .arg(id)
                        .arg(uuid)) &&
         runSql(db, QStringLiteral("INSERT INTO items (collection_id, path, name, last_modified, "
                                   "play_count, collection_uuid) VALUES "
                                   "(%1, '%2', 'a', 'x', %3, '%4')")
                        .arg(QString::number(id), path, QString::number(playCount), uuid)) &&
         runSql(db, QStringLiteral("INSERT INTO item_metadata (collection_uuid, path, title) "
                                   "VALUES ('%1', '%2', '%3')")
                        .arg(uuid, path, title)) &&
         runSql(db, QStringLiteral("INSERT INTO launch_history (collection_uuid, path, name, "
                                   "launched_at) VALUES ('%1', '%2', 'a', 'x')")
                        .arg(uuid, path));
}

/// An artwork link and a playlist entry for the item seedItem() stored.
bool seedArtworkAndPlaylistEntry(QSqlDatabase &db, const QString &uuid) {
  return runSql(db, QStringLiteral("INSERT INTO item_artwork (collection_uuid, path, "
                                   "artwork_type, updated_at) VALUES ('%1', '/m/a.bin', "
                                   "'cover', 'x')")
                        .arg(uuid)) &&
         runSql(db, "INSERT INTO playlists (id, name) VALUES ('p1', 'PL')") &&
         runSql(db, QStringLiteral("INSERT INTO playlist_items (playlist_id, position, "
                                   "source_collection_uuid, source_path, added_at) VALUES "
                                   "('p1', 0, '%1', '/m/a.bin', 'x')")
                        .arg(uuid));
}

/// What the two seed functions stored, as found under @p uuid: the play count
/// and title (-1 when gone), then the row count of every table.
QStringList seededRowsUnder(QSqlDatabase &db, const QString &uuid) {
  const auto value = [&db, &uuid](const char *what, const char *table, const char *column) {
    return scalar(db,
                  QStringLiteral("SELECT %1 FROM %2 WHERE %3='%4'")
                      .arg(QLatin1String(what), QLatin1String(table), QLatin1String(column), uuid))
        .toString();
  };
  return {QStringLiteral("plays ") + value("play_count", "items", "collection_uuid"),
          QStringLiteral("title ") + value("title", "item_metadata", "collection_uuid"),
          QStringLiteral("items ") + value("COUNT(*)", "items", "collection_uuid"),
          QStringLiteral("metadata ") + value("COUNT(*)", "item_metadata", "collection_uuid"),
          QStringLiteral("history ") + value("COUNT(*)", "launch_history", "collection_uuid"),
          QStringLiteral("artwork ") + value("COUNT(*)", "item_artwork", "collection_uuid"),
          QStringLiteral("playlist ") +
              value("COUNT(*)", "playlist_items", "source_collection_uuid")};
}

} // namespace

class TestSettingsDialogController : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void cancelAfterMidSessionSaveStillMigratesAndPurges();
  void cancelWithoutAnySaveSkipsReconciliation();
  void acceptedSessionStillMigratesAndPurges();
  void renameWithSharedDirectorySiblingMigratesOnlyThatRow();
  void multiRenameMigratesEachRow();
  void renamePlusDirectoryChangeStillMigrates();
  void cornerRadiusSaveKeepsHiddenPaneWidth();
  void cornerRadiusSaveWithPaneOpenKeepsPrimaryWidth();
  void cornerRadiusSaveWithoutHiddenOverrideKeepsPrimaryWidth();
  void gridWidthEditWithPaneHiddenKeepsHiddenPaneWidth();
  void horizontalSaveWithPaneHiddenKeepsBaseRowCount();
  void renameWithTildePathMigratesExpandedUuid();
  void renameWithUncleanPathMigratesScannedUuid_data();
  void renameWithUncleanPathMigratesScannedUuid();
  void renameWithCollectionPlaceholderMigratesExpandedUuid();
  void moveFromMissingTildeDirectoryMigrates();
  void cleanAbsolutePathRecordsOneMigration();
  void cleanPathToTildeWithRenameMigratesToExpandedUuid();
  void cleanPathToMissingFolderMigratesToTypedUuidOnce_data();
  void cleanPathToMissingFolderMigratesToTypedUuidOnce();
  void spellingChangeAloneLeavesStoredRowsInPlace();
  void relativePathMigratesTypedFormOnly();
  void removalLeavesSiblingsWithSharedTypedPathAlone_data();
  void removalLeavesSiblingsWithSharedTypedPathAlone();
  void renameKeepsRowsInRealDatabase();
  void trailingSlashAndBackKeepsRowsInRealDatabase_data();
  void trailingSlashAndBackKeepsRowsInRealDatabase();
  void missingFolderScannedLaterGivesRowsBackInRealDatabase();
  void storedRowsWinOverTypedRowsInRealDatabase();
};

void TestSettingsDialogController::initTestCase() {
  // The real-database slots open media.db under AppDataLocation.
  KartendTest::initSandboxedTestCase(QStringLiteral("kartend-test-settingsdialogcontroller"));
}

void TestSettingsDialogController::horizontalSaveWithPaneHiddenKeepsBaseRowCount() {
  // Kartend-utd3p is a Grid Width fix only. Horizontal view with Horizontal
  // Height 3 / Horizontal Height (pane hidden) 5 and the pane hidden: a Corner
  // Radius-only Save keeps the row count the untouched base gives, i.e. the
  // primary height pushed through updateHorizontalGridHeight. The width
  // override is left unset so the width fix cannot take part here.
  const auto horizontal = [](CollectionConfig &c) {
    c.viewType = ViewType::Horizontal;
    c.gridLayout.horizontalGridHeight = 3;
    c.gridLayout.horizontalGridHeightSidebarHidden = 5;
  };
  GridHarness h(0, /*paneHidden=*/true, horizontal);
  QCOMPARE(h.appliedColumns(), 5);
  int rowsAtSave = -1;
  h.controller.openSettingsDialog(
      h.makeContext([](CollectionConfig &c) { c.gridLayout.cornerRadius += 4; },
                    [&h, &rowsAtSave]() { rowsAtSave = h.appliedColumns(); }));

  // Expectation from the normal Horizontal path with the base call: a twin
  // harness that receives the same cluster through onGridLayoutChanged.
  GridHarness twin(0, /*paneHidden=*/true, horizontal);
  GridLayoutPreferences saved = twin.collections[0].gridLayout;
  saved.cornerRadius += 4;
  twin.scroll.onGridLayoutChanged(0, saved);
  QCOMPARE(rowsAtSave, twin.appliedColumns());
  QCOMPARE(rowsAtSave, 3);
  // Both stored heights are untouched by the Save.
  QCOMPARE(h.collections[0].gridLayout.horizontalGridHeight, 3);
  QCOMPARE(h.collections[0].gridLayout.horizontalGridHeightSidebarHidden, 5);
  QCOMPARE(h.sm.lastSaved[0].gridLayout.horizontalGridHeight, 3);
  QCOMPARE(h.sm.lastSaved[0].gridLayout.horizontalGridHeightSidebarHidden, 5);
}

void TestSettingsDialogController::cornerRadiusSaveKeepsHiddenPaneWidth() {
  // Pane hidden in Expand mode, Grid Width 4 / Grid Width (pane hidden) 6:
  // only Corner Radius changes, Save, then OK. The grid must stay at 6 both
  // right after Save and after the post-dialog apply — never reflow to 4.
  GridHarness h(6, /*paneHidden=*/true);
  QCOMPARE(h.appliedColumns(), 6);
  int columnsAtSave = -1;
  h.controller.openSettingsDialog(
      h.makeContext([](CollectionConfig &c) { c.gridLayout.cornerRadius += 4; },
                    [&h, &columnsAtSave]() { columnsAtSave = h.appliedColumns(); }));
  QCOMPARE(columnsAtSave, 6);
  QCOMPARE(h.appliedColumns(), 6);
  QCOMPARE(h.scroll.getCurrentGridWidth(), 6);
  QVERIFY(h.scroll.sidebarShrinkingActive());
  // Neither stored width was rewritten.
  QCOMPARE(h.collections[0].gridLayout.gridWidth, 4);
  QCOMPARE(h.collections[0].gridLayout.gridWidthSidebarHidden, 6);
  QCOMPARE(h.sm.lastSaved[0].gridLayout.gridWidth, 4);
  QCOMPARE(h.sm.lastSaved[0].gridLayout.gridWidthSidebarHidden, 6);
  // Opening the pane afterwards still lands on the usual width.
  h.scroll.setSidebarShrinkingActive(false);
  QCOMPARE(h.scroll.getCurrentGridWidth(), 4);
}

void TestSettingsDialogController::cornerRadiusSaveWithPaneOpenKeepsPrimaryWidth() {
  GridHarness h(6, /*paneHidden=*/false);
  QCOMPARE(h.appliedColumns(), 4);
  int columnsAtSave = -1;
  h.controller.openSettingsDialog(
      h.makeContext([](CollectionConfig &c) { c.gridLayout.cornerRadius += 4; },
                    [&h, &columnsAtSave]() { columnsAtSave = h.appliedColumns(); }));
  QCOMPARE(columnsAtSave, 4);
  QCOMPARE(h.appliedColumns(), 4);
  QCOMPARE(h.scroll.getCurrentGridWidth(), 4);
}

void TestSettingsDialogController::cornerRadiusSaveWithoutHiddenOverrideKeepsPrimaryWidth() {
  // Hidden override unset (0 = inherit): the pane-hidden grid uses Grid Width.
  GridHarness h(0, /*paneHidden=*/true);
  QCOMPARE(h.appliedColumns(), 4);
  int columnsAtSave = -1;
  h.controller.openSettingsDialog(
      h.makeContext([](CollectionConfig &c) { c.gridLayout.cornerRadius += 4; },
                    [&h, &columnsAtSave]() { columnsAtSave = h.appliedColumns(); }));
  QCOMPARE(columnsAtSave, 4);
  QCOMPARE(h.appliedColumns(), 4);
  QCOMPARE(h.collections[0].gridLayout.gridWidthSidebarHidden, 0);
}

void TestSettingsDialogController::gridWidthEditWithPaneHiddenKeepsHiddenPaneWidth() {
  // The direct width-edit branch: Grid Width 4 -> 5 while the pane is hidden
  // with the override at 6. The live grid keeps 6; the new primary applies
  // once the pane opens.
  GridHarness h(6, /*paneHidden=*/true);
  int columnsAtSave = -1;
  h.controller.openSettingsDialog(
      h.makeContext([](CollectionConfig &c) { c.gridLayout.gridWidth = 5; },
                    [&h, &columnsAtSave]() { columnsAtSave = h.appliedColumns(); }));
  QCOMPARE(columnsAtSave, 6);
  QCOMPARE(h.appliedColumns(), 6);
  QCOMPARE(h.scroll.getCurrentGridWidth(), 6);
  QCOMPARE(h.collections[0].gridLayout.gridWidth, 5);
  QCOMPARE(h.collections[0].gridLayout.gridWidthSidebarHidden, 6);
  h.scroll.setSidebarShrinkingActive(false);
  QCOMPARE(h.scroll.getCurrentGridWidth(), 5);
}

void TestSettingsDialogController::cancelAfterMidSessionSaveStillMigratesAndPurges() {
  Harness h;
  h.controller.openSettingsDialog(h.makeContext(true, QDialog::Rejected));

  // The saved rename must be reconciled even though the dialog was cancelled:
  // old-uuid rows migrate to the new uuid, then orphans are purged against
  // the persisted list.
  QCOMPARE(h.db.migrations.size(), 1);
  QCOMPARE(h.db.migrations[0].first,
           CollectionUtils::computeCollectionUuid(QStringLiteral("Old"),
                                                  QStringLiteral("/tmp/kartend-test-media")));
  QCOMPARE(h.db.migrations[0].second,
           CollectionUtils::computeCollectionUuid(QStringLiteral("New"),
                                                  QStringLiteral("/tmp/kartend-test-media")));
  QCOMPARE(h.db.purgeCount, 1);
  QCOMPARE(h.db.lastPurgeList.size(), 1);
  QCOMPARE(h.db.lastPurgeList[0].name, QStringLiteral("New"));
  // The live list keeps the persisted state.
  QCOMPARE(h.collections[0].name, QStringLiteral("New"));
  QCOMPARE(h.currentIndex, 0);
}

void TestSettingsDialogController::cancelWithoutAnySaveSkipsReconciliation() {
  Harness h;
  h.controller.openSettingsDialog(h.makeContext(false, QDialog::Rejected));

  // Nothing was persisted during the session, so the cancel must remain a
  // pure no-op: no migration, no purge, live list untouched.
  QVERIFY(h.db.migrations.isEmpty());
  QCOMPARE(h.db.purgeCount, 0);
  QCOMPARE(h.collections[0].name, QStringLiteral("Old"));
}

void TestSettingsDialogController::acceptedSessionStillMigratesAndPurges() {
  Harness h;
  h.controller.openSettingsDialog(h.makeContext(false, QDialog::Accepted));

  // Regression guard for the accepted path: identical reconciliation.
  QCOMPARE(h.db.migrations.size(), 1);
  QCOMPARE(h.db.purgeCount, 1);
  QCOMPARE(h.collections[0].name, QStringLiteral("New"));
}

void TestSettingsDialogController::renameWithSharedDirectorySiblingMigratesOnlyThatRow() {
  // Two collections share one media directory; the SECOND is renamed. The
  // old first-mediaDirectory-match pairing latched onto the first sibling
  // and migrated ITS uuid onto the renamed row's new uuid, corrupting the
  // untouched sibling's history. Index pairing must migrate exactly the
  // renamed row.
  Harness h;
  const QString sharedDir = QStringLiteral("/tmp/kartend-test-shared");
  h.collections = {makeCollection(QStringLiteral("SiblingA"), sharedDir),
                   makeCollection(QStringLiteral("SiblingB"), sharedDir)};

  h.controller.openSettingsDialog(h.makeMutatedContext(
      [](QList<CollectionConfig> &list) { list[1].name = QStringLiteral("SiblingB2"); }));

  QCOMPARE(h.db.migrations.size(), 1);
  QCOMPARE(h.db.migrations[0].first,
           CollectionUtils::computeCollectionUuid(QStringLiteral("SiblingB"), sharedDir));
  QCOMPARE(h.db.migrations[0].second,
           CollectionUtils::computeCollectionUuid(QStringLiteral("SiblingB2"), sharedDir));
}

void TestSettingsDialogController::multiRenameMigratesEachRow() {
  // Two renames in one session: the old pairing broke out of the inner loop
  // after the first directory match, so only one row could ever migrate.
  Harness h;
  const QString dirA = QStringLiteral("/tmp/kartend-test-a");
  const QString dirB = QStringLiteral("/tmp/kartend-test-b");
  h.collections = {makeCollection(QStringLiteral("A"), dirA),
                   makeCollection(QStringLiteral("B"), dirB)};

  h.controller.openSettingsDialog(h.makeMutatedContext([](QList<CollectionConfig> &list) {
    list[0].name = QStringLiteral("A2");
    list[1].name = QStringLiteral("B2");
  }));

  QCOMPARE(h.db.migrations.size(), 2);
  QCOMPARE(h.db.migrations[0].first,
           CollectionUtils::computeCollectionUuid(QStringLiteral("A"), dirA));
  QCOMPARE(h.db.migrations[0].second,
           CollectionUtils::computeCollectionUuid(QStringLiteral("A2"), dirA));
  QCOMPARE(h.db.migrations[1].first,
           CollectionUtils::computeCollectionUuid(QStringLiteral("B"), dirB));
  QCOMPARE(h.db.migrations[1].second,
           CollectionUtils::computeCollectionUuid(QStringLiteral("B2"), dirB));
}

void TestSettingsDialogController::renamePlusDirectoryChangeStillMigrates() {
  // Renaming AND moving a collection in one session changes both uuid
  // inputs; the old directory-anchored pairing skipped it entirely and the
  // orphan purge dropped the history. With index pairing (and no structural
  // shift) the row still migrates.
  Harness h;
  h.collections = {makeCollection(QStringLiteral("Old"), QStringLiteral("/tmp/kartend-test-old")),
                   makeCollection(QStringLiteral("Stable"), QStringLiteral("/tmp/kartend-test-s"))};

  h.controller.openSettingsDialog(h.makeMutatedContext([](QList<CollectionConfig> &list) {
    list[0].name = QStringLiteral("New");
    list[0].mediaDirectory = QStringLiteral("/tmp/kartend-test-new");
  }));

  QCOMPARE(h.db.migrations.size(), 1);
  QCOMPARE(h.db.migrations[0].first,
           CollectionUtils::computeCollectionUuid(QStringLiteral("Old"),
                                                  QStringLiteral("/tmp/kartend-test-old")));
  QCOMPARE(h.db.migrations[0].second,
           CollectionUtils::computeCollectionUuid(QStringLiteral("New"),
                                                  QStringLiteral("/tmp/kartend-test-new")));
}

// ─────────────────────────────────────────────────────────────────────────────
// Media paths whose typed and expanded forms differ (Kartend-wri0e): scans and
// launches key rows by the expanded path, so that uuid must be migrated too.
// ─────────────────────────────────────────────────────────────────────────────

void TestSettingsDialogController::renameWithTildePathMigratesExpandedUuid() {
  Harness h;
  const QString typed = QStringLiteral("~/kartend-test-media");
  const QString stored = QDir::home().absoluteFilePath(QStringLiteral("kartend-test-media"));
  h.collections = {makeCollection(QStringLiteral("Old"), typed)};

  h.controller.openSettingsDialog(h.makeMutatedContext(renameFirstToNew));

  // The typed form is kept, and goes first so the real rows win a conflict.
  const Migrations expected = {{uuidOf("Old", typed), uuidOf("New", typed)},
                               {uuidOf("Old", stored), uuidOf("New", stored)}};
  QCOMPARE(h.db.migrations, expected);
  QCOMPARE(h.db.purgeCount, 1);
}

void TestSettingsDialogController::renameWithUncleanPathMigratesScannedUuid_data() {
  QTest::addColumn<QString>("prefix");
  QTest::addColumn<QString>("suffix");
  QTest::newRow("trailing slash") << QString() << QStringLiteral("/");
  QTest::newRow("two trailing slashes") << QString() << QStringLiteral("//");
  QTest::newRow("dot segment") << QString() << QStringLiteral("/./");
  QTest::newRow("dot-dot segment") << QString() << QStringLiteral("/sub/..");
  QTest::newRow("surrounding spaces") << QStringLiteral(" ") << QStringLiteral("/ ");
}

void TestSettingsDialogController::renameWithUncleanPathMigratesScannedUuid() {
  QFETCH(QString, prefix);
  QFETCH(QString, suffix);
  QTemporaryDir media;
  QVERIFY(media.isValid());
  QVERIFY(QDir(media.path()).mkpath(QStringLiteral("sub")));
  const QString typed = prefix + media.path() + suffix;
  // The directory exists, so the very function scans and launches key by
  // says where the rows are.
  const QString stored = PathUtils::validateAndExpandPath(typed, QStringLiteral("Old"));
  QVERIFY(!stored.isEmpty());
  QVERIFY(stored != typed);

  Harness h;
  h.collections = {makeCollection(QStringLiteral("Old"), typed)};
  h.controller.openSettingsDialog(h.makeMutatedContext(renameFirstToNew));

  const Migrations expected = {{uuidOf("Old", typed), uuidOf("New", typed)},
                               {uuidOf("Old", stored), uuidOf("New", stored)}};
  QCOMPARE(h.db.migrations, expected);
}

void TestSettingsDialogController::renameWithCollectionPlaceholderMigratesExpandedUuid() {
  // The directory changes with the name.
  Harness h;
  const QString base = cleanAbsoluteBase();
  const QString typed = base + QStringLiteral("/%collection%");
  h.collections = {makeCollection(QStringLiteral("Old"), typed)};

  h.controller.openSettingsDialog(h.makeMutatedContext(renameFirstToNew));

  const Migrations expected = {
      {uuidOf("Old", typed), uuidOf("New", typed)},
      {uuidOf("Old", base + QStringLiteral("/Old")), uuidOf("New", base + QStringLiteral("/New"))}};
  QCOMPARE(h.db.migrations, expected);
}

void TestSettingsDialogController::moveFromMissingTildeDirectoryMigrates() {
  const QString oldTyped = QStringLiteral("~/kartend-test-directory-that-is-gone");
  const QString oldStored =
      QDir::home().absoluteFilePath(QStringLiteral("kartend-test-directory-that-is-gone"));
  QVERIFY(!QFileInfo::exists(oldStored));
  const QString newDir = cleanAbsoluteBase();

  Harness h;
  h.collections = {makeCollection(QStringLiteral("Same"), oldTyped)};
  h.controller.openSettingsDialog(h.makeMutatedContext(
      [newDir](QList<CollectionConfig> &list) { list[0].mediaDirectory = newDir; }));

  // Both forms share the target; the expanded (real) rows come last and win.
  const Migrations expected = {{uuidOf("Same", oldTyped), uuidOf("Same", newDir)},
                               {uuidOf("Same", oldStored), uuidOf("Same", newDir)}};
  QCOMPARE(h.db.migrations, expected);
}

void TestSettingsDialogController::cleanAbsolutePathRecordsOneMigration() {
  Harness h;
  const QString dir = cleanAbsoluteBase();
  h.collections = {makeCollection(QStringLiteral("Old"), dir)};

  h.controller.openSettingsDialog(h.makeMutatedContext(renameFirstToNew));

  const Migrations expected = {{uuidOf("Old", dir), uuidOf("New", dir)}};
  QCOMPARE(h.db.migrations, expected);
}

void TestSettingsDialogController::cleanPathToTildeWithRenameMigratesToExpandedUuid() {
  // The rows are at the clean old path. Carrying them to the typed new uuid
  // would put them where neither scans nor launches look. "~" itself, because
  // the new folder must exist.
  Harness h;
  const QString typed = QStringLiteral("~");
  const QString stored = PathUtils::validateAndExpandPath(typed);
  QVERIFY(!stored.isEmpty() && stored != typed);
  h.collections = {makeCollection(QStringLiteral("Old"), stored)};

  h.controller.openSettingsDialog(h.makeMutatedContext([typed](QList<CollectionConfig> &list) {
    list[0].name = QStringLiteral("New");
    list[0].mediaDirectory = typed;
  }));

  const Migrations expected = {{uuidOf("Old", stored), uuidOf("New", stored)}};
  QCOMPARE(h.db.migrations, expected);
}

void TestSettingsDialogController::cleanPathToMissingFolderMigratesToTypedUuidOnce_data() {
  // <base> is a temporary directory holding only the regular file "file".
  QTest::addColumn<QString>("oldDir");
  QTest::addColumn<QString>("newName");
  QTest::addColumn<QString>("typed");
  const QString other = QStringLiteral("<base>/other");
  const QString same = QStringLiteral("Same");
  QTest::newRow("trailing slash") << other << same << QStringLiteral("<base>/gone/");
  QTest::newRow("trailing slash and rename")
      << other << QStringLiteral("New") << QStringLiteral("<base>/gone/");
  QTest::newRow("spelling only") << QStringLiteral("<base>/gone") << same
                                 << QStringLiteral("<base>/gone/");
  QTest::newRow("%collection%") << other << same << QStringLiteral("<base>/%collection%");
  QTest::newRow("~") << other << same << QStringLiteral("~/kartend-test-directory-that-is-gone");
  QTest::newRow("a file, not a folder") << other << same << QStringLiteral("<base>/file/");
  QTest::newRow("leading newline") << other << same << QStringLiteral("\n<base>/gone");
}

void TestSettingsDialogController::cleanPathToMissingFolderMigratesToTypedUuidOnce() {
  // The purge drops the expanded uuid of a missing folder at once, so the real
  // rows go to the typed uuid, and nothing is moved to the expanded one.
  QFETCH(QString, oldDir);
  QFETCH(QString, newName);
  QFETCH(QString, typed);
  QTemporaryDir base;
  QVERIFY(base.isValid());
  QFile file(base.filePath(QStringLiteral("file")));
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.close();
  oldDir.replace(QStringLiteral("<base>"), base.path());
  typed.replace(QStringLiteral("<base>"), base.path());
  QVERIFY(PathUtils::validateAndExpandPath(typed, newName).isEmpty());

  Harness h;
  h.collections = {makeCollection(QStringLiteral("Same"), oldDir)};
  h.controller.openSettingsDialog(
      h.makeMutatedContext([newName, typed](QList<CollectionConfig> &list) {
        list[0].name = newName;
        list[0].mediaDirectory = typed;
      }));

  const Migrations expected = {{uuidOf("Same", oldDir), uuidOf(newName, typed)}};
  QCOMPARE(h.db.migrations, expected);
  QCOMPARE(h.db.purgeCount, 1);
}

void TestSettingsDialogController::spellingChangeAloneLeavesStoredRowsInPlace() {
  // "~" itself, because the new folder must exist.
  const QString typed = QStringLiteral("~");
  const QString stored = PathUtils::validateAndExpandPath(typed);
  QVERIFY(!stored.isEmpty() && stored != typed);
  {
    Harness h;
    h.collections = {makeCollection(QStringLiteral("Same"), stored)};
    h.controller.openSettingsDialog(h.makeMutatedContext(
        [typed](QList<CollectionConfig> &list) { list[0].mediaDirectory = typed; }));
    QVERIFY(h.db.migrations.isEmpty());
    QCOMPARE(h.db.purgeCount, 1);
  }
  {
    // The other way round the typed uuid is dropped from the live set, so
    // whatever it holds still moves; the stored rows are never a source.
    Harness h;
    h.collections = {makeCollection(QStringLiteral("Same"), typed)};
    h.controller.openSettingsDialog(h.makeMutatedContext(
        [stored](QList<CollectionConfig> &list) { list[0].mediaDirectory = stored; }));
    const Migrations expected = {{uuidOf("Same", typed), uuidOf("Same", stored)}};
    QCOMPARE(h.db.migrations, expected);
  }
}

void TestSettingsDialogController::relativePathMigratesTypedFormOnly() {
  // Never scanned, so never resolved against the working directory.
  const QString relative = QStringLiteral("kartend-test-media/");
  {
    Harness h;
    h.collections = {makeCollection(QStringLiteral("Old"), relative)};
    h.controller.openSettingsDialog(h.makeMutatedContext(renameFirstToNew));
    const Migrations expected = {{uuidOf("Old", relative), uuidOf("New", relative)}};
    QCOMPARE(h.db.migrations, expected);
  }
  {
    // Mistyping a ~ path as a relative one keeps the real rows under the only
    // uuid the purge keeps for it, so correcting the path brings them back.
    // "~" itself, because the folder it is corrected to must exist.
    Harness h;
    const QString typed = QStringLiteral("~");
    const QString stored = PathUtils::validateAndExpandPath(typed);
    QVERIFY(!stored.isEmpty() && stored != typed);
    h.collections = {makeCollection(QStringLiteral("Same"), typed)};
    h.controller.openSettingsDialog(h.makeMutatedContext(
        [relative](QList<CollectionConfig> &list) { list[0].mediaDirectory = relative; }));
    const Migrations away = {{uuidOf("Same", typed), uuidOf("Same", relative)},
                             {uuidOf("Same", stored), uuidOf("Same", relative)}};
    QCOMPARE(h.db.migrations, away);

    h.db.migrations.clear();
    h.controller.openSettingsDialog(h.makeMutatedContext(
        [typed](QList<CollectionConfig> &list) { list[0].mediaDirectory = typed; }));
    const Migrations back = {{uuidOf("Same", relative), uuidOf("Same", stored)}};
    QCOMPARE(h.db.migrations, back);
  }
}

void TestSettingsDialogController::removalLeavesSiblingsWithSharedTypedPathAlone_data() {
  QTest::addColumn<QString>("typed");
  QTest::newRow("%collection% template") << cleanAbsoluteBase() + QStringLiteral("/%collection%");
  QTest::newRow("shared ~ folder") << QStringLiteral("~/kartend-test-media");
}

void TestSettingsDialogController::removalLeavesSiblingsWithSharedTypedPathAlone() {
  // Removing the first collection shifts the others up. They share the typed
  // path, so the index pairing sees A->B and B->C, but B and C did not change:
  // moving their stored rows would hand B's history to C.
  QFETCH(QString, typed);
  const QStringList names = {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")};
  Harness h;
  h.collections.clear();
  QStringList storedUuids;
  for (const QString &name : names) {
    h.collections.append(makeCollection(name, typed));
    storedUuids.append(
        uuidOf(name, QDir(PathUtils::expandPathWithoutExistenceCheck(typed, name)).absolutePath()));
  }

  h.controller.openSettingsDialog(
      h.makeMutatedContext([](QList<CollectionConfig> &list) { list.removeAt(0); }));

  for (const auto &[from, to] : std::as_const(h.db.migrations)) {
    QVERIFY(!storedUuids.contains(from));
    QVERIFY(!storedUuids.contains(to));
  }
  QCOMPARE(h.db.purgeCount, 1);
}

void TestSettingsDialogController::renameKeepsRowsInRealDatabase() {
  // Real DatabaseManager on the sandboxed on-disk media.db. The directory must
  // exist: the purge only keeps the expanded uuid of an existing one.
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString typed = media.path() + QLatin1Char('/');
  const QString stored = PathUtils::validateAndExpandPath(typed);
  QVERIFY(!stored.isEmpty() && stored != typed);
  const QString oldUuid = uuidOf("Old", stored);
  const QString newUuid = uuidOf("New", stored);

  SessionManager session;
  ApplicationContext dbCtx;
  dbCtx.managers.sessionManager = &session;
  DatabaseManager db(&dbCtx);
  db.initDatabase();
  QSqlDatabase insp = openInspector(db.databaseFilePath());
  QVERIFY(insp.isOpen());
  QVERIFY(clearTables(insp));
  QVERIFY(seedItem(insp, 1, oldUuid, 7, QStringLiteral("Real title")));
  QVERIFY(seedItem(insp, 2, QStringLiteral("orphan-uuid"), 3, QStringLiteral("Orphan")));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO item_artwork (collection_uuid, path, "
                                      "artwork_type, updated_at) VALUES ('%1', '/m/a.bin', "
                                      "'cover', 'x')")
                           .arg(oldUuid)));
  QVERIFY(runSql(insp, "INSERT INTO playlists (id, name) VALUES ('p1', 'PL')"));
  QVERIFY(runSql(insp, QStringLiteral("INSERT INTO playlist_items (playlist_id, position, "
                                      "source_collection_uuid, source_path, added_at) VALUES "
                                      "('p1', 0, '%1', '/m/a.bin', 'x')")
                           .arg(oldUuid)));

  Harness h;
  h.collections = {makeCollection(QStringLiteral("Old"), typed)};
  SettingsDialogContext context = h.makeMutatedContext(renameFirstToNew);
  context.databaseManager = &db;
  h.controller.openSettingsDialog(context);

  // The purge is queued on the worker and commits as one transaction, so the
  // orphan's disappearance proves that all of it has run.
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='orphan-uuid'").toInt(), 0,
      10000);
  QCOMPARE(scalar(insp, "SELECT COUNT(*) FROM launch_history WHERE collection_uuid='orphan-uuid'")
               .toInt(),
           0);

  QCOMPARE(scalar(insp, QStringLiteral("SELECT play_count FROM items WHERE collection_uuid='%1' "
                                       "AND path='/m/a.bin'")
                            .arg(newUuid))
               .toInt(),
           7);
  QCOMPARE(scalar(insp, QStringLiteral("SELECT title FROM item_metadata WHERE "
                                       "collection_uuid='%1' AND path='/m/a.bin'")
                            .arg(newUuid))
               .toString(),
           QStringLiteral("Real title"));
  for (const char *table : {"items", "item_metadata", "launch_history", "item_artwork"}) {
    QCOMPARE(scalar(insp, QStringLiteral("SELECT COUNT(*) FROM %1 WHERE collection_uuid='%2'")
                              .arg(QLatin1String(table), newUuid))
                 .toInt(),
             1);
  }
  QCOMPARE(scalar(insp, QStringLiteral("SELECT COUNT(*) FROM playlist_items WHERE "
                                       "source_collection_uuid='%1'")
                            .arg(newUuid))
               .toInt(),
           1);
}

void TestSettingsDialogController::trailingSlashAndBackKeepsRowsInRealDatabase_data() {
  // Only the folder "media" exists.
  QTest::addColumn<QString>("cleanFolder");
  QTest::addColumn<QString>("newFolder");
  QTest::addColumn<bool>("newFolderExists");
  QTest::newRow("another folder, missing")
      << QStringLiteral("media") << QStringLiteral("gone") << false;
  QTest::newRow("same folder, missing")
      << QStringLiteral("gone") << QStringLiteral("gone") << false;
  QTest::newRow("same folder, present")
      << QStringLiteral("media") << QStringLiteral("media") << true;
}

void TestSettingsDialogController::trailingSlashAndBackKeepsRowsInRealDatabase() {
  // If the new folder does not exist (a typo, an unmounted drive), the purge
  // keeps only the typed uuid of it, so the rows must be there. Either way they
  // must come back when the path is corrected.
  QFETCH(QString, cleanFolder);
  QFETCH(QString, newFolder);
  QFETCH(bool, newFolderExists);
  QTemporaryDir base;
  QVERIFY(base.isValid());
  QVERIFY(QDir(base.path()).mkpath(QStringLiteral("media")));
  const QString clean = QDir(base.path()).absoluteFilePath(cleanFolder);
  const QString typed = QDir(base.path()).absoluteFilePath(newFolder) + QLatin1Char('/');
  const QString expanded = PathUtils::validateAndExpandPath(typed);
  QCOMPARE(!expanded.isEmpty(), newFolderExists);
  const QString cleanUuid = uuidOf("Same", clean);
  const QString awayUuid = uuidOf("Same", newFolderExists ? expanded : typed);

  SessionManager session;
  ApplicationContext dbCtx;
  dbCtx.managers.sessionManager = &session;
  DatabaseManager db(&dbCtx);
  db.initDatabase();
  QSqlDatabase insp = openInspector(db.databaseFilePath());
  QVERIFY(insp.isOpen());
  QVERIFY(clearTables(insp));
  QVERIFY(seedItem(insp, 1, cleanUuid, 7, QStringLiteral("Real title")));
  QVERIFY(seedArtworkAndPlaylistEntry(insp, cleanUuid));
  const QStringList seeded = seededRowsUnder(insp, cleanUuid);
  const QStringList expected = {"plays 7",   "title Real title", "items 1",   "metadata 1",
                                "history 1", "artwork 1",        "playlist 1"};
  QCOMPARE(seeded, expected);

  Harness h;
  h.collections = {makeCollection(QStringLiteral("Same"), clean)};
  const auto changePathTo = [&h, &db](const QString &path) {
    SettingsDialogContext context = h.makeMutatedContext(
        [path](QList<CollectionConfig> &list) { list[0].mediaDirectory = path; });
    context.databaseManager = &db;
    h.controller.openSettingsDialog(context);
  };

  // Each session gets its own orphan: the purge is one transaction on the
  // worker, so the orphan's disappearance proves that this one has run.
  QVERIFY(seedItem(insp, 2, QStringLiteral("orphan-1"), 3, QStringLiteral("Orphan")));
  changePathTo(typed);
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='orphan-1'").toInt(), 0,
      10000);
  QCOMPARE(seededRowsUnder(insp, awayUuid), expected);

  QVERIFY(seedItem(insp, 3, QStringLiteral("orphan-2"), 3, QStringLiteral("Orphan")));
  changePathTo(clean);
  QTRY_COMPARE_WITH_TIMEOUT(
      scalar(insp, "SELECT COUNT(*) FROM items WHERE collection_uuid='orphan-2'").toInt(), 0,
      10000);
  QCOMPARE(seededRowsUnder(insp, cleanUuid), expected);
}

void TestSettingsDialogController::missingFolderScannedLaterGivesRowsBackInRealDatabase() {
  // The rows waited under the typed uuid while the folder was missing. It then
  // turned up (a mounted drive) and was scanned, and now the path goes back.
  QTemporaryDir base;
  QVERIFY(base.isValid());
  const QString clean = QDir(base.path()).absoluteFilePath(QStringLiteral("media"));
  const QString mounted = QDir(base.path()).absoluteFilePath(QStringLiteral("mounted"));
  QVERIFY(QDir().mkpath(clean) && QDir().mkpath(mounted));
  const QString typed = mounted + QLatin1Char('/');
  const QString item = clean + QStringLiteral("/a.bin");

  SessionManager session;
  ApplicationContext dbCtx;
  dbCtx.managers.sessionManager = &session;
  DatabaseManager db(&dbCtx);
  db.initDatabase();
  QSqlDatabase insp = openInspector(db.databaseFilePath());
  QVERIFY(insp.isOpen());
  QVERIFY(clearTables(insp));
  QVERIFY(seedItem(insp, 1, uuidOf("Same", typed), 7, QStringLiteral("Real title"), item));
  QVERIFY(seedItem(insp, 2, uuidOf("Same", mounted), 0, QStringLiteral("Scanned"),
                   mounted + QStringLiteral("/b.bin")));

  Harness h;
  h.collections = {makeCollection(QStringLiteral("Same"), typed)};
  SettingsDialogContext context = h.makeMutatedContext(
      [clean](QList<CollectionConfig> &list) { list[0].mediaDirectory = clean; });
  context.databaseManager = &db;
  h.controller.openSettingsDialog(context);

  // The migrations run synchronously, before the purge is queued.
  const QString where =
      QStringLiteral(" WHERE collection_uuid='%1' AND path='%2'").arg(uuidOf("Same", clean), item);
  QCOMPARE(scalar(insp, QStringLiteral("SELECT play_count FROM items") + where).toInt(), 7);
  QCOMPARE(scalar(insp, QStringLiteral("SELECT title FROM item_metadata") + where).toString(),
           QStringLiteral("Real title"));
  QCOMPARE(scalar(insp, QStringLiteral("SELECT COUNT(*) FROM launch_history") + where).toInt(), 1);
}

void TestSettingsDialogController::storedRowsWinOverTypedRowsInRealDatabase() {
  // Rows under both forms of the old path, and one uuid for the new path.
  QTemporaryDir media;
  QVERIFY(media.isValid());
  const QString typed = media.path() + QLatin1Char('/');
  const QString stored = PathUtils::validateAndExpandPath(typed);
  QVERIFY(!stored.isEmpty() && stored != typed);

  SessionManager session;
  ApplicationContext dbCtx;
  dbCtx.managers.sessionManager = &session;
  DatabaseManager db(&dbCtx);
  db.initDatabase();
  QSqlDatabase insp = openInspector(db.databaseFilePath());
  QVERIFY(insp.isOpen());
  QVERIFY(clearTables(insp));
  QVERIFY(seedItem(insp, 1, uuidOf("Old", typed), 2, QStringLiteral("Stray title")));
  QVERIFY(seedItem(insp, 2, uuidOf("Old", stored), 7, QStringLiteral("Real title")));

  Harness h;
  h.collections = {makeCollection(QStringLiteral("Old"), typed)};
  SettingsDialogContext context = h.makeMutatedContext([stored](QList<CollectionConfig> &list) {
    list[0].name = QStringLiteral("New");
    list[0].mediaDirectory = stored;
  });
  context.databaseManager = &db;
  h.controller.openSettingsDialog(context);

  // The migrations run synchronously, before the purge is queued.
  const QString newUuid = uuidOf("New", stored);
  QCOMPARE(scalar(insp, QStringLiteral("SELECT title FROM item_metadata WHERE "
                                       "collection_uuid='%1' AND path='/m/a.bin'")
                            .arg(newUuid))
               .toString(),
           QStringLiteral("Real title"));
  QCOMPARE(scalar(insp, QStringLiteral("SELECT play_count FROM items WHERE collection_uuid='%1' "
                                       "AND path='/m/a.bin'")
                            .arg(newUuid))
               .toInt(),
           7);
}

QTEST_MAIN(TestSettingsDialogController)
#include "test_settingsdialogcontroller.moc"
