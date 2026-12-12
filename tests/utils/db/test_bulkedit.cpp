// Tests for BulkEdit::applyAction. Pure logic over ItemMetadata, no DB.
#include <QObject>
#include <QStringList>
#include <QTest>

#include "bulkedit.h"
#include "itemmetadata.h"

using BulkEdit::Action;
using ItemMetadataStore::ItemMetadata;

class TestBulkEdit : public QObject {
  Q_OBJECT
private slots:
  void addTag_appendsAndDedupesCaseInsensitively();
  void removeTag_dropsCaseInsensitively();
  void markHidden_onlyChangesRowsThatWerentAlreadyHidden();
  void clearRating_skipsRowsAlreadyUnset();
  void changedFlagDrivesPersistencePath();
  void source_stampedOnChangedRowsOnly();
  void setFlag_onlyChangesRowsThatNeedIt_data();
  void setFlag_onlyChangesRowsThatNeedIt();
  void blankTagParameter_leavesRowsUnchanged_data();
  void blankTagParameter_leavesRowsUnchanged();
  void actionRequiresParameter_data();
  void actionRequiresParameter();
};

namespace {
ItemMetadata makeItem(const QString &path, const QString &tagsJson = QString()) {
  ItemMetadata md;
  md.collectionUuid = "u1";
  md.path = path;
  md.tags = tagsJson;
  return md;
}
} // namespace

void TestBulkEdit::addTag_appendsAndDedupesCaseInsensitively() {
  QList<ItemMetadata> items{
      makeItem("/a", ItemMetadataStore::serializeTags({"live"})),
      makeItem("/b", ItemMetadataStore::serializeTags({"LIVE"})), // dedupe → no change
      makeItem("/c"), // empty tags → new tag added fresh
  };
  const auto out = BulkEdit::applyAction(Action::AddTag, "Live", items);
  QCOMPARE(out.size(), 3);
  // "live" matches "Live" case-insensitively, so adding a second one is a
  // no-op — the row stays untouched.
  QVERIFY(!out[0].changed);
  QVERIFY(!out[1].changed); // "LIVE" exists, same case-insensitive match
  QVERIFY(out[2].changed);
  QCOMPARE(ItemMetadataStore::parseTags(out[2].metadata.tags), QStringList{"Live"});
}

void TestBulkEdit::removeTag_dropsCaseInsensitively() {
  QList<ItemMetadata> items{
      makeItem("/a", ItemMetadataStore::serializeTags({"Live", "Jazz"})),
      makeItem("/b", ItemMetadataStore::serializeTags({"rock"})), // doesn't have the tag
  };
  const auto out = BulkEdit::applyAction(Action::RemoveTag, "LIVE", items);
  QVERIFY(out[0].changed);
  QCOMPARE(ItemMetadataStore::parseTags(out[0].metadata.tags), QStringList{"Jazz"});
  QVERIFY(!out[1].changed);
}

void TestBulkEdit::markHidden_onlyChangesRowsThatWerentAlreadyHidden() {
  ItemMetadata alreadyHidden;
  alreadyHidden.isHidden = true;
  QList<ItemMetadata> items{makeItem("/a"), alreadyHidden, makeItem("/c")};
  const auto out = BulkEdit::applyAction(Action::MarkHidden, QString(), items);
  QVERIFY(out[0].changed);
  QVERIFY(out[0].metadata.isHidden);
  QVERIFY(!out[1].changed); // was already hidden
  QVERIFY(out[2].changed);
}

void TestBulkEdit::clearRating_skipsRowsAlreadyUnset() {
  ItemMetadata rated;
  rated.rating = 8;
  ItemMetadata unrated;
  unrated.rating = -1;
  QList<ItemMetadata> items{rated, unrated};
  const auto out = BulkEdit::applyAction(Action::ClearRating, QString(), items);
  QVERIFY(out[0].changed);
  QCOMPARE(out[0].metadata.rating, -1);
  QVERIFY(!out[1].changed);
}

void TestBulkEdit::changedFlagDrivesPersistencePath() {
  // The persistence flag is the only contract the dialog has with us —
  // changed = true means the row must be written back; false means skip.
  ItemMetadata alreadyHidden;
  alreadyHidden.isHidden = true;
  QList<ItemMetadata> items{makeItem("/a"), alreadyHidden};
  const auto out = BulkEdit::applyAction(Action::MarkHidden, QString(), items);
  int writes = 0;
  for (const auto &change : out) {
    if (change.changed) ++writes;
  }
  QCOMPARE(writes, 1);
}

void TestBulkEdit::source_stampedOnChangedRowsOnly() {
  // Changed rows get source="user" so future scraper integrations can
  // tell user-touched rows from scraper-populated ones. Unchanged rows
  // must keep their original source.
  ItemMetadata original;
  original.source = "screenscraper";
  ItemMetadata fresh;
  QList<ItemMetadata> items{original, fresh};
  const auto out = BulkEdit::applyAction(Action::MarkHidden, QString(), items);
  // original had isHidden=false → would be changed, so source flips
  QVERIFY(out[0].changed);
  QCOMPARE(out[0].metadata.source, QStringLiteral("user"));
  QVERIFY(out[1].changed);
  QCOMPARE(out[1].metadata.source, QStringLiteral("user"));

  // Now exercise the no-op path: clearRating on rows that are already
  // unset must NOT touch the source.
  QList<ItemMetadata> rated{original}; // source = "screenscraper", rating = -1 (unset)
  const auto out2 = BulkEdit::applyAction(Action::ClearRating, QString(), rated);
  QVERIFY(!out2[0].changed);
  QCOMPARE(out2[0].metadata.source, QStringLiteral("screenscraper"));
}

void TestBulkEdit::setFlag_onlyChangesRowsThatNeedIt_data() {
  QTest::addColumn<Action>("action");
  QTest::addColumn<bool>("pinnedFlag");
  QTest::addColumn<bool>("requestedValue");

  QTest::newRow("MarkPinned") << Action::MarkPinned << true << true;
  QTest::newRow("UnmarkPinned") << Action::UnmarkPinned << true << false;
  QTest::newRow("MarkContinueLater") << Action::MarkContinueLater << false << true;
  QTest::newRow("UnmarkContinueLater") << Action::UnmarkContinueLater << false << false;
}

void TestBulkEdit::setFlag_onlyChangesRowsThatNeedIt() {
  QFETCH(Action, action);
  QFETCH(bool, pinnedFlag);
  QFETCH(bool, requestedValue);
  const auto flag = pinnedFlag ? &ItemMetadata::isPinned : &ItemMetadata::continueLater;

  ItemMetadata unset = makeItem("/unset");
  unset.*flag = false;
  unset.source = QStringLiteral("screenscraper");
  ItemMetadata set = makeItem("/set");
  set.*flag = true;
  set.source = QStringLiteral("thegamesdb");

  const auto out = BulkEdit::applyAction(action, QString(), {unset, set});
  QCOMPARE(out.size(), 2);
  QCOMPARE(out[0].metadata.*flag, requestedValue);
  QCOMPARE(out[1].metadata.*flag, requestedValue);
  QCOMPARE(out[0].changed, requestedValue);
  QCOMPARE(out[1].changed, !requestedValue);
  const int unchangedRow = requestedValue ? 1 : 0;
  QCOMPARE(out[unchangedRow].metadata.source, requestedValue ? set.source : unset.source);
}

void TestBulkEdit::blankTagParameter_leavesRowsUnchanged_data() {
  QTest::addColumn<Action>("action");
  QTest::addColumn<QString>("parameter");

  QTest::newRow("AddTag-empty") << Action::AddTag << QStringLiteral("");
  QTest::newRow("AddTag-spaces") << Action::AddTag << QStringLiteral("   ");
  QTest::newRow("RemoveTag-empty") << Action::RemoveTag << QStringLiteral("");
  QTest::newRow("RemoveTag-spaces") << Action::RemoveTag << QStringLiteral("   ");
}

void TestBulkEdit::blankTagParameter_leavesRowsUnchanged() {
  QFETCH(Action, action);
  QFETCH(QString, parameter);
  ItemMetadata original = makeItem("/a", ItemMetadataStore::serializeTags({"Live", "Jazz"}));
  original.source = QStringLiteral("screenscraper");

  const auto out = BulkEdit::applyAction(action, parameter, {original});
  QCOMPARE(out.size(), 1);
  QVERIFY(!out[0].changed);
  QCOMPARE(out[0].metadata.tags, original.tags);
  QCOMPARE(out[0].metadata.source, original.source);
}

void TestBulkEdit::actionRequiresParameter_data() {
  QTest::addColumn<Action>("action");
  QTest::addColumn<bool>("requiresParameter");

  QTest::newRow("AddTag") << Action::AddTag << true;
  QTest::newRow("RemoveTag") << Action::RemoveTag << true;
  QTest::newRow("MarkPinned") << Action::MarkPinned << false;
  QTest::newRow("UnmarkPinned") << Action::UnmarkPinned << false;
  QTest::newRow("MarkHidden") << Action::MarkHidden << false;
  QTest::newRow("UnmarkHidden") << Action::UnmarkHidden << false;
  QTest::newRow("MarkContinueLater") << Action::MarkContinueLater << false;
  QTest::newRow("UnmarkContinueLater") << Action::UnmarkContinueLater << false;
  QTest::newRow("ClearRating") << Action::ClearRating << false;
}

void TestBulkEdit::actionRequiresParameter() {
  QFETCH(Action, action);
  QFETCH(bool, requiresParameter);
  QCOMPARE(BulkEdit::actionRequiresParameter(action), requiresParameter);
}

QTEST_MAIN(TestBulkEdit)
#include "test_bulkedit.moc"
