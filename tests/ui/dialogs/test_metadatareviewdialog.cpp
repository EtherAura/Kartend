// Kartend-0eeuk: MetadataReviewDialog queue-walking decisions. The dialog
// owns the cursor over a MetadataQueue::Entry list; these tests cover the
// decision branches: Skip advances, a cancelled edit keeps the cursor put
// (and never reloads), a saved edit that left fields missing keeps the
// entry with its refreshed missing-field list, a fully-populated reload
// (or a saved edit with no reload handler) drops the entry so the next one
// slides into the same cursor slot, also after a Skip, and queue exhaustion
// — by Skip, by filling in the last entry, or by an empty queue — disables
// the action buttons but not Close. They also pin the reload argument order
// (uuid, path) and that a second setQueue starts over at the first entry.
// The Edit/Reload bridges are plain closures, so no DB or child dialog is
// involved. Driven headlessly — the dialog is never shown or exec()'d.

#include "metadatareviewdialog.h"

#include "itemmetadata.h"
#include "metadataqueue.h"

#include <QApplication>
#include <QLabel>
#include <QPushButton>
#include <QTest>

namespace {

MetadataQueue::Entry makeEntry(const QString &path, const QString &name,
                               bool hasArtworkOnDisk = true) {
  MetadataQueue::Entry e;
  e.filePath = path;
  e.collectionUuid = QStringLiteral("uuid-1");
  e.itemName = name;
  e.hasArtworkOnDisk = hasArtworkOnDisk;
  e.missingFields = {QStringLiteral("Title"), QStringLiteral("Description"),
                     QStringLiteral("Genre")};
  return e;
}

QPushButton *buttonWithText(const QWidget &dlg, const QString &text) {
  const auto buttons = dlg.findChildren<QPushButton *>();
  for (QPushButton *b : buttons) {
    if (b->text() == text) {
      return b;
    }
  }
  return nullptr;
}

QPushButton *editButton(const QWidget &dlg) {
  return buttonWithText(dlg, QStringLiteral("Edit metadata…"));
}

QPushButton *skipButton(const QWidget &dlg) {
  return buttonWithText(dlg, QStringLiteral("Skip"));
}

QPushButton *closeButton(const QWidget &dlg) {
  return buttonWithText(dlg, QStringLiteral("Close"));
}

QLabel *labelContaining(const QWidget &dlg, const QString &needle) {
  const auto labels = dlg.findChildren<QLabel *>();
  for (QLabel *l : labels) {
    if (l->text().contains(needle)) {
      return l;
    }
  }
  return nullptr;
}

ItemMetadataStore::ItemMetadata completeMetadata() {
  ItemMetadataStore::ItemMetadata complete;
  complete.title = QStringLiteral("Title");
  complete.description = QStringLiteral("desc");
  complete.genre = QStringLiteral("documentary");
  return complete;
}

} // namespace

class TestMetadataReviewDialog : public QObject {
  Q_OBJECT

private slots:
  void rendersFirstEntryWithProgressAndMissingFields();
  void skipAdvancesAndExhaustionDisablesActions();
  void cancelledEditKeepsCursorAndSkipsReload();
  void savedEditStillMissingKeepsEntryWithRefreshedFields();
  void savedEditFullyPopulatedDropsEntry();
  void editButtonDisabledWithoutHandler();
  void savedEditReloadsWithUuidThenPath();
  void savedEditWithoutReloadHandlerDropsEntry();
  void editAfterSkipActsOnCursorEntry();
  void fillingInLastEntryShowsEmptyState();
  void emptyQueueShowsEmptyState();
  void secondSetQueueRestartsAtFirstEntry();
};

void TestMetadataReviewDialog::rendersFirstEntryWithProgressAndMissingFields() {
  MetadataReviewDialog dlg;
  dlg.setQueue({makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
                makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
               nullptr, nullptr);

  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 1 of 2")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Alpha")));
  QVERIFY(labelContaining(dlg, QStringLiteral("/m/a.mkv")));
  QLabel *missing = labelContaining(dlg, QStringLiteral("Missing:"));
  QVERIFY(missing);
  QVERIFY(missing->text().contains(QStringLiteral("Title")));
  QVERIFY(missing->text().contains(QStringLiteral("Genre")));
}

void TestMetadataReviewDialog::skipAdvancesAndExhaustionDisablesActions() {
  MetadataReviewDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
      [](const QString &, const QString &) { return true; }, nullptr);

  QPushButton *skip = skipButton(dlg);
  QVERIFY(skip);
  skip->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 2 of 2")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Beta")));

  skip->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("No more items to review.")));
  QVERIFY(!editButton(dlg)->isEnabled());
  QVERIFY(!skip->isEnabled());
}

void TestMetadataReviewDialog::cancelledEditKeepsCursorAndSkipsReload() {
  MetadataReviewDialog dlg;
  int reloadCalls = 0;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
      [](const QString &, const QString &) { return false; }, // user cancelled
      [&reloadCalls](const QString &, const QString &) {
        ++reloadCalls;
        return ItemMetadataStore::ItemMetadata{};
      });

  editButton(dlg)->click();
  QCOMPARE(reloadCalls, 0); // nothing was saved, so nothing to re-evaluate
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 1 of 2")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Alpha")));
}

void TestMetadataReviewDialog::savedEditStillMissingKeepsEntryWithRefreshedFields() {
  MetadataReviewDialog dlg;
  // Reload reports the title now filled in, but description/genre still
  // blank — the entry must stay at the cursor with an updated missing list.
  ItemMetadataStore::ItemMetadata partial;
  partial.title = QStringLiteral("Alpha");
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
      [](const QString &, const QString &) { return true; },
      [partial](const QString &, const QString &) { return partial; });

  editButton(dlg)->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 1 of 2"))); // still item 1
  QLabel *missing = labelContaining(dlg, QStringLiteral("Missing:"));
  QVERIFY(missing);
  QVERIFY(!missing->text().contains(QStringLiteral("Title"))); // resolved
  QVERIFY(missing->text().contains(QStringLiteral("Description")));
  QVERIFY(missing->text().contains(QStringLiteral("Genre")));
}

void TestMetadataReviewDialog::savedEditFullyPopulatedDropsEntry() {
  MetadataReviewDialog dlg;
  ItemMetadataStore::ItemMetadata complete;
  complete.title = QStringLiteral("Alpha");
  complete.description = QStringLiteral("desc");
  complete.genre = QStringLiteral("documentary");
  QStringList editedPaths;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
      [&editedPaths](const QString &filePath, const QString &) {
        editedPaths << filePath;
        return true;
      },
      [complete](const QString &, const QString &) { return complete; });

  editButton(dlg)->click();
  QCOMPARE(editedPaths, QStringList{QStringLiteral("/m/a.mkv")});
  // Entry dropped — the queue is now one item long and Beta occupies the
  // same cursor slot.
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 1 of 1")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Beta")));
}

void TestMetadataReviewDialog::editButtonDisabledWithoutHandler() {
  MetadataReviewDialog dlg;
  dlg.setQueue({makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha"))}, nullptr, nullptr);
  QVERIFY(!editButton(dlg)->isEnabled());
  QVERIFY(skipButton(dlg)->isEnabled());
}

void TestMetadataReviewDialog::savedEditReloadsWithUuidThenPath() {
  MetadataReviewDialog dlg;
  MetadataQueue::Entry first = makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha"));
  first.collectionUuid = QStringLiteral("uuid-2"); // not makeEntry's uuid-1
  QStringList reloadArgs;
  dlg.setQueue(
      {first, makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
      [](const QString &, const QString &) { return true; },
      [&reloadArgs](const QString &uuid, const QString &filePath) {
        reloadArgs << uuid << filePath;
        return completeMetadata();
      });

  editButton(dlg)->click();
  // One call, with the edited entry's own uuid first and its path second.
  QCOMPARE(reloadArgs, (QStringList{QStringLiteral("uuid-2"), QStringLiteral("/m/a.mkv")}));
}

void TestMetadataReviewDialog::savedEditWithoutReloadHandlerDropsEntry() {
  MetadataReviewDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
      [](const QString &, const QString &) { return true; }, nullptr);

  editButton(dlg)->click();
  // Nothing can re-check the entry, so the saved edit counts as done.
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 1 of 1")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Beta")));
  QVERIFY(!labelContaining(dlg, QStringLiteral("Alpha")));
}

void TestMetadataReviewDialog::editAfterSkipActsOnCursorEntry() {
  MetadataReviewDialog dlg;
  QStringList editArgs;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta")),
       makeEntry(QStringLiteral("/m/c.mkv"), QStringLiteral("Gamma"))},
      [&editArgs](const QString &filePath, const QString &itemName) {
        editArgs << filePath << itemName;
        return true;
      },
      [](const QString &, const QString &) { return completeMetadata(); });

  skipButton(dlg)->click();
  editButton(dlg)->click();
  QCOMPARE(editArgs, (QStringList{QStringLiteral("/m/b.mkv"), QStringLiteral("Beta")}));
  // Beta dropped, the skipped Alpha stays counted — Gamma slides into slot 2.
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 2 of 2")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Gamma")));
  QVERIFY(labelContaining(dlg, QStringLiteral("/m/c.mkv")));
}

void TestMetadataReviewDialog::fillingInLastEntryShowsEmptyState() {
  MetadataReviewDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha"))},
      [](const QString &, const QString &) { return true; },
      [](const QString &, const QString &) { return completeMetadata(); });

  editButton(dlg)->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("No more items to review.")));
  // Nothing of the finished entry is left on screen.
  QVERIFY(!labelContaining(dlg, QStringLiteral("Alpha")));
  QVERIFY(!labelContaining(dlg, QStringLiteral("/m/a.mkv")));
  QVERIFY(!labelContaining(dlg, QStringLiteral("Missing:")));
  QVERIFY(!editButton(dlg)->isEnabled());
  QVERIFY(!skipButton(dlg)->isEnabled());
  QVERIFY(closeButton(dlg)->isEnabled());
}

void TestMetadataReviewDialog::emptyQueueShowsEmptyState() {
  MetadataReviewDialog dlg;
  // With an edit handler, so that Edit is disabled by the empty queue alone.
  dlg.setQueue({}, [](const QString &, const QString &) { return true; }, nullptr);

  QVERIFY(labelContaining(dlg, QStringLiteral("No more items to review.")));
  QVERIFY(!editButton(dlg)->isEnabled());
  QVERIFY(!skipButton(dlg)->isEnabled());
  QVERIFY(closeButton(dlg)->isEnabled());
}

void TestMetadataReviewDialog::secondSetQueueRestartsAtFirstEntry() {
  MetadataReviewDialog dlg;
  dlg.setQueue({makeEntry(QStringLiteral("/m/a.mkv"), QStringLiteral("Alpha")),
                makeEntry(QStringLiteral("/m/b.mkv"), QStringLiteral("Beta"))},
               nullptr, nullptr);
  skipButton(dlg)->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 2 of 2"))); // cursor moved

  dlg.setQueue({makeEntry(QStringLiteral("/m/c.mkv"), QStringLiteral("Gamma")),
                makeEntry(QStringLiteral("/m/d.mkv"), QStringLiteral("Delta")),
                makeEntry(QStringLiteral("/m/e.mkv"), QStringLiteral("Epsilon"))},
               nullptr, nullptr);
  QVERIFY(labelContaining(dlg, QStringLiteral("Reviewing item 1 of 3")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Gamma")));
  QVERIFY(labelContaining(dlg, QStringLiteral("/m/c.mkv")));
}

QTEST_MAIN(TestMetadataReviewDialog)
#include "test_metadatareviewdialog.moc"
