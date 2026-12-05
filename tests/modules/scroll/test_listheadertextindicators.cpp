#include "listheaderwidget.h"

#include <QLabel>
#include <QLayout>
#include <QTest>

class TestListHeaderTextIndicators : public QObject {
  Q_OBJECT

private slots:
  void updatesAndClearsSortArrows();
};

void TestListHeaderTextIndicators::updatesAndClearsSortArrows() {
  ListHeaderWidget header;
  const auto *layout = header.layout();
  QVERIFY(layout);
  QVERIFY(layout->count() >= 2);

  // Name and Collection are the first two columns in the header layout.
  const auto *name = qobject_cast<QLabel *>(layout->itemAt(0)->widget());
  const auto *collection = qobject_cast<QLabel *>(layout->itemAt(1)->widget());
  QVERIFY(name);
  QVERIFY(collection);

  QCOMPARE(name->text(), QStringLiteral("Name ▲"));
  QCOMPARE(collection->text(), QStringLiteral("Collection"));

  header.setSortColumn(ListSortColumn::Name, false);
  QCOMPARE(name->text(), QStringLiteral("Name ▼"));
  QCOMPARE(collection->text(), QStringLiteral("Collection"));

  header.setSortColumn(ListSortColumn::Collection, true);
  QCOMPARE(name->text(), QStringLiteral("Name"));
  QCOMPARE(collection->text(), QStringLiteral("Collection ▲"));

  header.setSortColumn(ListSortColumn::Collection, false);
  QCOMPARE(name->text(), QStringLiteral("Name"));
  QCOMPARE(collection->text(), QStringLiteral("Collection ▼"));

  header.setSortColumn(ListSortColumn::Artwork, true);
  QCOMPARE(name->text(), QStringLiteral("Name"));
  QCOMPARE(collection->text(), QStringLiteral("Collection"));

  header.setSortColumn(ListSortColumn::Name, true);
  QCOMPARE(name->text(), QStringLiteral("Name ▲"));
  QCOMPARE(collection->text(), QStringLiteral("Collection"));
}

QTEST_MAIN(TestListHeaderTextIndicators)
#include "test_listheadertextindicators.moc"
