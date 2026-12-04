#include "datlibrarydiscovery.h"
#include "datlibrarystate.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

namespace {

bool writeCatalogue(const QString &path) {
  QFile file(path);
  const QByteArray data = R"xml(<?xml version="1.0"?>
<datafile>
  <header><name>Concert Recordings</name></header>
  <game name="Entry"><rom name="Entry.mkv" size="1" crc="deadbeef"/></game>
</datafile>
)xml";
  return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.flush();
}

DatCollectionMatch::CollectionInfo concertCollection() {
  DatCollectionMatch::CollectionInfo collection;
  collection.uuid = QStringLiteral("concerts");
  collection.name = QStringLiteral("Concert Recordings");
  collection.extensions = {QStringLiteral("mkv")};
  return collection;
}

} // namespace

class TestDatLibraryDirectoryDiscovery : public QObject {
  Q_OBJECT

private slots:
  void excludesDotSubtrees();
  void capsCandidatesBeforeDismissalAndValidation();
};

void TestDatLibraryDirectoryDiscovery::excludesDotSubtrees() {
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const QDir root(temp.filePath(QStringLiteral(".library")));
  QVERIFY(root.mkpath(QStringLiteral(".cache/child")));
  QVERIFY(root.mkpath(QStringLiteral("music.cache/child")));
  QVERIFY(root.mkpath(QStringLiteral("music.cache/.metadata")));
  const QStringList excluded{QStringLiteral(".cache/hidden.dat"),
                             QStringLiteral(".cache/child/nested.dat"),
                             QStringLiteral("music.cache/.metadata/nested.dat")};
  QStringList eligible{QStringLiteral("root.dat"), QStringLiteral("music.cache/child/ordinary.dat"),
                       QStringLiteral("music.cache/ordinary.xml")};
#ifdef Q_OS_UNIX
  QVERIFY(root.mkpath(QStringLiteral("line\nbreak")));
  eligible.append(QStringLiteral("line\nbreak/newline.dat"));
#endif
  for (const QString &path : excluded + eligible) {
    QVERIFY(writeCatalogue(root.filePath(path)));
  }
  QVERIFY(writeCatalogue(root.filePath(QStringLiteral("not-a-catalogue.txt"))));
#ifdef Q_OS_UNIX
  QVERIFY(QFile::link(root.filePath(eligible.first()), root.filePath(QStringLiteral("alias.dat"))));
  QVERIFY(QFile::link(root.filePath(QStringLiteral("music.cache")),
                      root.filePath(QStringLiteral("alias-directory"))));
#endif

  const QString dotBasename = QStringLiteral(".catalogue.dat");
  QVERIFY(writeCatalogue(root.filePath(dotBasename)));

  // Explicitly expose dot entries so even a platform that hides them
  // natively exercises the same discovery filter used by the scan.
  const auto visibleForTest = QDir::Files | QDir::NoSymLinks | QDir::Hidden;
  const QStringList catalogueFilters{QStringLiteral("*.dat"), QStringLiteral("*.xml")};
  QDirIterator raw(root.path(), catalogueFilters, visibleForTest, QDirIterator::Subdirectories);
  QStringList rawPaths;
  while (raw.hasNext()) {
    rawPaths.append(root.relativeFilePath(raw.next()));
  }
  for (const QString &path : excluded) {
    QVERIFY(rawPaths.contains(path));
  }

  auto exposedOrder = rawPaths;
  for (const QString &path : excluded) {
    exposedOrder.removeAll(path);
  }
  QStringList opened;
  QStringList yielded;
  DatLibraryDiscovery::ScanOptions options;
  options.exposeHiddenForTest = true;
  options.directoryOpened = [&](const QString &path) {
    opened.append(root.relativeFilePath(path));
  };
  options.candidateYielded = [&](const QString &path) {
    yielded.append(root.relativeFilePath(path));
  };
  const auto collection = concertCollection();
  const auto exposed = DatLibraryDiscovery::scan(root.path(), {collection}, {}, options);
  QStringList expectedOpened{root.relativeFilePath(root.path()), QStringLiteral("music.cache"),
                             QStringLiteral("music.cache/child")};
#ifdef Q_OS_UNIX
  expectedOpened.append(QStringLiteral("line\nbreak"));
#endif
  expectedOpened.sort();
  opened.sort();
  QCOMPARE(opened, expectedOpened);
  QVERIFY(yielded.contains(dotBasename));
  QCOMPARE(yielded, exposedOrder);
  QCOMPARE(exposed.scannedDats, eligible.size() + 1);
  QCOMPARE(exposed.proposals.size(), eligible.size() + 1);
  QVERIFY(exposed.unmatched.isEmpty());

  // Native handling of a dot-prefixed file depends on the platform.
  const auto nativeFilters = QDir::Files | QDir::NoSymLinks;
  if (root.entryList({dotBasename}, nativeFilters).contains(dotBasename)) {
    eligible.append(dotBasename);
  }
  auto expected = eligible;
  expected.sort();

  const auto result = DatLibraryScan::scan(root.path(), {collection}, {});
  QCOMPARE(result.scannedDats, eligible.size());
  QVERIFY(result.unmatched.isEmpty());
  QStringList proposed;
  for (const auto &proposal : result.proposals) {
    proposed.append(root.relativeFilePath(proposal.datPath));
    QVERIFY(!proposal.candidates.isEmpty());
    QCOMPARE(proposal.candidates.first().collectionUuid, collection.uuid);
  }
  proposed.sort();
  QCOMPARE(proposed, expected);

  for (const QString &badRoot :
       {QString(), root.filePath(QStringLiteral("missing")), root.filePath(eligible.first())}) {
    const auto invalid = DatLibraryScan::scan(badRoot, {collection}, {});
    QCOMPARE(invalid.scannedDats, 0);
    QVERIFY(invalid.proposals.isEmpty());
    QVERIFY(invalid.unmatched.isEmpty());
  }
}

void TestDatLibraryDirectoryDiscovery::capsCandidatesBeforeDismissalAndValidation() {
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const QDir root(temp.path());
  for (const QString &name :
       {QStringLiteral("first.dat"), QStringLiteral("second.xml"), QStringLiteral("third.dat")}) {
    QVERIFY(writeCatalogue(root.filePath(name)));
  }

  // Assign fixture roles in native traversal order, which need not be alphabetical.
  QDirIterator raw(root.path(), QDir::Files | QDir::NoSymLinks);
  QStringList order;
  while (raw.hasNext()) {
    order.append(raw.next());
  }
  QCOMPARE(order.size(), 3);
  const QFileInfo dismissed(order.at(0));
  const QSet<QString> dismissedKeys{DatLibraryState::dismissalKey(
      dismissed.canonicalFilePath(), dismissed.lastModified().toMSecsSinceEpoch())};
  QFile invalid(order.at(1));
  QVERIFY(invalid.open(QIODevice::WriteOnly | QIODevice::Truncate));
  invalid.close();

  DatLibraryDiscovery::ScanOptions options;
  QCOMPARE(options.candidateLimit, 5000);
  options.candidateLimit = 2;
  QStringList yielded;
  options.candidateYielded = [&](const QString &path) { yielded.append(path); };
  const auto collection = concertCollection();
  const auto capped = DatLibraryDiscovery::scan(root.path(), {collection}, dismissedKeys, options);
  QCOMPARE(yielded, order.first(2));
  QCOMPARE(capped.scannedDats, 0);
  QVERIFY(capped.proposals.isEmpty());
  QVERIFY(capped.unmatched.isEmpty());

  const auto complete = DatLibraryScan::scan(root.path(), {collection}, dismissedKeys);
  QCOMPARE(complete.scannedDats, 1);
  QCOMPARE(complete.proposals.size(), 1);
  QCOMPARE(complete.proposals.first().datPath, order.at(2));
  QVERIFY(complete.unmatched.isEmpty());
}

QTEST_GUILESS_MAIN(TestDatLibraryDirectoryDiscovery)
#include "test_datlibrarydirectorydiscovery.moc"
