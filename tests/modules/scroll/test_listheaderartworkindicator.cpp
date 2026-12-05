#include "listheaderwidget.h"
#include "uiconstants/icons.h"

#include <QDir>
#include <QFile>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QTemporaryDir>
#include <QTest>

class TestListHeaderArtworkIndicator : public QObject {
  Q_OBJECT

private slots:
  void sortTransitions_data() {
    QTest::addColumn<bool>("hasIcon");
    QTest::newRow("icon available") << true;
    QTest::newRow("icon unavailable") << false;
  }

  void sortTransitions() {
    QFETCH(bool, hasIcon);

    QTemporaryDir icons(QDir::current().filePath(QStringLiteral("kartend-test-icons-XXXXXX")));
    QVERIFY(icons.isValid());
    // Restrict both lookups to this test's directory, including Qt's hicolor fallback.
    QIcon::setThemeSearchPaths({icons.path()});
    QIcon::setFallbackSearchPaths({icons.path()});
    QIcon::setThemeName(QStringLiteral("kartend-test-theme"));
    QIcon::setFallbackThemeName(QStringLiteral("kartend-test-theme"));
    if (hasIcon) {
      const QString filename = QString::fromLatin1(UIConstants::Icons::IMAGE) + ".png";
      QVERIFY(QFile::copy(QStringLiteral(KARTEND_TEST_ICON_PATH), icons.filePath(filename)));
    }

    ListHeaderWidget header;
    auto *artworkItem = header.layout()->itemAt(2);
    QVERIFY(artworkItem);
    const auto *artwork = qobject_cast<QLabel *>(artworkItem->widget());
    QVERIFY(artwork);
    const QPixmap initialPixmap = artwork->pixmap();
    QCOMPARE(initialPixmap.isNull(), !hasIcon);
    QVERIFY(artwork->text().isEmpty());

    header.setSortColumn(ListSortColumn::Name, true);
    QCOMPARE(artwork->pixmap().toImage(), initialPixmap.toImage());
    QVERIFY(artwork->text().isEmpty());

    header.setSortColumn(ListSortColumn::Artwork, true);
    QCOMPARE(artwork->text(), QStringLiteral(" ▲"));
    QVERIFY(artwork->pixmap().isNull());

    header.setSortColumn(ListSortColumn::Artwork, false);
    QCOMPARE(artwork->text(), QStringLiteral(" ▼"));
    QVERIFY(artwork->pixmap().isNull());

    header.setSortColumn(ListSortColumn::Collection, false);
    QCOMPARE(artwork->pixmap().toImage(), initialPixmap.toImage());
    QVERIFY(artwork->text().isEmpty());
  }
};

QTEST_MAIN(TestListHeaderArtworkIndicator)
#include "test_listheaderartworkindicator.moc"
