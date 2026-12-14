// Tests for ThirdPartyNotices (Kartend-pbzya): Help -> About credits the
// third-party material Kartend shows, with its licence and a link to it.

#include "thirdpartynotices.h"

#include <QObject>
#include <QString>
#include <QTest>

class TestThirdPartyNotices : public QObject {
  Q_OBJECT
private slots:
  void retroArchAssets_creditedUnderCcBy4();
  void aboutHtml_namesTheWorkItsLicenceAndBothLinks();
  void aboutHtml_escapesEveryField();
};

void TestThirdPartyNotices::retroArchAssets_creditedUnderCcBy4() {
  const auto all = ThirdPartyNotices::notices();
  int found = 0;
  for (const auto &n : all) {
    if (n.sourceUrl != QStringLiteral("https://github.com/libretro/retroarch-assets")) continue;
    ++found;
    QVERIFY(n.work.contains(QStringLiteral("retroarch-assets")));
    QCOMPARE(n.licence, QStringLiteral("CC BY 4.0"));
    QCOMPARE(n.licenceUrl, QStringLiteral("https://creativecommons.org/licenses/by/4.0/"));
    QVERIFY(!n.use.isEmpty());
  }
  QCOMPARE(found, 1);
}

void TestThirdPartyNotices::aboutHtml_namesTheWorkItsLicenceAndBothLinks() {
  const QString html = ThirdPartyNotices::aboutHtml();
  QVERIFY(html.contains(QStringLiteral("Third-party material")));
  QVERIFY(html.contains(QStringLiteral("RetroArch assets (libretro/retroarch-assets)")));
  QVERIFY(html.contains(QStringLiteral(">CC BY 4.0</a>")));
  QVERIFY(html.contains(QStringLiteral("href=\"https://creativecommons.org/licenses/by/4.0/\"")));
  QVERIFY(html.contains(QStringLiteral("href=\"https://github.com/libretro/retroarch-assets\"")));
}

void TestThirdPartyNotices::aboutHtml_escapesEveryField() {
  // The text is rich text in a QMessageBox: a field must never be able to
  // open a tag of its own.
  const QString html = ThirdPartyNotices::aboutHtml();
  for (const auto &n : ThirdPartyNotices::notices()) {
    QVERIFY(html.contains(n.work.toHtmlEscaped()));
    QVERIFY(html.contains(n.use.toHtmlEscaped()));
  }
}

QTEST_GUILESS_MAIN(TestThirdPartyNotices)
#include "test_thirdpartynotices.moc"
