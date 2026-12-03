#include "test_filtermanager.h"

#include "artworkutils.h"
#include "collection/collectionconfig.h"
#include "filtermanager.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QList>
#include <QSet>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

namespace {

// FilterManager::setSourceData stores const-pointers to the caller's
// QStringList / QHash containers (see filtermanager.h: m_filePaths,
// m_fileNames). The seed data therefore has to outlive every FilterManager
// the tests construct — making it static here keeps it in the .data
// segment for the program's lifetime. The previous local-variable version
// triggered an ASan stack-use-after-return when applyFilter("") routed
// through clearFilter()'s `emit filterChanged(m_filePaths->size(), …)` on
// a manager whose seed had already gone out of scope.
const QStringList &seedPaths() {
  static const QStringList paths = {
      QStringLiteral("/items/Alpha.bin"),
      QStringLiteral("/items/Beta.bin"),
      QStringLiteral("/items/Gamma.bin"),
  };
  return paths;
}

const QHash<QString, QString> &seedNames() {
  static const QHash<QString, QString> names = [] {
    QHash<QString, QString> out;
    out.insert(seedPaths().at(0), QStringLiteral("Alpha"));
    out.insert(seedPaths().at(1), QStringLiteral("Beta"));
    out.insert(seedPaths().at(2), QStringLiteral("Gamma"));
    return out;
  }();
  return names;
}

const QHash<QString, QString> &seedEmptyDisplayNames() {
  static const QHash<QString, QString> empty;
  return empty;
}

const QList<int> &seedEmptySubcollections() {
  static const QList<int> empty;
  return empty;
}

// Virtual folder paths are stored relative to the media directory; display
// names (the matchable text) are the LAST path component, mirroring the
// scroll pipeline's QFileInfo(path).fileName() resolution.
const QStringList &seedFolders() {
  static const QStringList folders = {
      QStringLiteral("Docs"),
      QStringLiteral("Nested/Extras"),
  };
  return folders;
}

const QStringList &seedEmptyFolders() {
  static const QStringList empty;
  return empty;
}

const QList<int> &seedOneSubcollection() {
  static const QList<int> subs = {0};
  return subs;
}

const QList<int> &seedTwoSubcollections() {
  static const QList<int> subs = {0, 1};
  return subs;
}

// Static for the same setCollections-lifetime reason as the seeds above:
// FilterManager keeps a pointer to the caller's list.
const QList<CollectionConfig> &seedAlphaOtherCollections() {
  static const QList<CollectionConfig> collections = [] {
    QList<CollectionConfig> out;
    CollectionConfig alpha;
    alpha.name = QStringLiteral("Alpha");
    out.append(alpha);
    CollectionConfig other;
    other.name = QStringLiteral("Other");
    out.append(other);
    return out;
  }();
  return collections;
}

void seedThreeItems(FilterManager &mgr) {
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
}

} // namespace

void TestFilterManager::testInitialStateIsUnfiltered() {
  FilterManager mgr;
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(mgr.filteredCount(), 0);
  QCOMPARE(mgr.currentFilter(), QString());
  QVERIFY(mgr.filteredIndices().isEmpty());
}

void TestFilterManager::testSetSourceDataLeavesUnfilteredCountInvariant() {
  FilterManager mgr;
  seedThreeItems(mgr);
  // No filter applied yet → filteredCount stays 0 (indices populate lazily
  // on the first apply / clear). The contract under test is that simply
  // pushing source data doesn't activate a filter as a side effect.
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QString());
}

void TestFilterManager::testApplyEmptyFilterIsNoOp() {
  FilterManager mgr;
  seedThreeItems(mgr);
  mgr.applyFilter(QString());
  // An empty search string is the canonical clear-filter — isFiltered() stays
  // false (the unfiltered passthrough is the steady state).
  QVERIFY(!mgr.isFiltered());
}

void TestFilterManager::testApplyCaseInsensitiveSubstringFilter() {
  FilterManager mgr;
  seedThreeItems(mgr);
  // An all-uppercase needle matches the mixed-case "Beta" (media index 1; no
  // prefix bands, so actual index == media index).
  mgr.applyFilter(QStringLiteral("BETA"));
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));
  QCOMPARE(mgr.currentFilter(), QStringLiteral("BETA"));
  // Surrounding whitespace is trimmed before storing / matching; the
  // mixed-case remainder still matches "Alpha".
  mgr.applyFilter(QStringLiteral("  aLpHa  "));
  QCOMPARE(mgr.currentFilter(), QStringLiteral("aLpHa"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));
}

void TestFilterManager::testApplyFilterEmitsFilterChanged() {
  FilterManager mgr;
  seedThreeItems(mgr);
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());

  // "a" occurs in Alpha, Beta and Gamma → (visible 3, total 3).
  mgr.applyFilter(QStringLiteral("a"));
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 3);
  QCOMPARE(spy.at(0).at(1).toInt(), 3);

  // No match → (0, 3) and an empty filtered view.
  mgr.applyFilter(QStringLiteral("zzz"));
  QCOMPARE(spy.count(), 2);
  QCOMPARE(spy.at(1).at(0).toInt(), 0);
  QCOMPARE(spy.at(1).at(1).toInt(), 3);
  QCOMPARE(mgr.filteredCount(), 0);

  // Empty search routes through clearFilter → (3, 3) and unfiltered again.
  mgr.applyFilter(QString());
  QCOMPARE(spy.count(), 3);
  QCOMPARE(spy.at(2).at(0).toInt(), 3);
  QCOMPARE(spy.at(2).at(1).toInt(), 3);
  QVERIFY(!mgr.isFiltered());
}

void TestFilterManager::testClearFilterRestoresUnfilteredView() {
  FilterManager mgr;
  seedThreeItems(mgr);
  // clearFilter on a never-filtered manager is a no-op steady state.
  mgr.clearFilter();
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QString());
}

void TestFilterManager::testWhitespaceClearsActiveSearch() {
  FilterManager mgr;
  seedThreeItems(mgr);
  mgr.applyFilter(QStringLiteral("beta"));
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QStringLiteral("beta"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));

  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());
  mgr.applyFilter(QStringLiteral("  \t\n"));

  QVERIFY(mgr.currentFilter().isEmpty());
  QVERIFY(!mgr.isFiltered());
  QVERIFY(mgr.filteredIndices().isEmpty());
  QCOMPARE(mgr.getActualIndex(0), 0);
  QCOMPARE(mgr.getActualIndex(1), 1);
  QCOMPARE(mgr.getActualIndex(2), 2);
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 3);
  QCOMPARE(spy.at(0).at(1).toInt(), 3);
}

void TestFilterManager::testGetActualIndexBoundsCheck() {
  FilterManager mgr;
  seedThreeItems(mgr);
  // Out-of-range visual indices must return -1 (documented in the doxygen).
  // Negative-index path is the cheap-to-verify guarantee that doesn't need
  // the upstream DI graph.
  QCOMPARE(mgr.getActualIndex(-1), -1);
}

void TestFilterManager::testHideMissingArtworkFlagToggles() {
  FilterManager mgr;
  QVERIFY(!mgr.hideMissingArtworkEnabled());
  mgr.setHideMissingArtworkFilter(true, QStringLiteral("/tmp/artwork"));
  QVERIFY(mgr.hideMissingArtworkEnabled());
  mgr.setHideMissingArtworkFilter(false, QString());
  QVERIFY(!mgr.hideMissingArtworkEnabled());
}

void TestFilterManager::testSearchWithVirtualFoldersOffsetsMediaIndices() {
  FilterManager mgr;
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedFolders());
  mgr.applyFilter(QStringLiteral("gamma"));
  QVERIFY(mgr.isFiltered());
  // Actual-index space is [subcollections(0)][virtualFolders(2)][media]:
  // Gamma is media index 2, so its actual index is 2 + 2 = 4 — the last item
  // stays reachable through the folder offset.
  QCOMPARE(mgr.filteredCount(), 1);
  QCOMPARE(mgr.getActualIndex(0), 4);
}

void TestFilterManager::testSearchMatchesVirtualFolderByDisplayName() {
  FilterManager mgr;
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedFolders());
  // "Nested/Extras" matches on its display name (last path component)...
  mgr.applyFilter(QStringLiteral("extras"));
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredCount(), 1);
  QCOMPARE(mgr.getActualIndex(0), 1); // folder band starts after 0 subcollections
  // ...and only on the display name — parent path components don't match.
  mgr.applyFilter(QStringLiteral("nested"));
  QCOMPARE(mgr.filteredCount(), 0);
}

void TestFilterManager::testSearchMatchesMediaDisplayNameNotPath() {
  // Display names come from the fileNames map ("Alpha", "Beta", "Gamma"); the
  // raw entries' extension ("bin") and parent directory ("items") occur in
  // every raw path but in no display name, so matching the raw entry would
  // turn each of these empty results into (3, 3).
  {
    FilterManager mgr;
    seedThreeItems(mgr);
    QSignalSpy spy(&mgr, &FilterManager::filterChanged);
    QVERIFY(spy.isValid());

    mgr.applyFilter(QStringLiteral("bin"));
    QVERIFY(mgr.isFiltered());
    QCOMPARE(mgr.filteredCount(), 0);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 0);
    QCOMPARE(spy.at(0).at(1).toInt(), 3);

    mgr.applyFilter(QStringLiteral("items"));
    QVERIFY(mgr.isFiltered());
    QCOMPARE(mgr.filteredCount(), 0);
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(1).at(0).toInt(), 0);
    QCOMPARE(spy.at(1).at(1).toInt(), 3);
  }

  // showAllSubcollectionItems mode reads the display-name map instead: the
  // raw basename ("disc") and extension ("img") don't match, the mapped
  // display name does. Declared before the manager so they outlive it
  // (setSourceData stores pointers).
  const QStringList paths = {QStringLiteral("/library/disc-07.img")};
  const QHash<QString, QString> displayNames = {
      {paths.at(0), QStringLiteral("Nebula Quest")},
  };
  CollectionContext ctx;
  ctx.config.showAllSubcollectionItems = true;

  FilterManager mgr;
  mgr.setContext(ctx);
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &displayNames, &seedEmptySubcollections(),
                    &seedEmptyFolders());
  mgr.applyFilter(QStringLiteral("disc"));
  QVERIFY(mgr.filteredIndices().isEmpty());
  mgr.applyFilter(QStringLiteral("img"));
  QVERIFY(mgr.filteredIndices().isEmpty());
  mgr.applyFilter(QStringLiteral("quest"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));
}

void TestFilterManager::testHideMissingArtworkBaselineKeepsPrefixBands() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  for (const QString &name : {QStringLiteral("Alpha.png"), QStringLiteral("Gamma.png")}) {
    QFile art(artDir.filePath(name));
    QVERIFY(art.open(QIODevice::WriteOnly));
    art.write("x");
    art.close();
  }
  // mediaItemHasArtwork resolves through the DirectoryCache; warm it
  // synchronously so the lookup takes the cached-hit path the app sees after
  // its prewarm pass instead of the queue-and-return-empty cold path. The
  // FULL cascade, not just the root: since Kartend-l66sn an artless verdict
  // is only authoritative once every directory the lookup would probe is
  // warm — a root-only prewarm leaves the cascade unsettled and the filter
  // fails open.
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));

  FilterManager mgr;
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &seedOneSubcollection(),
                    &seedFolders());
  mgr.setHideMissingArtworkFilter(true, artDir.path());
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  mgr.clearFilter();

  // clearFilter transitions to the artwork-only baseline: every subcollection
  // and virtual folder survives unconditionally, media without artwork (Beta)
  // is pruned. Space is [sub 0][folders 1,2][Alpha 3, Beta 4, Gamma 5].
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1, 2, 3, 5}));
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 2); // visible media
  QCOMPARE(spy.at(0).at(1).toInt(), 3); // total media

  // Drop the temp directory's cached listing so later tests (and other
  // suites in this binary) don't see stale entries for a deleted path.
  ArtworkUtils::DirectoryCache::instance().clear();
}

void TestFilterManager::testHideMissingArtworkKeepsUnloadedRowsVisible() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  QFile art(artDir.filePath(QStringLiteral("Alpha.png")));
  QVERIFY(art.open(QIODevice::WriteOnly));
  art.write("x");
  art.close();
  // The FULL lookup cascade, not just the root: the artless verdict for Beta
  // below is only authoritative once artworkKeySetSettled() holds, and that
  // requires every directory the lookup would probe to be warm.
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));

  // The store pre-sizes m_filePaths with EMPTY entries for rows whose chunk
  // has not arrived yet. The baseline must treat those as "artwork unknown"
  // and keep them visible: item ranges are only requested by widget
  // creation, so hiding every unloaded row leaves zero widgets to request
  // them and the collection deadlocks on "No items" (Kartend-l66sn).
  // Static for the same setSourceData-lifetime reason as the file's seeds.
  static const QStringList paths = {
      QString(),                          // unloaded
      QStringLiteral("/items/Alpha.bin"), // loaded, has artwork
      QStringLiteral("/items/Beta.bin"),  // loaded, artless -> pruned
      QString(),                          // unloaded
  };
  FilterManager mgr;
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  mgr.setHideMissingArtworkFilter(true, artDir.path());
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  mgr.clearFilter();

  QVERIFY(mgr.isFiltered());
  // Only the loaded-and-provably-artless row disappears.
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1, 3}));
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 3); // visible: 2 unknown + Alpha
  QCOMPARE(spy.at(0).at(1).toInt(), 4); // total media

  ArtworkUtils::DirectoryCache::instance().clear();
}

void TestFilterManager::testHideMissingArtworkColdCascadeFailsOpen() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  QFile art(artDir.filePath(QStringLiteral("Alpha.png")));
  QVERIFY(art.open(QIODevice::WriteOnly));
  art.write("x");
  art.close();
  // Deliberately NO prewarm: a freshly-opened collection filters before the
  // DirectoryCache has scanned its artwork directory.
  ArtworkUtils::DirectoryCache::instance().clear();

  static const QStringList paths = {
      QStringLiteral("/items/Alpha.bin"),
      QStringLiteral("/items/Beta.bin"),
  };
  FilterManager mgr;
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  mgr.setHideMissingArtworkFilter(true, artDir.path());

  // Cold cascade: an empty key set means "not scanned yet", not "artless" —
  // condemning on it blanked whole collections at startup (Kartend-l66sn).
  // Everything stays visible and the manager reports the cascade unsettled
  // so the caller knows this pass was not authoritative.
  mgr.clearFilter();
  QVERIFY(!mgr.artworkKeySetSettled());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1}));

  // Once the cascade is warm the same call prunes authoritatively.
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));
  mgr.clearFilter();
  QVERIFY(mgr.artworkKeySetSettled());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));

  ArtworkUtils::DirectoryCache::instance().clear();
}

void TestFilterManager::testBuildArtworkKeySetFromCachedListings() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  QVERIFY(QDir(artDir.path()).mkpath(QStringLiteral("front")));
  for (const QString &name : {QStringLiteral("Alpha.png"), QStringLiteral("front/Beta.png")}) {
    QFile art(artDir.filePath(name));
    QVERIFY(art.open(QIODevice::WriteOnly));
    art.write("x");
    art.close();
  }

  // Cold cache: the set contributes nothing and the directories are queued
  // for a background scan — the same non-blocking contract as the per-item
  // findInDirectory path.
  const QSet<QString> cold = ArtworkUtils::buildArtworkKeySet(artDir.path());
  QVERIFY(cold.isEmpty());
  QVERIFY(ArtworkUtils::DirectoryCache::instance().isDirectoryQueued(artDir.path()));

  // Warm cache: the flat root AND the typed cover subdirs contribute their
  // artwork basenames. prewarmDirectories expands existing typed subdirs
  // itself, matching the app's collection-switch prewarm.
  const quint64 generationBefore = ArtworkUtils::DirectoryCache::instance().contentsGeneration();
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories({artDir.path()});
  QVERIFY(ArtworkUtils::DirectoryCache::instance().contentsGeneration() > generationBefore);
  const QSet<QString> keys = ArtworkUtils::buildArtworkKeySet(artDir.path());
  // Keys are baseMatchKey-normalized: lowercased on the case-insensitive
  // platforms (macOS/Windows), verbatim on Linux (Kartend-58ddn) — so the
  // expectation must run through the same normalization, not literal case.
  QCOMPARE(keys, (QSet<QString>{ArtworkUtils::baseMatchKey(QStringLiteral("Alpha")),
                                ArtworkUtils::baseMatchKey(QStringLiteral("Beta"))}));

  ArtworkUtils::DirectoryCache::instance().clear();
}

void TestFilterManager::testHideMissingArtworkResolvesSubdirAndFullNameKeys() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  QVERIFY(QDir(artDir.path()).mkpath(QStringLiteral("front")));
  // Flat-root cover for Alpha; typed-subdir cover for Beta; a full-filename
  // keyed cover for Gamma ("Gamma.bin.png" backs "Gamma.bin" through the
  // second name-key variant of the artwork cascade). Delta has no artwork.
  const QStringList covers = {
      QStringLiteral("Alpha.png"),
      QStringLiteral("front/Beta.png"),
      QStringLiteral("Gamma.bin.png"),
  };
  for (const QString &name : covers) {
    QFile art(artDir.filePath(name));
    QVERIFY(art.open(QIODevice::WriteOnly));
    art.write("x");
    art.close();
  }
  // Full cascade — Delta's pruning is only authoritative once every probed
  // directory is warm (Kartend-l66sn); root-only leaves it unsettled and
  // the filter fails open.
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));

  static const QStringList paths = {
      QStringLiteral("/items/Alpha.bin"),
      QStringLiteral("/items/Beta.bin"),
      QStringLiteral("/items/Gamma.bin"),
      QStringLiteral("/items/Delta.bin"),
  };
  FilterManager mgr;
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  mgr.setHideMissingArtworkFilter(true, artDir.path());
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  mgr.clearFilter();

  // The artwork-only baseline keeps exactly the set-backed items: Alpha via
  // the flat root, Beta via front/, Gamma via the full-filename key; Delta
  // is pruned.
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1, 2}));
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 3); // visible media
  QCOMPARE(spy.at(0).at(1).toInt(), 4); // total media

  ArtworkUtils::DirectoryCache::instance().clear();
}

// Kartend-7f76f: with includeArtworkSubfolders on, the render path resolves an
// item's cover under <artwork>/<the item's media subfolder>. The predicate
// built one key set from the artwork ROOT, so it saw nothing for any item in a
// subfolder — it failed OPEN, which meant hideMissingArtwork quietly did
// nothing at all for a mirrored collection rather than hiding the wrong rows.
void TestFilterManager::testHideMissingArtworkMirrorsSubfolderIntoArtworkTree() {
  QTemporaryDir mediaDir;
  QTemporaryDir artDir;
  QVERIFY(mediaDir.isValid());
  QVERIFY(artDir.isValid());
  QVERIFY(QDir(mediaDir.path()).mkpath(QStringLiteral("Live")));
  QVERIFY(QDir(artDir.path()).mkpath(QStringLiteral("Live")));

  // Recital is arted under the MIRRORED subdirectory; Encore, beside it, is
  // not. Overture sits at the media root and is arted at the artwork root, so
  // the flat case has to keep working through the very same pass.
  const QStringList covers = {
      QStringLiteral("Live/Recital.png"),
      QStringLiteral("Overture.png"),
  };
  for (const QString &name : covers) {
    QFile art(QDir(artDir.path()).filePath(name));
    QVERIFY(art.open(QIODevice::WriteOnly));
    art.write("x");
    art.close();
  }
  // Warm both cascades — the root's and the mirrored subdirectory's. A cold
  // directory fails open, which would pass this test for the wrong reason.
  ArtworkUtils::DirectoryCache::instance().clear();
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(QDir(artDir.path()).filePath(QStringLiteral("Live"))));

  const QStringList paths = {
      QDir(mediaDir.path()).filePath(QStringLiteral("Live/Recital.bin")),
      QDir(mediaDir.path()).filePath(QStringLiteral("Live/Encore.bin")),
      QDir(mediaDir.path()).filePath(QStringLiteral("Overture.bin")),
  };

  CollectionContext ctx;
  ctx.config.mediaDirectory = mediaDir.path();
  ctx.config.artworkDirectory = artDir.path();
  ctx.config.folderBrowsing.includeArtworkSubfolders = true;
  ctx.config.hideMissingArtwork = true;

  FilterManager mgr;
  mgr.setContext(ctx);
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  mgr.clearFilter();

  // Recital survives on its mirrored cover and Overture on the root one;
  // Encore is the only genuinely artless item and the only one pruned.
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 2}));

  ArtworkUtils::DirectoryCache::instance().clear();
}

// The mirroring branch must not change collections that do not mirror: with
// the flag off, a subfolder item is still answered by the artwork ROOT.
void TestFilterManager::testHideMissingArtworkWithoutMirroringStillUsesTheRoot() {
  QTemporaryDir mediaDir;
  QTemporaryDir artDir;
  QVERIFY(mediaDir.isValid());
  QVERIFY(artDir.isValid());
  QVERIFY(QDir(mediaDir.path()).mkpath(QStringLiteral("Live")));
  QVERIFY(QDir(artDir.path()).mkpath(QStringLiteral("Live")));

  // Named for the subfolder item but filed at the ROOT — which is exactly
  // where a non-mirroring collection is supposed to look.
  QFile art(QDir(artDir.path()).filePath(QStringLiteral("Recital.png")));
  QVERIFY(art.open(QIODevice::WriteOnly));
  art.write("x");
  art.close();
  // A decoy under the mirrored directory, for an item that has nothing at the
  // root: it must NOT be consulted while the flag is off.
  QFile decoy(QDir(artDir.path()).filePath(QStringLiteral("Live/Encore.png")));
  QVERIFY(decoy.open(QIODevice::WriteOnly));
  decoy.write("x");
  decoy.close();

  ArtworkUtils::DirectoryCache::instance().clear();
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));

  const QStringList paths = {
      QDir(mediaDir.path()).filePath(QStringLiteral("Live/Recital.bin")),
      QDir(mediaDir.path()).filePath(QStringLiteral("Live/Encore.bin")),
  };

  CollectionContext ctx;
  ctx.config.mediaDirectory = mediaDir.path();
  ctx.config.artworkDirectory = artDir.path();
  ctx.config.folderBrowsing.includeArtworkSubfolders = false;
  ctx.config.hideMissingArtwork = true;

  FilterManager mgr;
  mgr.setContext(ctx);
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  mgr.clearFilter();

  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));

  ArtworkUtils::DirectoryCache::instance().clear();
}

void TestFilterManager::testActualIndexRoundTripAcrossPrefixBands() {
  static const QList<CollectionConfig> collections = [] {
    QList<CollectionConfig> out;
    CollectionConfig first;
    first.name = QStringLiteral("Alpha Shelf");
    out.append(first);
    CollectionConfig second;
    second.name = QStringLiteral("Beta Shelf");
    out.append(second);
    return out;
  }();
  static const QList<int> subs = {0, 1};

  FilterManager mgr;
  mgr.setCollections(&collections);
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &subs, &seedFolders());
  // "a" matches both shelves, the "Extras" folder, and all three media items;
  // "Docs" (concat index 2) is the only miss.
  mgr.applyFilter(QStringLiteral("a"));
  QVERIFY(mgr.isFiltered());

  const QList<int> expected = {0, 1, 3, 4, 5, 6};
  QCOMPARE(mgr.filteredIndices(), expected);
  for (int visual = 0; visual < mgr.filteredCount(); ++visual) {
    QCOMPARE(mgr.getActualIndex(visual), expected[visual]);
  }
  QCOMPARE(mgr.getActualIndex(mgr.filteredCount()), -1);
}

void TestFilterManager::testSearchExcludesNonMatchingSubcollections() {
  static const QList<CollectionConfig> collections = [] {
    QList<CollectionConfig> out;
    CollectionConfig first;
    first.name = QStringLiteral("Alpha Shelf");
    out.append(first);
    CollectionConfig second;
    second.name = QStringLiteral("Beta Shelf");
    out.append(second);
    return out;
  }();
  static const QList<int> subs = {0, 1};

  FilterManager mgr;
  mgr.setCollections(&collections);
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &subs, &seedFolders());
  // Actual-index space: [Alpha Shelf(0) Beta Shelf(1)][Docs(2) Extras(3)]
  // [Alpha(4) Beta(5) Gamma(6)].

  {
    // "beta" keeps only the matching shelf and the matching media item; the
    // "Alpha Shelf" subcollection is excluded, and the count covers media only.
    QSignalSpy spy(&mgr, &FilterManager::filterChanged);
    mgr.applyFilter(QStringLiteral("beta"));
    QVERIFY(mgr.isFiltered());
    QCOMPARE(mgr.filteredIndices(), (QList<int>{1, 5}));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 1);
    QCOMPARE(spy.at(0).at(1).toInt(), 3);
  }

  {
    // "shelf" matches both subcollections and no media item, so the media
    // count is zero even though two rows stay visible.
    QSignalSpy spy(&mgr, &FilterManager::filterChanged);
    mgr.applyFilter(QStringLiteral("shelf"));
    QVERIFY(mgr.isFiltered());
    QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1}));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 0);
    QCOMPARE(spy.at(0).at(1).toInt(), 3);
  }
}

void TestFilterManager::testUnifiedSortMapRemapsFilteredIndices() {
  FilterManager mgr;
  // Pretend the store's unified sort interleaved the items name-ascending:
  // Alpha(m0) Beta(m1) Docs(f0) Extras(f1) Gamma(m2). Concat space is
  // [f0 f1 m0 m1 m2], so the concat→actual permutation is:
  static const QList<int> concatToActual = {2, 3, 0, 1, 4};
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedFolders(), concatToActual);
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  // "a" matches Extras + all three media items (concat {1, 2, 3, 4}), which
  // remap to actual {3, 0, 1, 4} and re-sort into unified display order.
  mgr.applyFilter(QStringLiteral("a"));
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1, 3, 4}));
  QCOMPARE(mgr.getActualIndex(0), 0); // Alpha leads in unified order
  QCOMPARE(mgr.getActualIndex(2), 3); // Extras sits at its permuted slot
  // Media counting happens in concat space, so the readout is unaffected.
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 3);
  QCOMPARE(spy.at(0).at(1).toInt(), 3);
}

void TestFilterManager::testReapplyKeepsSubcollectionFilterSemantics() {
  static const QList<CollectionConfig> collections = [] {
    QList<CollectionConfig> out;
    CollectionConfig first;
    first.name = QStringLiteral("Alpha Shelf");
    out.append(first);
    CollectionConfig second;
    second.name = QStringLiteral("Beta Shelf");
    out.append(second);
    return out;
  }();
  static const QList<int> subs = {0, 1};

  FilterManager mgr;
  mgr.setCollections(&collections);
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &subs, &seedFolders());
  mgr.applySubcollectionFilter(0);
  QVERIFY(mgr.isFiltered());
  const QList<int> prefixRows = {0, 1, 2, 3};
  QCOMPARE(mgr.filteredIndices().mid(0, prefixRows.size()), prefixRows);

  // primeLayoutFor's settings-save / navigation reapply. Re-running it as a
  // text search for "Alpha Shelf" (the old applyFilter(currentFilter())) kept
  // only the matching shelf and dropped "Beta Shelf" and both folders; the
  // subcollection filter keeps every prefix row.
  mgr.reapplyActiveFilter();
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices().mid(0, prefixRows.size()), prefixRows);
  QCOMPARE(mgr.currentFilter(), QStringLiteral("Alpha Shelf"));
}

void TestFilterManager::testReapplyRerunsSearchAgainstNewSourceData() {
  // Static: setSourceData keeps pointers to these containers.
  static const QStringList swappedPaths = {
      QStringLiteral("/items/Beta Two.bin"),
      QStringLiteral("/items/Delta.bin"),
      QStringLiteral("/items/Beta.bin"),
      QStringLiteral("/items/Epsilon.bin"),
  };
  static const QHash<QString, QString> swappedNames = [] {
    QHash<QString, QString> out;
    out.insert(swappedPaths.at(0), QStringLiteral("Beta Two"));
    out.insert(swappedPaths.at(1), QStringLiteral("Delta"));
    out.insert(swappedPaths.at(2), QStringLiteral("Beta"));
    out.insert(swappedPaths.at(3), QStringLiteral("Epsilon"));
    return out;
  }();

  FilterManager mgr;
  seedThreeItems(mgr);
  mgr.applyFilter(QStringLiteral("beta"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));

  mgr.setSourceData(&swappedPaths, &swappedNames, &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());

  // The search re-runs over the new rows: the stale {1} would now point at
  // "Delta", the refreshed result is both "Beta" rows.
  mgr.reapplyActiveFilter();
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QStringLiteral("beta"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 2}));
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 2);
  QCOMPARE(spy.at(0).at(1).toInt(), 4);
}

void TestFilterManager::testReapplyClearsStaleSubcollectionFilter() {
  // Static: setCollections keeps a pointer to the list for the manager's
  // lifetime, so the replacement must outlive the reapply below.
  static const QList<CollectionConfig> oneCollection = [] {
    QList<CollectionConfig> out;
    CollectionConfig only;
    only.name = QStringLiteral("Alpha");
    out.append(only);
    return out;
  }();

  FilterManager mgr;
  mgr.setCollections(&seedAlphaOtherCollections());
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &seedTwoSubcollections(),
                    &seedFolders());
  mgr.applySubcollectionFilter(1);
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QStringLiteral("Other"));
  QVERIFY(!mgr.filteredIndices().isEmpty());

  // Index 1 no longer exists in the one-entry list.
  mgr.setCollections(&oneCollection);
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());

  mgr.reapplyActiveFilter();
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QString());
  QVERIFY(mgr.filteredIndices().isEmpty());
  const int total = static_cast<int>(seedPaths().size());
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), total);
  QCOMPARE(spy.at(0).at(1).toInt(), total);

  // The cleared kind sticks: a further reapply does not resurrect the filter.
  mgr.reapplyActiveFilter();
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QString());
}

void TestFilterManager::testReapplyWithoutActiveFilterStaysUnfiltered() {
  FilterManager mgr;
  seedThreeItems(mgr);
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());

  // Never filtered.
  mgr.reapplyActiveFilter();
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QString());
  QVERIFY(mgr.filteredIndices().isEmpty());
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 3);
  QCOMPARE(spy.at(0).at(1).toInt(), 3);

  // A search that was cleared leaves no active filter to re-run.
  mgr.applyFilter(QStringLiteral("beta"));
  QVERIFY(mgr.isFiltered());
  mgr.clearFilter();
  mgr.reapplyActiveFilter();
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(mgr.currentFilter(), QString());
  QVERIFY(mgr.filteredIndices().isEmpty());
}

// ─────────────────────────────────────────────────────────────────────────────
// applySubcollectionFilter (Kartend-kie1n). No ApplicationContext is set, so
// itemBelongsToTargetCollections takes the name-matching fallback: a media
// item belongs when its display name (here the path's completeBaseName, as the
// display-name map is empty) contains the collection name.
// ─────────────────────────────────────────────────────────────────────────────

void TestFilterManager::testSubcollectionFilterIgnoresOutOfRangeIndex() {
  FilterManager mgr;
  mgr.setCollections(&seedAlphaOtherCollections());
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &seedTwoSubcollections(),
                    &seedFolders());
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());

  mgr.applySubcollectionFilter(-1);
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(spy.count(), 0);

  mgr.applySubcollectionFilter(static_cast<int>(seedAlphaOtherCollections().size()));
  QVERIFY(!mgr.isFiltered());
  QCOMPARE(spy.count(), 0);
  QCOMPARE(mgr.currentFilter(), QString());
  QVERIFY(mgr.filteredIndices().isEmpty());
}

void TestFilterManager::testSubcollectionFilterIgnoresMissingSourceData() {
  // No collection list at all: even index 0 is rejected.
  {
    FilterManager mgr;
    mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(),
                      &seedTwoSubcollections(), &seedFolders());
    QSignalSpy spy(&mgr, &FilterManager::filterChanged);
    mgr.applySubcollectionFilter(0);
    QVERIFY(!mgr.isFiltered());
    QCOMPARE(spy.count(), 0);
    QCOMPARE(mgr.currentFilter(), QString());
    QVERIFY(mgr.filteredIndices().isEmpty());
  }
  // A valid index but no source data pushed yet.
  {
    FilterManager mgr;
    mgr.setCollections(&seedAlphaOtherCollections());
    QSignalSpy spy(&mgr, &FilterManager::filterChanged);
    mgr.applySubcollectionFilter(0);
    QVERIFY(!mgr.isFiltered());
    QCOMPARE(spy.count(), 0);
    QCOMPARE(mgr.currentFilter(), QString());
    QVERIFY(mgr.filteredIndices().isEmpty());
  }
  // Source data pushed, but with neither media nor subcollections.
  {
    static const QStringList noPaths;
    FilterManager mgr;
    mgr.setCollections(&seedAlphaOtherCollections());
    mgr.setSourceData(&noPaths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                      &seedEmptySubcollections(), &seedFolders());
    QSignalSpy spy(&mgr, &FilterManager::filterChanged);
    mgr.applySubcollectionFilter(0);
    QVERIFY(!mgr.isFiltered());
    QCOMPARE(spy.count(), 0);
    QCOMPARE(mgr.currentFilter(), QString());
    QVERIFY(mgr.filteredIndices().isEmpty());
  }
}

void TestFilterManager::testSubcollectionFilterKeepsPrefixBandsAndCountsMediaOnly() {
  FilterManager mgr;
  mgr.setCollections(&seedAlphaOtherCollections());
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &seedTwoSubcollections(),
                    &seedFolders());
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());

  mgr.applySubcollectionFilter(0);

  // Space is [subs 0,1][folders 2,3][Alpha 4, Beta 5, Gamma 6]. Both
  // subcollections and both folders survive whatever their names; of the
  // media only Alpha belongs to "Alpha".
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1, 2, 3, 4}));
  QCOMPARE(mgr.currentFilter(), QStringLiteral("Alpha"));
  // Media-only readout: 1 visible of 3 media, prefix rows not counted.
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 1);
  QCOMPARE(spy.at(0).at(1).toInt(), 3);
}

void TestFilterManager::testSubcollectionFilterComposesWithHideMissingArtwork() {
  QTemporaryDir artDir;
  QVERIFY(artDir.isValid());
  // Covers exist, just not for Alpha — the one member of the filter.
  QFile art(artDir.filePath(QStringLiteral("Beta.png")));
  QVERIFY(art.open(QIODevice::WriteOnly));
  art.write("x");
  art.close();
  // Full cascade so the artless verdict for Alpha is authoritative rather
  // than failing open (Kartend-l66sn).
  ArtworkUtils::DirectoryCache::instance().clear();
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));

  FilterManager mgr;
  mgr.setCollections(&seedAlphaOtherCollections());
  mgr.setSourceData(&seedPaths(), &seedNames(), &seedEmptyDisplayNames(), &seedTwoSubcollections(),
                    &seedFolders());
  mgr.setHideMissingArtworkFilter(true, artDir.path());
  QSignalSpy spy(&mgr, &FilterManager::filterChanged);
  QVERIFY(spy.isValid());

  mgr.applySubcollectionFilter(0);

  // Alpha matches the collection but has no artwork, so only the prefix
  // rows remain; Beta has artwork but is outside the filter.
  QVERIFY(mgr.artworkKeySetSettled());
  QVERIFY(mgr.isFiltered());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1, 2, 3}));
  QCOMPARE(mgr.currentFilter(), QStringLiteral("Alpha"));
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toInt(), 0);
  QCOMPARE(spy.at(0).at(1).toInt(), 3);

  ArtworkUtils::DirectoryCache::instance().clear();
}

// ─────────────────────────────────────────────────────────────────────────────
// Hand-linked covers (Kartend-1js9j). The key set is built from artwork FILE
// NAMES, so it has no way to know an item was linked to an image that is named
// nothing like it. Once the grid tile and the cover-flow card started painting
// those links, a key-set-only predicate hid items that visibly render a cover.
// ─────────────────────────────────────────────────────────────────────────────

void TestFilterManager::testHideMissingArtworkKeepsHandLinkedItems() {
  QTemporaryDir artDir;
  QTemporaryDir elsewhere;
  QVERIFY(artDir.isValid() && elsewhere.isValid());
  // Alpha is covered the ordinary way; Beta's cover was picked by hand and
  // lives outside the artwork directory under an unrelated name; Gamma has
  // nothing at all.
  QFile art(artDir.filePath(QStringLiteral("Alpha.png")));
  QVERIFY(art.open(QIODevice::WriteOnly));
  art.write("x");
  art.close();
  const QString linked = elsewhere.filePath(QStringLiteral("hand-picked.png"));
  QFile linkedFile(linked);
  QVERIFY(linkedFile.open(QIODevice::WriteOnly));
  linkedFile.write("x");
  linkedFile.close();

  ArtworkUtils::DirectoryCache::instance().clear();
  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));

  static const QStringList paths = {
      QStringLiteral("/items/Alpha.bin"),
      QStringLiteral("/items/Beta.bin"),
      QStringLiteral("/items/Gamma.bin"),
  };
  FilterManager mgr;
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  mgr.setHideMissingArtworkFilter(true, artDir.path());
  mgr.setManualCoverPaths({{QStringLiteral("/items/Beta.bin"), linked}});

  mgr.clearFilter();
  QVERIFY(mgr.artworkKeySetSettled());
  // Beta survives on its link; only the genuinely artless Gamma is pruned.
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1}));

  // Clearing the links puts Beta back where the key set alone would have it,
  // so the predicate tracks the map rather than latching a verdict.
  mgr.setManualCoverPaths({});
  mgr.clearFilter();
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));

  ArtworkUtils::DirectoryCache::instance().clear();
}

void TestFilterManager::testHideMissingArtworkHandLinkAnswersEvenOnAColdCascade() {
  QTemporaryDir artDir;
  QTemporaryDir elsewhere;
  QVERIFY(artDir.isValid() && elsewhere.isValid());
  const QString linked = elsewhere.filePath(QStringLiteral("hand-picked.png"));
  QFile linkedFile(linked);
  QVERIFY(linkedFile.open(QIODevice::WriteOnly));
  linkedFile.write("x");
  linkedFile.close();
  // No prewarm: the cold-cascade fail-open path (Kartend-l66sn) is active.
  ArtworkUtils::DirectoryCache::instance().clear();

  static const QStringList paths = {
      QStringLiteral("/items/Alpha.bin"),
      QStringLiteral("/items/Beta.bin"),
  };
  FilterManager mgr;
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &seedEmptyDisplayNames(),
                    &seedEmptySubcollections(), &seedEmptyFolders());
  mgr.setHideMissingArtworkFilter(true, artDir.path());
  mgr.setManualCoverPaths({{QStringLiteral("/items/Beta.bin"), linked}});

  // Everything is visible while the cascade is cold — but Beta is visible for
  // a stronger reason than Alpha, and stays visible once the cascade settles
  // and the pass turns authoritative.
  mgr.clearFilter();
  QVERIFY(!mgr.artworkKeySetSettled());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0, 1}));

  ArtworkUtils::DirectoryCache::instance().prewarmDirectories(
      ArtworkUtils::artworkLookupDirectories(artDir.path()));
  mgr.clearFilter();
  QVERIFY(mgr.artworkKeySetSettled());
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));

  ArtworkUtils::DirectoryCache::instance().clear();
}

// ─────────────────────────────────────────────────────────────────────────────
// Display-name cache invalidation (Kartend-1d0h0). getDisplayNameForMediaItem
// caches by raw entry, so the same raw path is searched before and after the
// name source changes. Raw basenames ("disc-07", "disc-08") contain none of the
// needles, so a basename fallback can never satisfy an assertion, and every
// first search runs over all items, so the cache is fully populated before the
// data or context is replaced.
// ─────────────────────────────────────────────────────────────────────────────

void TestFilterManager::testSetSourceDataDropsCachedDisplayNames() {
  // Declared before the manager so they outlive it (setSourceData stores
  // pointers).
  const QStringList paths = {
      QStringLiteral("/library/disc-07.img"),
      QStringLiteral("/library/disc-08.img"),
  };
  const QHash<QString, QString> firstNames = {
      {paths.at(0), QStringLiteral("Nebula Quest")},
      {paths.at(1), QStringLiteral("Harbor Lights")},
  };
  // Same raw entries, swapped-around names: a stale cache would keep matching
  // "nebula" on disc-07.
  const QHash<QString, QString> secondNames = {
      {paths.at(0), QStringLiteral("Copper Canyon")},
      {paths.at(1), QStringLiteral("Nebula Rising")},
  };

  CollectionContext ctx;
  ctx.config.showAllSubcollectionItems = true;

  FilterManager mgr;
  mgr.setContext(ctx);
  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &firstNames, &seedEmptySubcollections(),
                    &seedEmptyFolders());
  mgr.applyFilter(QStringLiteral("nebula"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));
  mgr.applyFilter(QStringLiteral("harbor"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));

  mgr.setSourceData(&paths, &seedEmptyDisplayNames(), &secondNames, &seedEmptySubcollections(),
                    &seedEmptyFolders());
  mgr.applyFilter(QStringLiteral("nebula"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));
  mgr.applyFilter(QStringLiteral("copper"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));
  mgr.applyFilter(QStringLiteral("harbor"));
  QVERIFY(mgr.filteredIndices().isEmpty());
}

void TestFilterManager::testSetContextSwitchesDisplayNameSource() {
  // Per-collection mode looks names up by the entry resolved against the media
  // directory; build the keys the same way so the test holds on every platform.
  const QString mediaDir = QStringLiteral("/library/roms");
  const QStringList paths = {
      QStringLiteral("disc-07.img"),
      QStringLiteral("disc-08.img"),
  };
  const QHash<QString, QString> fileNames = {
      {QDir(mediaDir).absoluteFilePath(paths.at(0)), QStringLiteral("Orbit Patrol")},
      {QDir(mediaDir).absoluteFilePath(paths.at(1)), QStringLiteral("Lantern Bay")},
  };
  const QHash<QString, QString> showAllNames = {
      {paths.at(0), QStringLiteral("Nebula Quest")},
      {paths.at(1), QStringLiteral("Harbor Lights")},
  };

  CollectionContext showAll;
  showAll.config.showAllSubcollectionItems = true;
  showAll.config.mediaDirectory = mediaDir;
  CollectionContext perCollection;
  perCollection.config.showAllSubcollectionItems = false;
  perCollection.config.mediaDirectory = mediaDir;

  FilterManager mgr;
  mgr.setContext(showAll);
  mgr.setSourceData(&paths, &fileNames, &showAllNames, &seedEmptySubcollections(),
                    &seedEmptyFolders());
  mgr.applyFilter(QStringLiteral("nebula"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));
  mgr.applyFilter(QStringLiteral("orbit"));
  QVERIFY(mgr.filteredIndices().isEmpty());

  // Per-collection mode: the fileNames map is the active source.
  mgr.setContext(perCollection);
  mgr.applyFilter(QStringLiteral("orbit"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{0}));
  mgr.applyFilter(QStringLiteral("lantern"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));
  mgr.applyFilter(QStringLiteral("nebula"));
  QVERIFY(mgr.filteredIndices().isEmpty());

  // And back: the per-collection names cached above must not survive.
  mgr.setContext(showAll);
  mgr.applyFilter(QStringLiteral("harbor"));
  QCOMPARE(mgr.filteredIndices(), (QList<int>{1}));
  mgr.applyFilter(QStringLiteral("lantern"));
  QVERIFY(mgr.filteredIndices().isEmpty());
}
