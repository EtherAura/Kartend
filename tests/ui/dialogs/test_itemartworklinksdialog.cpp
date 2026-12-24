// Kartend-0eeuk: ItemArtworkLinksDialog link-resolution mapping. The dialog
// is an in-memory snapshot editor (persistence is the caller's job), so the
// tests cover the map semantics: setOverrides/overrides() round trip with
// blank + whitespace rows dropped, auto-resolved paths fill only empty rows
// and are NOT promoted to overrides on read-back (freezing them would stop
// auto-discovery from following renames), a user edit over an auto value
// does become an override, the Clear action drops the row, and standard
// types render their friendly display name while custom types render raw.
// Driven headlessly — the dialog is never shown or exec()'d.

#include "itemartworklinksdialog.h"

#include "itemartwork.h"

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QEvent>
#include <QPalette>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTest>
#include <QToolButton>

namespace {

constexpr int kColumnLabel = 0;
constexpr int kColumnPath = 1;
constexpr int kColumnClear = 3;

QTableWidget *table(const QWidget &dlg) {
  return dlg.findChild<QTableWidget *>();
}

int rowWithLabel(const QTableWidget *t, const QString &label) {
  for (int row = 0; row < t->rowCount(); ++row) {
    if (t->item(row, kColumnLabel) && t->item(row, kColumnLabel)->text() == label) {
      return row;
    }
  }
  return -1;
}

const QString kAutoShot = QStringLiteral("/auto/screenshot.png");

// The auto-discovered look: italic, muted, and a tooltip naming the file.
bool hasHintLook(const QTableWidgetItem *item, const QString &autoPath) {
  return item->font().italic() && item->data(Qt::ForegroundRole).isValid() &&
         item->toolTip().contains(QStringLiteral("Auto-discovered from %1.").arg(autoPath));
}

// No font or foreground of its own, so the row follows the table's font and
// the palette.
bool hasDefaultStyle(const QTableWidgetItem *item) {
  return !item->data(Qt::FontRole).isValid() && !item->data(Qt::ForegroundRole).isValid();
}

} // namespace

class TestItemArtworkLinksDialog : public QObject {
  Q_OBJECT

private slots:
  void overridesRoundTripAndBlanksDrop();
  void autoResolvedPathsFillEmptyRowsButAreNotPromoted();
  void editingAnAutoFilledRowCreatesARealOverride();
  void clearButtonDropsTheOverride();
  void standardTypesRenderDisplayNamesCustomRenderRaw();
  void editingAnAutoRowRemovesTheHint();
  void clearingAnAutoRowRestoresTheDefaultLook();
  void untouchedAutoRowKeepsTheHint();
  void paletteChangeMutesOnlyUntouchedAutoRows();
  void typingTheAutoPathBackRestoresTheHint();
  void hintFollowsTheRuleOverridesUses_data();
  void hintFollowsTheRuleOverridesUses();
  void customRowGetsItsOwnTooltipBack();
  void savedOverrideEqualToTheAutoPathIsAHint();
  void newAutoPathsAndRebuiltRowsUpdateTheLook();
  void stylingStillNotifiesTheViewAndDoesNotRecurse();
  void paletteChangeLeavesPlainRowsAlone();
};

void TestItemArtworkLinksDialog::overridesRoundTripAndBlanksDrop() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front"), QStringLiteral("box")}, {QStringLiteral("disc-scan")});
  dlg.setOverrides({{QStringLiteral("front"), QStringLiteral("/art/front/a.png")},
                    {QStringLiteral("disc-scan"), QStringLiteral("/art/disc/a.png")}});

  QHash<QString, QString> out = dlg.overrides();
  QCOMPARE(out.size(), 2);
  QCOMPARE(out.value(QStringLiteral("front")), QStringLiteral("/art/front/a.png"));
  QCOMPARE(out.value(QStringLiteral("disc-scan")), QStringLiteral("/art/disc/a.png"));
  QVERIFY(!out.contains(QStringLiteral("box"))); // never set → absent, not empty

  // A whitespace-only edit counts as cleared — the caller diffs against the
  // original map, so a phantom "   " override would create a bogus DB row.
  QTableWidget *t = table(dlg);
  QVERIFY(t);
  const int frontRow =
      rowWithLabel(t, ItemArtworkStore::standardTypeDisplayName(QStringLiteral("front")));
  QVERIFY(frontRow >= 0);
  t->item(frontRow, kColumnPath)->setText(QStringLiteral("   "));
  out = dlg.overrides();
  QVERIFY(!out.contains(QStringLiteral("front")));
  QCOMPARE(out.size(), 1);
}

void TestItemArtworkLinksDialog::autoResolvedPathsFillEmptyRowsButAreNotPromoted() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front"), QStringLiteral("screenshot")}, {});
  dlg.setOverrides({{QStringLiteral("front"), QStringLiteral("/override/front.png")}});
  dlg.setAutoResolvedPaths(
      {{QStringLiteral("front"), QStringLiteral("/auto/front.png")},
       {QStringLiteral("screenshot"), QStringLiteral("/auto/screenshot.png")}});

  QTableWidget *t = table(dlg);
  QVERIFY(t);
  const int frontRow =
      rowWithLabel(t, ItemArtworkStore::standardTypeDisplayName(QStringLiteral("front")));
  const int shotRow =
      rowWithLabel(t, ItemArtworkStore::standardTypeDisplayName(QStringLiteral("screenshot")));
  QVERIFY(frontRow >= 0 && shotRow >= 0);

  // The saved override is never overwritten by the auto hint…
  QCOMPARE(t->item(frontRow, kColumnPath)->text(), QStringLiteral("/override/front.png"));
  // …while the empty row displays the auto value (italic hint).
  QCOMPARE(t->item(shotRow, kColumnPath)->text(), QStringLiteral("/auto/screenshot.png"));
  QVERIFY(t->item(shotRow, kColumnPath)->font().italic());

  // Read-back: the untouched auto row must NOT become a frozen override.
  const QHash<QString, QString> out = dlg.overrides();
  QCOMPARE(out.size(), 1);
  QCOMPARE(out.value(QStringLiteral("front")), QStringLiteral("/override/front.png"));
}

void TestItemArtworkLinksDialog::editingAnAutoFilledRowCreatesARealOverride() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  dlg.setOverrides({});
  dlg.setAutoResolvedPaths(
      {{QStringLiteral("screenshot"), QStringLiteral("/auto/screenshot.png")}});

  QTableWidget *t = table(dlg);
  QVERIFY(t);
  t->item(0, kColumnPath)->setText(QStringLiteral("/custom/screenshot.png"));

  const QHash<QString, QString> out = dlg.overrides();
  QCOMPARE(out.size(), 1);
  QCOMPARE(out.value(QStringLiteral("screenshot")), QStringLiteral("/custom/screenshot.png"));
}

void TestItemArtworkLinksDialog::clearButtonDropsTheOverride() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front")}, {});
  dlg.setOverrides({{QStringLiteral("front"), QStringLiteral("/art/front/a.png")}});
  QCOMPARE(dlg.overrides().size(), 1);

  QTableWidget *t = table(dlg);
  QVERIFY(t);
  auto *clear = qobject_cast<QToolButton *>(t->cellWidget(0, kColumnClear));
  QVERIFY(clear);
  clear->click();

  QVERIFY(dlg.overrides().isEmpty());
  QCOMPARE(t->item(0, kColumnPath)->text(), QString());
}

void TestItemArtworkLinksDialog::standardTypesRenderDisplayNamesCustomRenderRaw() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front")}, {QStringLiteral("disc-scan")});

  QTableWidget *t = table(dlg);
  QVERIFY(t);
  QCOMPARE(t->rowCount(), 2);

  const QString frontDisplay = ItemArtworkStore::standardTypeDisplayName(QStringLiteral("front"));
  QVERIFY(!frontDisplay.isEmpty());
  QCOMPARE(t->item(0, kColumnLabel)->text(), frontDisplay);
  // Custom types have no friendly-name registry yet — rendered as-is, with
  // the "no auto-discovery" hint on the label.
  QCOMPARE(t->item(1, kColumnLabel)->text(), QStringLiteral("disc-scan"));
  QVERIFY(t->item(1, kColumnLabel)->toolTip().contains(QStringLiteral("Custom type")));
}

// Kartend-gamqx: the auto-discovered look (italic, muted, "Auto-discovered
// from …" tooltip) belongs to a row only while it shows its auto path.

void TestItemArtworkLinksDialog::editingAnAutoRowRemovesTheHint() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), kAutoShot}});

  QTableWidgetItem *item = table(dlg)->item(0, kColumnPath);
  QVERIFY(hasHintLook(item, kAutoShot));

  item->setText(QStringLiteral("/custom/screenshot.png"));
  QVERIFY(!item->font().italic());
  QVERIFY(hasDefaultStyle(item));
  QVERIFY(!item->toolTip().contains(QStringLiteral("Auto-discovered")));
}

void TestItemArtworkLinksDialog::clearingAnAutoRowRestoresTheDefaultLook() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  QTableWidget *t = table(dlg);
  QTableWidgetItem *item = t->item(0, kColumnPath);
  const QString originalToolTip = item->toolTip();
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), kAutoShot}});
  QVERIFY(hasHintLook(item, kAutoShot));

  auto *clear = qobject_cast<QToolButton *>(t->cellWidget(0, kColumnClear));
  QVERIFY(clear);
  clear->click();

  QCOMPARE(item->text(), QString());
  QVERIFY(!item->font().italic());
  QVERIFY(hasDefaultStyle(item));
  QVERIFY(item->toolTip().startsWith(QStringLiteral("Leave empty to auto-discover")));
  QCOMPARE(item->toolTip(), originalToolTip);
}

void TestItemArtworkLinksDialog::untouchedAutoRowKeepsTheHint() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front"), QStringLiteral("screenshot")}, {});
  dlg.setAutoResolvedPaths({{QStringLiteral("front"), QStringLiteral("/auto/front.png")},
                            {QStringLiteral("screenshot"), kAutoShot}});

  // Editing one row must leave its neighbour alone.
  QTableWidget *t = table(dlg);
  t->item(0, kColumnPath)->setText(QStringLiteral("/custom/front.png"));

  QTableWidgetItem *untouched = t->item(1, kColumnPath);
  QCOMPARE(untouched->text(), kAutoShot);
  QVERIFY(hasHintLook(untouched, kAutoShot));
  QCOMPARE(untouched->foreground(), dlg.palette().brush(QPalette::Disabled, QPalette::Text));
}

void TestItemArtworkLinksDialog::paletteChangeMutesOnlyUntouchedAutoRows() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front"), QStringLiteral("screenshot")}, {});
  dlg.setAutoResolvedPaths({{QStringLiteral("front"), QStringLiteral("/auto/front.png")},
                            {QStringLiteral("screenshot"), kAutoShot}});
  QTableWidget *t = table(dlg);
  QTableWidgetItem *edited = t->item(0, kColumnPath);
  QTableWidgetItem *untouched = t->item(1, kColumnPath);
  edited->setText(QStringLiteral("/custom/front.png"));

  // A colour no default palette uses, so a stale brush cannot pass.
  const QBrush muted(QColor(12, 34, 56));
  QPalette palette = dlg.palette();
  palette.setBrush(QPalette::Disabled, QPalette::Text, muted);
  dlg.setPalette(palette);
  QEvent paletteChange(QEvent::PaletteChange);
  QCoreApplication::sendEvent(&dlg, &paletteChange);

  QVERIFY(hasDefaultStyle(edited));
  QVERIFY(!edited->toolTip().contains(QStringLiteral("Auto-discovered")));
  QVERIFY(hasHintLook(untouched, kAutoShot));
  QCOMPARE(untouched->foreground(), muted);
}

void TestItemArtworkLinksDialog::typingTheAutoPathBackRestoresTheHint() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), kAutoShot}});

  QTableWidgetItem *item = table(dlg)->item(0, kColumnPath);
  item->setText(QStringLiteral("/custom/screenshot.png"));
  QCOMPARE(dlg.overrides().size(), 1);
  QVERIFY(hasDefaultStyle(item));

  item->setText(kAutoShot);
  QVERIFY(hasHintLook(item, kAutoShot));
  QVERIFY(dlg.overrides().isEmpty());
}

void TestItemArtworkLinksDialog::hintFollowsTheRuleOverridesUses_data() {
  QTest::addColumn<QString>("autoPath");
  QTest::addColumn<QString>("text");
  QTest::addColumn<bool>("hint");
  QTest::addColumn<bool>("isOverride");

  const QString other = QStringLiteral("/custom/a.png");
  const QString lineBreak = QStringLiteral("/auto/line\nbreak.png");
  QTest::newRow("exact") << kAutoShot << kAutoShot << true << false;
  QTest::newRow("spaces around") << kAutoShot << QStringLiteral("  %1\t").arg(kAutoShot) << true
                                 << false;
  QTest::newRow("line break inside") << lineBreak << lineBreak << true << false;
  QTest::newRow("longer path") << kAutoShot << kAutoShot + QStringLiteral(".bak") << false << true;
  QTest::newRow("shorter path") << kAutoShot << kAutoShot.chopped(4) << false << true;
  QTest::newRow("other case") << kAutoShot << kAutoShot.toUpper() << false << true;
  QTest::newRow("only spaces") << kAutoShot << QStringLiteral("   ") << false << false;
  QTest::newRow("empty") << kAutoShot << QString() << false << false;
  QTest::newRow("empty auto path, empty text") << QString() << QString() << false << false;
  QTest::newRow("empty auto path, own file") << QString() << other << false << true;
}

void TestItemArtworkLinksDialog::hintFollowsTheRuleOverridesUses() {
  QFETCH(QString, autoPath);
  QFETCH(QString, text);
  QFETCH(bool, hint);
  QFETCH(bool, isOverride);

  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), autoPath}});
  QTableWidgetItem *item = table(dlg)->item(0, kColumnPath);
  // Through another value first, so every case really is an edit.
  item->setText(QStringLiteral("/elsewhere.png"));
  item->setText(text);

  QCOMPARE(hasHintLook(item, autoPath), hint);
  QCOMPARE(hasDefaultStyle(item), !hint);
  QCOMPARE(item->toolTip().contains(QStringLiteral("Auto-discovered")), hint);
  QCOMPARE(dlg.overrides().contains(QStringLiteral("screenshot")), isOverride);
}

void TestItemArtworkLinksDialog::customRowGetsItsOwnTooltipBack() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front")}, {QStringLiteral("disc-scan")});
  QTableWidget *t = table(dlg);
  QTableWidgetItem *item = t->item(1, kColumnPath);
  const QString originalToolTip = item->toolTip();
  QVERIFY(originalToolTip.startsWith(QStringLiteral("Leave empty to hide this custom type")));

  const QString autoPath = QStringLiteral("/auto/disc-scan.png");
  dlg.setAutoResolvedPaths({{QStringLiteral("disc-scan"), autoPath}});
  QVERIFY(hasHintLook(item, autoPath));

  item->setText(QStringLiteral("/custom/disc.png"));
  QVERIFY(hasDefaultStyle(item));
  QCOMPARE(item->toolTip(), originalToolTip);
}

void TestItemArtworkLinksDialog::savedOverrideEqualToTheAutoPathIsAHint() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  dlg.setOverrides({{QStringLiteral("screenshot"), kAutoShot}});
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), kAutoShot}});

  // overrides() leaves this row out, so it must not look like an override.
  QVERIFY(dlg.overrides().isEmpty());
  QVERIFY(hasHintLook(table(dlg)->item(0, kColumnPath), kAutoShot));
}

void TestItemArtworkLinksDialog::newAutoPathsAndRebuiltRowsUpdateTheLook() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), kAutoShot}});
  QTableWidget *t = table(dlg);
  QVERIFY(hasHintLook(t->item(0, kColumnPath), kAutoShot));

  // The row still shows the first auto path, which overrides() now reports.
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), QStringLiteral("/auto/new.png")}});
  QCOMPARE(dlg.overrides().value(QStringLiteral("screenshot")), kAutoShot);
  QVERIFY(hasDefaultStyle(t->item(0, kColumnPath)));

  // Rows built after auto paths are known start out plain.
  dlg.setTypeRows({QStringLiteral("front"), QStringLiteral("screenshot")},
                  {QStringLiteral("disc-scan")});
  QCOMPARE(t->rowCount(), 3);
  for (int row = 0; row < t->rowCount(); ++row) {
    QVERIFY(hasDefaultStyle(t->item(row, kColumnPath)));
    QVERIFY(t->item(row, kColumnPath)->toolTip().startsWith(QStringLiteral("Leave empty to ")));
  }

  // setOverrides on such a row follows the same rule as typing.
  dlg.setOverrides({{QStringLiteral("screenshot"), QStringLiteral("/auto/new.png")}});
  QVERIFY(hasHintLook(t->item(1, kColumnPath), QStringLiteral("/auto/new.png")));
  dlg.setOverrides({});
  QVERIFY(hasDefaultStyle(t->item(1, kColumnPath)));
}

void TestItemArtworkLinksDialog::stylingStillNotifiesTheViewAndDoesNotRecurse() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("screenshot")}, {});
  dlg.setAutoResolvedPaths({{QStringLiteral("screenshot"), kAutoShot}});
  QTableWidget *t = table(dlg);
  QTableWidgetItem *item = t->item(0, kColumnPath);

  // The view repaints from the model's dataChanged, so the style change has to
  // arrive there: one signal for the text and one each for font, foreground and
  // tooltip.
  QSignalSpy dataChanged(t->model(), &QAbstractItemModel::dataChanged);
  item->setText(QStringLiteral("/custom/screenshot.png"));
  QCOMPARE(dataChanged.count(), 4);
  QVERIFY(!t->signalsBlocked());
  QVERIFY(!t->model()->signalsBlocked());

  // Another edit of the plain row has nothing left to restyle.
  dataChanged.clear();
  item->setText(QStringLiteral("/custom/other.png"));
  QCOMPARE(dataChanged.count(), 1);
}

void TestItemArtworkLinksDialog::paletteChangeLeavesPlainRowsAlone() {
  ItemArtworkLinksDialog dlg;
  dlg.setTypeRows({QStringLiteral("front"), QStringLiteral("box")}, {QStringLiteral("disc-scan")});
  dlg.setOverrides({{QStringLiteral("front"), QStringLiteral("/art/front/a.png")}});

  // A data change makes the view reload an open editor, which would throw away
  // a path the user is still typing when the desktop switches its theme.
  QSignalSpy dataChanged(table(dlg)->model(), &QAbstractItemModel::dataChanged);
  QEvent paletteChange(QEvent::PaletteChange);
  QCoreApplication::sendEvent(&dlg, &paletteChange);
  QCOMPARE(dataChanged.count(), 0);
}

QTEST_MAIN(TestItemArtworkLinksDialog)
#include "test_itemartworklinksdialog.moc"
