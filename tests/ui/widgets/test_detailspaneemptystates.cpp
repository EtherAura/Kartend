// DetailsPane's empty-state rendering (Kartend-um69l): the Item area
// renders an item-styled COLLECTION overview when nothing is selected or a
// subcollection tile carries the selection, and an unscraped item keeps the
// full details skeleton (dimmed placeholder rows) instead of collapsing to
// a bare file-info list.
//
// Constructed headlessly and never shown, same pattern as
// test_detailspanefileinfo.cpp: labels are reached by objectName so the
// test needs no friendship with DetailsPane.
#include <algorithm>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QImage>
#include <QLabel>
#include <QLocale>
#include <QObject>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScrollArea>
#include <QStringList>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocumentFragment>
#include <QThreadPool>
#include <QToolButton>

#include "detailspane.h"
#include "uiconstants/detailspaneconstants.h"
#include "videopreviewwidget.h"

class TestDetailsPaneEmptyStates : public QObject {
  Q_OBJECT

private slots:
  void noSelectionRendersCollectionOverview();
  void subcollectionSummaryWinsAndClearsWithSelection();
  void collectionSwitchDropsStaleSubcollectionSummary();
  void unscrapedItemShowsPlaceholderSkeleton();
  void unscrapedItemDeveloperPlaceholderOnly();
  void itemReleaseAndPlayersRows_data();
  void itemReleaseAndPlayersRows();
  void itemDeveloperAndPublisherRows_data();
  void itemDeveloperAndPublisherRows();
  void itemReleaseDateRowsUpdateOnReuse();
  void overviewShowsNoFilesystemPaths();
  void collectionTabShowsItemCount_data();
  void collectionTabShowsItemCount();
  void collectionTabFollowsSelectionOwner();
  void collectionTabCardKeepsUsableHeightAfterItemRender();
  void scrapedCollectionFieldsRenderInBothSummarySurfaces();
  void fileTabShowsCollectionOnDiskStory();
  void tabRoundTripKeepsCollectionOverview();
  void summaryCardCapNeverClipsContent();
  void fileTabItemViewIsCompact();
  void collectionSurfacesShowScrapedImageGallery();
  void collectionTabStripIgnoresItemPushes();
  void collectionTabDropsLateItemCover();
  void collectionTabHidesItemVideo();
  void horizontalDockCollectionTabMatchesStrip();
  void itemCoverArrivesOnItemTab();
  void clearedSelectionDropsLateItemCover();
  void clearedSelectionKeepsLateCoverOutOfGallery_data();
  void clearedSelectionKeepsLateCoverOutOfGallery();
  void subcollectionOverviewDropsLateItemCover();
  void overviewDropsLateImageOfAnotherCollection_data();
  void overviewDropsLateImageOfAnotherCollection();
  void itemWithoutBaseNameDropsLateCover();
  void sameCollectionKeepsLatePickedImage();
  void displayedItemKeepsLateCoverAcrossSummaryPushes();

private:
  static constexpr int LOAD_TIMEOUT_MS = 10000;
  QTemporaryDir m_dir;

  // A solid-colour PNG, so the big preview's centre pixel names its source.
  QString stageImage(const QString &relativePath, const QColor &color) {
    const QString path = m_dir.filePath(relativePath);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
      return {};
    }
    QImage img(64, 64, QImage::Format_RGB32);
    img.fill(color);
    return img.save(path) ? path : QString();
  }

  static QColor previewColor(DetailsPane &pane) {
    const QImage img = label(pane, "artworkDisplay")->pixmap().toImage();
    return img.isNull() ? QColor() : img.pixelColor(img.rect().center());
  }

  // Lets every pending decode finish on the pool and deliver its result.
  static void finishImageLoads() {
    QThreadPool::globalInstance()->waitForDone();
    QTest::qWait(50);
  }

  // finishImageLoads() gives delivery a fixed time and cannot fail. A case that
  // asserts an image did NOT arrive has to see every load end: a load's watcher
  // stays a child of the pane until its result was handled.
  static bool imageLoadsDelivered(const DetailsPane &pane) {
    return pane.findChildren<QFutureWatcherBase *>().isEmpty();
  }

  static QWidget *gallerySection(DetailsPane &pane) {
    return pane.findChild<QWidget *>(QStringLiteral("galleryBackdrop"));
  }

  static QList<QToolButton *> stripThumbs(DetailsPane &pane) {
    // Replaced thumbs stay QObject children until deleteLater runs.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QList<QToolButton *> thumbs;
    const auto buttons = gallerySection(pane)->findChildren<QToolButton *>();
    for (QToolButton *button : buttons) {
      if (button->property("kartendGalleryPath").isValid()) thumbs.append(button);
    }
    return thumbs;
  }

  static QStringList stripPaths(DetailsPane &pane) {
    QStringList paths;
    const auto thumbs = stripThumbs(pane);
    for (const QToolButton *thumb : thumbs) {
      paths.append(thumb->property("kartendGalleryPath").toString());
    }
    return paths;
  }

  static bool stripEditButtonShown(DetailsPane &pane) {
    const auto *button = gallerySection(pane)->findChild<QPushButton *>();
    return button && button->isVisibleTo(&pane);
  }

  // The horizontal dock's visible thumbs. They carry a label but, unlike the
  // vertical strip's, no path property.
  static QStringList dockThumbLabels(DetailsPane &pane) {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QStringList labels;
    const auto buttons = pane.findChildren<QToolButton *>();
    for (const QToolButton *button : buttons) {
      if (!button->isVisibleTo(&pane) || button->accessibleName().isEmpty() ||
          button->property("kartendGalleryPath").isValid() ||
          qobject_cast<QTabBar *>(button->parentWidget())) {
        continue;
      }
      labels.append(button->accessibleName());
    }
    return labels;
  }

  // What the manager pushes for a selected item, whatever tab is active.
  static void pushItem(DetailsPane &pane, const QString &path, const QString &artworkDirectory,
                       const QList<DetailsPane::GalleryEntry> &entries) {
    pane.setMetadata(path, QStringLiteral("A Game"), artworkDirectory);
    pane.setExtendedMetadata({});
    pane.setArtworkGallery(entries);
    pane.setArtworkEditEnabled(true);
  }

  QString stageFile(const QString &name) {
    const QString path = m_dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
      return {};
    }
    f.write(QByteArrayLiteral("x"));
    f.close();
    return path;
  }

  static QLabel *label(DetailsPane &pane, const char *objectName) {
    return pane.findChild<QLabel *>(QLatin1String(objectName));
  }

  static DetailsPane::CollectionSummary gamesSummary() {
    DetailsPane::CollectionSummary s;
    s.name = QStringLiteral("Games");
    s.type = QStringLiteral("Games");
    s.itemCount = 21;
    s.mediaDirectory = QStringLiteral("/secret/media/root");
    s.artworkDirectory = QStringLiteral("/secret/artwork/root");
    return s;
  }
};

void TestDetailsPaneEmptyStates::noSelectionRendersCollectionOverview() {
  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setCollectionSummary(gamesSummary());

  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Games"));
  QCOMPARE(label(pane, "titleLabel")->text(), QStringLiteral("Collection"));
}

void TestDetailsPaneEmptyStates::subcollectionSummaryWinsAndClearsWithSelection() {
  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setCollectionSummary(gamesSummary());

  DetailsPane::CollectionSummary child;
  child.name = QStringLiteral("Open Source Games");
  child.type = QStringLiteral("Games");
  child.itemCount = 21;
  child.parentName = QStringLiteral("Games");
  pane.setSelectionCollectionSummary(child);

  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Open Source Games"));
  QCOMPARE(label(pane, "titleLabel")->text(), QStringLiteral("Subcollection"));

  // A real item selection replaces the overview…
  const QString path = stageFile(QStringLiteral("game.kartlink"));
  QVERIFY(!path.isEmpty());
  pane.setMetadata(path, QStringLiteral("A Game"));
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("A Game"));
  QVERIFY(!pane.selectionSummaryForTesting().isValid());

  // …and deselection falls back to the CURRENT collection, not the child.
  pane.clearMetadata();
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Games"));
  QCOMPARE(label(pane, "titleLabel")->text(), QStringLiteral("Collection"));
}

void TestDetailsPaneEmptyStates::collectionSwitchDropsStaleSubcollectionSummary() {
  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setCollectionSummary(gamesSummary());

  DetailsPane::CollectionSummary child;
  child.name = QStringLiteral("Open Source Games");
  pane.setSelectionCollectionSummary(child);
  QVERIFY(pane.selectionSummaryForTesting().isValid());

  DetailsPane::CollectionSummary films;
  films.name = QStringLiteral("Films");
  films.type = QStringLiteral("Videos");
  films.itemCount = 13;
  pane.setCollectionSummary(films);

  QVERIFY(!pane.selectionSummaryForTesting().isValid());
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Films"));
}

void TestDetailsPaneEmptyStates::unscrapedItemShowsPlaceholderSkeleton() {
  const QString path = stageFile(QStringLiteral("clip.mp4"));
  QVERIFY(!path.isEmpty());

  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setMetadata(path, QStringLiteral("Clip"));
  pane.setExtendedMetadata({});

  // The skeleton keeps the details card in play (it used to be hidden for
  // unscraped items) with the dimmed stand-in rows in place.
  auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(backdrop);
  bool sawPlaceholderDescription = false;
  bool sawPlaceholderRow = false;
  const auto labels = pane.findChildren<QLabel *>();
  for (const QLabel *l : labels) {
    if (l->text().contains(QStringLiteral("No description available"))) {
      sawPlaceholderDescription = true;
    }
    // The dash rows render as rich text "<b>Genre:</b> —" etc.
    if (l->text().contains(QStringLiteral("Genre")) && l->text().contains(QStringLiteral("—"))) {
      sawPlaceholderRow = true;
    }
  }
  QVERIFY(sawPlaceholderDescription);
  QVERIFY(sawPlaceholderRow);
}

// Kartend-dj3zl: the no-metadata skeleton carries a dimmed Developer
// placeholder row but no Publisher placeholder. This pins the current rule.
void TestDetailsPaneEmptyStates::unscrapedItemDeveloperPlaceholderOnly() {
  const QLocale previousLocale;
  const auto restoreLocale = qScopeGuard([previousLocale] { QLocale::setDefault(previousLocale); });
  QLocale::setDefault(QLocale::c());

  const QString path = stageFile(QStringLiteral("clip.mp4"));
  QVERIFY(!path.isEmpty());

  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setMetadata(path, QStringLiteral("Clip"));
  pane.setExtendedMetadata({});
  // Rows replaced along the way remain QObject children until deleteLater runs.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

  const auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(backdrop);
  QStringList developerRows;
  QStringList developerRichTexts;
  QStringList publisherRows;
  bool sawGenre = false;
  const auto labels = backdrop->findChildren<QLabel *>();
  for (const QLabel *row : labels) {
    if (!row->isVisibleTo(&pane)) continue;
    const QString text = QTextDocumentFragment::fromHtml(row->text()).toPlainText();
    if (text == QStringLiteral("Genre: —")) sawGenre = true;
    if (text.startsWith(QStringLiteral("Developer"))) {
      developerRows.append(text);
      developerRichTexts.append(row->text());
    }
    if (text.startsWith(QStringLiteral("Publisher"))) publisherRows.append(text);
  }
  // The visible Genre placeholder proves the scan reached the rendered
  // skeleton rows, so an empty Publisher list means "no Publisher row", not
  // "only hidden widgets were inspected".
  QVERIFY(sawGenre);
  QCOMPARE(developerRows, QStringList{QStringLiteral("Developer: —")});
  QCOMPARE(publisherRows, QStringList{});
  QCOMPARE(developerRichTexts.size(), 1);
  QVERIFY2(developerRichTexts.first().contains(QStringLiteral("font-style:italic")),
           qPrintable(developerRichTexts.first()));
}

void TestDetailsPaneEmptyStates::itemReleaseAndPlayersRows_data() {
  QTest::addColumn<QString>("releaseDate");
  QTest::addColumn<QString>("players");
  QTest::addColumn<QStringList>("expectedReleaseRows");
  QTest::addColumn<QStringList>("expectedPlayersRows");

  const auto fullDate = QStringLiteral("1991-06-23");
  const auto year = QStringLiteral("1991");
  const auto singlePlayer = QStringLiteral("1");
  const auto playerRange = QStringLiteral("1-2");
  const auto whitespace = QStringLiteral(" \t\n ");
  const QStringList fullDateRow{QStringLiteral("Release date: 1991-06-23")};
  const QStringList yearRow{QStringLiteral("Release date: 1991")};
  const QStringList singlePlayerRow{QStringLiteral("Players: 1")};
  const QStringList playerRangeRow{QStringLiteral("Players: 1-2")};
  const QStringList noRows;

  QTest::newRow("full-date-single-player")
      << fullDate << singlePlayer << fullDateRow << singlePlayerRow;
  QTest::newRow("year-player-range") << year << playerRange << yearRow << playerRangeRow;
  QTest::newRow("missing-release-date") << QString() << singlePlayer << noRows << singlePlayerRow;
  QTest::newRow("whitespace-release-date") << whitespace << playerRange << noRows << playerRangeRow;
  QTest::newRow("missing-players") << fullDate << QString() << fullDateRow << noRows;
  QTest::newRow("whitespace-players") << year << whitespace << yearRow << noRows;
  QTest::newRow("empty-record") << QString() << QString()
                                << QStringList{QStringLiteral("Release date: —")} << noRows;
}

void TestDetailsPaneEmptyStates::itemReleaseAndPlayersRows() {
  QFETCH(QString, releaseDate);
  QFETCH(QString, players);
  QFETCH(QStringList, expectedReleaseRows);
  QFETCH(QStringList, expectedPlayersRows);

  const QLocale previousLocale;
  const auto restoreLocale = qScopeGuard([previousLocale] { QLocale::setDefault(previousLocale); });
  QLocale::setDefault(QLocale::c());

  const QString path = stageFile(QStringLiteral("game.kartlink"));
  QVERIFY(!path.isEmpty());

  ItemMetadataStore::ItemMetadata metadata;
  metadata.releaseDate = releaseDate;
  metadata.players = players;

  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setMetadata(path, QStringLiteral("A Game"));
  pane.setExtendedMetadata(metadata);

  auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(backdrop);
  QStringList releaseRows;
  QStringList playersRows;
  const auto labels = backdrop->findChildren<QLabel *>();
  for (const QLabel *row : labels) {
    if (!row->isVisibleTo(&pane)) continue;
    const QString text = QTextDocumentFragment::fromHtml(row->text()).toPlainText();
    if (text.startsWith(QStringLiteral("Release date"))) releaseRows.append(text);
    if (text.startsWith(QStringLiteral("Players"))) playersRows.append(text);
  }
  QCOMPARE(releaseRows, expectedReleaseRows);
  QCOMPARE(playersRows, expectedPlayersRows);
}

// Kartend-hkei7: a scraped item shows Developer then Publisher, and a blank
// (empty or whitespace-only) value leaves its row out.
void TestDetailsPaneEmptyStates::itemDeveloperAndPublisherRows_data() {
  QTest::addColumn<QString>("developer");
  QTest::addColumn<QString>("publisher");
  QTest::addColumn<QStringList>("expectedRows");

  const auto developer = QStringLiteral("Wildfire Games");
  const auto publisher = QStringLiteral("Wildfire Games Collective");
  const auto whitespace = QStringLiteral(" \t\n ");
  const QString developerRow = QStringLiteral("Developer: Wildfire Games");
  const QString publisherRow = QStringLiteral("Publisher: Wildfire Games Collective");

  QTest::newRow("both") << developer << publisher << QStringList{developerRow, publisherRow};
  QTest::newRow("developer-only") << developer << QString() << QStringList{developerRow};
  QTest::newRow("publisher-only") << whitespace << publisher << QStringList{publisherRow};
  QTest::newRow("neither") << QString() << QString() << QStringList{};
  QTest::newRow("html-escaped") << QStringLiteral("Tom & Jerry <Games>") << QString()
                                << QStringList{QStringLiteral("Developer: Tom & Jerry <Games>")};
}

void TestDetailsPaneEmptyStates::itemDeveloperAndPublisherRows() {
  QFETCH(QString, developer);
  QFETCH(QString, publisher);
  QFETCH(QStringList, expectedRows);

  const QLocale previousLocale;
  const auto restoreLocale = qScopeGuard([previousLocale] { QLocale::setDefault(previousLocale); });
  QLocale::setDefault(QLocale::c());

  const QString path = stageFile(QStringLiteral("game.kartlink"));
  QVERIFY(!path.isEmpty());

  ItemMetadataStore::ItemMetadata metadata;
  // A genre keeps the record non-empty, so the scraped layout (not the
  // placeholder skeleton) renders in every row.
  metadata.genre = QStringLiteral("Strategy");
  metadata.developer = developer;
  metadata.publisher = publisher;

  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setMetadata(path, QStringLiteral("A Game"));
  pane.setExtendedMetadata(metadata);

  auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(backdrop);
  // Walk the grid in its own item order (the order rows were added), so the
  // Developer-before-Publisher check does not depend on sorting text.
  QStringList rows;
  bool sawGenre = false;
  const auto grids = backdrop->findChildren<QGridLayout *>();
  QVERIFY(!grids.isEmpty());
  for (const QGridLayout *grid : grids) {
    for (int i = 0; i < grid->count(); ++i) {
      const auto *row = qobject_cast<const QLabel *>(grid->itemAt(i)->widget());
      if (!row || !row->isVisibleTo(&pane)) continue;
      const QString text = QTextDocumentFragment::fromHtml(row->text()).toPlainText();
      if (text == QStringLiteral("Genre: Strategy")) sawGenre = true;
      if (text.startsWith(QStringLiteral("Developer")) ||
          text.startsWith(QStringLiteral("Publisher"))) {
        rows.append(text);
      }
    }
  }
  // The genre row proves the scan reached the rendered rows, so an empty
  // list means "no Developer/Publisher row", not "found nothing at all".
  QVERIFY(sawGenre);
  QCOMPARE(rows, expectedRows);
}

void TestDetailsPaneEmptyStates::itemReleaseDateRowsUpdateOnReuse() {
  const QLocale previousLocale;
  const auto restoreLocale = qScopeGuard([previousLocale] { QLocale::setDefault(previousLocale); });
  QLocale::setDefault(QLocale::c());

  const QString path = stageFile(QStringLiteral("game.kartlink"));
  QVERIFY(!path.isEmpty());

  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setMetadata(path, QStringLiteral("A Game"));

  ItemMetadataStore::ItemMetadata metadata;
  metadata.releaseDate = QStringLiteral("1991-06-23");
  pane.setExtendedMetadata(metadata);

  const auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(backdrop);
  const auto releaseRows = [backdrop] {
    // Rows removed from the layout remain QObject children until deleteLater runs.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QStringList rows;
    const auto labels = backdrop->findChildren<QLabel *>();
    for (const QLabel *row : labels) {
      const QString text = QTextDocumentFragment::fromHtml(row->text()).toPlainText();
      if (text.startsWith(QStringLiteral("Release date"))) rows.append(text);
    }
    return rows;
  };

  QCOMPARE(releaseRows(), QStringList{QStringLiteral("Release date: 1991-06-23")});

  metadata.releaseDate.clear();
  metadata.title = QStringLiteral("A Game");
  pane.setExtendedMetadata(metadata);
  QCOMPARE(releaseRows(), QStringList{});

  pane.setExtendedMetadata({});
  QCOMPARE(releaseRows(), QStringList{QStringLiteral("Release date: —")});

  metadata.releaseDate = QStringLiteral("1992");
  pane.setExtendedMetadata(metadata);
  QCOMPARE(releaseRows(), QStringList{QStringLiteral("Release date: 1992")});
}

void TestDetailsPaneEmptyStates::overviewShowsNoFilesystemPaths() {
  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setCollectionSummary(gamesSummary());

  // The Collection tab shows directories; the Item area's overview must
  // not (published captures carry it, and paths are the Collection tab's
  // job). The staged summary uses "/secret/…" paths that would be easy to
  // spot in any rendered label.
  const auto labels = pane.findChildren<QLabel *>();
  for (const QLabel *l : labels) {
    QVERIFY2(!l->text().contains(QStringLiteral("/secret/")),
             qPrintable(QStringLiteral("path leaked into overview: %1").arg(l->text())));
  }
}

void TestDetailsPaneEmptyStates::collectionTabShowsItemCount_data() {
  QTest::addColumn<int>("itemCount");
  QTest::addColumn<QString>("expectedRow");

  QTest::newRow("empty") << 0 << QStringLiteral("Items: 0");
  QTest::newRow("single-item") << 1 << QStringLiteral("Items: 1");
  QTest::newRow("multi-item") << 3 << QStringLiteral("Items: 3");
}

void TestDetailsPaneEmptyStates::collectionTabShowsItemCount() {
  QFETCH(int, itemCount);
  QFETCH(QString, expectedRow);

  DetailsPane pane;
  pane.setActiveTab(DetailsPaneTab::Collection);
  auto summary = gamesSummary();
  summary.itemCount = itemCount;
  pane.setCollectionSummary(summary);
  QCOMPARE(pane.activeTab(), DetailsPaneTab::Collection);

  const auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(backdrop);
  QStringList itemRows;
  const auto labels = backdrop->findChildren<QLabel *>();
  for (const QLabel *row : labels) {
    if (!row->isVisibleTo(&pane)) continue;
    const QString text = QTextDocumentFragment::fromHtml(row->text()).toPlainText();
    if (text.startsWith(QStringLiteral("Items:"))) itemRows.append(text);
  }
  QCOMPARE(itemRows, QStringList{expectedRow});
}

void TestDetailsPaneEmptyStates::collectionTabFollowsSelectionOwner() {
  DetailsPane pane;
  pane.setCollectionSummary(gamesSummary());
  pane.setActiveTab(DetailsPaneTab::Collection);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Games"));

  // An aggregated view pushes the selected item's OWNING collection — the
  // Collection tab follows it via the dedicated owner channel
  // (Kartend-6i10t; user decision 2026-08-23).
  DetailsPane::CollectionSummary owner;
  owner.name = QStringLiteral("Famicom");
  owner.type = QStringLiteral("Games");
  owner.parentName = QStringLiteral("Games");
  pane.setOwnerCollectionSummary(owner);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Famicom"));

  // Clearing the selection returns the tab to the viewed collection.
  pane.clearOwnerCollectionSummary();
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Games"));

  // A subcollection TILE, by contrast, does NOT surface on this tab — its
  // parent (the viewed collection) does; the tile's own info belongs to
  // the Item area (Kartend-6i10t user report: root-level tiles showed
  // their own info here).
  DetailsPane::CollectionSummary tile;
  tile.name = QStringLiteral("Sega");
  tile.parentName = QStringLiteral("Games");
  pane.setSelectionCollectionSummary(tile);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Games"));
  pane.setActiveTab(DetailsPaneTab::Item);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Sega"));
}

void TestDetailsPaneEmptyStates::collectionTabCardKeepsUsableHeightAfterItemRender() {
  // Reproduces the collapsed Collection-tab card seen in the guest
  // (Kartend-um69l follow-up): after an item render, pushing the owning
  // collection's summary while the Collection tab is active left the
  // metadata card capped to a sliver. The card must stay tall enough to
  // show its rows.
  DetailsPane pane;
  pane.resize(400, 1000);
  pane.show();
  QTest::qWait(50);

  pane.setCollectionSummary(gamesSummary());
  pane.setActiveTab(DetailsPaneTab::Collection);
  QTest::qWait(50);

  auto *scroll = pane.findChild<QScrollArea *>(QStringLiteral("metadataScroll"));
  auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(scroll);
  QVERIFY(backdrop);
  const int firstCap = scroll->maximumHeight();
  qInfo("first render: cap=%d scrollH=%d hintH=%d", firstCap, scroll->height(),
        backdrop->sizeHint().height());

  // Aggregated flow: item selected (owner differs), then the owner push.
  const QString path = stageFile(QStringLiteral("probe.kartlink"));
  QVERIFY(!path.isEmpty());
  pane.setMetadata(path, QStringLiteral("A Game"));
  pane.setExtendedMetadata({});
  QTest::qWait(50);
  DetailsPane::CollectionSummary owner;
  owner.name = QStringLiteral("Open Source Games");
  owner.type = QStringLiteral("Games");
  owner.itemCount = 21;
  owner.mediaDirectory = QStringLiteral("/m/osg");
  pane.setOwnerCollectionSummary(owner);
  QTest::qWait(100);
  qInfo("after owner push: cap=%d scrollH=%d hintH=%d", scroll->maximumHeight(), scroll->height(),
        backdrop->sizeHint().height());

  // The card needs at least a few row-heights of space; the guest showed
  // ~15px. Use the row font's line spacing as the yardstick.
  const int rowH = pane.fontMetrics().lineSpacing();
  QVERIFY2(scroll->maximumHeight() >= rowH * 3,
           qPrintable(QStringLiteral("card capped to %1px (row height %2)")
                          .arg(scroll->maximumHeight())
                          .arg(rowH)));
}

void TestDetailsPaneEmptyStates::scrapedCollectionFieldsRenderInBothSummarySurfaces() {
  DetailsPane pane;
  DetailsPane::CollectionSummary s = gamesSummary();
  s.scrapedDescription = QStringLiteral("A shelf of open-source classics.");
  s.scrapedManufacturer = QStringLiteral("Various");
  s.scrapedReleaseDate = QStringLiteral("1991");
  // Kartend-6i10t: the wider fact set renders alongside the original trio.
  s.scrapedCountry = QStringLiteral("Norway");
  s.scrapedDeveloper = QStringLiteral("Hobbyists United");
  s.scrapedPublisher = QStringLiteral("Freeware Press");
  s.scrapedGenre = QStringLiteral("Arcade");
  s.scrapedWebsite = QStringLiteral("https://classics.example");
  // Kartend-5b5r1: the spec sheet renders as plain rows after the facts.
  s.scrapedSpecs = {{QStringLiteral("CPU"), QStringLiteral("Motorola 68000")},
                    {QStringLiteral("Units sold"), QStringLiteral("30,750,000")}};
  pane.setCollectionSummary(s);

  const auto textsContain = [&pane](const QString &needle) {
    const auto labels = pane.findChildren<QLabel *>();
    return std::any_of(labels.cbegin(), labels.cend(),
                       [&needle](const QLabel *l) { return l->text().contains(needle); });
  };

  // Item-area overview (no selection).
  pane.setActiveTab(DetailsPaneTab::Item);
  QVERIFY(textsContain(QStringLiteral("open-source classics")));
  QVERIFY(textsContain(QStringLiteral("Various")));
  QVERIFY(textsContain(QStringLiteral("1991")));
  QVERIFY(textsContain(QStringLiteral("Norway")));
  QVERIFY(textsContain(QStringLiteral("Hobbyists United")));
  QVERIFY(textsContain(QStringLiteral("Freeware Press")));
  QVERIFY(textsContain(QStringLiteral("Arcade")));
  QVERIFY(textsContain(QStringLiteral("Motorola 68000")));
  QVERIFY(textsContain(QStringLiteral("30,750,000")));
  // The website renders as an anchor that opens externally — never as an
  // inert text run (Kartend-6i10t).
  {
    const auto labels = pane.findChildren<QLabel *>();
    const QLabel *websiteRow = nullptr;
    for (const QLabel *l : labels) {
      if (l->text().contains(QStringLiteral("classics.example"))) websiteRow = l;
    }
    QVERIFY(websiteRow);
    QVERIFY(websiteRow->text().contains(QStringLiteral("<a href=\"https://classics.example\"")));
    QVERIFY(websiteRow->openExternalLinks());
  }

  // Collection tab.
  pane.setActiveTab(DetailsPaneTab::Collection);
  QVERIFY(textsContain(QStringLiteral("open-source classics")));
  QVERIFY(textsContain(QStringLiteral("Various")));
  QVERIFY(textsContain(QStringLiteral("Norway")));
  QVERIFY(textsContain(QStringLiteral("https://classics.example")));
}

void TestDetailsPaneEmptyStates::fileTabShowsCollectionOnDiskStory() {
  // Kartend-6i10t: with a collection selected (no item), the File tab tells
  // the collection's on-disk story instead of "No item selected".
  DetailsPane pane;
  DetailsPane::CollectionSummary s = gamesSummary();
  s.totalSizeBytes = 5LL * 1024 * 1024 * 1024; // 5 GiB
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::File);

  const auto textsContain = [&pane](const QString &needle) {
    const auto labels = pane.findChildren<QLabel *>();
    return std::any_of(labels.cbegin(), labels.cend(),
                       [&needle](const QLabel *l) { return l->text().contains(needle); });
  };
  QVERIFY(!textsContain(QStringLiteral("No item selected")));
  QVERIFY(textsContain(s.mediaDirectory));
  QVERIFY(textsContain(QLocale().formattedDataSize(s.totalSizeBytes)));
  QVERIFY(textsContain(QStringLiteral("Last scanned")));

  // An unknown size (-1 — DB absent) hides the row rather than showing 0.
  DetailsPane pane2;
  DetailsPane::CollectionSummary s2 = gamesSummary();
  s2.totalSizeBytes = -1;
  pane2.setCollectionSummary(s2);
  pane2.setActiveTab(DetailsPaneTab::File);
  const auto labels2 = pane2.findChildren<QLabel *>();
  QVERIFY(std::none_of(labels2.cbegin(), labels2.cend(), [](const QLabel *l) {
    return l->text().contains(QStringLiteral("Size on disk"));
  }));
}

void TestDetailsPaneEmptyStates::tabRoundTripKeepsCollectionOverview() {
  // User report (Kartend-6i10t screenshots): with a subcollection selected,
  // Item tab -> Collection tab -> Item tab lost the overview card.
  DetailsPane pane;
  DetailsPane::CollectionSummary viewed = gamesSummary();
  pane.setCollectionSummary(viewed);
  DetailsPane::CollectionSummary sub = gamesSummary();
  sub.name = QStringLiteral("Sony");
  sub.scrapedDescription = QStringLiteral("A Japanese conglomerate.");
  pane.setSelectionCollectionSummary(sub);

  const auto textsContain = [&pane](const QString &needle) {
    const auto labels = pane.findChildren<QLabel *>();
    return std::any_of(labels.cbegin(), labels.cend(), [&needle, &pane](const QLabel *l) {
      return l->isVisibleTo(&pane) && l->text().contains(needle);
    });
  };

  pane.setActiveTab(DetailsPaneTab::Item);
  QVERIFY(textsContain(QStringLiteral("Japanese conglomerate")));
  // The Collection tab shows the tile's PARENT (the viewed collection),
  // not the tile itself (Kartend-6i10t). Cleared rows die via deleteLater —
  // flush deferred deletes before asserting their absence.
  pane.setActiveTab(DetailsPaneTab::Collection);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Games"));
  QTest::qWait(0);
  QVERIFY(!textsContain(QStringLiteral("Japanese conglomerate")));
  pane.setActiveTab(DetailsPaneTab::Item);
  QVERIFY2(textsContain(QStringLiteral("Japanese conglomerate")),
           "overview card lost after Item -> Collection -> Item round trip");
  QVERIFY(textsContain(QStringLiteral("Sony")));

  // Same round trip through the File tab.
  pane.setActiveTab(DetailsPaneTab::File);
  pane.setActiveTab(DetailsPaneTab::Item);
  QVERIFY2(textsContain(QStringLiteral("Japanese conglomerate")),
           "overview card lost after Item -> File -> Item round trip");
}

void TestDetailsPaneEmptyStates::summaryCardCapNeverClipsContent() {
  // User decision (Kartend-6i10t, 2026-08-23): summary cards FILL the
  // sidebar's height like item details do — no hug-to-content cap. The
  // rows stay top-aligned inside the full-height card (the backdrop's
  // trailing stretch), so nothing can clip and nothing floats.
  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.scrapedDescription =
      QStringLiteral("A very long description that wraps across many narrow sidebar lines: "
                     "games are activities defined by challenges and rules, played for "
                     "enjoyment, competition, or development, in formats from board and "
                     "card games to video games and sports, debated by scholars at length.");
  s.scrapedCountry = QStringLiteral("Japan");
  s.scrapedWebsite = QStringLiteral("https://example.org/a/rather/long/path");
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::Collection);
  QTest::qWait(50);

  auto *scroll = pane.findChild<QScrollArea *>(QStringLiteral("metadataScroll"));
  auto *backdrop = pane.findChild<QFrame *>(QStringLiteral("metadataBackdrop"));
  QVERIFY(scroll && backdrop);
  QCOMPARE(scroll->maximumHeight(), QWIDGETSIZE_MAX); // no height clamp
  // The card genuinely fills leftover pane height rather than hugging the
  // rows: with a 900px pane the scroll must be far taller than the rows.
  QVERIFY2(scroll->height() > backdrop->sizeHint().height(),
           qPrintable(QStringLiteral("card %1 does not fill pane beyond rows %2")
                          .arg(scroll->height())
                          .arg(backdrop->sizeHint().height())));

  // Same contract on the File tab's collection surface.
  pane.setActiveTab(DetailsPaneTab::File);
  QTest::qWait(50);
  QCOMPARE(scroll->maximumHeight(), QWIDGETSIZE_MAX);
}

void TestDetailsPaneEmptyStates::fileTabItemViewIsCompact() {
  // Kartend-6i10t user report ("the File page can be tightened up"): with
  // the details container hidden, leftover height used to spread the
  // path/size/modified rows across the whole pane, and the section header
  // duplicated the tab title.
  const QString path = stageFile(QStringLiteral("compact.mp4"));
  QVERIFY(!path.isEmpty());
  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  pane.setMetadata(path, QStringLiteral("Compact"));
  pane.setActiveTab(DetailsPaneTab::File);
  QTest::qWait(50);

  QLabel *title = label(pane, "fileInfoTitle");
  QVERIFY(title);
  QVERIFY(!title->isVisibleTo(&pane)); // tab title already says it

  QLabel *lastRow = label(pane, "fileExtensionValue");
  QVERIFY(lastRow);
  const int bottom = lastRow->mapTo(&pane, lastRow->rect().bottomLeft()).y();
  QVERIFY2(bottom < pane.height() / 2,
           qPrintable(QStringLiteral("file rows spread to y=%1 in a %2px pane")
                          .arg(bottom)
                          .arg(pane.height())));
}

void TestDetailsPaneEmptyStates::collectionSurfacesShowScrapedImageGallery() {
  // Kartend-5b5r1 (user decision): the scraped system images feed the same
  // gallery strip items get, on the Item-area overview AND the Collection
  // tab; no entries hides it.
  // Real decodable PNGs: the gallery skips entries whose bytes aren't an
  // image (the libqpdf-abort guard), so 1-byte stand-ins would render an
  // empty strip.
  const QString a = m_dir.filePath(QStringLiteral("platform_42.png"));
  const QString b = m_dir.filePath(QStringLiteral("collection_u1.png"));
  {
    QImage img(4, 4, QImage::Format_RGB32);
    img.fill(Qt::darkRed);
    QVERIFY(img.save(a));
    QVERIFY(img.save(b));
  }
  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.galleryEntries = {{QStringLiteral("wheel"), a, false}, {QStringLiteral("photo"), b, false}};
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::Item);
  QTest::qWait(50);
  auto *gallery = pane.findChild<QWidget *>(QStringLiteral("galleryBackdrop"));
  QVERIFY(gallery);
  QVERIFY(gallery->isVisibleTo(&pane));

  pane.setActiveTab(DetailsPaneTab::Collection);
  QTest::qWait(50);
  QVERIFY(gallery->isVisibleTo(&pane));

  // No scraped images → no gallery strip.
  DetailsPane::CollectionSummary bare = gamesSummary();
  pane.setCollectionSummary(bare);
  QTest::qWait(50);
  QVERIFY(!gallery->isVisibleTo(&pane));
}

// Kartend-5b5r1: the manager pushes the selected item's gallery and edit
// permission on every tab; the Collection tab's strip stays the collection's.
void TestDetailsPaneEmptyStates::collectionTabStripIgnoresItemPushes() {
  const QString icon = stageImage(QStringLiteral("strip/icon.png"), Qt::green);
  const QString wheel = stageImage(QStringLiteral("strip/platform_42.png"), Qt::blue);
  const QString photo = stageImage(QStringLiteral("strip/collection_u1.png"), Qt::blue);
  const QString front = stageImage(QStringLiteral("strip-item/front/Game.png"), Qt::red);
  const QString item = stageFile(QStringLiteral("Game.kartlink"));
  const QString plainItem = stageFile(QStringLiteral("Plain.kartlink"));
  QVERIFY(!icon.isEmpty() && !wheel.isEmpty() && !photo.isEmpty() && !front.isEmpty());
  QVERIFY(!item.isEmpty() && !plainItem.isEmpty());
  const QString itemArt = m_dir.filePath(QStringLiteral("strip-item"));
  const QList<DetailsPane::GalleryEntry> itemEntries{{QStringLiteral("Front"), front, false}};

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = icon;
  s.galleryEntries = {{QStringLiteral("wheel"), wheel, false},
                      {QStringLiteral("photo"), photo, false}};
  const QStringList collectionStrip{icon, wheel, photo};
  pane.setCollectionSummary(s);

  pane.setActiveTab(DetailsPaneTab::Item);
  pushItem(pane, item, itemArt, itemEntries);
  finishImageLoads();
  QCOMPARE(stripPaths(pane), QStringList{front});
  QVERIFY(stripEditButtonShown(pane));

  pane.setActiveTab(DetailsPaneTab::Collection);
  QCOMPARE(stripPaths(pane), collectionStrip);
  pushItem(pane, item, itemArt, itemEntries);
  finishImageLoads();
  QCOMPARE(stripPaths(pane), collectionStrip);
  QVERIFY(gallerySection(pane)->isVisibleTo(&pane));
  QVERIFY(!stripEditButtonShown(pane));
  // The expand-mode overlay mirrors the ITEM's artwork through this call.
  QStringList overlayPaths;
  const auto overlayEntries = pane.currentGalleryEntries();
  for (const auto &entry : overlayEntries) overlayPaths.append(entry.path);
  QCOMPARE(overlayPaths, QStringList{front});

  // No scraped images: no section, not even a heading kept by the item's
  // edit permission. The collection's own artwork alone is no gallery.
  DetailsPane::CollectionSummary bare = gamesSummary();
  bare.artworkPath = icon;
  pane.setCollectionSummary(bare);
  QVERIFY(!gallerySection(pane)->isVisibleTo(&pane));
  pushItem(pane, item, itemArt, itemEntries);
  finishImageLoads();
  QVERIFY(!gallerySection(pane)->isVisibleTo(&pane));

  // Back on the Item tab the item's gallery and edit button return.
  pane.setActiveTab(DetailsPaneTab::Item);
  pushItem(pane, item, itemArt, itemEntries);
  finishImageLoads();
  QCOMPARE(stripPaths(pane), QStringList{front});
  QVERIFY(stripEditButtonShown(pane));
  // An item without art keeps the heading for its edit button.
  pushItem(pane, plainItem, itemArt, {});
  finishImageLoads();
  QCOMPARE(stripPaths(pane), QStringList{});
  QVERIFY(gallerySection(pane)->isVisibleTo(&pane));
  QVERIFY(stripEditButtonShown(pane));

  // The no-item overview still shows the collection's images.
  pane.setCollectionSummary(s);
  pane.clearMetadata();
  QCOMPARE(stripPaths(pane), collectionStrip);
  QVERIFY(!stripEditButtonShown(pane));
}

// Kartend-5b5r1: an item cover still decoding when the Collection tab opens
// must not replace the collection's preview; a clicked collection thumb must,
// even when a summary refresh lands before its image does.
void TestDetailsPaneEmptyStates::collectionTabDropsLateItemCover() {
  const QString icon = stageImage(QStringLiteral("late/icon.png"), Qt::green);
  const QString photo = stageImage(QStringLiteral("late/photo.png"), Qt::blue);
  const QString cover = stageImage(QStringLiteral("late-item/Late.png"), Qt::red);
  const QString item = stageFile(QStringLiteral("Late.kartlink"));
  QVERIFY(!icon.isEmpty() && !photo.isEmpty() && !cover.isEmpty() && !item.isEmpty());
  const QString itemArt = m_dir.filePath(QStringLiteral("late-item"));

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = icon;
  s.galleryEntries = {{QStringLiteral("photo"), photo, false}};
  pane.setCollectionSummary(s);

  // Control: left alone on the Item tab, this cover does arrive.
  pane.setActiveTab(DetailsPaneTab::Item);
  pushItem(pane, item, itemArt, {});
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::red));

  // The result can only be delivered by the event loop, which has not run
  // between the push and the tab switch: the cover is late by construction.
  pushItem(pane, item, itemArt, {});
  pane.setActiveTab(DetailsPaneTab::Collection);
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::green));

  // A selection change while the tab is open pushes another cover.
  pushItem(pane, item, itemArt, {});
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::green));

  const auto thumbs = stripThumbs(pane);
  QCOMPARE(stripPaths(pane), (QStringList{icon, photo}));
  thumbs.last()->click();
  pane.refreshCollectionSummary(s);
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  // Nor may a refresh or an item push flip it back once it is shown.
  pane.refreshCollectionSummary(s);
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  pushItem(pane, item, itemArt, {});
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  QCOMPARE(stripPaths(pane), (QStringList{icon, photo}));
  // Leaving the tab, or viewing another collection, ends the pick.
  pane.setActiveTab(DetailsPaneTab::File);
  pane.setActiveTab(DetailsPaneTab::Collection);
  QCOMPARE(previewColor(pane), QColor(Qt::green));
  stripThumbs(pane).last()->click();
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  pane.setCollectionSummary(s); // the same one again, as a settings save does
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
  DetailsPane::CollectionSummary other = s;
  other.name = QStringLiteral("Films");
  pane.setCollectionSummary(other);
  QCOMPARE(previewColor(pane), QColor(Qt::green));

  // The item's own cover comes back with the Item tab's push.
  pane.setActiveTab(DetailsPaneTab::Item);
  pushItem(pane, item, itemArt, {});
  finishImageLoads();
  QCOMPARE(previewColor(pane), QColor(Qt::red));
}

// Kartend-5b5r1: the item's preview video shares the artwork slot; on the
// Collection tab the slot is the collection's.
void TestDetailsPaneEmptyStates::collectionTabHidesItemVideo() {
  const QString icon = stageImage(QStringLiteral("video/icon.png"), Qt::green);
  const QString item = stageFile(QStringLiteral("Trailer.kartlink"));
  QVERIFY(!icon.isEmpty() && !item.isEmpty());
  const QString trailer = stageFile(QStringLiteral("Trailer.mp4"));
  QVERIFY(!trailer.isEmpty());

  QStringList starts;
  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = icon;
  pane.setCollectionSummary(s);
  auto *video = pane.findChild<VideoPreviewWidget *>();
  QVERIFY(video);
  // The one-byte file exercises lookup, not decoding. Keep the real debounce,
  // source state and tab transitions without starting PulseAudio or GStreamer.
  video->setPlaybackStarterForTesting([&starts](const QString &path) { starts.append(path); });

  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setMetadata(item, QStringLiteral("Trailer"), QString(), m_dir.path());
  QTRY_VERIFY_WITH_TIMEOUT(video->isVisible(), 5000);
  QCOMPARE(starts, QStringList{trailer});
  QCOMPARE(video->currentVideoPath(), trailer);
  // Control: closing an overlay brings the video back on the Item tab.
  pane.pausePreviewVideo();
  QVERIFY(!video->isVisible());
  QCOMPARE(video->currentVideoPath(), trailer);
  pane.resumePreviewVideo();
  QVERIFY(video->isVisible());
  QCOMPARE(video->currentVideoPath(), trailer);
  QCOMPARE(starts, QStringList{trailer});

  pane.setActiveTab(DetailsPaneTab::Collection);
  QVERIFY(!video->isVisible());
  QVERIFY(label(pane, "artworkDisplay")->isVisibleTo(&pane));
  QCOMPARE(previewColor(pane), QColor(Qt::green));
  pane.pausePreviewVideo();
  pane.resumePreviewVideo();
  QVERIFY(!video->isVisible());

  // The manager's re-push schedules the video again; it must not start here.
  pane.setMetadata(item, QStringLiteral("Trailer"), QString(), m_dir.path());
  QTest::qWait(UIConstants::DetailsPane::VIDEO_PREVIEW_DEBOUNCE_MS + 200);
  QVERIFY(!video->isVisible());
  QCOMPARE(starts, QStringList{trailer});
  QVERIFY(!video->hasLoadedSource());
  QVERIFY(label(pane, "artworkDisplay")->isVisibleTo(&pane));
  QCOMPARE(previewColor(pane), QColor(Qt::green));
}

// Kartend-5b5r1: docked at the bottom, the Collection tab shows the same
// entries as the vertical strip, and no item edit button.
void TestDetailsPaneEmptyStates::horizontalDockCollectionTabMatchesStrip() {
  const QString icon = stageImage(QStringLiteral("dock/icon.png"), Qt::green);
  const QString photo = stageImage(QStringLiteral("dock/photo.png"), Qt::blue);
  const QString wheel = stageImage(QStringLiteral("dock/wheel.png"), Qt::blue);
  const QString front = stageImage(QStringLiteral("dock-item/front/Dock.png"), Qt::red);
  const QString item = stageFile(QStringLiteral("Dock.kartlink"));
  QVERIFY(!icon.isEmpty() && !photo.isEmpty() && !wheel.isEmpty() && !front.isEmpty());
  QVERIFY(!item.isEmpty());
  const QString itemArt = m_dir.filePath(QStringLiteral("dock-item"));
  const QList<DetailsPane::GalleryEntry> itemEntries{{QStringLiteral("Front"), front, false}};

  DetailsPane pane;
  pane.setFixedSize(900, 220);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = icon;
  s.galleryEntries = {{QStringLiteral("photo"), photo, false},
                      {QStringLiteral("wheel"), wheel, false}};
  pane.setCollectionSummary(s);
  CollectionConfig bottomDock;
  bottomDock.sidebar.sidebarPosition = DetailsPanePosition::Bottom;
  bottomDock.sidebar.sidebarActiveTab = DetailsPaneTab::Item;
  pane.applyAppearance(bottomDock);

  const auto dockEditShown = [&pane] {
    const auto buttons = pane.findChildren<QPushButton *>();
    return std::any_of(buttons.cbegin(), buttons.cend(), [&pane](const QPushButton *button) {
      return button->text() == QStringLiteral("Edit") && button->isVisibleTo(&pane);
    });
  };
  const auto dockShowsName = [&pane](const QString &name) {
    const auto labels = pane.findChildren<QLabel *>();
    return std::any_of(labels.cbegin(), labels.cend(),
                       [&](const QLabel *l) { return l->isVisibleTo(&pane) && l->text() == name; });
  };

  pushItem(pane, item, itemArt, itemEntries);
  finishImageLoads();
  QCOMPARE(dockThumbLabels(pane), QStringList{QStringLiteral("Front")});
  QVERIFY(dockEditShown());

  const QStringList expected{QStringLiteral("Artwork"), QStringLiteral("photo"),
                             QStringLiteral("wheel")};
  pane.setActiveTab(DetailsPaneTab::Collection);
  finishImageLoads(); // a layout shows newly added buttons on the next turn
  QCOMPARE(dockThumbLabels(pane), expected);
  pushItem(pane, item, itemArt, itemEntries);
  finishImageLoads();
  QCOMPARE(dockThumbLabels(pane), expected);
  QCOMPARE(stripPaths(pane), (QStringList{icon, photo, wheel}));
  QVERIFY(!dockEditShown());
  QVERIFY(dockShowsName(QStringLiteral("Games")));

  // The item's owning collection takes over both the entries and the name.
  DetailsPane::CollectionSummary owner;
  owner.name = QStringLiteral("Famicom");
  owner.galleryEntries = {{QStringLiteral("wheel"), wheel, false}};
  pane.setOwnerCollectionSummary(owner);
  finishImageLoads();
  QCOMPARE(dockThumbLabels(pane), QStringList{QStringLiteral("wheel")});
  QVERIFY(dockShowsName(QStringLiteral("Famicom")));

  // The File tab stays without thumbs, the Item tab gets the item's back.
  pane.setActiveTab(DetailsPaneTab::File);
  QCOMPARE(dockThumbLabels(pane), QStringList{});
  pane.setActiveTab(DetailsPaneTab::Item);
  pushItem(pane, item, itemArt, itemEntries);
  finishImageLoads();
  QCOMPARE(dockThumbLabels(pane), QStringList{QStringLiteral("Front")});
  QVERIFY(dockEditShown());
}

// Kartend-kc9d3, control for the cases below: a cover nothing overtakes does
// arrive, also when the item is selected again right after a deselection.
void TestDetailsPaneEmptyStates::itemCoverArrivesOnItemTab() {
  const QString art = stageImage(QStringLiteral("arrives/collection.png"), Qt::red);
  const QString cover = stageImage(QStringLiteral("arrives-item/Arrives.png"), Qt::blue);
  const QString item = stageFile(QStringLiteral("Arrives.kartlink"));
  QVERIFY(!art.isEmpty() && !cover.isEmpty() && !item.isEmpty());
  const QString itemArt = m_dir.filePath(QStringLiteral("arrives-item"));

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = art;
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::Item);
  QCOMPARE(previewColor(pane), QColor(Qt::red));

  pane.setMetadata(item, QStringLiteral("A Game"), itemArt);
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QVERIFY(label(pane, "artworkDisplay")->isVisibleTo(&pane));
  QCOMPARE(previewColor(pane), QColor(Qt::blue));

  pane.setMetadata(item, QStringLiteral("A Game"), itemArt);
  pane.clearMetadata();
  pane.setMetadata(item, QStringLiteral("A Game"), itemArt);
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
}

// Kartend-kc9d3: a result is delivered by the event loop, which does not run
// between the calls of one turn, so in these cases the image is always late.
void TestDetailsPaneEmptyStates::clearedSelectionDropsLateItemCover() {
  const QString art = stageImage(QStringLiteral("cleared/collection.png"), Qt::red);
  const QString cover = stageImage(QStringLiteral("cleared-item/Cleared.png"), Qt::blue);
  const QString item = stageFile(QStringLiteral("Cleared.kartlink"));
  QVERIFY(!art.isEmpty() && !cover.isEmpty() && !item.isEmpty());

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = art;
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::Item);

  pushItem(pane, item, m_dir.filePath(QStringLiteral("cleared-item")), {});
  pane.clearMetadata();
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Games"));
  QVERIFY(label(pane, "artworkDisplay")->isVisibleTo(&pane));
  QCOMPARE(previewColor(pane), QColor(Qt::red));
  QCOMPARE(stripPaths(pane), QStringList{art});
}

void TestDetailsPaneEmptyStates::clearedSelectionKeepsLateCoverOutOfGallery_data() {
  QTest::addColumn<DetailsPaneTab>("tab");

  QTest::newRow("item-tab") << DetailsPaneTab::Item;
  QTest::newRow("file-tab") << DetailsPaneTab::File;
}

// An artwork folder that is not cached yet makes the late result push the
// gallery again, with the cover in it.
void TestDetailsPaneEmptyStates::clearedSelectionKeepsLateCoverOutOfGallery() {
  QFETCH(DetailsPaneTab, tab);
  const QString itemArt =
      QStringLiteral("cold-%1").arg(QString::fromLatin1(QTest::currentDataTag()));
  const QString cover = stageImage(itemArt + QStringLiteral("/Cold.png"), Qt::blue);
  const QString item = stageFile(QStringLiteral("Cold.kartlink"));
  QVERIFY(!cover.isEmpty() && !item.isEmpty());

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  pane.setCollectionSummary(gamesSummary());
  pane.setActiveTab(tab);

  pushItem(pane, item, m_dir.filePath(itemArt), {});
  pane.clearMetadata();
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QVERIFY(pane.currentGalleryEntries().isEmpty());
  QCOMPARE(stripPaths(pane), QStringList{});
  QVERIFY(!label(pane, "artworkDisplay")->isVisibleTo(&pane));
}

void TestDetailsPaneEmptyStates::subcollectionOverviewDropsLateItemCover() {
  const QString parentArt = stageImage(QStringLiteral("tile/parent.png"), Qt::green);
  const QString childArt = stageImage(QStringLiteral("tile/child.png"), Qt::red);
  const QString cover = stageImage(QStringLiteral("tile-item/Tile.png"), Qt::blue);
  const QString item = stageFile(QStringLiteral("Tile.kartlink"));
  QVERIFY(!parentArt.isEmpty() && !childArt.isEmpty() && !cover.isEmpty() && !item.isEmpty());

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = parentArt;
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::Item);
  DetailsPane::CollectionSummary child;
  child.name = QStringLiteral("Sega");
  child.parentName = QStringLiteral("Games");
  child.artworkPath = childArt;

  // The manager's two calls when the selection moves from an item to a tile.
  pushItem(pane, item, m_dir.filePath(QStringLiteral("tile-item")), {});
  pane.clearMetadata();
  pane.setSelectionCollectionSummary(child);
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("Sega"));
  QVERIFY(label(pane, "artworkDisplay")->isVisibleTo(&pane));
  QCOMPARE(previewColor(pane), QColor(Qt::red));
  QCOMPARE(stripPaths(pane), QStringList{childArt});
}

void TestDetailsPaneEmptyStates::overviewDropsLateImageOfAnotherCollection_data() {
  // The viewed collection is "Games"; the tile names are its subcollections.
  QTest::addColumn<QString>("tileBefore");
  QTest::addColumn<QString>("tileAfter");
  QTest::addColumn<QString>("collectionAfter"); // empty: none is sent
  QTest::addColumn<QString>("shownAfter");

  const QString none;
  const auto games = QStringLiteral("Games");
  const auto sega = QStringLiteral("Sega");
  const auto sony = QStringLiteral("Sony");
  const auto films = QStringLiteral("Films");
  QTest::newRow("tile-selected") << none << sega << none << sega;
  QTest::newRow("tile-named-like-its-parent") << none << games << none << games;
  QTest::newRow("other-tile-selected") << sony << sega << none << sega;
  QTest::newRow("tile-deselected") << sony << none << none << games;
  QTest::newRow("collection-switched") << none << none << films << films;
  // Sending a collection again also ends a tile's overview.
  QTest::newRow("collection-resent-over-tile") << sony << none << games << games;
}

// The same for a gallery image picked in the no-item overview.
void TestDetailsPaneEmptyStates::overviewDropsLateImageOfAnotherCollection() {
  QFETCH(QString, tileBefore);
  QFETCH(QString, tileAfter);
  QFETCH(QString, collectionAfter);
  QFETCH(QString, shownAfter);
  const QString folder =
      QStringLiteral("pick-%1/").arg(QString::fromLatin1(QTest::currentDataTag()));
  const QString art = stageImage(folder + QStringLiteral("art/collection.png"), Qt::red);
  const QString photo = stageImage(folder + QStringLiteral("shared/photo.png"), Qt::blue);
  QVERIFY(!art.isEmpty() && !photo.isEmpty());

  const DetailsPane::GalleryEntry pick{QStringLiteral("photo"), photo, false};
  const auto summary = [&](const QString &name, const QString &parentName) {
    DetailsPane::CollectionSummary s = gamesSummary();
    s.name = name;
    s.parentName = parentName;
    s.artworkPath = art;
    s.galleryEntries = {pick};
    return s;
  };
  const auto games = QStringLiteral("Games");

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  pane.setActiveTab(DetailsPaneTab::Item);
  pane.setCollectionSummary(summary(games, QString()));
  if (!tileBefore.isEmpty()) pane.setSelectionCollectionSummary(summary(tileBefore, games));

  pane.showMainPreviewForEntry(pick);
  if (!collectionAfter.isEmpty()) {
    pane.setCollectionSummary(summary(collectionAfter, QString()));
  } else if (!tileAfter.isEmpty()) {
    pane.setSelectionCollectionSummary(summary(tileAfter, games));
  } else {
    pane.clearSelectionCollectionSummary();
  }
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(label(pane, "itemNameValue")->text(), shownAfter);
  QVERIFY(label(pane, "artworkDisplay")->isVisibleTo(&pane));
  QCOMPARE(previewColor(pane), QColor(Qt::red));
}

// A file like ".name" has no base name to look artwork up by. It starts no
// load of its own, and the previous item's must not land on it.
void TestDetailsPaneEmptyStates::itemWithoutBaseNameDropsLateCover() {
  const QString cover = stageImage(QStringLiteral("nameless-item/Named.png"), Qt::blue);
  const QString item = stageFile(QStringLiteral("Named.kartlink"));
  const QString nameless = stageFile(QStringLiteral(".name"));
  QVERIFY(!cover.isEmpty() && !item.isEmpty() && !nameless.isEmpty());
  const QString itemArt = m_dir.filePath(QStringLiteral("nameless-item"));

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  pane.setCollectionSummary(gamesSummary());
  pane.setActiveTab(DetailsPaneTab::Item);

  pushItem(pane, item, itemArt, {});
  pushItem(pane, nameless, itemArt, {});
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QVERIFY(label(pane, "artworkDisplay")->pixmap().isNull());
  QVERIFY(pane.currentGalleryEntries().isEmpty());
  QCOMPARE(stripPaths(pane), QStringList{});
}

// Guard: a scan or a settings save sends the same collection again. That must
// not drop the image the user has just picked.
void TestDetailsPaneEmptyStates::sameCollectionKeepsLatePickedImage() {
  const QString art = stageImage(QStringLiteral("same/art/collection.png"), Qt::red);
  const QString photo = stageImage(QStringLiteral("same/shared/photo.png"), Qt::blue);
  QVERIFY(!art.isEmpty() && !photo.isEmpty());
  const DetailsPane::GalleryEntry pick{QStringLiteral("photo"), photo, false};

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = art;
  s.galleryEntries = {pick};
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::Item);

  pane.showMainPreviewForEntry(pick);
  s.itemCount = 22;
  pane.refreshCollectionSummary(s);
  QCOMPARE(previewColor(pane), QColor(Qt::red)); // the pick is still decoding
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(previewColor(pane), QColor(Qt::blue));

  pane.showMainPreviewForEntry(pick);
  pane.setCollectionSummary(s);
  QCOMPARE(previewColor(pane), QColor(Qt::red));
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(previewColor(pane), QColor(Qt::blue));

  // The Collection tab never shows a selected tile, so selecting one there does
  // not end a pick either.
  pane.setActiveTab(DetailsPaneTab::Collection);
  QCOMPARE(previewColor(pane), QColor(Qt::red));
  DetailsPane::CollectionSummary child = s;
  child.name = QStringLiteral("Sega");
  child.parentName = QStringLiteral("Games");
  pane.showMainPreviewForEntry(pick);
  pane.setSelectionCollectionSummary(child);
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
}

// Guard: while an item is displayed no summary is on the Item tab, so pushing
// one must not cost the item its cover.
void TestDetailsPaneEmptyStates::displayedItemKeepsLateCoverAcrossSummaryPushes() {
  const QString art = stageImage(QStringLiteral("pushes/collection.png"), Qt::red);
  const QString cover = stageImage(QStringLiteral("pushes-item/Pushes.png"), Qt::blue);
  const QString item = stageFile(QStringLiteral("Pushes.kartlink"));
  QVERIFY(!art.isEmpty() && !cover.isEmpty() && !item.isEmpty());

  DetailsPane pane;
  pane.resize(340, 900);
  pane.show();
  DetailsPane::CollectionSummary s = gamesSummary();
  s.artworkPath = art;
  pane.setCollectionSummary(s);
  pane.setActiveTab(DetailsPaneTab::Item);

  pushItem(pane, item, m_dir.filePath(QStringLiteral("pushes-item")), {});
  s.name = QStringLiteral("Films");
  pane.setCollectionSummary(s);
  pane.refreshCollectionSummary(s);
  DetailsPane::CollectionSummary child = s;
  child.name = QStringLiteral("Shorts");
  pane.setSelectionCollectionSummary(child);
  pane.clearSelectionCollectionSummary();
  QTRY_VERIFY_WITH_TIMEOUT(imageLoadsDelivered(pane), LOAD_TIMEOUT_MS);
  QCOMPARE(label(pane, "itemNameValue")->text(), QStringLiteral("A Game"));
  QCOMPARE(previewColor(pane), QColor(Qt::blue));
}

QTEST_MAIN(TestDetailsPaneEmptyStates)
#include "test_detailspaneemptystates.moc"
