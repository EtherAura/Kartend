// Tests for PlaylistManager.
//
// PlaylistManager owns CRUD against the v10 `playlists` + `playlist_items`
// tables on the same media.db the rest of the app uses. The tests below
// stand up a fresh temp data dir, run create/rename/delete + add/remove
// against it, and assert the behaviours the synthesizer + QueryManager
// playlist branch rely on (densified positions, idempotent adds, FK
// cascades).
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "../../support/inspectordb.h"
#include "databaseschema.h"
#include "playlistmanager.h"
#include "smartfilter.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <functional>

class TestPlaylistManager : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void init();
  void cleanup();

  void initialize_opensConnection();
  void initialize_addsSmartColumnsToV10Table();
  void initialize_preservesSchemaVersionOnBootstrappedDb();
  void createPlaylist_returnsIdAndPersists();
  void createPlaylist_rejectsBlankName();
  void renamePlaylist_updatesName();
  void renamePlaylist_maxLengthRoundTripsThroughJson();
  void renamePlaylist_trimsBeforeCheckingLength();
  void renamePlaylist_rejectsInvalidNameWithoutChanges_data();
  void renamePlaylist_rejectsInvalidNameWithoutChanges();
  void renamePlaylist_allowsDuplicateNames();
  void deletePlaylist_cascadesItems();
  void addItem_appendsAtEndAndIsIdempotent();
  void membership_nullAndEmptySourceUuidsAreEquivalent_data();
  void membership_nullAndEmptySourceUuidsAreEquivalent();
  void removeItem_redensifiesPositions();
  void removeItem_survivorReadFailureRollsBack_data();
  void removeItem_survivorReadFailureRollsBack();
  void removeThenAdd_stampsUpdatedAtDespiteRowidReuse();
  void containsItem_reflectsCurrentMembership();
  void loadAll_returnsAllPlaylists();
  void loadItems_returnsItemsInPositionOrder();
  void loadItems_emptyId();
  void loadItems_databaseNotOpen();
  void parentCollectionUuid_isPersisted();
  void playlistsChangedSignal_firesOnEveryMutation();
  void ensureFavoritesPlaylist_createsExactlyOnce();
  void ensureFavoritesPlaylist_returnsExistingRow();
  void deletePlaylist_refusesReservedRow();
  void favoritesMembership_survivesReopen();
  void exportToJson_writesAllItemsAndRoundTrips();
  void exportToJson_emptyPlaylistWritesEmptyArray();
  void exportToJson_deletedPlaylistPreservesDestination();
  void exportToM3U_writesExtendedFormatWithBasenameTitles();
  void exportToM3U_deletedPlaylistPreservesDestination();
  void exportToM3U_emptyPlaylistWritesExtendedHeader();
  void export_playlistLookupFailurePreservesDestination_data();
  void export_playlistLookupFailurePreservesDestination();
  void export_itemReadFailurePreservesDestination_data();
  void export_itemReadFailurePreservesDestination();
  void importFromM3U_skipsUnresolvableEntries();
  void importFromM3U_resolvesMultiCollectionPathDeterministically();
  void importFromM3U_bomCrlfAndDuplicatesPreserveOrderAndCounts();
  void importFromM3U_lookupFailureLeavesPlaylistsUnchanged_data();
  void importFromM3U_lookupFailureLeavesPlaylistsUnchanged();
  void importFromM3U_skipsLookupWhenNoPathIsEligible();
  void importFromM3U_rollsBackWhenSecondItemInsertFails();
  void importFromJson_rejectsMissingVersion();
  void importFromJson_isAtomicAndDedupsDuplicates();
  void importFromJson_itemsWithoutSourceCollection_data();
  void importFromJson_itemsWithoutSourceCollection();
  void importFromJson_rollsBackWhenSecondItemInsertFails();
  void createSmartPlaylist_persistsFlagAndFilter();
  void updateSmartFilter_changesPersistedJson();
  void loadSmartFilter_rejectsStaticPlaylist();
  void exportImportSmartPlaylist_roundTripsViaV2Json();
  void multiRuleSmartPlaylist_survivesStoreAndJsonRoundTrip();
  void importV1Json_stillCreatesStaticPlaylist();

private:
  void verifyImportRollback(const std::function<ErrorUtils::Result<QString>()> &import);

  QTemporaryDir m_tempDir;
  PlaylistManager *m_pm = nullptr;
};

void TestPlaylistManager::initTestCase() {
  // Tests must NOT touch the user's real ~/.local/share/kartend. setTestModeEnabled
  // re-routes QStandardPaths::AppDataLocation under XDG_DATA_HOME with a
  // /qttest/ prefix so each test run is isolated and disposable.
  QStandardPaths::setTestModeEnabled(true);
}

void TestPlaylistManager::init() {
  // Wipe any prior media.db left behind by an earlier test run so each test
  // starts from a fresh schema. Using QTemporaryDir would force us to override
  // PlaylistManager's path resolution; deleting the file is simpler and
  // exercises the real production code path.
  const QString dbPath =
      QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/media.db";
  QFile::remove(dbPath);
  QFile::remove(dbPath + "-wal");
  QFile::remove(dbPath + "-shm");

  m_pm = new PlaylistManager();
  QVERIFY(m_pm->initialize());
}

void TestPlaylistManager::cleanup() {
  delete m_pm;
  m_pm = nullptr;
}

void TestPlaylistManager::initialize_opensConnection() {
  // initialize() has been called in init(); a second call should be a no-op
  // and still return true (idempotency contract callers rely on).
  QVERIFY(m_pm->initialize());
}

void TestPlaylistManager::initialize_addsSmartColumnsToV10Table() {
  // A long-lived install whose media.db last saw the v10 migration has a
  // playlists table without is_smart/smart_filter. The standalone
  // initialize() must bring it to the v11 shape via the migration ladder's
  // probe-first ensureColumn — the previous blind ALTERs discarded their
  // results, conflating the benign duplicate-column case with real
  // locked-database/IO failures.
  delete m_pm; // release the connection init() opened so the file can be replaced
  m_pm = nullptr;
  const QString dbPath =
      QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/media.db";
  QFile::remove(dbPath);
  QFile::remove(dbPath + "-wal");
  QFile::remove(dbPath + "-shm");

  {
    auto seed = QSqlDatabase::addDatabase("QSQLITE", "seed_v10");
    seed.setDatabaseName(dbPath);
    QVERIFY(seed.open());
    QSqlQuery q(seed);
    // The exact v10 playlists shape (no smart-playlist columns).
    QVERIFY(q.exec("CREATE TABLE playlists ("
                   "id TEXT PRIMARY KEY, "
                   "name TEXT NOT NULL, "
                   "icon TEXT NOT NULL DEFAULT '', "
                   "parent_collection_uuid TEXT NOT NULL DEFAULT '', "
                   "reserved_kind TEXT NOT NULL DEFAULT '', "
                   "created_at TEXT NOT NULL DEFAULT '', "
                   "updated_at TEXT NOT NULL DEFAULT ''"
                   ")"));
    QVERIFY(q.exec("INSERT INTO playlists (id, name) VALUES ('pre', 'Pre-upgrade')"));
    seed.close();
  }
  QSqlDatabase::removeDatabase("seed_v10");

  m_pm = new PlaylistManager();
  QVERIFY(m_pm->initialize());

  // The columns were added…
  {
    QSqlQuery info(QSqlDatabase::database("kartend_playlists_main"));
    QVERIFY(info.exec("PRAGMA table_info(playlists)"));
    QStringList columns;
    while (info.next()) {
      columns << info.value(1).toString();
    }
    QVERIFY(columns.contains("is_smart"));
    QVERIFY(columns.contains("smart_filter"));
  }

  // …the pre-existing row survived as a static playlist (loadAll selects the
  // new columns, so it would fail outright without the upgrade)…
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().id, QString("pre"));
  QCOMPARE(rows.first().name, QString("Pre-upgrade"));
  QVERIFY(!rows.first().isSmart);

  // …and the upgraded table supports smart playlists end-to-end.
  SmartFilter::Filter filter;
  filter.kind = SmartFilter::Kind::TopPlayed;
  filter.limit = 5;
  QVERIFY(m_pm->createSmartPlaylist("Top 5", {SmartFilter::MatchMode::All, {filter}}).isOk());
}

void TestPlaylistManager::initialize_preservesSchemaVersionOnBootstrappedDb() {
  // Production startup order: DatabaseManager bootstraps + migrates media.db,
  // THEN the standalone playlist connection opens the same file. Its local
  // DDL must be a pure no-op there — the probe helper sees the v11 columns
  // already in place — and it must never touch user_version (it does not run
  // the migration ladder). Runs the production bootstrap directly: the same
  // sequence as the shared MigratedDb fixture, which cannot be used here
  // because PlaylistManager resolves the AppDataLocation path itself.
  delete m_pm;
  m_pm = nullptr;
  const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  QFile::remove(dataDir + "/media.db");
  QFile::remove(dataDir + "/media.db-wal");
  QFile::remove(dataDir + "/media.db-shm");

  int migratedVersion = 0;
  {
    auto boot = QSqlDatabase::addDatabase("QSQLITE", "boot_bootstrap");
    QVERIFY(DatabaseSchema::openConnection(boot, dataDir));
    DatabaseSchema::applyConnectionPragmas(boot);
    DatabaseSchema::createTables(boot); // runs the migration ladder internally
    DatabaseSchema::createIndexes(boot);
    QSqlQuery q(boot);
    QVERIFY(q.exec("PRAGMA user_version") && q.next());
    migratedVersion = q.value(0).toInt();
    QVERIFY(migratedVersion > 0);
    boot.close();
  }
  QSqlDatabase::removeDatabase("boot_bootstrap");

  m_pm = new PlaylistManager();
  QVERIFY(m_pm->initialize());
  QVERIFY(m_pm->createPlaylist("After bootstrap").isOk());

  QSqlQuery check(QSqlDatabase::database("kartend_playlists_main"));
  QVERIFY(check.exec("PRAGMA user_version") && check.next());
  QCOMPARE(check.value(0).toInt(), migratedVersion);
}

void TestPlaylistManager::createPlaylist_returnsIdAndPersists() {
  auto result = m_pm->createPlaylist("Favourites");
  QVERIFY(result.isOk());
  const QString id = result.value();
  QVERIFY(!id.isEmpty());

  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().id, id);
  QCOMPARE(rows.first().name, QString("Favourites"));
}

void TestPlaylistManager::createPlaylist_rejectsBlankName() {
  auto blank = m_pm->createPlaylist("   ");
  QVERIFY(blank.isError());
  QCOMPARE(m_pm->loadAll().size(), 0);
}

void TestPlaylistManager::renamePlaylist_updatesName() {
  auto created = m_pm->createPlaylist("Old");
  QVERIFY(created.isOk());
  const QString id = created.value();

  QVERIFY(m_pm->renamePlaylist(id, "New"));
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().name, QString("New"));

  // Renaming to blank should be refused so the row never carries an empty
  // user-visible name.
  QVERIFY(!m_pm->renamePlaylist(id, "  "));
  QCOMPARE(m_pm->loadAll().first().name, QString("New"));

  // Unknown id should also fail without affecting other rows.
  QVERIFY(!m_pm->renamePlaylist("no-such-id", "Whatever"));
  QCOMPARE(m_pm->loadAll().first().name, QString("New"));
}

void TestPlaylistManager::renamePlaylist_maxLengthRoundTripsThroughJson() {
  const auto created = m_pm->createPlaylist("Old");
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->addItem(id, "uuid-a", "/games/a.rom"));

  const QString name(512, QLatin1Char('x'));
  QVERIFY(m_pm->renamePlaylist(id, name));
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().name, name);

  QVERIFY(m_tempDir.isValid());
  const QString path = m_tempDir.filePath("renamed.json");
  QVERIFY(m_pm->exportToJson(id, path).isOk());
  QVERIFY(m_pm->deletePlaylist(id));
  const auto imported = m_pm->importFromJson(path);
  QVERIFY(imported.isOk());
  const auto restored = m_pm->loadAll();
  QCOMPARE(restored.size(), 1);
  QCOMPARE(restored.first().id, imported.value());
  QCOMPARE(restored.first().name, name);
  QVERIFY(m_pm->containsItem(imported.value(), "uuid-a", "/games/a.rom"));
}

void TestPlaylistManager::renamePlaylist_trimsBeforeCheckingLength() {
  const auto created = m_pm->createPlaylist("Old");
  QVERIFY(created.isOk());
  const QString name(512, QLatin1Char('x'));
  QVERIFY(m_pm->renamePlaylist(created.value(), "  " + name + "  "));
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().name, name);
}

void TestPlaylistManager::renamePlaylist_rejectsInvalidNameWithoutChanges_data() {
  QTest::addColumn<QString>("name");
  const QString tooLong(513, QLatin1Char('x'));
  QTest::newRow("513") << tooLong;
  QTest::newRow("513-with-spaces") << "  " + tooLong + "  ";
  QTest::newRow("513-including-newline") << QString(511, QLatin1Char('x')) + "\ny";
  QTest::newRow("empty") << QStringLiteral("");
  QTest::newRow("null") << QString();
}

void TestPlaylistManager::renamePlaylist_rejectsInvalidNameWithoutChanges() {
  QFETCH(QString, name);
  const auto created = m_pm->createPlaylist("Original");
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->addItem(id, "uuid-a", "/games/a.rom"));
  const auto before = m_pm->loadItems(id);
  QCOMPARE(before.size(), 1);

  // A write in the same clock tick as addItem must still be detectable.
  const QString oldStamp = "2000-01-01T00:00:00.000Z";
  QSqlQuery stamp(QSqlDatabase::database("kartend_playlists_main"));
  QVERIFY(stamp.prepare("UPDATE playlists SET updated_at = ? WHERE id = ?"));
  stamp.addBindValue(oldStamp);
  stamp.addBindValue(id);
  QVERIFY(stamp.exec());
  QCOMPARE(stamp.numRowsAffected(), 1);

  QSignalSpy changed(m_pm, &PlaylistManager::playlistsChanged);
  QVERIFY(changed.isValid());
  QVERIFY(!m_pm->renamePlaylist(id, name));
  QCOMPARE(changed.count(), 0);
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().id, id);
  QCOMPARE(rows.first().name, QString("Original"));
  QCOMPARE(rows.first().updatedAt, oldStamp);
  const auto after = m_pm->loadItems(id);
  QCOMPARE(after.size(), 1);
  QCOMPARE(after.first().position, before.first().position);
  QCOMPARE(after.first().sourceCollectionUuid, before.first().sourceCollectionUuid);
  QCOMPARE(after.first().sourcePath, before.first().sourcePath);
  QCOMPARE(after.first().addedAt, before.first().addedAt);
}

void TestPlaylistManager::renamePlaylist_allowsDuplicateNames() {
  const auto first = m_pm->createPlaylist("Shared");
  QVERIFY(first.isOk());
  const auto second = m_pm->createPlaylist("Other");
  QVERIFY(second.isOk());
  QVERIFY(m_pm->renamePlaylist(second.value(), "Shared"));

  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 2);
  QStringList ids;
  for (const auto &row : rows) {
    QCOMPARE(row.name, QString("Shared"));
    ids << row.id;
  }
  QVERIFY(ids.contains(first.value()));
  QVERIFY(ids.contains(second.value()));
}

void TestPlaylistManager::deletePlaylist_cascadesItems() {
  auto created = m_pm->createPlaylist("Doomed");
  QVERIFY(created.isOk());
  const QString id = created.value();

  QVERIFY(m_pm->addItem(id, "uuid-a", "/games/a.rom"));
  QVERIFY(m_pm->addItem(id, "uuid-a", "/games/b.rom"));
  QCOMPARE(m_pm->loadItems(id).size(), 2);

  QVERIFY(m_pm->deletePlaylist(id));
  QCOMPARE(m_pm->loadAll().size(), 0);
  // FK ON DELETE CASCADE should have removed the items too.
  QCOMPARE(m_pm->loadItems(id).size(), 0);
}

void TestPlaylistManager::addItem_appendsAtEndAndIsIdempotent() {
  auto created = m_pm->createPlaylist("Mix");
  QVERIFY(created.isOk());
  const QString id = created.value();

  QVERIFY(m_pm->addItem(id, "uuid-a", "/a.rom"));
  QVERIFY(m_pm->addItem(id, "uuid-a", "/b.rom"));
  QVERIFY(m_pm->addItem(id, "uuid-b", "/c.iso"));

  const auto items = m_pm->loadItems(id);
  QCOMPARE(items.size(), 3);
  QCOMPARE(items[0].position, 0);
  QCOMPARE(items[0].sourcePath, QString("/a.rom"));
  QCOMPARE(items[1].position, 1);
  QCOMPARE(items[1].sourcePath, QString("/b.rom"));
  QCOMPARE(items[2].position, 2);
  QCOMPARE(items[2].sourcePath, QString("/c.iso"));

  // Re-adding the same (uuid, path) is an explicit no-op; positions don't
  // change and the loader still returns three rows. This contract lets the
  // context-menu dispatcher fire add() unconditionally without de-duping
  // upstream.
  QVERIFY(!m_pm->addItem(id, "uuid-a", "/a.rom"));
  QCOMPARE(m_pm->loadItems(id).size(), 3);
}

void TestPlaylistManager::membership_nullAndEmptySourceUuidsAreEquivalent_data() {
  QTest::addColumn<QString>("addedUuid");
  QTest::addColumn<QString>("otherUuid");
  QTest::newRow("null-to-empty") << QString() << QStringLiteral("");
  QTest::newRow("empty-to-null") << QStringLiteral("") << QString();
}

void TestPlaylistManager::membership_nullAndEmptySourceUuidsAreEquivalent() {
  QFETCH(QString, addedUuid);
  QFETCH(QString, otherUuid);
  QVERIFY(addedUuid.isNull() != otherUuid.isNull());
  const auto created = m_pm->createPlaylist("Mix");
  QVERIFY(created.isOk());
  const QString id = created.value();
  const QString path = "/games/shared.rom";
  const QString otherPath = "/games/other.rom";
  const QString source = "uuid-A";
  QSignalSpy changed(m_pm, &PlaylistManager::playlistsChanged);

  QVERIFY(m_pm->addItem(id, addedUuid, path));
  QVERIFY(m_pm->containsItem(id, otherUuid, path));
  QVERIFY(!m_pm->addItem(id, otherUuid, path));
  QCOMPARE(changed.count(), 1);
  QCOMPARE(m_pm->loadItems(id).size(), 1);

  QVERIFY(!m_pm->containsItem(id, source, path));
  QVERIFY(m_pm->addItem(id, source, path));
  QVERIFY(m_pm->addItem(id, addedUuid, otherPath));
  QVERIFY(m_pm->removeItem(id, otherUuid, path));
  QVERIFY(!m_pm->containsItem(id, addedUuid, path));
  QVERIFY(m_pm->containsItem(id, source, path));
  QVERIFY(m_pm->containsItem(id, otherUuid, otherPath));
  const auto items = m_pm->loadItems(id);
  QCOMPARE(items.size(), 2);
  QCOMPARE(items[0].position, 0);
  QCOMPARE(items[0].sourceCollectionUuid, source);
  QCOMPARE(items[0].sourcePath, path);
  QCOMPARE(items[1].position, 1);
  QVERIFY(items[1].sourceCollectionUuid.isEmpty());
  QCOMPARE(items[1].sourcePath, otherPath);

  QVERIFY(m_pm->removeItem(id, source, path));
  const auto remaining = m_pm->loadItems(id);
  QCOMPARE(remaining.size(), 1);
  QCOMPARE(remaining[0].position, 0);
  QVERIFY(remaining[0].sourceCollectionUuid.isEmpty());
  QCOMPARE(remaining[0].sourcePath, otherPath);
}

void TestPlaylistManager::removeItem_redensifiesPositions() {
  auto created = m_pm->createPlaylist("Mix");
  QVERIFY(created.isOk());
  const QString id = created.value();

  m_pm->addItem(id, "u", "/a");
  m_pm->addItem(id, "u", "/b");
  m_pm->addItem(id, "u", "/c");
  m_pm->addItem(id, "u", "/d");

  // Remove the middle entry; positions must collapse to 0..N-1 so a future
  // ORDER BY position keeps surfacing the surviving rows in the original
  // user-visible order.
  QVERIFY(m_pm->removeItem(id, "u", "/b"));
  const auto items = m_pm->loadItems(id);
  QCOMPARE(items.size(), 3);
  QCOMPARE(items[0].position, 0);
  QCOMPARE(items[0].sourcePath, QString("/a"));
  QCOMPARE(items[1].position, 1);
  QCOMPARE(items[1].sourcePath, QString("/c"));
  QCOMPARE(items[2].position, 2);
  QCOMPARE(items[2].sourcePath, QString("/d"));

  // Removing a non-member returns false rather than throwing, mirroring the
  // pattern in renamePlaylist for unknown ids.
  QVERIFY(!m_pm->removeItem(id, "u", "/never-added"));
}

void TestPlaylistManager::removeItem_survivorReadFailureRollsBack_data() {
  QTest::addColumn<QString>("reservedKind");
  QTest::newRow("playlist") << QString();
  QTest::newRow("favorites") << QString("favorites");
}

void TestPlaylistManager::removeItem_survivorReadFailureRollsBack() {
  QFETCH(QString, reservedKind);
  const auto created = m_pm->createPlaylist("Read failure", QString(), reservedKind);
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->addItem(id, "uuid-a", "/remove.rom"));
  QVERIFY(m_pm->addItem(id, "uuid-b", "/first.rom"));
  QVERIFY(m_pm->addItem(id, "uuid-c", "/second.rom"));
  const auto original = m_pm->loadItems(id);
  QCOMPARE(original.size(), 3);
  const auto &target = original.first();

  // Keep the real table and its (playlist_id, position) index so DELETE works and
  // ORDER BY streams the rows. Only reading the second survivor's added_at fails.
  QSqlDatabase db = QSqlDatabase::database("kartend_playlists_main");
  QVERIFY(db.isOpen());
  QSqlQuery ddl(db);
  QVERIFY(ddl.exec("ALTER TABLE playlist_items RENAME COLUMN added_at TO stored_added_at"));
  QVERIFY(ddl.exec("ALTER TABLE playlist_items ADD COLUMN added_at TEXT GENERATED ALWAYS AS "
                   "(CASE WHEN position = 2 THEN abs(-9223372036854775808) "
                   "ELSE stored_added_at END) VIRTUAL"));
  ddl.finish();

  // Prove the failure occurs during the ordered fetch, not the delete or exec().
  QVERIFY(db.transaction());
  QSqlQuery q(db);
  QVERIFY(q.prepare("DELETE FROM playlist_items WHERE playlist_id = ? "
                    "AND source_collection_uuid = ? AND source_path = ?"));
  q.addBindValue(id);
  q.addBindValue(target.sourceCollectionUuid);
  q.addBindValue(target.sourcePath);
  QVERIFY(q.exec());
  QCOMPARE(q.numRowsAffected(), 1);
  q.finish();
  QVERIFY(q.prepare("SELECT source_collection_uuid, source_path, added_at FROM playlist_items "
                    "WHERE playlist_id = ? ORDER BY position"));
  q.addBindValue(id);
  QVERIFY(q.exec());
  QVERIFY(q.next());
  QCOMPARE(q.value(1).toString(), QString("/first.rom"));
  QVERIFY(!q.next());
  QVERIFY(q.lastError().isValid());
  q.finish();
  QVERIFY(db.rollback());

  // Reinsertion into a generated column would also fail and roll back. total_changes()
  // on the manager's connection counts even rolled-back deletes, exposing any wipe.
  QSignalSpy changed(m_pm, &PlaylistManager::playlistsChanged);
  QVERIFY(changed.isValid());
  QVERIFY(q.prepare("SELECT total_changes(), updated_at FROM playlists WHERE id = ?"));
  q.addBindValue(id);
  QVERIFY(q.exec() && q.next());
  const auto changesBefore = q.value(0).toLongLong();
  const QString updatedAt = q.value(1).toString();
  q.finish();

  QVERIFY(!m_pm->removeItem(id, target.sourceCollectionUuid, target.sourcePath));
  QCOMPARE(changed.count(), 0);
  QVERIFY(q.exec() && q.next());
  QCOMPARE(q.value(0).toLongLong() - changesBefore, 1LL);
  QCOMPARE(q.value(1).toString(), updatedAt);
  q.finish();

  QVERIFY(q.prepare("SELECT position, source_collection_uuid, source_path, stored_added_at "
                    "FROM playlist_items WHERE playlist_id = ? ORDER BY position"));
  q.addBindValue(id);
  QVERIFY(q.exec());
  for (const auto &item : original) {
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toInt(), item.position);
    QCOMPARE(q.value(1).toString(), item.sourceCollectionUuid);
    QCOMPARE(q.value(2).toString(), item.sourcePath);
    QCOMPARE(q.value(3).toString(), item.addedAt);
  }
  QVERIFY(!q.next());
  QVERIFY(!q.lastError().isValid());
}

void TestPlaylistManager::removeThenAdd_stampsUpdatedAtDespiteRowidReuse() {
  // Regression for the static-playlist scope cache key (Kartend-309nh.5):
  // playlist_items is a non-AUTOINCREMENT rowid table and removeItem's
  // wipe-and-reinsert frees the top rowids, so remove-one-then-add-one
  // re-mints the previous MAX(rowid) for different contents. QueryManager's
  // scope key therefore folds in playlists.updated_at, which both mutations
  // must stamp inside their transactions.
  auto created = m_pm->createPlaylist("Scope");
  QVERIFY(created.isOk());
  const QString id = created.value();

  QVERIFY(m_pm->addItem(id, "u", "/a"));
  QVERIFY(m_pm->addItem(id, "u", "/b"));

  const QString dbPath =
      QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/media.db";
  KartendTest::InspectorDb inspector(dbPath, QStringLiteral("test_playlistmanager_scope_inspect"));
  QVERIFY2(inspector.isOpen(), "Failed to open inspector database");

  struct Snapshot {
    qlonglong maxRowid = -1;
    QString updatedAt;
  };
  const auto snapshot = [&]() -> Snapshot {
    Snapshot s;
    QSqlQuery q(inspector.db());
    q.prepare(QStringLiteral(
        "SELECT (SELECT COALESCE(MAX(rowid), 0) FROM playlist_items WHERE playlist_id = ?), "
        "(SELECT updated_at FROM playlists WHERE id = ?)"));
    q.addBindValue(id);
    q.addBindValue(id);
    if (q.exec() && q.next()) {
      s.maxRowid = q.value(0).toLongLong();
      s.updatedAt = q.value(1).toString();
    }
    return s;
  };

  const Snapshot before = snapshot();
  QVERIFY(before.maxRowid > 0);
  QVERIFY(!before.updatedAt.isEmpty());

  // isoNow() has millisecond precision; make sure the mutation below lands on
  // a later tick than the setup adds so a same-stamp pass can't mask a
  // missing touch.
  QTest::qSleep(2);
  QVERIFY(m_pm->removeItem(id, "u", "/b"));
  QVERIFY(m_pm->addItem(id, "u", "/c"));

  const Snapshot after = snapshot();
  // The re-densify wipe empties the playlist's rowids, so the reinsert + add
  // re-mint the same MAX(rowid) — this is exactly why the raw rowid probe is
  // not a sufficient invalidation token on its own.
  QCOMPARE(after.maxRowid, before.maxRowid);
  // updated_at must have moved, so the folded scope key still changes.
  QVERIFY(after.updatedAt != before.updatedAt);
}

void TestPlaylistManager::containsItem_reflectsCurrentMembership() {
  auto created = m_pm->createPlaylist("Probe");
  const QString id = created.value();
  m_pm->addItem(id, "u", "/x");

  QVERIFY(m_pm->containsItem(id, "u", "/x"));
  QVERIFY(!m_pm->containsItem(id, "u", "/y"));

  m_pm->removeItem(id, "u", "/x");
  QVERIFY(!m_pm->containsItem(id, "u", "/x"));
}

void TestPlaylistManager::loadAll_returnsAllPlaylists() {
  m_pm->createPlaylist("A");
  m_pm->createPlaylist("B");
  m_pm->createPlaylist("C");
  QCOMPARE(m_pm->loadAll().size(), 3);
}

void TestPlaylistManager::loadItems_returnsItemsInPositionOrder() {
  auto created = m_pm->createPlaylist("Ordered");
  const QString id = created.value();
  m_pm->addItem(id, "u", "/zeta");
  m_pm->addItem(id, "u", "/alpha");
  m_pm->addItem(id, "u", "/mu");

  // Position order is insertion order — alphabetic input shouldn't reorder.
  const auto items = m_pm->loadItems(id);
  QCOMPARE(items.size(), 3);
  QCOMPARE(items[0].sourcePath, QString("/zeta"));
  QCOMPARE(items[1].sourcePath, QString("/alpha"));
  QCOMPARE(items[2].sourcePath, QString("/mu"));
}

void TestPlaylistManager::loadItems_emptyId() {
  QVERIFY(m_pm->loadItems(QString()).isEmpty());
  QVERIFY(m_tempDir.isValid());
  const auto json = m_pm->exportToJson(QString(), m_tempDir.filePath("empty-id.json"));
  const auto m3u = m_pm->exportToM3U(QString(), m_tempDir.filePath("empty-id.m3u"));
  QVERIFY(json.hasErrorCode(ErrorUtils::ErrorCode::InvalidArgument));
  QVERIFY(m3u.hasErrorCode(ErrorUtils::ErrorCode::InvalidArgument));
}

void TestPlaylistManager::loadItems_databaseNotOpen() {
  const auto created = m_pm->createPlaylist("Existing");
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->addItem(id, "u", "/first.rom"));

  PlaylistManager unopened;
  QVERIFY(unopened.loadItems(id).isEmpty());
  QVERIFY(m_tempDir.isValid());
  const auto json = unopened.exportToJson(id, m_tempDir.filePath("unopened.json"));
  const auto m3u = unopened.exportToM3U(id, m_tempDir.filePath("unopened.m3u"));
  QVERIFY(json.hasErrorCode(ErrorUtils::ErrorCode::DatabaseNotOpen));
  QVERIFY(m3u.hasErrorCode(ErrorUtils::ErrorCode::DatabaseNotOpen));
}

void TestPlaylistManager::parentCollectionUuid_isPersisted() {
  auto created = m_pm->createPlaylist("Nested", "parent-uuid", "favorites");
  QVERIFY(created.isOk());
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.first().parentCollectionUuid, QString("parent-uuid"));
  QCOMPARE(rows.first().reservedKind, QString("favorites"));
}

void TestPlaylistManager::playlistsChangedSignal_firesOnEveryMutation() {
  // The synthesizer wired in MainWindow re-runs on every emission of this
  // signal — this test pins the contract so a future refactor that drops an
  // emission point breaks the suite instead of the sidebar.
  QSignalSpy spy(m_pm, &PlaylistManager::playlistsChanged);

  auto created = m_pm->createPlaylist("S");
  QCOMPARE(spy.count(), 1);
  const QString id = created.value();

  m_pm->renamePlaylist(id, "Sx");
  QCOMPARE(spy.count(), 2);

  m_pm->addItem(id, "u", "/a");
  QCOMPARE(spy.count(), 3);

  m_pm->removeItem(id, "u", "/a");
  QCOMPARE(spy.count(), 4);

  m_pm->deletePlaylist(id);
  QCOMPARE(spy.count(), 5);
}

void TestPlaylistManager::ensureFavoritesPlaylist_createsExactlyOnce() {
  // First call creates the row; subsequent calls return the same id without
  // inserting duplicates. The synthesizer in MainWindow relies on this
  // idempotency so resyncPlaylistCollections() can call it on every refresh
  // without piling up rows.
  const QString first = m_pm->ensureFavoritesPlaylist();
  QVERIFY(!first.isEmpty());

  const QString second = m_pm->ensureFavoritesPlaylist();
  QCOMPARE(second, first);

  const auto rows = m_pm->loadAll();
  int favCount = 0;
  for (const auto &row : rows) {
    if (row.reservedKind == "favorites") {
      ++favCount;
    }
  }
  QCOMPARE(favCount, 1);
}

void TestPlaylistManager::ensureFavoritesPlaylist_returnsExistingRow() {
  // Pre-seed the row with a custom name (mimicking a user-renamed favorites
  // slot persisted from a prior session). ensureFavoritesPlaylist must adopt
  // the existing id rather than creating a parallel "Favorites" row.
  auto created = m_pm->createPlaylist("My Loves", QString(), "favorites");
  QVERIFY(created.isOk());
  const QString preExistingId = created.value();

  // Drop the cached id to force the SQL probe path (mirrors a fresh-process
  // ensure-on-startup, where the cache is empty but a row exists).
  delete m_pm;
  m_pm = new PlaylistManager();
  QVERIFY(m_pm->initialize());

  const QString resolvedId = m_pm->ensureFavoritesPlaylist();
  QCOMPARE(resolvedId, preExistingId);
  // The custom name survives — ensureFavoritesPlaylist never overwrites the
  // user's chosen label.
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().name, QString("My Loves"));
}

void TestPlaylistManager::deletePlaylist_refusesReservedRow() {
  const QString favId = m_pm->ensureFavoritesPlaylist();
  QVERIFY(!favId.isEmpty());

  // Reserved rows can be added to and renamed, but never deleted — preserves
  // the stable id callers cache, and avoids the silent-data-loss footgun of
  // a future ensureFavoritesPlaylist() recreating it under a fresh id with
  // every prior starred reference orphaned.
  m_pm->addItem(favId, "u", "/g/1");
  QVERIFY(!m_pm->deletePlaylist(favId));
  QCOMPARE(m_pm->loadAll().size(), 1);
  QCOMPARE(m_pm->loadItems(favId).size(), 1);

  // Rename still works — users can localize the label without losing the row.
  QVERIFY(m_pm->renamePlaylist(favId, "Bookmarks"));
  QCOMPARE(m_pm->loadAll().first().name, QString("Bookmarks"));
  QCOMPARE(m_pm->loadAll().first().reservedKind, QString("favorites"));
}

void TestPlaylistManager::favoritesMembership_survivesReopen() {
  // Starring and unstarring must reach media.db, not just the manager's
  // in-memory state: a fresh PlaylistManager on the same file (a new session)
  // sees the kept star and not the dropped one (Kartend-u2jv8).
  const QString favId = m_pm->ensureFavoritesPlaylist();
  QVERIFY(!favId.isEmpty());
  QVERIFY(m_pm->addItem(favId, "uuid-a", "/games/kept.rom"));
  QVERIFY(m_pm->addItem(favId, "uuid-a", "/games/dropped.rom"));
  QVERIFY(m_pm->removeItem(favId, "uuid-a", "/games/dropped.rom"));

  // Reopen against the same database; init() is not re-run, so the file stays.
  delete m_pm;
  m_pm = new PlaylistManager();
  QVERIFY(m_pm->initialize());

  QCOMPARE(m_pm->ensureFavoritesPlaylist(), favId);
  QVERIFY(m_pm->containsItem(favId, "uuid-a", "/games/kept.rom"));
  QVERIFY(!m_pm->containsItem(favId, "uuid-a", "/games/dropped.rom"));

  const auto items = m_pm->loadItems(favId);
  QCOMPARE(items.size(), 1);
  QCOMPARE(items[0].sourceCollectionUuid, QString("uuid-a"));
  QCOMPARE(items[0].sourcePath, QString("/games/kept.rom"));
  QCOMPARE(items[0].position, 0);
}

// ────────────────────────────────────────────────────────────────────────────
// Import / export tests
// ────────────────────────────────────────────────────────────────────────────

namespace {

// Drops the in-memory items table back to a known shape. PlaylistManager
// doesn't create or own this table — it's normally populated by
// DatabaseManager — but the M3U import path queries it to resolve paths to
// (uuid, path) pairs, so we stand up a minimal version on the same
// connection.
void seedItemsTable(QSqlDatabase db) {
  QSqlQuery q(db);
  q.exec("CREATE TABLE IF NOT EXISTS items (id INTEGER PRIMARY KEY, "
         "collection_uuid TEXT, path TEXT)");
  q.exec("DELETE FROM items");
}

void insertItem(QSqlDatabase db, const QString &uuid, const QString &path) {
  QSqlQuery q(db);
  q.prepare("INSERT INTO items (collection_uuid, path) VALUES (?, ?)");
  q.addBindValue(uuid);
  q.addBindValue(path);
  q.exec();
}

QSqlDatabase openSharedConnection() {
  // PlaylistManager opens the connection name "kartend_playlists_main" on
  // its own; we ride alongside via the same name to seed the items table.
  return QSqlDatabase::database("kartend_playlists_main");
}

} // namespace

void TestPlaylistManager::exportToJson_writesAllItemsAndRoundTrips() {
  auto created = m_pm->createPlaylist("Round Trip");
  QVERIFY(created.isOk());
  const QString id = created.value();
  m_pm->addItem(id, "uuid-a", "/games/a.rom");
  m_pm->addItem(id, "uuid-b", "/movies/b.mkv");

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString jsonPath = tmp.filePath("export.json");
  auto exported = m_pm->exportToJson(id, jsonPath);
  QVERIFY(exported.isOk());
  QCOMPARE(exported.value(), 2);

  // Re-import the exported file and assert all items survived with their
  // original (uuid, path) pairs preserved — this is the lossless round-trip
  // promise of the JSON format.
  auto reimport = m_pm->importFromJson(jsonPath, "Round Trip Copy");
  QVERIFY(reimport.isOk());
  const QString newId = reimport.value();

  const auto items = m_pm->loadItems(newId);
  QCOMPARE(items.size(), 2);
  QCOMPARE(items[0].sourceCollectionUuid, QString("uuid-a"));
  QCOMPARE(items[0].sourcePath, QString("/games/a.rom"));
  QCOMPARE(items[1].sourceCollectionUuid, QString("uuid-b"));
  QCOMPARE(items[1].sourcePath, QString("/movies/b.mkv"));

  // The override-name beat the embedded "Round Trip", confirming the
  // disambiguation path that lets users distinguish a re-imported copy.
  bool sawCopyName = false;
  for (const auto &row : m_pm->loadAll()) {
    if (row.id == newId && row.name == "Round Trip Copy") {
      sawCopyName = true;
    }
  }
  QVERIFY(sawCopyName);
}

void TestPlaylistManager::exportToJson_emptyPlaylistWritesEmptyArray() {
  const auto created = m_pm->createPlaylist("Empty playlist");
  QVERIFY(created.isOk());

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile file(tmp.filePath("empty.json"));
  const auto result = m_pm->exportToJson(created.value(), file.fileName());
  QVERIFY(result.isOk());
  QCOMPARE(result.value(), 0);

  QVERIFY(file.open(QIODevice::ReadOnly));
  const auto doc = QJsonDocument::fromJson(file.readAll()).object();
  QCOMPARE(doc.value("name").toString(), QString("Empty playlist"));
  QVERIFY(!doc.value("is_smart").toBool(true));
  QVERIFY(doc.value("items").isArray());
  QVERIFY(doc.value("items").toArray().isEmpty());
}

void TestPlaylistManager::exportToJson_deletedPlaylistPreservesDestination() {
  const auto created = m_pm->createPlaylist("Deleted playlist");
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->deletePlaylist(id));

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile file(tmp.filePath("existing.json"));
  const QByteArray original = "{\"name\":\"Original\"}\r\n";
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(file.write(original), original.size());
  QVERIFY(file.flush());
  file.close();

  const auto result = m_pm->exportToJson(id, file.fileName());
  QVERIFY(result.isError());
  QCOMPARE(result.error().code, ErrorUtils::ErrorCode::InvalidArgument);
  QCOMPARE(result.error().message, QString("Playlist not found"));
  QVERIFY(file.open(QIODevice::ReadOnly));
  QCOMPARE(file.readAll(), original);

  const QString fresh = tmp.filePath("fresh.json");
  QVERIFY(!QFile::exists(fresh));
  const auto create = m_pm->exportToJson(id, fresh);
  QVERIFY(create.hasErrorCode(ErrorUtils::ErrorCode::InvalidArgument));
  QCOMPARE(create.error().message, QString("Playlist not found"));
  QVERIFY(!QFile::exists(fresh));
}

void TestPlaylistManager::exportToM3U_writesExtendedFormatWithBasenameTitles() {
  auto created = m_pm->createPlaylist("Mix");
  const QString id = created.value();
  m_pm->addItem(id, "u", "/games/Sonic 2.gen");
  m_pm->addItem(id, "u", "/movies/Akira.mkv");

  QTemporaryDir tmp;
  const QString m3uPath = tmp.filePath("mix.m3u");
  auto result = m_pm->exportToM3U(id, m3uPath);
  QVERIFY(result.isOk());
  QCOMPARE(result.value(), 2);

  QFile f(m3uPath);
  QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
  const QString contents = QString::fromUtf8(f.readAll());
  // #EXTM3U on line 1 unlocks the extended-format path in most parsers; the
  // EXTINF/path pairs must follow in insertion order so the output stays
  // consistent with what the user sees in the grid.
  QVERIFY(contents.startsWith("#EXTM3U\n"));
  QVERIFY(contents.contains("#EXTINF:-1,Sonic 2"));
  QVERIFY(contents.contains("/games/Sonic 2.gen"));
  QVERIFY(contents.contains("#EXTINF:-1,Akira"));
  QVERIFY(contents.contains("/movies/Akira.mkv"));
}

void TestPlaylistManager::exportToM3U_deletedPlaylistPreservesDestination() {
  auto created = m_pm->createPlaylist("Deleted playlist");
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->deletePlaylist(id));

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString m3uPath = tmp.filePath("existing.m3u");
  const QByteArray original = "#EXTM3U\r\n/games/original.rom\r\n";
  QFile file(m3uPath);
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write(original), original.size());
  QVERIFY(file.flush());
  file.close();

  auto result = m_pm->exportToM3U(id, m3uPath);
  QVERIFY(!result.isOk());
  QCOMPARE(result.error().code, ErrorUtils::ErrorCode::InvalidArgument);
  QCOMPARE(result.error().message, QString("Playlist not found"));
  QVERIFY(file.open(QIODevice::ReadOnly));
  QCOMPARE(file.readAll(), original);

  const QString fresh = tmp.filePath("fresh.m3u");
  QVERIFY(!QFile::exists(fresh));
  const auto create = m_pm->exportToM3U(id, fresh);
  QVERIFY(create.hasErrorCode(ErrorUtils::ErrorCode::InvalidArgument));
  QCOMPARE(create.error().message, QString("Playlist not found"));
  QVERIFY(!QFile::exists(fresh));
}

void TestPlaylistManager::exportToM3U_emptyPlaylistWritesExtendedHeader() {
  auto created = m_pm->createPlaylist("Empty playlist");
  QVERIFY(created.isOk());

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString m3uPath = tmp.filePath("empty.m3u");
  auto result = m_pm->exportToM3U(created.value(), m3uPath);
  QVERIFY(result.isOk());
  QCOMPARE(result.value(), 0);

  QFile file(m3uPath);
  QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
  QCOMPARE(file.readLine(), QByteArray("#EXTM3U\n"));
  QVERIFY(file.atEnd());
}

void TestPlaylistManager::export_playlistLookupFailurePreservesDestination_data() {
  QTest::addColumn<bool>("asJson");
  QTest::addColumn<bool>("failAtExec");
  QTest::newRow("json-missing-column") << true << false;
  QTest::newRow("m3u-missing-column") << false << false;
  QTest::newRow("json-exec-error") << true << true;
  QTest::newRow("m3u-exec-error") << false << true;
}

void TestPlaylistManager::export_playlistLookupFailurePreservesDestination() {
  QFETCH(bool, asJson);
  QFETCH(bool, failAtExec);
  const auto created = m_pm->createPlaylist("Lookup failure");
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->addItem(id, "u", "/first.rom"));

  // Shadow only the manager's playlists table. Omit smart_filter or make reading it overflow.
  QSqlQuery q(openSharedConnection());
  const QString filterColumn = failAtExec ? ", abs(-9223372036854775808) AS smart_filter" : "";
  QVERIFY2(q.exec(QStringLiteral("CREATE TEMP VIEW playlists AS SELECT id, name, icon, "
                                 "parent_collection_uuid, reserved_kind, created_at, updated_at, "
                                 "is_smart%1 FROM main.playlists")
                      .arg(filterColumn)),
           qPrintable(q.lastError().text()));
  const auto dropView = qScopeGuard(
      [&] { QVERIFY2(q.exec("DROP VIEW temp.playlists"), qPrintable(q.lastError().text())); });

  const auto items = m_pm->loadItems(id);
  QCOMPARE(items.size(), 1);
  QCOMPARE(items.first().sourcePath, QString("/first.rom"));
  const QString lookup = "SELECT smart_filter FROM playlists WHERE id = ?";
  if (failAtExec) {
    QVERIFY(q.prepare(lookup));
    q.addBindValue(id);
    QVERIFY(!q.exec());
  } else {
    QVERIFY(!q.prepare(lookup));
  }
  QVERIFY(q.lastError().isValid());
  const QString diagnostic = q.lastError().databaseText();
  QVERIFY(!diagnostic.isEmpty());
  q.finish();

  const auto exportPlaylist = [&](const QString &path) {
    return asJson ? m_pm->exportToJson(id, path) : m_pm->exportToM3U(id, path);
  };
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString suffix = asJson ? ".json" : ".m3u";
  QFile existing(tmp.filePath("existing" + suffix));
  const QByteArray original = QByteArrayLiteral("original\0bytes\r\n");
  QVERIFY(existing.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(existing.write(original), original.size());
  QVERIFY(existing.flush());
  existing.close();

  const auto overwrite = exportPlaylist(existing.fileName());
  QVERIFY(overwrite.isError());
  QCOMPARE(overwrite.error().code, ErrorUtils::ErrorCode::DatabaseQueryFailed);
  QVERIFY(overwrite.error().details.contains(diagnostic));
  QVERIFY(existing.open(QIODevice::ReadOnly));
  QCOMPARE(existing.readAll(), original);

  const QString fresh = tmp.filePath("fresh" + suffix);
  QVERIFY(!QFile::exists(fresh));
  const auto create = exportPlaylist(fresh);
  QVERIFY(create.isError());
  QCOMPARE(create.error().code, ErrorUtils::ErrorCode::DatabaseQueryFailed);
  QVERIFY(create.error().details.contains(diagnostic));
  QVERIFY(!QFile::exists(fresh));
}

void TestPlaylistManager::export_itemReadFailurePreservesDestination_data() {
  QTest::addColumn<bool>("asJson");
  QTest::addColumn<int>("errorPosition");
  QTest::newRow("json-missing-table") << true << -1;
  QTest::newRow("m3u-missing-table") << false << -1;
  QTest::newRow("json-exec-error") << true << 0;
  QTest::newRow("m3u-exec-error") << false << 0;
  QTest::newRow("json-second-row-error") << true << 1;
  QTest::newRow("m3u-second-row-error") << false << 1;
}

void TestPlaylistManager::export_itemReadFailurePreservesDestination() {
  QFETCH(bool, asJson);
  QFETCH(int, errorPosition);
  const auto created = m_pm->createPlaylist("Read failure");
  QVERIFY(created.isOk());
  const QString id = created.value();
  QVERIFY(m_pm->addItem(id, "u", "/first.rom"));
  QVERIFY(m_pm->addItem(id, "u", "/second.rom"));

  QSqlQuery q(openSharedConnection());
  if (errorPosition < 0) {
    QVERIFY(q.exec("DROP TABLE playlist_items"));
  } else {
    // Keep the (playlist_id, position) index so ORDER BY can stream the rows.
    // A temporary sort could evaluate the overflow before returning the first item.
    QVERIFY(q.exec("ALTER TABLE playlist_items RENAME TO stored_items"));
    QVERIFY(q.exec(
        QStringLiteral(
            "CREATE VIEW playlist_items AS SELECT playlist_id, position, source_collection_uuid, "
            "CASE WHEN position = %1 THEN abs(-9223372036854775808) ELSE source_path END AS "
            "source_path, added_at FROM stored_items")
            .arg(errorPosition)));

    // Check the actual failure point with the same ordered read as the exporter.
    QVERIFY(q.prepare("SELECT position, source_collection_uuid, source_path, added_at "
                      "FROM playlist_items WHERE playlist_id = ? ORDER BY position"));
    q.addBindValue(id);
    if (errorPosition == 0) {
      QVERIFY(!q.exec());
    } else {
      QVERIFY(q.exec());
      QVERIFY(q.next());
      QCOMPARE(q.value(2).toString(), QString("/first.rom"));
      QVERIFY(!q.next());
    }
    QVERIFY(q.lastError().isValid());
    q.finish();
  }
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QCOMPARE(rows.first().id, id);
  QVERIFY(!rows.first().isSmart);

  const auto exportPlaylist = [&](const QString &path) {
    return asJson ? m_pm->exportToJson(id, path) : m_pm->exportToM3U(id, path);
  };
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString suffix = asJson ? ".json" : ".m3u";
  QFile existing(tmp.filePath("existing" + suffix));
  const QByteArray original = QByteArrayLiteral("original\0bytes\r\n");
  QVERIFY(existing.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(existing.write(original), original.size());
  QVERIFY(existing.flush());
  existing.close();

  const auto overwrite = exportPlaylist(existing.fileName());
  QVERIFY(overwrite.isError());
  QCOMPARE(overwrite.error().code, ErrorUtils::ErrorCode::DatabaseQueryFailed);
  QVERIFY(existing.open(QIODevice::ReadOnly));
  QCOMPARE(existing.readAll(), original);

  const QString fresh = tmp.filePath("fresh" + suffix);
  QVERIFY(!QFile::exists(fresh));
  const auto create = exportPlaylist(fresh);
  QVERIFY(create.isError());
  QCOMPARE(create.error().code, ErrorUtils::ErrorCode::DatabaseQueryFailed);
  QVERIFY(!QFile::exists(fresh));
  QVERIFY(m_pm->loadItems(id).isEmpty());
}

void TestPlaylistManager::importFromM3U_skipsUnresolvableEntries() {
  // Seed two items in the DB; the M3U file references three. The third
  // should be skipped and counted in outSkipped — the alternative ("store
  // as broken ref") would silently bloat the playlist with unresolvable
  // rows that the existence-checked fetch SQL never surfaces anyway.
  QSqlDatabase db = openSharedConnection();
  seedItemsTable(db);
  insertItem(db, "uuid-x", "/games/found1.rom");
  insertItem(db, "uuid-y", "/games/found2.rom");

  QTemporaryDir tmp;
  const QString m3uPath = tmp.filePath("input.m3u");
  QFile f(m3uPath);
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
  f.write("#EXTM3U\n");
  f.write("/games/found1.rom\n");
  f.write("/games/missing.rom\n");
  f.write("#EXTINF:-1,Found Two\n");
  f.write("/games/found2.rom\n");
  f.close();

  int skipped = -1;
  auto created = m_pm->importFromM3U(m3uPath, "Imported", &skipped);
  QVERIFY(created.isOk());
  QCOMPARE(skipped, 1);

  const auto items = m_pm->loadItems(created.value());
  QCOMPARE(items.size(), 2);
  // Resolved uuids come from the items table — confirms importFromM3U is
  // doing the path → uuid lookup rather than blindly storing empty uuids.
  QCOMPARE(items[0].sourceCollectionUuid, QString("uuid-x"));
  QCOMPARE(items[1].sourceCollectionUuid, QString("uuid-y"));
}

void TestPlaylistManager::importFromM3U_resolvesMultiCollectionPathDeterministically() {
  // Kartend-o84pt: a path present in more than one collection is ambiguous in
  // M3U (the format carries no collection identity). Import must resolve it
  // deterministically (lowest collection uuid via ORDER BY), not by SQLite row
  // order. Insert the higher uuid first so a naive LIMIT-1-by-rowid would pick
  // the wrong one.
  QSqlDatabase db = openSharedConnection();
  seedItemsTable(db);
  insertItem(db, "uuid-zeta", "/games/shared.rom");
  insertItem(db, "uuid-alpha", "/games/shared.rom");

  QTemporaryDir tmp;
  const QString m3uPath = tmp.filePath("dup.m3u");
  QFile f(m3uPath);
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
  f.write("#EXTM3U\n/games/shared.rom\n");
  f.close();

  auto created = m_pm->importFromM3U(m3uPath, "Imported");
  QVERIFY(created.isOk());
  const auto items = m_pm->loadItems(created.value());
  QCOMPARE(items.size(), 1);
  QCOMPARE(items[0].sourceCollectionUuid, QString("uuid-alpha")); // lowest uuid wins, deterministic
}

void TestPlaylistManager::importFromM3U_bomCrlfAndDuplicatesPreserveOrderAndCounts() {
  const QByteArray firstPathUtf8 = "/games/zo\xC3\xAB.rom";
  const QString firstPath = QString::fromUtf8(firstPathUtf8);
  const QString sharedPath = "/games/shared.rom";
  const auto db = openSharedConnection();
  seedItemsTable(db);
  // Neither insertion order nor sorting by path or UUID matches the file order.
  insertItem(db, "uuid-zeta", sharedPath);
  insertItem(db, "uuid-alpha", sharedPath);
  insertItem(db, "uuid-solo", firstPath);

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile file(tmp.filePath("mixed.m3u"));
  // Put the BOM on the first path, not a header, and leave the last path unterminated.
  const QByteArray contents =
      QByteArrayLiteral("\xEF\xBB\xBF") + firstPathUtf8 + "\r\n# duplicate\r\n\r\n" +
      firstPathUtf8 + "\r\nrelative/missing.rom\r\n#EXTINF:-1,Shared\r\n" + sharedPath.toUtf8();
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(file.write(contents), contents.size());
  QVERIFY(file.flush());
  file.close();

  const QString name = "Imported";
  int skipped = -1;
  int ambiguous = -1;
  const auto first = m_pm->importFromM3U(file.fileName(), name, &skipped, &ambiguous);
  QVERIFY(first.isOk());
  QCOMPARE(skipped, 1); // Only the unresolved relative path, not the duplicate.
  QCOMPARE(ambiguous, 1);

  const auto initialRows = m_pm->loadAll();
  QCOMPARE(initialRows.size(), 1);
  const auto &before = initialRows.first();
  QCOMPARE(before.id, first.value());
  QCOMPARE(before.name, name);
  const auto items = m_pm->loadItems(first.value());
  QCOMPARE(items.size(), 2);
  QCOMPARE(items[0].sourcePath, firstPath);
  QCOMPARE(items[0].sourceCollectionUuid, QString("uuid-solo"));
  QCOMPARE(items[0].position, 0);
  QCOMPARE(items[1].sourcePath, sharedPath);
  QCOMPARE(items[1].sourceCollectionUuid, QString("uuid-alpha"));
  QCOMPARE(items[1].position, 1);

  int skippedAgain = -1;
  int ambiguousAgain = -1;
  const auto second = m_pm->importFromM3U(file.fileName(), name, &skippedAgain, &ambiguousAgain);
  QVERIFY(second.isOk());
  QVERIFY(second.value() != first.value());
  QCOMPARE(skippedAgain, skipped);
  QCOMPARE(ambiguousAgain, ambiguous);

  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 2);
  // loadAll() does not guarantee row order.
  const int originalIndex = rows[0].id == first.value() ? 0 : 1;
  const auto &original = rows[originalIndex];
  const auto &copy = rows[1 - originalIndex];
  QCOMPARE(copy.id, second.value());
  QCOMPARE(copy.name, name);
  QCOMPARE(original.id, before.id);
  QCOMPARE(original.name, before.name);
  QCOMPARE(original.icon, before.icon);
  QCOMPARE(original.parentCollectionUuid, before.parentCollectionUuid);
  QCOMPARE(original.reservedKind, before.reservedKind);
  QCOMPARE(original.createdAt, before.createdAt);
  QCOMPARE(original.updatedAt, before.updatedAt);
  QCOMPARE(original.isSmart, before.isSmart);
  QCOMPARE(original.smartFilterJson, before.smartFilterJson);

  for (const auto &id : {first.value(), second.value()}) {
    const auto reloaded = m_pm->loadItems(id);
    QCOMPARE(reloaded.size(), items.size());
    for (qsizetype i = 0; i < items.size(); ++i) {
      QCOMPARE(reloaded[i].sourcePath, items[i].sourcePath);
      QCOMPARE(reloaded[i].sourceCollectionUuid, items[i].sourceCollectionUuid);
      QCOMPARE(reloaded[i].position, items[i].position);
      if (id == first.value()) {
        QCOMPARE(reloaded[i].addedAt, items[i].addedAt);
      }
    }
  }
}

void TestPlaylistManager::importFromM3U_lookupFailureLeavesPlaylistsUnchanged_data() {
  QTest::addColumn<bool>("failAtExec");
  QTest::newRow("missing-items-table") << false;
  QTest::newRow("sqlite-execution-error") << true;
}

void TestPlaylistManager::importFromM3U_lookupFailureLeavesPlaylistsUnchanged() {
  QFETCH(bool, failAtExec);
  const auto existing = m_pm->createPlaylist("Existing");
  QVERIFY(existing.isOk());
  QVERIFY(m_pm->addItem(existing.value(), "uuid-existing", "/games/existing.rom"));

  QSqlQuery q(openSharedConnection());
  QVERIFY(q.exec("DROP TABLE IF EXISTS items"));
  if (failAtExec) {
    // SQLite accepts the view at prepare time, then raises integer overflow when queried.
    QVERIFY(q.exec("CREATE VIEW items AS SELECT '/games/lookup.rom' AS path, "
                   "abs(-9223372036854775808) AS collection_uuid"));
  }

  const QString countRows = "SELECT (SELECT COUNT(*) FROM playlists), "
                            "(SELECT COUNT(*) FROM playlist_items)";
  QVERIFY(q.exec(countRows));
  QVERIFY(q.next());
  const int playlistCount = q.value(0).toInt();
  const int itemCount = q.value(1).toInt();
  q.finish();
  QCOMPARE(playlistCount, 1);
  QCOMPARE(itemCount, 1);

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString m3uPath = tmp.filePath("lookup.m3u");
  QFile f(m3uPath);
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
  const QByteArray contents = "#EXTM3U\n/games/lookup.rom\n";
  QCOMPARE(f.write(contents), contents.size());
  QVERIFY(f.flush());
  f.close();

  QSignalSpy changed(m_pm, &PlaylistManager::playlistsChanged);
  int skipped = -1;
  int ambiguous = -1;
  const auto result = m_pm->importFromM3U(m3uPath, "Imported", &skipped, &ambiguous);
  QVERIFY(result.isError());
  QCOMPARE(result.error().code, ErrorUtils::ErrorCode::DatabaseQueryFailed);
  QCOMPARE(skipped, 0);
  QCOMPARE(ambiguous, 0);
  QCOMPARE(changed.count(), 0);

  QVERIFY(q.exec(countRows));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toInt(), playlistCount);
  QCOMPARE(q.value(1).toInt(), itemCount);
}

void TestPlaylistManager::importFromM3U_skipsLookupWhenNoPathIsEligible() {
  QSqlQuery q(openSharedConnection());
  QVERIFY(q.exec("DROP TABLE IF EXISTS items"));

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString m3uPath = tmp.filePath("playlist.m3u");
  const QByteArray header = "#EXTM3U\n\n";
  const QList<QByteArray> entries = {QByteArray(), "/" + QByteArray(4096, 'a') + '\n'};
  for (const auto &entry : entries) {
    QFile f(m3uPath);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    const QByteArray contents = header + entry;
    QCOMPARE(f.write(contents), contents.size());
    QVERIFY(f.flush());
    f.close();

    int skipped = -1;
    int ambiguous = -1;
    const auto result = m_pm->importFromM3U(m3uPath, QString(), &skipped, &ambiguous);
    QVERIFY(result.isOk());
    QCOMPARE(skipped, entry.isEmpty() ? 0 : 1);
    QCOMPARE(ambiguous, 0);
    QVERIFY(m_pm->loadItems(result.value()).isEmpty());
  }
}

void TestPlaylistManager::importFromJson_rejectsMissingVersion() {
  QTemporaryDir tmp;
  const QString jsonPath = tmp.filePath("bad.json");
  QFile f(jsonPath);
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write(R"({"name": "No Version", "items": []})");
  f.close();

  // Without kartend_playlist_version, we can't know the schema shape — bail
  // rather than guess, so a future schema bump catches stale tooling
  // explicitly instead of silently accepting incompatible data.
  auto result = m_pm->importFromJson(jsonPath);
  QVERIFY(result.isError());
  QCOMPARE(m_pm->loadAll().size(), 0);
}

void TestPlaylistManager::importFromJson_isAtomicAndDedupsDuplicates() {
  // Kartend-fd7xl: items now import inside a single transaction; duplicate
  // (uuid,path) entries collapse to one (matching addItem's idempotent skip)
  // and empty-path entries are dropped, with insertion order preserved.
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString jsonPath = tmp.filePath("dup.json");
  QFile f(jsonPath);
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write(R"({
    "kartend_playlist_version": 1,
    "name": "Dups",
    "items": [
      {"source_collection_uuid": "uuid-a", "source_path": "/games/a.rom"},
      {"source_collection_uuid": "uuid-b", "source_path": "/movies/b.mkv"},
      {"source_collection_uuid": "uuid-a", "source_path": "/games/a.rom"},
      {"source_collection_uuid": "", "source_path": ""}
    ]
  })");
  f.close();

  auto result = m_pm->importFromJson(jsonPath, "Dups Copy");
  QVERIFY(result.isOk());

  const auto items = m_pm->loadItems(result.value());
  QCOMPARE(items.size(), 2); // duplicate and empty-path entries dropped
  QCOMPARE(items[0].sourceCollectionUuid, QString("uuid-a"));
  QCOMPARE(items[0].sourcePath, QString("/games/a.rom"));
  QCOMPARE(items[1].sourceCollectionUuid, QString("uuid-b"));
  QCOMPARE(items[1].sourcePath, QString("/movies/b.mkv"));
}

void TestPlaylistManager::importFromJson_itemsWithoutSourceCollection_data() {
  QTest::addColumn<QByteArray>("contents");
  QTest::addColumn<QStringList>("paths");
  QTest::addColumn<QStringList>("uuids");
  QTest::addColumn<int>("expectedSkipped");

  const QByteArray distinctPaths = R"({
    "kartend_playlist_version": 2,
    "name": "Mixed sources",
    "items": [
      {"source_collection_uuid": "uuid-A", "source_path": "/z.rom"},
      {"source_path": "/missing.rom"},
      {"source_collection_uuid": null, "source_path": "/null.rom"},
      {"source_collection_uuid": "", "source_path": "/empty.rom"},
      {"source_collection_uuid": "uuid-B", "source_path": "/a.rom"}
    ]
  })";
  QTest::newRow("distinct-paths") << distinctPaths
                                  << QStringList{"/z.rom", "/missing.rom", "/null.rom",
                                                 "/empty.rom", "/a.rom"}
                                  << QStringList{"uuid-A", "", "", "", "uuid-B"} << 0;

  const QByteArray samePath = R"({
    "kartend_playlist_version": 1,
    "name": "Shared path",
    "items": [
      {"source_path": "/shared.rom"},
      {"source_collection_uuid": "uuid-A", "source_path": "/shared.rom"},
      {"source_collection_uuid": null, "source_path": "/shared.rom"},
      {"source_collection_uuid": "", "source_path": "/shared.rom"},
      {"source_collection_uuid": "uuid-A\n", "source_path": "/shared.rom"}
    ]
  })";
  QTest::newRow("same-path") << samePath << QStringList{"/shared.rom", "/shared.rom", "/shared.rom"}
                             << QStringList{"", "uuid-A", "uuid-A\n"} << 2;
}

void TestPlaylistManager::importFromJson_itemsWithoutSourceCollection() {
  QFETCH(QByteArray, contents);
  QFETCH(QStringList, paths);
  QFETCH(QStringList, uuids);
  QFETCH(int, expectedSkipped);
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile file(tmp.filePath("items.json"));
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(file.write(contents), contents.size());
  QVERIFY(file.flush());
  file.close();

  int skipped = -1;
  const auto imported = m_pm->importFromJson(file.fileName(), QString(), &skipped);
  QVERIFY(imported.isOk());
  QCOMPARE(skipped, expectedSkipped);
  const auto items = m_pm->loadItems(imported.value());
  QCOMPARE(items.size(), paths.size());
  QCOMPARE(items.size(), uuids.size());
  for (qsizetype i = 0; i < items.size(); ++i) {
    QCOMPARE(items[i].position, i);
    QCOMPARE(items[i].sourcePath, paths[i]);
    QCOMPARE(items[i].sourceCollectionUuid, uuids[i]);
  }

  // QString comparisons alone cannot distinguish SQL NULL from empty TEXT.
  QSqlQuery stored(openSharedConnection());
  QVERIFY(stored.prepare(
      "SELECT COUNT(*) FROM playlist_items WHERE playlist_id = ? "
      "AND typeof(source_collection_uuid) = 'text' AND source_collection_uuid = ''"));
  stored.addBindValue(imported.value());
  QVERIFY(stored.exec() && stored.next());
  QCOMPARE(stored.value(0).toInt(), uuids.count(QStringLiteral("")));
}

void TestPlaylistManager::importFromM3U_rollsBackWhenSecondItemInsertFails() {
  const auto db = openSharedConnection();
  seedItemsTable(db);
  insertItem(db, "uuid-a", "/games/a.rom");
  insertItem(db, "uuid-b", "/games/b.rom");

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile file(tmp.filePath("rollback.m3u"));
  const QByteArray contents = "#EXTM3U\n/games/a.rom\n/games/b.rom\n";
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write(contents), contents.size());
  QVERIFY(file.flush());
  file.close();

  verifyImportRollback([&] { return m_pm->importFromM3U(file.fileName(), "Failed Import"); });
  if (QTest::currentTestFailed()) {
    return;
  }
}

void TestPlaylistManager::importFromJson_rollsBackWhenSecondItemInsertFails() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile file(tmp.filePath("rollback.json"));
  const QByteArray contents = R"({
    "kartend_playlist_version": 1,
    "name": "Failed Import",
    "items": [
      {"source_collection_uuid": "uuid-a", "source_path": "/games/a.rom"},
      {"source_collection_uuid": "uuid-b", "source_path": "/games/b.rom"}
    ]
  })";
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write(contents), contents.size());
  QVERIFY(file.flush());
  file.close();

  verifyImportRollback([&] { return m_pm->importFromJson(file.fileName()); });
  if (QTest::currentTestFailed()) {
    return;
  }
}

void TestPlaylistManager::verifyImportRollback(
    const std::function<ErrorUtils::Result<QString>()> &import) {
  const auto existing = m_pm->createPlaylist("Existing");
  QVERIFY(existing.isOk());
  QVERIFY(m_pm->addItem(existing.value(), "uuid-existing", "/games/keep-a.rom"));
  QVERIFY(m_pm->addItem(existing.value(), "uuid-existing", "/games/keep-b.rom"));

  QSqlQuery q(openSharedConnection());
  const auto snapshot = [&](QList<QVariantList> &rows) {
    if (!q.exec("SELECT p.*, i.* FROM playlists p "
                "LEFT JOIN playlist_items i ON i.playlist_id = p.id "
                "ORDER BY p.id, i.position")) {
      QTest::qFail(qPrintable(q.lastError().text()), __FILE__, __LINE__);
      return false;
    }
    const int columns = q.record().count();
    while (q.next()) {
      QVariantList row;
      for (int column = 0; column < columns; ++column) {
        row.append(q.value(column));
      }
      rows.append(row);
    }
    if (q.lastError().isValid()) {
      QTest::qFail(qPrintable(q.lastError().text()), __FILE__, __LINE__);
      return false;
    }
    q.finish();
    return true;
  };
  QList<QVariantList> before;
  if (!snapshot(before)) {
    return;
  }
  QCOMPARE(before.size(), 2);

  const auto dropInsertTrigger = qScopeGuard([&] {
    QVERIFY2(q.exec("DROP TRIGGER IF EXISTS fail_second_import_item"),
             qPrintable(q.lastError().text()));
  });
  QVERIFY2(q.exec(R"(
    CREATE TRIGGER fail_second_import_item BEFORE INSERT ON playlist_items
    WHEN NEW.playlist_id IN (SELECT id FROM playlists WHERE name = 'Failed Import')
      AND (SELECT COUNT(*) FROM playlist_items WHERE playlist_id = NEW.playlist_id) = 1
    BEGIN
      SELECT RAISE(ABORT, 'injected second import item failure');
    END
  )"),
           qPrintable(q.lastError().text()));

  // Require rollback before cleanup, so ON DELETE CASCADE cannot hide a leftover item.
  const auto dropDeleteTrigger = qScopeGuard([&] {
    QVERIFY2(q.exec("DROP TRIGGER IF EXISTS require_empty_import_playlist"),
             qPrintable(q.lastError().text()));
  });
  QVERIFY2(q.exec(R"(
    CREATE TRIGGER require_empty_import_playlist BEFORE DELETE ON playlists
    WHEN OLD.name = 'Failed Import'
      AND EXISTS (SELECT 1 FROM playlist_items WHERE playlist_id = OLD.id)
    BEGIN
      SELECT RAISE(ABORT, 'import items still present at playlist cleanup');
    END
  )"),
           qPrintable(q.lastError().text()));

  const auto result = import();
  if (QTest::currentTestFailed()) {
    return;
  }
  QVERIFY(result.isError());
  QCOMPARE(result.error().code, ErrorUtils::ErrorCode::DatabaseQueryFailed);
  QVERIFY2(result.error().details.contains("injected second import item failure"),
           qPrintable(result.error().details));

  QVERIFY2(q.exec("SELECT (SELECT COUNT(*) FROM playlists WHERE name = 'Failed Import'), "
                  "(SELECT COUNT(*) FROM playlist_items i "
                  " WHERE NOT EXISTS (SELECT 1 FROM playlists p WHERE p.id = i.playlist_id))"),
           qPrintable(q.lastError().text()));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toInt(), 0);
  QCOMPARE(q.value(1).toInt(), 0);
  q.finish();

  QList<QVariantList> after;
  if (!snapshot(after)) {
    return;
  }
  QCOMPARE(after, before);
}

void TestPlaylistManager::createSmartPlaylist_persistsFlagAndFilter() {
  SmartFilter::Filter filter;
  filter.kind = SmartFilter::Kind::TopPlayed;
  filter.limit = 25;

  auto created = m_pm->createSmartPlaylist("Top 25", {SmartFilter::MatchMode::All, {filter}});
  QVERIFY(created.isOk());
  const QString id = created.value();

  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QVERIFY(rows.first().isSmart);
  QVERIFY(!rows.first().smartFilterJson.isEmpty());

  // The serialized filter must round-trip back through loadSmartFilter.
  auto loaded = m_pm->loadSmartFilter(id);
  QVERIFY(loaded.isOk());
  QCOMPARE(loaded.value().rules.size(), 1);
  QCOMPARE(static_cast<int>(loaded.value().rules[0].kind),
           static_cast<int>(SmartFilter::Kind::TopPlayed));
  QCOMPARE(loaded.value().rules[0].limit, 25);
}

void TestPlaylistManager::updateSmartFilter_changesPersistedJson() {
  SmartFilter::Filter initial;
  initial.kind = SmartFilter::Kind::RecentlyLaunched;
  initial.limit = 10;
  auto created = m_pm->createSmartPlaylist("Recents", {SmartFilter::MatchMode::All, {initial}});
  QVERIFY(created.isOk());
  const QString id = created.value();

  SmartFilter::Filter updated;
  updated.kind = SmartFilter::Kind::ByExtension;
  updated.extensions = {"mp4", "mkv"};
  QVERIFY(m_pm->updateSmartFilter(id, {SmartFilter::MatchMode::All, {updated}}));

  auto reloaded = m_pm->loadSmartFilter(id);
  QVERIFY(reloaded.isOk());
  QCOMPARE(reloaded.value().rules.size(), 1);
  QCOMPARE(static_cast<int>(reloaded.value().rules[0].kind),
           static_cast<int>(SmartFilter::Kind::ByExtension));
  QCOMPARE(reloaded.value().rules[0].extensions, QStringList({"mp4", "mkv"}));
}

void TestPlaylistManager::loadSmartFilter_rejectsStaticPlaylist() {
  // Static playlists carry no filter; the API surfaces an error so the
  // caller can avoid showing an empty Edit dialog rather than fabricating
  // a default filter.
  auto created = m_pm->createPlaylist("Static");
  QVERIFY(created.isOk());
  auto loaded = m_pm->loadSmartFilter(created.value());
  QVERIFY(loaded.isError());
}

void TestPlaylistManager::exportImportSmartPlaylist_roundTripsViaV2Json() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());

  SmartFilter::Filter filter;
  filter.kind = SmartFilter::Kind::NeverPlayed;
  filter.limit = 8;
  auto created = m_pm->createSmartPlaylist("Untouched", {SmartFilter::MatchMode::All, {filter}});
  QVERIFY(created.isOk());

  const QString jsonPath = tmp.filePath("untouched.json");
  auto exported = m_pm->exportToJson(created.value(), jsonPath);
  QVERIFY(exported.isOk());

  // Sniff the on-disk shape: v2 emits is_smart + smart_filter at the top
  // level so a downstream tool can route without parsing the items list.
  QFile f(jsonPath);
  QVERIFY(f.open(QIODevice::ReadOnly));
  const auto doc = QJsonDocument::fromJson(f.readAll());
  f.close();
  QVERIFY(doc.isObject());
  const auto root = doc.object();
  QCOMPARE(root.value("kartend_playlist_version").toInt(), 2);
  QVERIFY(root.value("is_smart").toBool(false));
  QVERIFY(!root.value("smart_filter").toString().isEmpty());

  // Round-trip: import the file under a new name and verify the smart
  // flag survives along with the filter contents.
  auto reimported = m_pm->importFromJson(jsonPath, "Untouched (Copy)");
  QVERIFY(reimported.isOk());
  const QString newId = reimported.value();
  auto reloaded = m_pm->loadSmartFilter(newId);
  QVERIFY(reloaded.isOk());
  QCOMPARE(reloaded.value().rules.size(), 1);
  QCOMPARE(static_cast<int>(reloaded.value().rules[0].kind),
           static_cast<int>(SmartFilter::Kind::NeverPlayed));
  QCOMPARE(reloaded.value().rules[0].limit, 8);
}

void TestPlaylistManager::multiRuleSmartPlaylist_survivesStoreAndJsonRoundTrip() {
  // Kartend-8pn2w. A composed playlist used to lose every rule but the
  // first, and to do it SILENTLY: the wire format mirrors rule[0] into the
  // legacy top-level fields precisely so an older build can still read the
  // playlist, which meant the single-Filter parse on the store and import
  // paths succeeded and quietly dropped the rest.
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());

  SmartFilter::Filter neverPlayed;
  neverPlayed.kind = SmartFilter::Kind::NeverPlayed;
  neverPlayed.limit = 8;
  SmartFilter::Filter pdfs;
  pdfs.kind = SmartFilter::Kind::ByExtension;
  pdfs.extensions = {"pdf"};
  const SmartFilter::FilterSet composed{SmartFilter::MatchMode::All, {neverPlayed, pdfs}};

  auto created = m_pm->createSmartPlaylist("Unread PDFs", composed);
  QVERIFY(created.isOk());

  // Straight out of the database first: both rules and the match mode.
  auto loaded = m_pm->loadSmartFilter(created.value());
  QVERIFY(loaded.isOk());
  QCOMPARE(loaded.value().rules.size(), 2);
  QCOMPARE(static_cast<int>(loaded.value().match), static_cast<int>(SmartFilter::MatchMode::All));
  QCOMPARE(static_cast<int>(loaded.value().rules[1].kind),
           static_cast<int>(SmartFilter::Kind::ByExtension));
  QCOMPARE(loaded.value().rules[1].extensions, QStringList{"pdf"});

  // …then through a v2 JSON export/import, which is the path that was
  // flattening. Any is a deliberate non-default so a match mode reset to
  // the All default would show up as a failure rather than a coincidence.
  const SmartFilter::FilterSet anyOf{SmartFilter::MatchMode::Any, {neverPlayed, pdfs}};
  QVERIFY(m_pm->updateSmartFilter(created.value(), anyOf));
  const QString jsonPath = tmp.filePath("unread.json");
  QVERIFY(m_pm->exportToJson(created.value(), jsonPath).isOk());

  auto reimported = m_pm->importFromJson(jsonPath, "Unread PDFs (Copy)");
  QVERIFY(reimported.isOk());
  auto reloaded = m_pm->loadSmartFilter(reimported.value());
  QVERIFY(reloaded.isOk());
  QCOMPARE(reloaded.value().rules.size(), 2);
  QCOMPARE(static_cast<int>(reloaded.value().match), static_cast<int>(SmartFilter::MatchMode::Any));
  QCOMPARE(static_cast<int>(reloaded.value().rules[0].kind),
           static_cast<int>(SmartFilter::Kind::NeverPlayed));
  QCOMPARE(reloaded.value().rules[0].limit, 8);
  QCOMPARE(reloaded.value().rules[1].extensions, QStringList{"pdf"});
}

void TestPlaylistManager::importV1Json_stillCreatesStaticPlaylist() {
  // A pre-v2 export has no is_smart field. The importer must keep
  // accepting these as static playlists rather than rejecting them — the
  // user's existing JSON files on disk (and any third-party-tool output
  // matching v1) need to keep working through the upgrade.
  QTemporaryDir tmp;
  const QString jsonPath = tmp.filePath("v1.json");
  QFile f(jsonPath);
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write(R"({"kartend_playlist_version": 1,
              "name": "Old style",
              "icon": "",
              "parent_collection_uuid": "",
              "items": []})");
  f.close();

  auto result = m_pm->importFromJson(jsonPath);
  QVERIFY(result.isOk());
  const auto rows = m_pm->loadAll();
  QCOMPARE(rows.size(), 1);
  QVERIFY(!rows.first().isSmart);
}

QTEST_MAIN(TestPlaylistManager)
#include "test_playlistmanager.moc"
