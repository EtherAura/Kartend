#include "test_playlistresync.h"

#include "applicationcontext.h"
#include "applicationmanager.h"
#include "collection/collectionconfig.h"
#include "collection/typehelpers.h"
#include "detailspanemanager.h"
#include "mainwindow.h"
#include "mainwindowfixture.h"
#include "mocks/mockedmainwindowfixture.h"
#include "navigationmanager.h"
#include "playlistmanager.h"
#include "scrollmanager.h"
#include "settingsmanager.h"

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

namespace {

int favoritesConfigCount(const QList<CollectionConfig> &collections) {
  int count = 0;
  for (const CollectionConfig &cfg : collections) {
    if (cfg.isPlaylist && cfg.playlistReservedKind == QStringLiteral("favorites")) {
      ++count;
    }
  }
  return count;
}

int favoritesRowCount(PlaylistManager *pm) {
  int count = 0;
  const auto rows = pm->loadAll();
  for (const auto &row : rows) {
    if (row.reservedKind == QStringLiteral("favorites")) {
      ++count;
    }
  }
  return count;
}

CollectionConfig videoCollection(const QString &name, const QTemporaryDir &media) {
  QFile clip(media.filePath(QStringLiteral("clip.mp4")));
  if (!media.isValid() || !clip.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
      clip.write("clip") != 4) {
    qFatal("Failed to create the test collection's clip");
  }
  CollectionConfig cfg;
  cfg.name = name;
  cfg.type = QStringLiteral("video");
  cfg.mediaDirectory = media.path();
  cfg.extensions = {QStringLiteral("mp4")};
  // Use the directory signature to avoid repeated scans on subsecond mtimes.
  cfg.folderBrowsing.includeContentSubfolders = true;
  return cfg;
}

void seedCollectionA(const QTemporaryDir &media) {
  ApplicationContext ctx;
  SettingsManager settings(&ctx);
  if (settings.saveCollections({videoCollection(QStringLiteral("A"), media)}).isError()) {
    qFatal("Failed to seed collection A");
  }
}

} // namespace

// Kartend-e120j: on a first run the wizard gates the deferred startup resync,
// but setupUI wires playlistsChanged -> resyncPlaylistCollections regardless.
// The first resync that actually executes then re-enters itself: its
// ensureFavoritesPlaylist() creates the reserved row and synchronously emits
// playlistsChanged, the wired handler runs a nested resync that appends a
// Favorites config, and the outer pass appends a second one. This test
// recreates that wiring topology directly — signal connected, favorites row
// absent, then one resync call — and requires the synthesized config to come
// out exactly once.
void TestPlaylistResync::reentrantPlaylistsChanged_doesNotDuplicateFavorites() {
  CollectionConfig shell;
  shell.name = QStringLiteral("Shell");
  KartendTest::MockedMainWindowFixture fixture({shell});
  MainWindow *win = fixture.window();
  QVERIFY(win);

  PlaylistManager *pm = win->applicationManager()->getPlaylistManager();
  QVERIFY(pm);

  // Preconditions that make the re-entry reachable: the reserved row must not
  // exist yet (so ensureFavoritesPlaylist inserts and emits), and no resync
  // may have run (the deferred startup singleShot has not fired — the event
  // loop was never pumped). If either fails, the test is no longer exercising
  // the first-run path and must be rethought, not relaxed.
  QCOMPARE(favoritesRowCount(pm), 0);
  QCOMPARE(favoritesConfigCount(win->collections()), 0);

  // Mirror the production playlistsChanged -> resync edge from setupUI.
  QObject::connect(pm, &PlaylistManager::playlistsChanged, win,
                   [win]() { win->resyncPlaylistCollections(); });

  win->resyncPlaylistCollections();

  QCOMPARE(favoritesRowCount(pm), 1);
  QCOMPARE(favoritesConfigCount(win->collections()), 1);

  // A follow-up resync (any later playlist edit lands here) must stay stable.
  win->resyncPlaylistCollections();
  QCOMPARE(favoritesConfigCount(win->collections()), 1);
}

void TestPlaylistResync::favoritesChanges_keepNewLibraryActive() {
  QTemporaryDir first;
  QTemporaryDir added;
  KartendTest::MainWindowFixture fixture([&] { seedCollectionA(first); });
  auto *win = fixture.window();
  auto *pm = win->applicationManager()->getPlaylistManager();
  auto *details = win->applicationManager()->getDetailsPaneManager();
  auto *scroll = win->applicationManager()->getScrollManager();
  auto *tree = win->findChild<QTreeWidget *>(QStringLiteral("collectionTreeWidget"));
  QVERIFY(pm && details && scroll && tree);

  // Let startup load A and wire the production playlistsChanged connection.
  const QString firstPath = first.filePath(QStringLiteral("clip.mp4"));
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{firstPath}, 30000);
  const QString favorites = pm->favoritesPlaylistId();
  QVERIFY(!favorites.isEmpty());
  QCOMPARE(win->collections().size(), 2);
  QCOMPARE(win->m_currentCollectionIndex, 0);
  QCOMPARE(win->collections().at(0).name, QStringLiteral("A"));
  QCOMPARE(favoritesConfigCount(win->collections()), 1);
  QCOMPARE(win->collections().at(1).playlistId, favorites);

  const auto b = videoCollection(QStringLiteral("B"), added);
  const QString path = added.filePath(QStringLiteral("clip.mp4"));
  const QString uuid = CollectionUtils::computeCollectionUuid(b);
  win->appendCollectionAndPersist(b, /*navigate=*/true);
  QTRY_COMPARE_WITH_TIMEOUT(scroll->getFilePaths(), QStringList{path}, 30000);
  QCOMPARE(win->collections().size(), 3);
  QCOMPARE(win->collections().at(1).playlistId, favorites);
  QCOMPARE(win->collections().at(2).mediaDirectory, b.mediaDirectory);
  QCOMPARE(win->m_currentCollectionIndex, 2);
  QCOMPARE(details->currentCollectionIndex(), 2);
  details->updateSidebarMetadata(path, QStringLiteral("clip"));
  details->refreshSidebarMetadataImmediate();
  QCOMPARE(details->currentItemContext().owningIndex, 2);

  QSignalSpy changed(pm, &PlaylistManager::playlistsChanged);
  QVERIFY(changed.isValid());
  for (bool adding : {true, false}) {
    if (adding) {
      QVERIFY(pm->addItem(favorites, uuid, path));
    } else {
      QVERIFY(pm->removeItem(favorites, uuid, path));
    }
    // The toggle handler reads the index immediately after the signal returns.
    QCOMPARE(changed.size(), adding ? 1 : 2);
    const int active = win->m_currentCollectionIndex;
    QCOMPARE(active, 1);
    QCOMPARE(win->collections().size(), 3);
    QVERIFY(!win->collections().at(active).isPlaylist);
    QCOMPARE(win->collections().at(active).mediaDirectory, b.mediaDirectory);
    QCOMPARE(win->getHierarchyCache().collectionUuid(active), uuid);
    QCOMPARE(win->getHierarchyCache().uuidToCollectionIndex(uuid), active);
    QCOMPARE(details->currentCollectionIndex(), active);
    QCOMPARE(details->currentItemContext().owningIndex, active);
    QVERIFY(tree->currentItem());
    QCOMPARE(tree->currentItem()->text(0), b.name);
    QCOMPARE(scroll->getFilePaths(), QStringList{path});
    QCOMPARE(favoritesConfigCount(win->collections()), 1);
    QCOMPARE(win->collections().at(2).playlistId, favorites);
    QCOMPARE(favoritesRowCount(pm), 1);
    const auto items = pm->loadItems(favorites);
    QCOMPARE(items.size(), adding ? 1 : 0);
    if (adding) {
      QCOMPARE(items.first().sourceCollectionUuid, uuid);
      QCOMPARE(items.first().sourcePath, path);
    }
  }
}

void TestPlaylistResync::realChild_keepsParentAndSelectionDespiteDuplicateName() {
  QTemporaryDir first;
  QTemporaryDir added;
  KartendTest::MainWindowFixture fixture([&] { seedCollectionA(first); });
  auto *win = fixture.window();
  auto *pm = win->applicationManager()->getPlaylistManager();
  QTRY_COMPARE(favoritesConfigCount(win->collections()), 1);
  const auto other = pm->createPlaylist(QStringLiteral("Other"));
  QVERIFY(!other.isError());

  // Two playlists precede the parent. The child shares its name with the first root.
  CollectionConfig parent;
  parent.name = QStringLiteral("Parent");
  win->appendCollectionAndPersist(parent, false);
  auto child = videoCollection(QStringLiteral("A"), added);
  child.parentCollectionIndex = 3;
  child.isSubcollection = true;
  win->appendCollectionAndPersist(child, true);
  QCOMPARE(win->m_currentCollectionIndex, 4);
  QCOMPARE(win->getHierarchyCache().directChildren(3), QList<int>{4});

  QVERIFY(pm->renamePlaylist(other.value(), QStringLiteral("Renamed")));
  QCOMPARE(win->m_currentCollectionIndex, 2);
  QCOMPARE(win->collections().size(), 5);
  QCOMPARE(win->collections().at(2).mediaDirectory, child.mediaDirectory);
  QVERIFY(win->collections().at(2).isSubcollection);
  QCOMPARE(win->collections().at(2).parentCollectionIndex, 1);
  QCOMPARE(win->collections().at(1).name, parent.name);
  QCOMPARE(win->getHierarchyCache().directChildren(1), QList<int>{2});
}

void TestPlaylistResync::activePlaylist_followsIdUntilDeleted() {
  QTemporaryDir first;
  QTemporaryDir added;
  KartendTest::MainWindowFixture fixture([&] { seedCollectionA(first); });
  auto *win = fixture.window();
  auto *pm = win->applicationManager()->getPlaylistManager();
  auto *details = win->applicationManager()->getDetailsPaneManager();
  QTRY_COMPARE(favoritesConfigCount(win->collections()), 1);
  const auto created = pm->createPlaylist(QStringLiteral("Later"));
  QVERIFY(!created.isError());
  QCOMPARE(win->collections().size(), 3);
  // Set up the active playlist directly: it has no media directory for
  // showCollectionItems' filesystem validation. loadAll order is unspecified.
  const int index = win->collections().at(1).playlistId == created.value() ? 1 : 2;
  QCOMPARE(win->collections().at(index).playlistId, created.value());
  win->m_currentCollectionIndex = index;
  details->applySidebarStateForCollection(index);
  win->appendCollectionAndPersist(videoCollection(QStringLiteral("B"), added), false);
  QCOMPARE(win->m_currentCollectionIndex, index);

  // Rename to the other playlist's name: only the ID identifies this playlist.
  QVERIFY(pm->renamePlaylist(created.value(), QStringLiteral("Favorites")));
  const int active = win->m_currentCollectionIndex;
  QVERIFY(active >= 2 && active < win->collections().size());
  QCOMPARE(win->collections().at(active).playlistId, created.value());
  QCOMPARE(win->collections().at(active).name, QStringLiteral("Favorites"));
  QCOMPARE(details->currentCollectionIndex(), active);

  QVERIFY(pm->deletePlaylist(created.value()));
  QCOMPARE(win->m_currentCollectionIndex, 0);
  QCOMPARE(details->currentCollectionIndex(), 0);
  QCOMPARE(win->collections().at(0).name, QStringLiteral("A"));
  QCOMPARE(win->collections().size(), 3);
  QCOMPARE(favoritesConfigCount(win->collections()), 1);
}

void TestPlaylistResync::home_staysUnselected() {
  QTemporaryDir first;
  KartendTest::MainWindowFixture fixture([&] { seedCollectionA(first); });
  auto *win = fixture.window();
  QTRY_COMPARE(favoritesConfigCount(win->collections()), 1);
  win->applicationManager()->getNavigationManager()->loadRootView();
  QCOMPARE(win->m_currentCollectionIndex, -1);
  auto *pm = win->applicationManager()->getPlaylistManager();
  QVERIFY(!pm->createPlaylist(QStringLiteral("Later")).isError());
  QCOMPARE(win->collections().size(), 3);
  QCOMPARE(win->m_currentCollectionIndex, -1);
}
