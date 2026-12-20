// Tests for MetadataQueue::build / reevaluate. Pure logic over a
// caller-supplied metadata loader closure — no DB.
#include <QObject>
#include <QTest>

#include "itemmetadata.h"
#include "metadataqueue.h"

using ItemMetadataStore::ItemMetadata;
using MetadataQueue::Entry;
using MetadataQueue::InputRow;

class TestMetadataQueue : public QObject {
  Q_OBJECT
private slots:
  void itemWithFullMetadataIsExcluded();
  void itemMissingTitle_isQueuedWithTitleField();
  void itemMissingArtworkOnDisk_isQueuedRegardlessOfMetadata();
  void multipleMissingFields_listedInStableOrder();
  void nullLoader_marksAllTextFieldsMissing();
  void emptyItemName_fallsBackToFilePath();
  void whitespaceOnlyTextFields_countAsMissing();
  void collectionUuid_passedToLoaderAndCopiedToEntry();
  void hasArtworkOnDisk_copiedForEachEntry();
  void reevaluate_removesEntryWhenAllFieldsFilledIn();
  void reevaluate_keepsEntryIfArtworkStillMissing();
  void orderPreservedFromInput();
};

namespace {
ItemMetadata fullMetadata() {
  ItemMetadata md;
  md.title = "Concert";
  md.description = "A live recording.";
  md.genre = "Jazz";
  return md;
}
} // namespace

void TestMetadataQueue::itemWithFullMetadataIsExcluded() {
  QList<InputRow> inputs{InputRow{"/a/full.mp4", "Full Item", true}};
  const auto out = MetadataQueue::build(
      "u1", inputs, [](const QString &, const QString &) { return fullMetadata(); });
  QVERIFY(out.isEmpty());
}

void TestMetadataQueue::itemMissingTitle_isQueuedWithTitleField() {
  QList<InputRow> inputs{InputRow{"/a/notitle.mp4", "No Title", true}};
  const auto out = MetadataQueue::build("u1", inputs, [](const QString &, const QString &) {
    ItemMetadata md;
    md.description = "filled";
    md.genre = "filled";
    // title missing
    return md;
  });
  QCOMPARE(out.size(), 1);
  QVERIFY(out.first().missingFields.contains("Title"));
  QVERIFY(!out.first().missingFields.contains("Description"));
}

void TestMetadataQueue::itemMissingArtworkOnDisk_isQueuedRegardlessOfMetadata() {
  // Artwork is sourced from items.artwork_path (the scanner-resolved
  // file), not item_metadata — so even a fully-populated metadata row
  // gets queued if no artwork file matched.
  QList<InputRow> inputs{InputRow{"/a/coverless.mp4", "No Cover", /*hasArtwork=*/false}};
  const auto out = MetadataQueue::build(
      "u1", inputs, [](const QString &, const QString &) { return fullMetadata(); });
  QCOMPARE(out.size(), 1);
  QVERIFY(out.first().missingFields.contains("Artwork"));
}

void TestMetadataQueue::multipleMissingFields_listedInStableOrder() {
  QList<InputRow> inputs{InputRow{"/a/empty.mp4", "Empty Item", false}};
  const auto out = MetadataQueue::build(
      "u1", inputs, [](const QString &, const QString &) { return ItemMetadata{}; });
  QCOMPARE(out.size(), 1);
  // Order is deterministic: Title, Description, Genre, then Artwork.
  // Tests stability so the UI's bulleted list reads predictably.
  QCOMPARE(out.first().missingFields, (QStringList{"Title", "Description", "Genre", "Artwork"}));
}

void TestMetadataQueue::nullLoader_marksAllTextFieldsMissing() {
  const QList<InputRow> inputs{InputRow{"/a/concert.mp4", "Concert", true}};
  const auto out = MetadataQueue::build("u1", inputs, nullptr);
  QCOMPARE(out.size(), 1);
  QCOMPARE(out.first().missingFields, (QStringList{"Title", "Description", "Genre"}));
}

void TestMetadataQueue::emptyItemName_fallsBackToFilePath() {
  const QList<InputRow> inputs{InputRow{"/a/Live Concert.mp4", "", false}};
  const auto out = MetadataQueue::build(
      "u1", inputs, [](const QString &, const QString &) { return fullMetadata(); });
  QCOMPARE(out.size(), 1);
  QCOMPARE(out.first().itemName, inputs.first().filePath);
}

void TestMetadataQueue::whitespaceOnlyTextFields_countAsMissing() {
  const QList<InputRow> inputs{InputRow{"/a/concert.mp4", "Concert", true}};
  const auto out = MetadataQueue::build("u1", inputs, [](const QString &, const QString &) {
    ItemMetadata md;
    md.title = "   ";
    md.description = " \n\t ";
    md.genre = "\t";
    return md;
  });
  QCOMPARE(out.size(), 1);
  QCOMPARE(out.first().missingFields, (QStringList{"Title", "Description", "Genre"}));
}

void TestMetadataQueue::collectionUuid_passedToLoaderAndCopiedToEntry() {
  const QString collectionUuid = QStringLiteral("a2b39a46-9158-4d12-8210-fc9c77b26751");
  const QList<InputRow> inputs{InputRow{"/a/concert.mp4", "Concert", false}};
  QString loadedUuid;
  const auto out = MetadataQueue::build(collectionUuid, inputs,
                                        [&loadedUuid](const QString &uuid, const QString &) {
                                          loadedUuid = uuid;
                                          return fullMetadata();
                                        });
  QCOMPARE(loadedUuid, collectionUuid);
  QCOMPARE(out.size(), 1);
  QCOMPARE(out.first().collectionUuid, collectionUuid);
}

void TestMetadataQueue::hasArtworkOnDisk_copiedForEachEntry() {
  const QList<InputRow> inputs{InputRow{"/a/covered.mp4", "Covered", true},
                               InputRow{"/a/coverless.mp4", "Coverless", false}};
  const auto out = MetadataQueue::build(
      "u1", inputs, [](const QString &, const QString &) { return ItemMetadata{}; });
  QCOMPARE(out.size(), 2);
  QVERIFY(out[0].hasArtworkOnDisk);
  QVERIFY(!out[1].hasArtworkOnDisk);
}

void TestMetadataQueue::reevaluate_removesEntryWhenAllFieldsFilledIn() {
  Entry e;
  e.hasArtworkOnDisk = true;
  e.missingFields = {"Title"};
  const bool stillMissing = MetadataQueue::reevaluate(e, fullMetadata());
  QVERIFY(!stillMissing);
  QVERIFY(e.missingFields.isEmpty());
}

void TestMetadataQueue::reevaluate_keepsEntryIfArtworkStillMissing() {
  Entry e;
  e.hasArtworkOnDisk = false; // no artwork match at scan time
  e.missingFields = {"Title", "Artwork"};
  // Metadata is now fully populated, but artwork is a scanner-level
  // attribute. The entry must stay queued until the next rescan
  // refreshes hasArtworkOnDisk.
  const bool stillMissing = MetadataQueue::reevaluate(e, fullMetadata());
  QVERIFY(stillMissing);
  QCOMPARE(e.missingFields, QStringList{"Artwork"});
}

void TestMetadataQueue::orderPreservedFromInput() {
  // Caller usually supplies items in name-sort order so the queue
  // matches the grid. build() must NOT shuffle.
  QList<InputRow> inputs{InputRow{"/a/a.mp4", "Alpha", false}, InputRow{"/a/b.mp4", "Beta", false},
                         InputRow{"/a/c.mp4", "Gamma", false}};
  const auto out = MetadataQueue::build(
      "u1", inputs, [](const QString &, const QString &) { return ItemMetadata{}; });
  QCOMPARE(out.size(), 3);
  QCOMPARE(out[0].itemName, QStringLiteral("Alpha"));
  QCOMPARE(out[1].itemName, QStringLiteral("Beta"));
  QCOMPARE(out[2].itemName, QStringLiteral("Gamma"));
}

QTEST_MAIN(TestMetadataQueue)
#include "test_metadataqueue.moc"
