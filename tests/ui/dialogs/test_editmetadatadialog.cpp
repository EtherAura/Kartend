// Kartend-0eeuk: EditMetadataDialog payload mapping. The dialog edits an
// in-memory EditMetadataPayload; these tests cover the value semantics the
// caller depends on: setPayload/payload round-trips, the messy-comma tag
// parsing (split, trim, drop empties), source-URL trimming, the rating
// widget + clear-button + label wiring, and the custom-fields table's
// add/remove row behavior (including the descending-order multi-row
// removal). Driven headlessly — the dialog is never shown or exec()'d.

#include "editmetadatadialog.h"

#include <QApplication>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTest>

namespace {

// The dialog has two QLineEdits; tell them apart by placeholder.
QLineEdit *editWithPlaceholderContaining(const QWidget &dlg, const QString &needle) {
  const auto edits = dlg.findChildren<QLineEdit *>();
  for (QLineEdit *e : edits) {
    if (e->placeholderText().contains(needle)) {
      return e;
    }
  }
  return nullptr;
}

QLineEdit *tagsEdit(const QWidget &dlg) {
  return editWithPlaceholderContaining(dlg, QStringLiteral("Comma-separated"));
}

QLineEdit *sourceUrlEdit(const QWidget &dlg) {
  return editWithPlaceholderContaining(dlg, QStringLiteral("URL"));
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

bool hasLabelWithText(const QWidget &dlg, const QString &text) {
  const auto labels = dlg.findChildren<QLabel *>();
  for (const QLabel *l : labels) {
    if (l->text() == text) {
      return true;
    }
  }
  return false;
}

EditMetadataPayload fullPayload() {
  EditMetadataPayload p;
  p.notes = QStringLiteral("first listen: great\nsecond: even better");
  p.tags = {QStringLiteral("live"), QStringLiteral("jazz")};
  p.rating = 7;
  p.sourceUrl = QStringLiteral("https://example.org/source");
  p.customFields = {{QStringLiteral("venue"), QStringLiteral("city hall")},
                    {QStringLiteral("lineage"), QString()}};
  return p;
}

} // namespace

class TestEditMetadataDialog : public QObject {
  Q_OBJECT

private slots:
  void defaultPayloadIsEmpty();
  void payloadRoundTripsThroughTheForm();
  void tagsAreSplitTrimmedAndEmptiesDropped();
  void untouchedTagWithCommaSurvivesOtherEdits();
  void editedTagLineIsSplitOnCommas();
  void restoredTagLineReturnsLoadedTags();
  void secondPayloadReplacesLoadedTags();
  void clearedTagLineReturnsNoTags();
  void untouchedTagAlteredByLineEditSurvives_data();
  void untouchedTagAlteredByLineEditSurvives();
  void sourceUrlIsTrimmed();
  void clearButtonResetsRatingToUnset();
  void loadedZeroRatingCanBeCleared();
  void ratingLabelRendersHalfAndWholeStars();
  void addRowAppendsEmptyCustomField();
  void removeSelectedRowsHandlesNonAdjacentSelection();
};

void TestEditMetadataDialog::defaultPayloadIsEmpty() {
  EditMetadataDialog dlg;
  const EditMetadataPayload p = dlg.payload();
  QVERIFY(p.notes.isEmpty());
  QVERIFY(p.tags.isEmpty());
  QCOMPARE(p.rating, -1);
  QVERIFY(p.sourceUrl.isEmpty());
  QVERIFY(p.customFields.isEmpty());
}

void TestEditMetadataDialog::payloadRoundTripsThroughTheForm() {
  EditMetadataDialog dlg;
  const EditMetadataPayload in = fullPayload();
  dlg.setPayload(in);

  const EditMetadataPayload out = dlg.payload();
  QCOMPARE(out.notes, in.notes);
  QCOMPARE(out.tags, in.tags);
  QCOMPARE(out.rating, in.rating);
  QCOMPARE(out.sourceUrl, in.sourceUrl);
  QCOMPARE(out.customFields, in.customFields); // empty values survive, order kept
}

void TestEditMetadataDialog::tagsAreSplitTrimmedAndEmptiesDropped() {
  EditMetadataDialog dlg;
  QLineEdit *tags = tagsEdit(dlg);
  QVERIFY(tags);
  tags->setText(QStringLiteral("  live ,, jazz ,archive,  ,"));
  QCOMPARE(dlg.payload().tags, (QStringList{QStringLiteral("live"), QStringLiteral("jazz"),
                                            QStringLiteral("archive")}));
}

// Kartend-8s7ch: a stored tag may itself contain a comma (Bulk edit's Add tag,
// Kart imports). Saving without touching the tag line must keep it whole.
void TestEditMetadataDialog::untouchedTagWithCommaSurvivesOtherEdits() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.tags = {QStringLiteral("Rock, Pop"), QStringLiteral("live")};
  dlg.setPayload(p);

  auto *notes = dlg.findChild<QPlainTextEdit *>();
  QVERIFY(notes);
  notes->setPlainText(QStringLiteral("new note"));

  const EditMetadataPayload out = dlg.payload();
  QCOMPARE(out.notes, QStringLiteral("new note"));
  QCOMPARE(out.tags, p.tags);
}

void TestEditMetadataDialog::editedTagLineIsSplitOnCommas() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.tags = {QStringLiteral("Rock, Pop"), QStringLiteral("live")};
  dlg.setPayload(p);

  QLineEdit *tags = tagsEdit(dlg);
  QVERIFY(tags);
  tags->setText(tags->text() + QStringLiteral(" ,, jazz "));
  QCOMPARE(dlg.payload().tags, (QStringList{QStringLiteral("Rock"), QStringLiteral("Pop"),
                                            QStringLiteral("live"), QStringLiteral("jazz")}));
}

void TestEditMetadataDialog::restoredTagLineReturnsLoadedTags() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.tags = {QStringLiteral("Rock, Pop"), QStringLiteral("live")};
  dlg.setPayload(p);

  QLineEdit *tags = tagsEdit(dlg);
  QVERIFY(tags);
  const QString loadedText = tags->text();
  tags->setText(QStringLiteral("jazz"));
  QCOMPARE(dlg.payload().tags, QStringList{QStringLiteral("jazz")});
  tags->setText(loadedText);
  QCOMPARE(dlg.payload().tags, p.tags);
}

void TestEditMetadataDialog::secondPayloadReplacesLoadedTags() {
  EditMetadataDialog dlg;
  EditMetadataPayload first;
  first.tags = {QStringLiteral("Rock, Pop"), QStringLiteral("live")};
  dlg.setPayload(first);

  EditMetadataPayload second;
  second.tags = {QStringLiteral("Drum, Bass"), QStringLiteral("archive")};
  dlg.setPayload(second);
  QCOMPARE(dlg.payload().tags, second.tags);

  dlg.setPayload(EditMetadataPayload{});
  QCOMPARE(dlg.payload().tags, QStringList{});
}

void TestEditMetadataDialog::clearedTagLineReturnsNoTags() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.tags = {QStringLiteral("Rock, Pop"), QStringLiteral("live")};
  dlg.setPayload(p);

  QLineEdit *tags = tagsEdit(dlg);
  QVERIFY(tags);
  tags->clear();
  QCOMPARE(dlg.payload().tags, QStringList{});
}

void TestEditMetadataDialog::untouchedTagAlteredByLineEditSurvives_data() {
  QTest::addColumn<QStringList>("loaded");
  QTest::newRow("line break in a tag")
      << QStringList{QStringLiteral("Rock,\nPop"), QStringLiteral("live")};
  // QLineEdit cuts its text off at maxLength(), 32767 by default.
  QTest::newRow("longer than the line edit")
      << QStringList{QString(40000, QLatin1Char('x')), QStringLiteral("live")};
}

// The line edit may not hold the joined tags verbatim, so "untouched" has to be
// judged by the text it reported after loading.
void TestEditMetadataDialog::untouchedTagAlteredByLineEditSurvives() {
  QFETCH(QStringList, loaded);
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.tags = loaded;
  dlg.setPayload(p);
  QCOMPARE(dlg.payload().tags, loaded);
}

void TestEditMetadataDialog::sourceUrlIsTrimmed() {
  EditMetadataDialog dlg;
  QLineEdit *url = sourceUrlEdit(dlg);
  QVERIFY(url);
  url->setText(QStringLiteral("  https://example.org/x  "));
  QCOMPARE(dlg.payload().sourceUrl, QStringLiteral("https://example.org/x"));
}

void TestEditMetadataDialog::clearButtonResetsRatingToUnset() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.rating = 8;
  dlg.setPayload(p);
  QCOMPARE(dlg.payload().rating, 8);

  QPushButton *clear = buttonWithText(dlg, QStringLiteral("Clear"));
  QVERIFY(clear);
  clear->click();
  QCOMPARE(dlg.payload().rating, -1);
  QVERIFY(hasLabelWithText(dlg, QStringLiteral("Unrated"))); // label tracked the change
}

void TestEditMetadataDialog::loadedZeroRatingCanBeCleared() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.rating = 0;
  dlg.setPayload(p);
  QVERIFY(hasLabelWithText(dlg, QStringLiteral("0 / 5")));
  QCOMPARE(dlg.payload().rating, 0);

  QPushButton *clear = buttonWithText(dlg, QStringLiteral("Clear"));
  QVERIFY(clear);
  clear->click();
  QVERIFY(hasLabelWithText(dlg, QStringLiteral("Unrated")));
  QCOMPARE(dlg.payload().rating, -1);
}

void TestEditMetadataDialog::ratingLabelRendersHalfAndWholeStars() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.rating = 7; // 3.5 stars
  dlg.setPayload(p);
  QVERIFY(hasLabelWithText(dlg, QStringLiteral("3.5 / 5")));

  p.rating = 8; // 4 stars — whole numbers drop the decimal
  dlg.setPayload(p);
  QVERIFY(hasLabelWithText(dlg, QStringLiteral("4 / 5")));

  p.rating = -1;
  dlg.setPayload(p);
  QVERIFY(hasLabelWithText(dlg, QStringLiteral("Unrated")));
}

void TestEditMetadataDialog::addRowAppendsEmptyCustomField() {
  EditMetadataDialog dlg;
  dlg.setPayload(fullPayload());
  QPushButton *add = buttonWithText(dlg, QStringLiteral("Add row"));
  QVERIFY(add);
  add->click();

  const auto fields = dlg.payload().customFields;
  QCOMPARE(fields.size(), 3);
  QVERIFY(fields.last().first.isEmpty());
  QVERIFY(fields.last().second.isEmpty());
}

void TestEditMetadataDialog::removeSelectedRowsHandlesNonAdjacentSelection() {
  EditMetadataDialog dlg;
  EditMetadataPayload p;
  p.customFields = {{QStringLiteral("a"), QStringLiteral("1")},
                    {QStringLiteral("b"), QStringLiteral("2")},
                    {QStringLiteral("c"), QStringLiteral("3")}};
  dlg.setPayload(p);

  auto *table = dlg.findChild<QTableWidget *>();
  QVERIFY(table);
  // Select rows 0 and 2 — removal must process them high-to-low or the
  // second removal would shift and delete the wrong row.
  auto *model = table->model();
  table->selectionModel()->select(model->index(0, 0),
                                  QItemSelectionModel::Select | QItemSelectionModel::Rows);
  table->selectionModel()->select(model->index(2, 0),
                                  QItemSelectionModel::Select | QItemSelectionModel::Rows);

  QPushButton *remove = buttonWithText(dlg, QStringLiteral("Remove row"));
  QVERIFY(remove);
  remove->click();

  const auto fields = dlg.payload().customFields;
  QCOMPARE(fields.size(), 1);
  QCOMPARE(fields.first().first, QStringLiteral("b")); // the middle row survived
}

QTEST_MAIN(TestEditMetadataDialog)
#include "test_editmetadatadialog.moc"
