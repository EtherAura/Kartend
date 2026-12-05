#include "itempositionlabel.h"

#include <QLabel>
#include <QTest>

class TestItemPositionLabel : public QObject {
  Q_OBJECT
private slots:
  void updatesTextAndHiddenState();
};

void TestItemPositionLabel::updatesTextAndHiddenState() {
  QWidget toolbar;
  QLabel label(&toolbar);

  ItemPositionLabel::update(label, 1000, 41);
  QCOMPARE(label.text(), QStringLiteral("42 / 1000"));
  QVERIFY(!label.isHidden());

  ItemPositionLabel::update(label, 0, -1);
  QVERIFY(label.text().isEmpty());
  QVERIFY(label.isHidden());

  ItemPositionLabel::update(label, 1000, -1);
  QCOMPARE(label.text(), QStringLiteral("1000"));
  QVERIFY(!label.isHidden());

  ItemPositionLabel::update(label, 1, 0);
  QCOMPARE(label.text(), QStringLiteral("1 / 1"));
  QVERIFY(!label.isHidden());
}

QTEST_MAIN(TestItemPositionLabel)
#include "test_itempositionlabel.moc"
