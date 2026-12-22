// Kartend-0eeuk: ArtworkWizardDialog queue-walking + candidate-list mapping.
// The fuzzy ranking lives in ArtworkCandidates::rank (covered under
// tests/utils/); the dialog's own logic is what these tests cover: the
// caller-supplied CandidatesProvider is invoked per entry and its results
// populate the list with the absolute path in Qt::UserRole (first row
// auto-selected, Pick enabled), the no-candidates empty state (label shown,
// Pick disabled, Browse/Skip still live), the Pick decision (a true return
// from the PickHandler advances the queue, false keeps the cursor put), Skip
// advancing, and the exhausted-queue state disabling the action row. The
// async thumbnail/preview decodes are exercised incidentally with paths that
// fail the decodable-image check, so no real image IO happens. Driven
// headlessly — the dialog is never shown or exec()'d; the Browse path is not
// driven because it opens a native QFileDialog.
//
// Kartend-72gfz: the decode-guard slots below use real PNGs in a QTemporaryDir
// so the thumbnail and preview jobs really decode. Skip / Pick is clicked
// synchronously right after setQueue, before any event processing, so the
// previous item's decodes are deterministically still undelivered when the
// list is cleared; settleDecodes() then waits for every pool job and delivers
// the results. A stale result must not paint the cleared preview.

#include "artworkwizarddialog.h"

#include "artworkcandidates.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QPixmap>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>

namespace {

ArtworkWizardDialog::Entry makeEntry(const QString &path, const QString &name) {
  ArtworkWizardDialog::Entry e;
  e.filePath = path;
  e.collectionUuid = QStringLiteral("uuid-1");
  e.itemName = name;
  return e;
}

// Candidate paths intentionally fail ExtensionUtils::isDecodableImagePath so
// the QtConcurrent thumbnail jobs return immediately without touching disk.
QList<ArtworkCandidates::Candidate> twoCandidates() {
  return {{QStringLiteral("/art/alpha-cover.notimg"), 90},
          {QStringLiteral("/art/alpha-back.notimg"), 60}};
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

QLabel *labelContaining(const QWidget &dlg, const QString &needle) {
  const auto labels = dlg.findChildren<QLabel *>();
  for (QLabel *l : labels) {
    if (l->text().contains(needle)) {
      return l;
    }
  }
  return nullptr;
}

// The preview pane is the only label with a 320x320 minimum size.
QLabel *previewLabel(const QWidget &dlg) {
  const auto labels = dlg.findChildren<QLabel *>();
  for (QLabel *l : labels) {
    if (l->minimumSize() == QSize(320, 320)) {
      return l;
    }
  }
  return nullptr;
}

// Writes a solid-colour PNG that the decode jobs really load (unlike the
// .notimg paths above). Returns an empty string if the save failed.
QString writePng(const QTemporaryDir &dir, const QString &name, const QColor &color) {
  QImage img(32, 32, QImage::Format_RGB32);
  img.fill(color);
  const QString path = dir.filePath(name);
  return img.save(path, "PNG") ? path : QString();
}

// Waits until every QtConcurrent decode job on the global pool has finished,
// then delivers the QFutureWatcher results to the GUI thread. No timing is
// involved; the loop repeats in case a delivered result posts further events.
void settleDecodes() {
  for (int round = 0; round < 3; ++round) {
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents();
  }
}

QColor centerColor(const QPixmap &pixmap) {
  const QImage img = pixmap.toImage();
  return img.pixelColor(img.width() / 2, img.height() / 2);
}

bool isRedish(const QColor &c) {
  return c.red() > 200 && c.green() < 60 && c.blue() < 60;
}

bool isBlueish(const QColor &c) {
  return c.blue() > 200 && c.red() < 60 && c.green() < 60;
}

} // namespace

class TestArtworkWizardDialog : public QObject {
  Q_OBJECT

private slots:
  void candidatesPopulateListWithPathPayloads();
  void noCandidatesShowsEmptyStateButKeepsBrowseAndSkip();
  void pickSuccessReportsChosenPathAndAdvances();
  void pickFailureKeepsCursorOnCurrentItem();
  void skipAdvancesAndExhaustionDisablesActions();
  void providerIsCalledWithEachEntryInTurn();
  void pngCandidatePaintsPreviewAndThumbnail();
  void skipToItemWithoutCandidatesLeavesPreviewEmpty();
  void skipPastLastItemLeavesPreviewEmpty();
  void pickOnLastItemLeavesPreviewEmpty();
  void skipToItemWithPngShowsOnlyItsPreview();
  void skipToItemWithUndecodableCandidateShowsFailureText();
};

void TestArtworkWizardDialog::candidatesPopulateListWithPathPayloads() {
  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha"))},
      [](const ArtworkWizardDialog::Entry &) { return twoCandidates(); },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });

  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  QCOMPARE(list->count(), 2);
  QCOMPARE(list->item(0)->data(Qt::UserRole).toString(), QStringLiteral("/art/alpha-cover.notimg"));
  QCOMPARE(list->item(0)->text(), QStringLiteral("alpha-cover.notimg")); // file name display
  QCOMPARE(list->currentRow(), 0);                                       // best match pre-selected

  QVERIFY(buttonWithText(dlg, QStringLiteral("Pick selected"))->isEnabled());
  QVERIFY(labelContaining(dlg, QStringLiteral("Assigning item 1 of 1")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Alpha")));
  QLabel *empty = labelContaining(dlg, QStringLiteral("No fuzzy-name matches"));
  QVERIFY(empty);
  QVERIFY(!empty->isVisibleTo(&dlg)); // hidden with candidates present
}

void TestArtworkWizardDialog::noCandidatesShowsEmptyStateButKeepsBrowseAndSkip() {
  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha"))},
      [](const ArtworkWizardDialog::Entry &) { return QList<ArtworkCandidates::Candidate>{}; },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });

  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  QCOMPARE(list->count(), 0);
  QLabel *empty = labelContaining(dlg, QStringLiteral("No fuzzy-name matches"));
  QVERIFY(empty);
  QVERIFY(empty->isVisibleTo(&dlg)); // would be visible once the dialog shows
  QVERIFY(!buttonWithText(dlg, QStringLiteral("Pick selected"))->isEnabled());
  QVERIFY(buttonWithText(dlg, QStringLiteral("Browse…"))->isEnabled());
  QVERIFY(buttonWithText(dlg, QStringLiteral("Skip"))->isEnabled());
}

void TestArtworkWizardDialog::pickSuccessReportsChosenPathAndAdvances() {
  ArtworkWizardDialog dlg;
  QStringList picks;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/beta.mkv"), QStringLiteral("Beta"))},
      [](const ArtworkWizardDialog::Entry &) { return twoCandidates(); },
      [&picks](const ArtworkWizardDialog::Entry &entry, const QString &chosen) {
        picks << entry.filePath + QStringLiteral("|") + chosen;
        return true;
      });

  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  list->setCurrentRow(1); // pick the second-ranked candidate deliberately
  buttonWithText(dlg, QStringLiteral("Pick selected"))->click();

  QCOMPARE(picks, QStringList{QStringLiteral("/m/alpha.mkv|/art/alpha-back.notimg")});
  QVERIFY(labelContaining(dlg, QStringLiteral("Assigning item 2 of 2")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Beta")));
}

void TestArtworkWizardDialog::pickFailureKeepsCursorOnCurrentItem() {
  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/beta.mkv"), QStringLiteral("Beta"))},
      [](const ArtworkWizardDialog::Entry &) { return twoCandidates(); },
      [](const ArtworkWizardDialog::Entry &, const QString &) {
        return false; // persist failed — the wizard must not move on
      });

  buttonWithText(dlg, QStringLiteral("Pick selected"))->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("Assigning item 1 of 2")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Alpha")));
}

void TestArtworkWizardDialog::skipAdvancesAndExhaustionDisablesActions() {
  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/beta.mkv"), QStringLiteral("Beta"))},
      [](const ArtworkWizardDialog::Entry &) { return twoCandidates(); },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });

  QPushButton *skip = buttonWithText(dlg, QStringLiteral("Skip"));
  skip->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("Assigning item 2 of 2")));

  skip->click();
  QVERIFY(labelContaining(dlg, QStringLiteral("Queue complete — no more items.")));
  QVERIFY(!buttonWithText(dlg, QStringLiteral("Pick selected"))->isEnabled());
  QVERIFY(!buttonWithText(dlg, QStringLiteral("Browse…"))->isEnabled());
  QVERIFY(!skip->isEnabled());
  auto *list = dlg.findChild<QListWidget *>();
  QCOMPARE(list->count(), 0); // stale candidates cleared with the queue
}

void TestArtworkWizardDialog::providerIsCalledWithEachEntryInTurn() {
  ArtworkWizardDialog dlg;
  QStringList probed;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/beta.mkv"), QStringLiteral("Beta"))},
      [&probed](const ArtworkWizardDialog::Entry &entry) {
        probed << entry.filePath;
        return QList<ArtworkCandidates::Candidate>{};
      },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });

  QCOMPARE(probed, QStringList{QStringLiteral("/m/alpha.mkv")});
  buttonWithText(dlg, QStringLiteral("Skip"))->click();
  QCOMPARE(probed, (QStringList{QStringLiteral("/m/alpha.mkv"), QStringLiteral("/m/beta.mkv")}));
}

// Positive control for the guard tests below: with nothing superseding it, the
// decode of a real PNG candidate reaches both the preview and the row icon.
void TestArtworkWizardDialog::pngCandidatePaintsPreviewAndThumbnail() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString png = writePng(dir, QStringLiteral("alpha-cover.png"), Qt::red);
  QVERIFY(!png.isEmpty());

  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha"))},
      [png](const ArtworkWizardDialog::Entry &) {
        return QList<ArtworkCandidates::Candidate>{{png, 90}};
      },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });
  settleDecodes();

  QLabel *preview = previewLabel(dlg);
  QVERIFY(preview);
  const QPixmap shown = preview->pixmap();
  QVERIFY(!shown.isNull());
  QVERIFY(isRedish(centerColor(shown)));
  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  QCOMPARE(list->count(), 1);
  QVERIFY(!list->item(0)->icon().isNull());
}

// Alpha's preview decode (and the one QListWidget::clear() itself starts for
// the still-current row) must not paint Alpha's image over Beta's empty state.
void TestArtworkWizardDialog::skipToItemWithoutCandidatesLeavesPreviewEmpty() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString png = writePng(dir, QStringLiteral("alpha-cover.png"), Qt::red);
  QVERIFY(!png.isEmpty());

  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/beta.mkv"), QStringLiteral("Beta"))},
      [png](const ArtworkWizardDialog::Entry &entry) {
        if (entry.itemName == QStringLiteral("Alpha")) {
          return QList<ArtworkCandidates::Candidate>{{png, 90}};
        }
        return QList<ArtworkCandidates::Candidate>{};
      },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });
  // Before any event processing: Alpha's decodes are still undelivered.
  buttonWithText(dlg, QStringLiteral("Skip"))->click();
  settleDecodes();

  QVERIFY(labelContaining(dlg, QStringLiteral("Assigning item 2 of 2")));
  QVERIFY(labelContaining(dlg, QStringLiteral("Beta")));
  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  QCOMPARE(list->count(), 0);
  QLabel *preview = previewLabel(dlg);
  QVERIFY(preview);
  QVERIFY(preview->pixmap().isNull());
}

// Skipping the last item before its decodes land: the thumbnail result must
// not reach the deleted row, the preview result must not paint the cleared
// preview.
void TestArtworkWizardDialog::skipPastLastItemLeavesPreviewEmpty() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString png = writePng(dir, QStringLiteral("alpha-cover.png"), Qt::red);
  QVERIFY(!png.isEmpty());

  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha"))},
      [png](const ArtworkWizardDialog::Entry &) {
        return QList<ArtworkCandidates::Candidate>{{png, 90}};
      },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });
  buttonWithText(dlg, QStringLiteral("Skip"))->click();
  settleDecodes();

  QVERIFY(labelContaining(dlg, QStringLiteral("Queue complete — no more items.")));
  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  QCOMPARE(list->count(), 0);
  QLabel *preview = previewLabel(dlg);
  QVERIFY(preview);
  QVERIFY(preview->pixmap().isNull());
}

// Same as above through Pick, the default button (Enter), which is the
// common way to finish the last item.
void TestArtworkWizardDialog::pickOnLastItemLeavesPreviewEmpty() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString png = writePng(dir, QStringLiteral("alpha-cover.png"), Qt::red);
  QVERIFY(!png.isEmpty());

  ArtworkWizardDialog dlg;
  QStringList picks;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha"))},
      [png](const ArtworkWizardDialog::Entry &) {
        return QList<ArtworkCandidates::Candidate>{{png, 90}};
      },
      [&picks](const ArtworkWizardDialog::Entry &, const QString &chosen) {
        picks << chosen;
        return true;
      });
  QPushButton *pick = buttonWithText(dlg, QStringLiteral("Pick selected"));
  QVERIFY(pick);
  QVERIFY(pick->isDefault());
  pick->click();
  settleDecodes();

  QCOMPARE(picks, QStringList{png});
  QVERIFY(labelContaining(dlg, QStringLiteral("Queue complete — no more items.")));
  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  QCOMPARE(list->count(), 0);
  QLabel *preview = previewLabel(dlg);
  QVERIFY(preview);
  QVERIFY(preview->pixmap().isNull());
}

// The guard must drop only the previous item's results: Beta's own preview
// and thumbnail decodes still land, and Alpha's image never wins.
void TestArtworkWizardDialog::skipToItemWithPngShowsOnlyItsPreview() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString alphaPng = writePng(dir, QStringLiteral("alpha-cover.png"), Qt::red);
  const QString betaPng = writePng(dir, QStringLiteral("beta-cover.png"), Qt::blue);
  QVERIFY(!alphaPng.isEmpty());
  QVERIFY(!betaPng.isEmpty());

  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/beta.mkv"), QStringLiteral("Beta"))},
      [alphaPng, betaPng](const ArtworkWizardDialog::Entry &entry) {
        const QString png = entry.itemName == QStringLiteral("Alpha") ? alphaPng : betaPng;
        return QList<ArtworkCandidates::Candidate>{{png, 90}};
      },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });
  buttonWithText(dlg, QStringLiteral("Skip"))->click();
  settleDecodes();

  QVERIFY(labelContaining(dlg, QStringLiteral("Assigning item 2 of 2")));
  auto *list = dlg.findChild<QListWidget *>();
  QVERIFY(list);
  QCOMPARE(list->count(), 1);
  QCOMPARE(list->item(0)->data(Qt::UserRole).toString(), betaPng);
  QVERIFY(!list->item(0)->icon().isNull());
  QLabel *preview = previewLabel(dlg);
  QVERIFY(preview);
  const QPixmap shown = preview->pixmap();
  QVERIFY(!shown.isNull());
  QVERIFY(isBlueish(centerColor(shown)));
}

// Beta's only candidate cannot be decoded: its failure text stays, Alpha's
// late preview does not replace it.
void TestArtworkWizardDialog::skipToItemWithUndecodableCandidateShowsFailureText() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString png = writePng(dir, QStringLiteral("alpha-cover.png"), Qt::red);
  QVERIFY(!png.isEmpty());

  ArtworkWizardDialog dlg;
  dlg.setQueue(
      {makeEntry(QStringLiteral("/m/alpha.mkv"), QStringLiteral("Alpha")),
       makeEntry(QStringLiteral("/m/beta.mkv"), QStringLiteral("Beta"))},
      [png](const ArtworkWizardDialog::Entry &entry) {
        if (entry.itemName == QStringLiteral("Alpha")) {
          return QList<ArtworkCandidates::Candidate>{{png, 90}};
        }
        return QList<ArtworkCandidates::Candidate>{{QStringLiteral("/art/beta-cover.notimg"), 80}};
      },
      [](const ArtworkWizardDialog::Entry &, const QString &) { return true; });
  buttonWithText(dlg, QStringLiteral("Skip"))->click();
  settleDecodes();

  QVERIFY(labelContaining(dlg, QStringLiteral("Assigning item 2 of 2")));
  QLabel *preview = previewLabel(dlg);
  QVERIFY(preview);
  QVERIFY(preview->pixmap().isNull());
  QCOMPARE(preview->text(), QStringLiteral("(failed to load preview)"));
}

QTEST_MAIN(TestArtworkWizardDialog)
#include "test_artworkwizarddialog.moc"
