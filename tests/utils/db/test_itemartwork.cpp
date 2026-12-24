// Tests for ItemArtworkStore::load / save / remove and the standard-type
// resolution helpers. Most cases run against an in-memory SQLite database; the
// loadManualCoverPaths fall-through and closed-connection cases use a real
// on-disk file in a QTemporaryDir. Both get their schema via DbMigrations.
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

#include "artworkutils.h"
#include "dbmigrations.h"
#include "itemartwork.h"

using ItemArtworkStore::ItemArtwork;

namespace {

QSqlDatabase openDb(const QString &conn, const QString &databaseName) {
  QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", conn);
  db.setDatabaseName(databaseName);
  if (!db.open()) {
    return db;
  }
  // Stub the minimum base schema the migrations expect; v6 only adds a brand-
  // new table but earlier migrations touch collections/items.
  QSqlQuery q(db);
  q.exec("CREATE TABLE collections (id INTEGER PRIMARY KEY, name TEXT)");
  q.exec("CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, "
         "name TEXT, path TEXT, last_modified TEXT)");
  DbMigrations::applySchemaMigrations(db, "test");
  return db;
}

QSqlDatabase openMemoryDb(const QString &conn) {
  return openDb(conn, QStringLiteral(":memory:"));
}

void closeAndRemove(QSqlDatabase &db, const QString &conn) {
  db.close();
  db = QSqlDatabase();
  QSqlDatabase::removeDatabase(conn);
}

bool touchFile(const QString &path) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) {
    return false;
  }
  f.close();
  return true;
}

} // namespace

class TestItemArtwork : public QObject {
  Q_OBJECT
private slots:
  void standardTypesAreOrderedAndStable();
  void isStandardTypeRecognisesCanonicalIds();
  void displayNameMatchesStandardTypes();
  void loadReturnsKeyedRowForMissingEntry();
  void saveAndLoadRoundTrip();
  void saveOverwritesExistingRow();
  void distinguishesByArtworkType();
  void loadAllForItemReturnsAllRowsInInsertionOrder();
  void removeDeletesOnlyTargetedRow();
  void saveRejectsEmptyPathOrType();
  void findStandardArtworkLooksInTypeSubdirectory();
  void findStandardArtworkRejectsNonStandardTypes();
  void findStandardArtworkMatchesCaseInsensitiveExtensions();
  void resolveArtworkPathPrefersValidOverride();
  void resolveArtworkPathFallsBackForStandardTypes();
  void resolveArtworkPathMissingOverrideReturnsEmpty();
  void resolveArtworkPathCustomTypeOnlyHonoursOverride();
  void resolveArtworkPathTildeOnlyExpandsHomePrefix();
  void resolveCoverPathFallsBackToAutoDiscoveryWithNoLinks();
  void resolveCoverPathPrefersAManualCoverLink();
  void resolveCoverPathSkipsALinkWhoseFileIsGone();
  void resolveCoverPathIgnoresGalleryOnlyTypes();
  void resolveCoverPathIgnoresScrapeWrittenNonStandardTypes();
  void resolveCoverPathFollowsCoverTypePriority();
  void resolveCoverPathFallsThroughABrokenLinkToTheNextType();
  void resolveCoverPathTrimsTheLink();
  void resolveCoverPathExpandsATildeLink();
  void loadManualCoverPathsMapsEveryHandLinkedItem();
  void loadManualCoverPathsSkipsGalleryOnlyAndBrokenLinks();
  void loadManualCoverPathsIsEmptyWithoutLinks();
  void loadManualCoverPathsFallsThroughBrokenAndIgnoresBlankLinks();
  void loadManualCoverPathsReportsAClosedDatabase();
};

void TestItemArtwork::standardTypesAreOrderedAndStable() {
  // The order is meaningful — sidebar gallery renders in this sequence and
  // the strings double as on-disk subdirectory names. A reorder or rename
  // here is breakage; this test pins the contract. "front" is the cross-
  // provider primary-cover id and leads the list; "box" follows for
  // libraries with hand-curated cover art.
  const auto &types = ItemArtworkStore::standardTypes();
  QCOMPARE(types.size(), 7);
  QCOMPARE(types[0], QStringLiteral("front"));
  QCOMPARE(types[1], QStringLiteral("box"));
  QCOMPARE(types[2], QStringLiteral("screenshot"));
  QCOMPARE(types[3], QStringLiteral("title"));
  QCOMPARE(types[4], QStringLiteral("marquee"));
  QCOMPARE(types[5], QStringLiteral("fanart"));
  QCOMPARE(types[6], QStringLiteral("logo"));
}

void TestItemArtwork::isStandardTypeRecognisesCanonicalIds() {
  for (const QString &id : ItemArtworkStore::standardTypes()) {
    QVERIFY(ItemArtworkStore::isStandardType(id));
  }
  QVERIFY(!ItemArtworkStore::isStandardType(QString()));
  QVERIFY(!ItemArtworkStore::isStandardType("Box")); // case-sensitive
  QVERIFY(!ItemArtworkStore::isStandardType("concept_art"));
}

void TestItemArtwork::displayNameMatchesStandardTypes() {
  QCOMPARE(ItemArtworkStore::standardTypeDisplayName("box"), QStringLiteral("Box"));
  QCOMPARE(ItemArtworkStore::standardTypeDisplayName("screenshot"), QStringLiteral("Screenshot"));
  QCOMPARE(ItemArtworkStore::standardTypeDisplayName("title"), QStringLiteral("Title Screen"));
  QCOMPARE(ItemArtworkStore::standardTypeDisplayName("marquee"), QStringLiteral("Marquee"));
  QCOMPARE(ItemArtworkStore::standardTypeDisplayName("fanart"), QStringLiteral("Fan Art"));
  QCOMPARE(ItemArtworkStore::standardTypeDisplayName("logo"), QStringLiteral("Logo"));
  // Non-standard types yield empty so callers can supply their own label.
  QVERIFY(ItemArtworkStore::standardTypeDisplayName("concept_art").isEmpty());
  QVERIFY(ItemArtworkStore::standardTypeDisplayName(QString()).isEmpty());
}

void TestItemArtwork::loadReturnsKeyedRowForMissingEntry() {
  const QString conn = "ia_load_missing";
  auto db = openMemoryDb(conn);
  QVERIFY(db.isOpen());

  auto result = ItemArtworkStore::load(db, "uuid-1", "/missing", "box");
  QVERIFY(result.isOk());
  ItemArtwork a = result.value();
  QCOMPARE(a.collectionUuid, QStringLiteral("uuid-1"));
  QCOMPARE(a.path, QStringLiteral("/missing"));
  QCOMPARE(a.artworkType, QStringLiteral("box"));
  QVERIFY(a.manualPath.isEmpty());
  QVERIFY(a.updatedAt.isEmpty());

  closeAndRemove(db, conn);
}

void TestItemArtwork::saveAndLoadRoundTrip() {
  const QString conn = "ia_round_trip";
  auto db = openMemoryDb(conn);

  ItemArtwork a;
  a.collectionUuid = "uuid-1";
  a.path = "/games/sonic.bin";
  a.artworkType = "box";
  a.manualPath = "/art/box/sonic.png";
  QVERIFY(ItemArtworkStore::save(db, a).isOk());

  auto loaded = ItemArtworkStore::load(db, "uuid-1", "/games/sonic.bin", "box");
  QVERIFY(loaded.isOk());
  ItemArtwork r = loaded.value();
  QCOMPARE(r.collectionUuid, a.collectionUuid);
  QCOMPARE(r.path, a.path);
  QCOMPARE(r.artworkType, a.artworkType);
  QCOMPARE(r.manualPath, a.manualPath);
  QVERIFY(!r.updatedAt.isEmpty()); // save() stamps current UTC ISO time

  closeAndRemove(db, conn);
}

void TestItemArtwork::saveOverwritesExistingRow() {
  const QString conn = "ia_upsert";
  auto db = openMemoryDb(conn);

  ItemArtwork a;
  a.collectionUuid = "uuid-1";
  a.path = "/p";
  a.artworkType = "box";
  a.manualPath = "/first.png";
  QVERIFY(ItemArtworkStore::save(db, a).isOk());

  a.manualPath = "/second.png";
  QVERIFY(ItemArtworkStore::save(db, a).isOk());

  QCOMPARE(ItemArtworkStore::load(db, "uuid-1", "/p", "box").value().manualPath,
           QStringLiteral("/second.png"));

  // Only one row should exist for the (uuid, path, type) triple.
  QSqlQuery q(db);
  QVERIFY(q.exec("SELECT COUNT(*) FROM item_artwork"));
  QVERIFY(q.next());
  QCOMPARE(q.value(0).toInt(), 1);

  closeAndRemove(db, conn);
}

void TestItemArtwork::distinguishesByArtworkType() {
  const QString conn = "ia_by_type";
  auto db = openMemoryDb(conn);

  ItemArtwork box;
  box.collectionUuid = "uuid-1";
  box.path = "/p";
  box.artworkType = "box";
  box.manualPath = "/box.png";
  QVERIFY(ItemArtworkStore::save(db, box).isOk());

  ItemArtwork shot;
  shot.collectionUuid = "uuid-1";
  shot.path = "/p";
  shot.artworkType = "screenshot";
  shot.manualPath = "/shot.png";
  QVERIFY(ItemArtworkStore::save(db, shot).isOk());

  QCOMPARE(ItemArtworkStore::load(db, "uuid-1", "/p", "box").value().manualPath,
           QStringLiteral("/box.png"));
  QCOMPARE(ItemArtworkStore::load(db, "uuid-1", "/p", "screenshot").value().manualPath,
           QStringLiteral("/shot.png"));

  closeAndRemove(db, conn);
}

void TestItemArtwork::loadAllForItemReturnsAllRowsInInsertionOrder() {
  const QString conn = "ia_load_all";
  auto db = openMemoryDb(conn);

  // Insert in non-canonical order; loadAllForItem orders by id (insertion),
  // not by the standardTypes() priority. Callers that want display order
  // should re-sort themselves so the storage stays index-friendly.
  for (const QString &type :
       {QStringLiteral("logo"), QStringLiteral("box"), QStringLiteral("screenshot")}) {
    ItemArtwork a;
    a.collectionUuid = "uuid-1";
    a.path = "/p";
    a.artworkType = type;
    a.manualPath = "/" + type + ".png";
    QVERIFY(ItemArtworkStore::save(db, a).isOk());
  }

  auto loaded = ItemArtworkStore::loadAllForItem(db, "uuid-1", "/p");
  QVERIFY(loaded.isOk());
  const auto rows = loaded.value();
  QCOMPARE(rows.size(), 3);
  QCOMPARE(rows[0].artworkType, QStringLiteral("logo"));
  QCOMPARE(rows[1].artworkType, QStringLiteral("box"));
  QCOMPARE(rows[2].artworkType, QStringLiteral("screenshot"));

  // Empty for an unknown item.
  auto none = ItemArtworkStore::loadAllForItem(db, "uuid-1", "/missing");
  QVERIFY(none.isOk());
  QVERIFY(none.value().isEmpty());

  closeAndRemove(db, conn);
}

void TestItemArtwork::removeDeletesOnlyTargetedRow() {
  const QString conn = "ia_remove_one";
  auto db = openMemoryDb(conn);

  for (const QString &type : {QStringLiteral("box"), QStringLiteral("screenshot")}) {
    ItemArtwork a;
    a.collectionUuid = "uuid-1";
    a.path = "/p";
    a.artworkType = type;
    a.manualPath = "/" + type + ".png";
    QVERIFY(ItemArtworkStore::save(db, a).isOk());
  }

  QVERIFY(ItemArtworkStore::remove(db, "uuid-1", "/p", "box").isOk());
  // Removing again must succeed (idempotent).
  QVERIFY(ItemArtworkStore::remove(db, "uuid-1", "/p", "box").isOk());

  QVERIFY(ItemArtworkStore::load(db, "uuid-1", "/p", "box").value().manualPath.isEmpty());
  QCOMPARE(ItemArtworkStore::load(db, "uuid-1", "/p", "screenshot").value().manualPath,
           QStringLiteral("/screenshot.png"));

  closeAndRemove(db, conn);
}

void TestItemArtwork::saveRejectsEmptyPathOrType() {
  const QString conn = "ia_reject_empty";
  auto db = openMemoryDb(conn);

  ItemArtwork noPath;
  noPath.collectionUuid = "uuid-1";
  noPath.artworkType = "box";
  auto pathResult = ItemArtworkStore::save(db, noPath);
  QVERIFY(pathResult.isError());
  QCOMPARE(pathResult.error().code, ErrorUtils::ErrorCode::InvalidArgument);

  ItemArtwork noType;
  noType.collectionUuid = "uuid-1";
  noType.path = "/p";
  auto typeResult = ItemArtworkStore::save(db, noType);
  QVERIFY(typeResult.isError());
  QCOMPARE(typeResult.error().code, ErrorUtils::ErrorCode::InvalidArgument);

  closeAndRemove(db, conn);
}

void TestItemArtwork::findStandardArtworkLooksInTypeSubdirectory() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  // Layout: {artDir}/box/Sonic.png — the subdirectory IS the type id.
  QDir(dir.path()).mkdir("box");
  const QString boxPath = dir.filePath("box/Sonic.png");
  QVERIFY(touchFile(boxPath));

  QCOMPARE(ItemArtworkStore::findStandardArtwork("Sonic", dir.path(), "box"), boxPath);
  // Different basename -> no match (we don't substring-match).
  QVERIFY(ItemArtworkStore::findStandardArtwork("Other", dir.path(), "box").isEmpty());
  // Type subdirectory missing -> no match (no recursion to root).
  QVERIFY(ItemArtworkStore::findStandardArtwork("Sonic", dir.path(), "marquee").isEmpty());
}

void TestItemArtwork::findStandardArtworkRejectsNonStandardTypes() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  // Even if the user creates a custom-named subdir on disk, find() refuses it.
  // Custom types route through manual-link only — that contract is enforced
  // here, not at the call site.
  QDir(dir.path()).mkdir("concept_art");
  QVERIFY(touchFile(dir.filePath("concept_art/Sonic.png")));

  QVERIFY(ItemArtworkStore::findStandardArtwork("Sonic", dir.path(), "concept_art").isEmpty());
  QVERIFY(ItemArtworkStore::findStandardArtwork("Sonic", dir.path(), QString()).isEmpty());
  QVERIFY(ItemArtworkStore::findStandardArtwork(QString(), dir.path(), "box").isEmpty());
  QVERIFY(ItemArtworkStore::findStandardArtwork("Sonic", QString(), "box").isEmpty());
}

void TestItemArtwork::findStandardArtworkMatchesCaseInsensitiveExtensions() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QDir(dir.path()).mkdir("screenshot");
  // Drop a screenshot with an uppercase extension to exercise the upper-case
  // probe in findStandardArtwork.
  const QString upper = dir.filePath("screenshot/Sonic.PNG");
  QVERIFY(touchFile(upper));
  // On Windows's case-insensitive filesystem the matcher's lowercase
  // probe finds "Sonic.PNG" but returns the lowercase candidate string;
  // Qt's canonicalFilePath doesn't normalise case on Windows (only
  // resolves symlinks/dots), so compare via case-insensitive match plus
  // a file-exists guard.
  const QString found = ItemArtworkStore::findStandardArtwork("Sonic", dir.path(), "screenshot");
  QVERIFY2(QFile::exists(found), qPrintable(QString("result does not exist: %1").arg(found)));
  QVERIFY2(QString::compare(found, upper, Qt::CaseInsensitive) == 0,
           qPrintable(QString("found %1 != upper %2 (case-insensitive)").arg(found, upper)));
}

void TestItemArtwork::resolveArtworkPathPrefersValidOverride() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QDir(dir.path()).mkdir("box");
  const QString autoPath = dir.filePath("box/Sonic.png");
  const QString overridePath = dir.filePath("box/Custom.png");
  QVERIFY(touchFile(autoPath));
  QVERIFY(touchFile(overridePath));

  // Override wins, even when subdirectory auto-discovery would have returned
  // a different file.
  QCOMPARE(ItemArtworkStore::resolveArtworkPath(overridePath, "Sonic", dir.path(), "box"),
           overridePath);
}

void TestItemArtwork::resolveArtworkPathFallsBackForStandardTypes() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QDir(dir.path()).mkdir("box");
  const QString autoPath = dir.filePath("box/Sonic.png");
  QVERIFY(touchFile(autoPath));

  // No override -> auto-discovery in {artDir}/{type}/ kicks in for standards.
  QCOMPARE(ItemArtworkStore::resolveArtworkPath(QString(), "Sonic", dir.path(), "box"), autoPath);
  // Whitespace-only override is treated as unset (matches the manual-link
  // resolver's behaviour).
  QCOMPARE(ItemArtworkStore::resolveArtworkPath("   ", "Sonic", dir.path(), "box"), autoPath);
}

void TestItemArtwork::resolveArtworkPathMissingOverrideReturnsEmpty() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QDir(dir.path()).mkdir("box");
  // An auto-discoverable file exists, but the user set a stale override
  // pointing at a non-existent path. We deliberately do NOT silently fall
  // back to auto-discovery — silent fallback would mask a typo'd override.
  const QString autoPath = dir.filePath("box/Sonic.png");
  QVERIFY(touchFile(autoPath));
  const QString stale = dir.filePath("box/Missing.png");
  QVERIFY(ItemArtworkStore::resolveArtworkPath(stale, "Sonic", dir.path(), "box").isEmpty());
}

void TestItemArtwork::resolveArtworkPathCustomTypeOnlyHonoursOverride() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  // Custom types route through manual-link only — even if the user creates
  // a `concept_art/` subdirectory on disk it must NOT be auto-discovered.
  QDir(dir.path()).mkdir("concept_art");
  const QString shadowAuto = dir.filePath("concept_art/Sonic.png");
  QVERIFY(touchFile(shadowAuto));

  // No override + custom type -> empty, regardless of disk layout.
  QVERIFY(ItemArtworkStore::resolveArtworkPath(QString(), "Sonic", dir.path(), "concept_art")
              .isEmpty());

  // With a valid override the file resolves normally.
  const QString overridePath = dir.filePath("concept_art/Custom.png");
  QVERIFY(touchFile(overridePath));
  QCOMPARE(ItemArtworkStore::resolveArtworkPath(overridePath, "Sonic", dir.path(), "concept_art"),
           overridePath);
}

void TestItemArtwork::resolveArtworkPathTildeOnlyExpandsHomePrefix() {
#ifdef Q_OS_WIN
  QSKIP("QDir::homePath() resolves via USERPROFILE on Windows; the HOME override has no effect.");
#else
  // Point HOME at a private directory inside a temp root so the "~/" case can
  // plant a real file without touching the developer's home directory (Unix
  // QDir::homePath() re-reads HOME on every call, so a scoped override works).
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString home = root.filePath("home");
  QVERIFY(QDir().mkpath(home));
  const QByteArray oldHome = qgetenv("HOME");
  qputenv("HOME", home.toUtf8());
  const auto restoreHome = qScopeGuard([&oldHome]() { qputenv("HOME", oldHome); });

  QVERIFY(touchFile(home + "/Cover.png"));
  // A "~/" override expands to the home directory.
  QCOMPARE(ItemArtworkStore::resolveArtworkPath("~/Cover.png", "Guide", QString(), "box"),
           home + "/Cover.png");

  // Regression: the old expandTilde turned ANY leading '~' into the home
  // path, so "~backup/..." wrongly resolved to "<home>backup/...". Plant a
  // file at exactly that wrong location and verify the override does NOT
  // resolve: a tilde not followed by a slash is a literal file name.
  const QString wrongDir = home + "backup";
  QVERIFY(QDir().mkpath(wrongDir));
  QVERIFY(touchFile(wrongDir + "/Cover.png"));
  QVERIFY(ItemArtworkStore::resolveArtworkPath("~backup/Cover.png", "Guide", QString(), "box")
              .isEmpty());

  // Same rules apply to the artwork directory used for auto-discovery.
  QVERIFY(QDir().mkpath(home + "/artwork/box"));
  QVERIFY(touchFile(home + "/artwork/box/Guide.png"));
  QCOMPARE(ItemArtworkStore::resolveArtworkPath(QString(), "Guide", "~/artwork", "box"),
           home + "/artwork/box/Guide.png");
  QVERIFY(ItemArtworkStore::resolveArtworkPath(QString(), "Guide", "~artwork", "box").isEmpty());
#endif
}

// ─────────────────────────────────────────────────────────────────────────────
// resolveCoverPath — the one rule that decides what `items.artwork_path` holds
// (Kartend-jkty9). The scan pass and the save-time write-through are both
// callers of this; drift between them would put the DB-side predicates back
// into disagreement with each other.
// ─────────────────────────────────────────────────────────────────────────────

void TestItemArtwork::resolveCoverPathFallsBackToAutoDiscoveryWithNoLinks() {
  // The overwhelmingly common case — an item the user has never hand-linked.
  QCOMPARE(ItemArtworkStore::resolveCoverPath({}, QStringLiteral("/art/Overture.png")),
           QStringLiteral("/art/Overture.png"));
  QVERIFY(ItemArtworkStore::resolveCoverPath({}, QString()).isEmpty());
}

void TestItemArtwork::resolveCoverPathPrefersAManualCoverLink() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString picked = QDir(dir.path()).filePath(QStringLiteral("picked.png"));
  QVERIFY(touchFile(picked));

  const QHash<QString, QString> links{{QStringLiteral("front"), picked}};
  // A link outranks auto-discovery, matching what the sidebar gallery renders.
  QCOMPARE(ItemArtworkStore::resolveCoverPath(links, QStringLiteral("/art/auto.png")), picked);
  // And it supplies a cover for an item auto-discovery found nothing for.
  QCOMPARE(ItemArtworkStore::resolveCoverPath(links, QString()), picked);
}

void TestItemArtwork::resolveCoverPathSkipsALinkWhoseFileIsGone() {
  const QHash<QString, QString> links{
      {QStringLiteral("front"), QStringLiteral("/nowhere/deleted.png")}};
  // Counting the row's mere existence would report a cover no render path can
  // resolve — the whole reason the check lives here rather than in a JOIN.
  QVERIFY(ItemArtworkStore::resolveCoverPath(links, QString()).isEmpty());
  // A stale link must not swallow the auto-discovered cover either.
  QCOMPARE(ItemArtworkStore::resolveCoverPath(links, QStringLiteral("/art/auto.png")),
           QStringLiteral("/art/auto.png"));
}

void TestItemArtwork::resolveCoverPathIgnoresGalleryOnlyTypes() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString logo = QDir(dir.path()).filePath(QStringLiteral("badge.png"));
  QVERIFY(touchFile(logo));

  // `logo` is absent from ArtworkUtils::coverSubdirPriority(), so it is never
  // auto-discovered as a cover and a link on it is gallery-only.
  QVERIFY(
      ItemArtworkStore::resolveCoverPath({{QStringLiteral("logo"), logo}}, QString()).isEmpty());
  QVERIFY(ItemArtworkStore::resolveCoverPath({{QStringLiteral("mycustomtype"), logo}}, QString())
              .isEmpty());
}

void TestItemArtwork::resolveCoverPathIgnoresScrapeWrittenNonStandardTypes() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString mix = QDir(dir.path()).filePath(QStringLiteral("composite.png"));
  QVERIFY(touchFile(mix));

  // Kartend-u67w0: the scraper records an item_artwork row for every
  // non-standard image it downloads (mixrbv1/2, box-3d). Those rows are
  // bookkeeping for the sidebar gallery, not user intent — they must not
  // displace the auto-discovered cover, and they never supply one on their
  // own (the files themselves still auto-discover via their subdirs).
  const QHash<QString, QString> scrapeRows{{QStringLiteral("mixrbv1"), mix},
                                           {QStringLiteral("mixrbv2"), mix},
                                           {QStringLiteral("box-3d"), mix}};
  QCOMPARE(ItemArtworkStore::resolveCoverPath(scrapeRows, QStringLiteral("/art/front/auto.png")),
           QStringLiteral("/art/front/auto.png"));
  QVERIFY(ItemArtworkStore::resolveCoverPath(scrapeRows, QString()).isEmpty());

  // The manual fold is exactly the standard cover types, in cover order.
  for (const QString &type : ItemArtworkStore::manualCoverTypes()) {
    QVERIFY(ItemArtworkStore::isStandardType(type));
    QVERIFY(ArtworkUtils::coverSubdirPriority().contains(type));
  }
  QCOMPARE(ItemArtworkStore::manualCoverTypes().first(), QStringLiteral("front"));
}

void TestItemArtwork::resolveCoverPathFollowsCoverTypePriority() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString front = QDir(dir.path()).filePath(QStringLiteral("front.png"));
  const QString box = QDir(dir.path()).filePath(QStringLiteral("box.png"));
  const QString screenshot = QDir(dir.path()).filePath(QStringLiteral("shot.png"));
  QVERIFY(touchFile(front));
  QVERIFY(touchFile(box));
  QVERIFY(touchFile(screenshot));

  QCOMPARE(ItemArtworkStore::resolveCoverPath({{QStringLiteral("box"), box},
                                               {QStringLiteral("front"), front},
                                               {QStringLiteral("screenshot"), screenshot}},
                                              QString()),
           front);
  // With the primary slot unlinked the next cover type in the cascade answers.
  QCOMPARE(
      ItemArtworkStore::resolveCoverPath(
          {{QStringLiteral("box"), box}, {QStringLiteral("screenshot"), screenshot}}, QString()),
      box);
}

void TestItemArtwork::resolveCoverPathFallsThroughABrokenLinkToTheNextType() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString front = QDir(dir.path()).filePath(QStringLiteral("front.png"));
  const QString box = QDir(dir.path()).filePath(QStringLiteral("box.png"));
  QVERIFY(touchFile(front));
  QVERIFY(touchFile(box));
  const QHash<QString, QString> links{{QStringLiteral("front"), front},
                                      {QStringLiteral("box"), box}};
  const QString autoDiscovered = QStringLiteral("/art/auto.png");
  QCOMPARE(ItemArtworkStore::resolveCoverPath(links, autoDiscovered), front);

  // Once the front file is deleted the walk has to go on to the box link. The
  // non-empty auto-discovered path is what a walk that gave up at the broken
  // link would answer with.
  QVERIFY(QFile::remove(front));
  QCOMPARE(ItemArtworkStore::resolveCoverPath(links, autoDiscovered), box);
}

void TestItemArtwork::resolveCoverPathTrimsTheLink() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString picked = QDir(dir.path()).filePath(QStringLiteral("picked.png"));
  QVERIFY(touchFile(picked));

  const QHash<QString, QString> links{
      {QStringLiteral("front"), QStringLiteral("  ") + picked + QStringLiteral("  ")}};
  QCOMPARE(ItemArtworkStore::resolveCoverPath(links, QStringLiteral("/art/auto.png")), picked);
}

void TestItemArtwork::resolveCoverPathExpandsATildeLink() {
#ifdef Q_OS_WIN
  QSKIP("QDir::homePath() resolves via USERPROFILE on Windows; the HOME override has no effect.");
#else
  // Same scoped HOME override as resolveArtworkPathTildeOnlyExpandsHomePrefix.
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QString home = QDir(root.path()).filePath(QStringLiteral("home"));
  QVERIFY(QDir().mkpath(home));
  const bool hadHome = qEnvironmentVariableIsSet("HOME");
  const QByteArray oldHome = qgetenv("HOME");
  qputenv("HOME", home.toUtf8());
  const auto restoreHome = qScopeGuard([hadHome, &oldHome]() {
    if (hadHome) {
      qputenv("HOME", oldHome);
    } else {
      qunsetenv("HOME");
    }
  });

  const QString cover = QDir(home).filePath(QStringLiteral("Cover.png"));
  QVERIFY(touchFile(cover));
  const QHash<QString, QString> links{{QStringLiteral("front"), QStringLiteral("~/Cover.png")}};
  QCOMPARE(ItemArtworkStore::resolveCoverPath(links, QStringLiteral("/art/auto.png")), cover);
#endif
}

// ─────────────────────────────────────────────────────────────────────────────
// loadManualCoverPaths — the bulk form the RENDER surfaces read (Kartend-1js9j).
// The grid tile, the cover-flow card and the hideMissingArtwork predicate all
// consult this map instead of asking the database per item, so it has to agree
// with resolveCoverPath row for row.
// ─────────────────────────────────────────────────────────────────────────────

void TestItemArtwork::loadManualCoverPathsMapsEveryHandLinkedItem() {
  const QString conn = QStringLiteral("test_itemartwork_manualmap");
  QSqlDatabase db = openMemoryDb(conn);
  QVERIFY(db.isOpen());
  auto guard = qScopeGuard([&db, &conn]() { closeAndRemove(db, conn); });

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString frontArt = QDir(dir.path()).filePath(QStringLiteral("hand-picked.png"));
  const QString boxArt = QDir(dir.path()).filePath(QStringLiteral("second.png"));
  QVERIFY(touchFile(frontArt));
  QVERIFY(touchFile(boxArt));

  const auto link = [&db](const QString &path, const QString &type, const QString &file) {
    ItemArtwork row;
    row.collectionUuid = QStringLiteral("uuid-a");
    row.path = path;
    row.artworkType = type;
    row.manualPath = file;
    QVERIFY(!ItemArtworkStore::save(db, row).isError());
  };
  // Two items, one of them linked on two cover types so the priority fold is
  // exercised through the bulk path and not just the single-item one.
  link(QStringLiteral("/media/Overture.flac"), QStringLiteral("box"), boxArt);
  link(QStringLiteral("/media/Overture.flac"), QStringLiteral("front"), frontArt);
  link(QStringLiteral("/media/Nocturne.flac"), QStringLiteral("box"), boxArt);

  auto result = ItemArtworkStore::loadManualCoverPaths(db);
  QVERIFY(!result.isError());
  const QHash<QString, QString> covers = result.value();
  QCOMPARE(covers.size(), 2);
  // `front` outranks `box` for the item that carries both — same order
  // resolveCoverPath applies, which is what the tile has to paint.
  QCOMPARE(covers.value(QStringLiteral("/media/Overture.flac")), frontArt);
  QCOMPARE(covers.value(QStringLiteral("/media/Nocturne.flac")), boxArt);
}

void TestItemArtwork::loadManualCoverPathsSkipsGalleryOnlyAndBrokenLinks() {
  const QString conn = QStringLiteral("test_itemartwork_manualmap_skips");
  QSqlDatabase db = openMemoryDb(conn);
  QVERIFY(db.isOpen());
  auto guard = qScopeGuard([&db, &conn]() { closeAndRemove(db, conn); });

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString logoArt = QDir(dir.path()).filePath(QStringLiteral("badge.png"));
  QVERIFY(touchFile(logoArt));

  const auto link = [&db](const QString &path, const QString &type, const QString &file) {
    ItemArtwork row;
    row.collectionUuid = QStringLiteral("uuid-a");
    row.path = path;
    row.artworkType = type;
    row.manualPath = file;
    QVERIFY(!ItemArtworkStore::save(db, row).isError());
  };
  // Gallery-only types never supply a cover, so neither of these items may
  // appear — a tile that showed one would contradict what the DB predicates
  // count. The scraper writes exactly this shape for non-standard types.
  link(QStringLiteral("/media/Logo.flac"), QStringLiteral("logo"), logoArt);
  link(QStringLiteral("/media/Custom.flac"), QStringLiteral("wheel"), logoArt);
  // A cover-type link whose file has been deleted since is skipped too, so the
  // map can never pin a cover the render path cannot load.
  link(QStringLiteral("/media/Gone.flac"), QStringLiteral("front"),
       QDir(dir.path()).filePath(QStringLiteral("deleted.png")));

  auto result = ItemArtworkStore::loadManualCoverPaths(db);
  QVERIFY(!result.isError());
  QVERIFY(result.value().isEmpty());
}

void TestItemArtwork::loadManualCoverPathsIsEmptyWithoutLinks() {
  const QString conn = QStringLiteral("test_itemartwork_manualmap_empty");
  QSqlDatabase db = openMemoryDb(conn);
  QVERIFY(db.isOpen());
  auto guard = qScopeGuard([&db, &conn]() { closeAndRemove(db, conn); });

  // The overwhelmingly common library. The consumers branch on isEmpty() to
  // stay off the hot path entirely, so "no rows" must really mean an empty map
  // and not a map of empty values.
  auto result = ItemArtworkStore::loadManualCoverPaths(db);
  QVERIFY(!result.isError());
  QVERIFY(result.value().isEmpty());

  // A row saved with a cleared manual path (the links dialog's "clear" writes
  // NULL rather than deleting) must not count either.
  ItemArtwork row;
  row.collectionUuid = QStringLiteral("uuid-a");
  row.path = QStringLiteral("/media/Overture.flac");
  row.artworkType = QStringLiteral("front");
  QVERIFY(!ItemArtworkStore::save(db, row).isError());
  auto cleared = ItemArtworkStore::loadManualCoverPaths(db);
  QVERIFY(!cleared.isError());
  QVERIFY(cleared.value().isEmpty());
}

void TestItemArtwork::loadManualCoverPathsFallsThroughBrokenAndIgnoresBlankLinks() {
  // Declared before the guard, so the connection is closed before the directory
  // that holds the database file is deleted.
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString conn = QStringLiteral("test_itemartwork_manualmap_fallthrough");
  const QString dbPath = QDir(dir.path()).filePath(QStringLiteral("artwork.db"));
  QSqlDatabase db = openDb(conn, dbPath);
  auto guard = qScopeGuard([&db, &conn]() { closeAndRemove(db, conn); });
  QVERIFY(db.isOpen());
  QVERIFY(QFile::exists(dbPath));

  const QString boxArt = QDir(dir.path()).filePath(QStringLiteral("box.png"));
  QVERIFY(touchFile(boxArt));
  const QString deleted = QDir(dir.path()).filePath(QStringLiteral("deleted.png"));
  QVERIFY(!QFile::exists(deleted));
  const QString blank = QStringLiteral("   ");

  const auto link = [&db](const QString &path, const QString &type, const QString &file) {
    ItemArtwork row;
    row.collectionUuid = QStringLiteral("uuid-a");
    row.path = path;
    row.artworkType = type;
    row.manualPath = file;
    QVERIFY(!ItemArtworkStore::save(db, row).isError());
  };
  // The front link outranks the box link but its file is gone: the bulk fold
  // has to answer with the box file, as resolveCoverPath does for one item.
  link(QStringLiteral("/media/Overture.flac"), QStringLiteral("front"), deleted);
  link(QStringLiteral("/media/Overture.flac"), QStringLiteral("box"), boxArt);
  // Whitespace gets past the query's manual_path != '' filter, so only the fold
  // can drop it.
  link(QStringLiteral("/media/Nocturne.flac"), QStringLiteral("front"), blank);

  // The blank row is stored as written; otherwise its missing map entry below
  // would prove nothing.
  auto stored =
      ItemArtworkStore::load(db, QStringLiteral("uuid-a"), QStringLiteral("/media/Nocturne.flac"),
                             QStringLiteral("front"));
  QVERIFY(!stored.isError());
  QCOMPARE(stored.value().manualPath, blank);

  auto result = ItemArtworkStore::loadManualCoverPaths(db);
  QVERIFY(!result.isError());
  const QHash<QString, QString> covers = result.value();
  QCOMPARE(covers.value(QStringLiteral("/media/Overture.flac")), boxArt);
  QVERIFY(!covers.contains(QStringLiteral("/media/Nocturne.flac")));
  QCOMPARE(covers.size(), 1);
}

void TestItemArtwork::loadManualCoverPathsReportsAClosedDatabase() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString conn = QStringLiteral("test_itemartwork_manualmap_closed");
  QSqlDatabase db = openDb(conn, QDir(dir.path()).filePath(QStringLiteral("artwork.db")));
  auto guard = qScopeGuard([&db, &conn]() { closeAndRemove(db, conn); });
  QVERIFY(db.isOpen());
  // The same connection answers while it is open, so the error below comes from
  // closing it and not from a database that never worked.
  QVERIFY(!ItemArtworkStore::loadManualCoverPaths(db).isError());

  db.close();
  auto result = ItemArtworkStore::loadManualCoverPaths(db);
  QVERIFY(result.isError());
  QCOMPARE(result.error().code, ErrorUtils::ErrorCode::DatabaseNotOpen);
}

QTEST_MAIN(TestItemArtwork)
#include "test_itemartwork.moc"
