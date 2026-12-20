// Unit coverage for AlphabeticNavigationHandler — the PageUp/PageDown
// letter-jump. The local scroll and filter roles supply the visible items
// and the shared StubSelectionManager supplies the current selection.

#include <QHash>
#include <QList>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTest>

#include "../../integration/mocks/fakescrollmanager.h"
#include "../../integration/mocks/stubselectionmanager.h"
#include "alphabeticnavigationhandler.h"
#include "applicationcontext.h"

namespace {

/// Like the scroll store, the path accessors take visual rows, while
/// subcollectionIndexFromActual takes a position in the unfiltered order.
class FakeScrollData : public KartendTest::FakeScrollManager {
public:
  QStringList subNames; // Full collection list
  QStringList folderPaths;
  QStringList filePaths;
  QHash<QString, QString> fileNames;

  // Each mapping defaults to identity for the simple unfiltered cases.
  QList<int> subcollectionIndices; // Subcollection slots -> full collection indices
  QList<int> unifiedOrder;         // Actual positions -> slots in [subs][folders][files]
  QList<int> filteredIndices;      // Visual rows -> actual positions

  [[nodiscard]] int getFilteredIndex(int visualIndex) const override {
    return filteredIndices.isEmpty() ? visualIndex : filteredIndices.value(visualIndex, -1);
  }
  [[nodiscard]] int getTotalItems() const override {
    if (!filteredIndices.isEmpty()) {
      return static_cast<int>(filteredIndices.size());
    }
    return getSubcollectionCount() + getVirtualFolderCount() + static_cast<int>(filePaths.size());
  }
  [[nodiscard]] const QStringList &getFilePaths() const override { return filePaths; }
  [[nodiscard]] const QHash<QString, QString> &getFileNames() const override { return fileNames; }
  [[nodiscard]] QString filePathForVisualIndex(int visualIndex) const override {
    const int slot = sourceSlot(getFilteredIndex(visualIndex));
    return filePaths.value(slot - getSubcollectionCount() - getVirtualFolderCount());
  }
  [[nodiscard]] int getSubcollectionCount() const override {
    return static_cast<int>(subcollectionIndices.isEmpty() ? subNames.size()
                                                           : subcollectionIndices.size());
  }
  [[nodiscard]] QString getSubcollectionName(int subcollectionIndex) const override {
    return subNames.value(subcollectionIndex);
  }
  [[nodiscard]] int getVirtualFolderCount() const override {
    return static_cast<int>(folderPaths.size());
  }
  [[nodiscard]] QString virtualFolderPathForVisualIndex(int visualIndex) const override {
    return folderPaths.value(sourceSlot(getFilteredIndex(visualIndex)) - getSubcollectionCount());
  }
  [[nodiscard]] int subcollectionIndexFromActual(int actualIndex) const override {
    const int slot = sourceSlot(actualIndex);
    if (slot < 0 || slot >= getSubcollectionCount()) {
      return -1;
    }
    return subcollectionIndices.isEmpty() ? slot : subcollectionIndices.at(slot);
  }

private:
  [[nodiscard]] int sourceSlot(int actualIndex) const {
    return unifiedOrder.isEmpty() ? actualIndex : unifiedOrder.value(actualIndex, -1);
  }
};

/// Handler + fake ctx roles wired for one test slot. `files` become media
/// paths "/media/<name>.mp4" so the display name falls back to the base name.
struct Harness {
  FakeScrollData data;
  KartendTest::StubSelectionManager selection;
  ApplicationContext ctx;
  AlphabeticNavigationHandler handler;

  explicit Harness(const QStringList &files = {}) {
    for (const QString &name : files) {
      data.filePaths << QStringLiteral("/media/%1.mp4").arg(name);
    }
    ctx.managers.seedScrollRoles(&data);
    ctx.managers.selectionManager = &selection;
    handler.setContext(&ctx);
  }
};

void verifyAlphaAnchorBeta(Harness &h) {
  QCOMPARE(h.handler.getFirstCharForIndex(0), QChar('A'));
  QCOMPARE(h.handler.getFirstCharForIndex(1), QChar('A'));
  QCOMPARE(h.handler.getFirstCharForIndex(2), QChar('B'));
  QVERIFY(h.handler.getFirstCharForIndex(3).isNull());

  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);
  h.selection.index = 0;
  QCOMPARE(h.handler.navigateToNextLetter(true), 2);
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.takeFirst().at(0).toInt(), 2);

  h.selection.index = 2;
  QCOMPARE(h.handler.navigateToNextLetter(false), 0);
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.takeFirst().at(0).toInt(), 0);
}

} // namespace

class TestAlphabeticNavigationHandler : public QObject {
  Q_OBJECT
private slots:
  void forwardJumpsToNextDifferentLetter();
  void forwardWrapsPastEndToBeginning();
  void forwardWrapSkipsSameInitialAtStart();
  void backwardJumpsToStartOfPreviousGroup();
  void backwardWrapsToLastGroupStart();
  void backwardFromMidGroupSkipsOwnGroupStart();
  void allSameLetterNavigatesNowhere();
  void noSelectionStartsAtEdge();
  void emptyViewReturnsMinusOne();
  void groupingIsCaseInsensitive();
  void numbersFormTheirOwnGroups();
  void subcollectionNamesLeadTheBandOrder();
  void nonconsecutiveCollectionIndices();
  void filteredSubcollectionRows();
  void unifiedFileSubcollectionAndFolder();
  void filteredUnifiedOrder();
  void unmappedRowHasNoInitialOrJump();
  void emptyCollectionNameDoesNotBorrowAnotherTitle();
  void missingFilePathIsSkippedInUnifiedOrder();
  void virtualFolderUsesFolderBaseName();
  void displayNameHashWinsOverFileBaseName();
  void firstCharUppercasesAndBoundsChecks();
};

void TestAlphabeticNavigationHandler::forwardJumpsToNextDifferentLetter() {
  Harness h({QStringLiteral("Alpha"), QStringLiteral("Anchor"), QStringLiteral("Beacon"),
             QStringLiteral("Breeze"), QStringLiteral("Canyon")});
  h.selection.index = 0;
  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);

  QCOMPARE(h.handler.navigateToNextLetter(/*forward=*/true), 2); // first "B"
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.takeFirst().at(0).toInt(), 2);
}

void TestAlphabeticNavigationHandler::forwardWrapsPastEndToBeginning() {
  Harness h({QStringLiteral("Beacon"), QStringLiteral("Breeze"), QStringLiteral("Canyon"),
             QStringLiteral("Cliff")});
  h.selection.index = 3;                             // inside the trailing "C" group
  QCOMPARE(h.handler.navigateToNextLetter(true), 0); // wraps to the "B" group
}

void TestAlphabeticNavigationHandler::forwardWrapSkipsSameInitialAtStart() {
  // Kartend-z8n8q: the forward wrap scan must skip leading items that share
  // the current initial, not stop on the first item after wrapping.
  Harness h({QStringLiteral("Alpha"), QStringLiteral("Beacon"), QStringLiteral("Anchor")});
  h.selection.index = 2; // "Anchor", last item, so the scan wraps immediately
  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);

  // Wraps past "Alpha" (0, same 'A' initial) and lands on "Beacon" (1).
  QCOMPARE(h.handler.navigateToNextLetter(true), 1);
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.takeFirst().at(0).toInt(), 1);
}

void TestAlphabeticNavigationHandler::backwardJumpsToStartOfPreviousGroup() {
  Harness h({QStringLiteral("Alpha"), QStringLiteral("Anchor"), QStringLiteral("Beacon"),
             QStringLiteral("Breeze"), QStringLiteral("Canyon")});
  h.selection.index = 4; // "Canyon"
  // Backward lands on the FIRST item of the previous group ("Beacon" at 2),
  // not the last, so repeated PageUp walks group starts.
  QCOMPARE(h.handler.navigateToNextLetter(/*forward=*/false), 2);
}

void TestAlphabeticNavigationHandler::backwardWrapsToLastGroupStart() {
  Harness h({QStringLiteral("Alpha"), QStringLiteral("Anchor"), QStringLiteral("Beacon"),
             QStringLiteral("Breeze")});
  h.selection.index = 0;
  // Nothing before index 0 → wrap: the previous group is the trailing "B"
  // run and the jump lands on its first member (index 2).
  QCOMPARE(h.handler.navigateToNextLetter(false), 2);
}

void TestAlphabeticNavigationHandler::backwardFromMidGroupSkipsOwnGroupStart() {
  // Kartend-4ep0k: PageUp from a non-first member of a group must skip its own
  // group's start and land on the first item of the previous group.
  Harness h({QStringLiteral("Alpha"), QStringLiteral("Anchor"), QStringLiteral("Beacon"),
             QStringLiteral("Breeze"), QStringLiteral("Canyon")});
  h.selection.index = 3; // "Breeze", second member of the "B" group
  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);

  // Lands on "Alpha" (0), not on "Beacon" (2), the current group's own start.
  QCOMPARE(h.handler.navigateToNextLetter(/*forward=*/false), 0);
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.takeFirst().at(0).toInt(), 0);
}

void TestAlphabeticNavigationHandler::allSameLetterNavigatesNowhere() {
  Harness h({QStringLiteral("Alpha"), QStringLiteral("Anchor"), QStringLiteral("Amber")});
  h.selection.index = 1;
  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);

  QCOMPARE(h.handler.navigateToNextLetter(true), -1);
  QCOMPARE(h.handler.navigateToNextLetter(false), -1);
  QCOMPARE(spy.count(), 0);
}

void TestAlphabeticNavigationHandler::noSelectionStartsAtEdge() {
  Harness h({QStringLiteral("Alpha"), QStringLiteral("Beacon"), QStringLiteral("Canyon")});
  h.selection.index = -1;
  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);

  // With no valid selection the jump anchors at the matching edge instead of
  // scanning: forward → first item, backward → last item.
  QCOMPARE(h.handler.navigateToNextLetter(true), 0);
  QCOMPARE(h.handler.navigateToNextLetter(false), 2);
  QCOMPARE(spy.count(), 2);
}

void TestAlphabeticNavigationHandler::emptyViewReturnsMinusOne() {
  Harness h;
  h.selection.index = 0;
  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);
  QCOMPARE(h.handler.navigateToNextLetter(true), -1);
  QCOMPARE(spy.count(), 0);
}

void TestAlphabeticNavigationHandler::groupingIsCaseInsensitive() {
  Harness h({QStringLiteral("apple"), QStringLiteral("Apricot"), QStringLiteral("banana"),
             QStringLiteral("Berry")});
  h.selection.index = 0;
  // "apple" and "Apricot" fold to the same 'A' group; the jump crosses to
  // lowercase "banana", not to "Apricot".
  QCOMPARE(h.handler.navigateToNextLetter(true), 2);
}

void TestAlphabeticNavigationHandler::numbersFormTheirOwnGroups() {
  Harness h({QStringLiteral("1942"), QStringLiteral("1943"), QStringLiteral("2020"),
             QStringLiteral("Alpha")});
  h.selection.index = 0;
  // The scan keys on "first character differs", so digit prefixes group and
  // jump exactly like letters.
  QCOMPARE(h.handler.navigateToNextLetter(true), 2);
  h.selection.index = 2;
  QCOMPARE(h.handler.navigateToNextLetter(true), 3);
}

void TestAlphabeticNavigationHandler::subcollectionNamesLeadTheBandOrder() {
  Harness h({QStringLiteral("Beacon")});
  h.data.subNames << QStringLiteral("Archive"); // visual index 0
  h.selection.index = 0;
  // Visual index 0 is the subcollection "Archive" ('A'); the file band
  // follows, so the jump lands on "Beacon" at visual index 1.
  QCOMPARE(h.handler.navigateToNextLetter(true), 1);
}

void TestAlphabeticNavigationHandler::nonconsecutiveCollectionIndices() {
  Harness h;
  h.ctx.managers.scrollSearch = nullptr; // Unfiltered view with just the data role
  h.data.subNames = {QStringLiteral("Zebra"),  QStringLiteral("Echo"), QStringLiteral("Delta"),
                     QStringLiteral("Anchor"), QStringLiteral("Kite"), QStringLiteral("Alpha"),
                     QStringLiteral("Lime"),   QStringLiteral("Beta")};
  h.data.subcollectionIndices = {5, 3, 7};
  verifyAlphaAnchorBeta(h);
}

void TestAlphabeticNavigationHandler::filteredSubcollectionRows() {
  Harness h;
  h.data.subNames = {QStringLiteral("001"), QStringLiteral("Alpha"), QStringLiteral("Anchor"),
                     QStringLiteral("Bend"), QStringLiteral("Beta")};
  h.data.filteredIndices = {1, 2, 4};
  verifyAlphaAnchorBeta(h);
}

void TestAlphabeticNavigationHandler::unifiedFileSubcollectionAndFolder() {
  Harness h({QStringLiteral("Alpha")});
  h.data.subNames << QStringLiteral("Anchor");
  h.data.folderPaths << QStringLiteral("/library/Beta");
  h.data.unifiedOrder = {2, 0, 1}; // File, subcollection, folder
  verifyAlphaAnchorBeta(h);
}

void TestAlphabeticNavigationHandler::filteredUnifiedOrder() {
  Harness h({QStringLiteral("zzz_dump"), QStringLiteral("Bend")});
  h.data.fileNames[h.data.filePaths.at(0)] = QStringLiteral("Anchor");
  h.data.folderPaths << QStringLiteral("/library/Alpha");
  // Beta is visual row 2, actual row 4, and collection 3.
  h.data.subNames = {QStringLiteral("Zero"), QStringLiteral("Echo"),       QStringLiteral("Lime"),
                     QStringLiteral("Beta"), QStringLiteral("Other Beta"), QStringLiteral("001")};
  h.data.subcollectionIndices = {5, 3};
  h.data.unifiedOrder = {0, 2, 3, 4, 1}; // 001, Alpha, Anchor, Bend, Beta
  h.data.filteredIndices = {1, 2, 4};    // Folder, file, subcollection
  verifyAlphaAnchorBeta(h);
}

void TestAlphabeticNavigationHandler::unmappedRowHasNoInitialOrJump() {
  Harness h;
  h.data.subNames = {QStringLiteral("Alpha"), QStringLiteral("Beta")};
  h.data.filteredIndices = {-1, 1};
  h.selection.index = 0;
  QSignalSpy spy(&h.handler, &AlphabeticNavigationHandler::requestSelection);

  QVERIFY(h.handler.getFirstCharForIndex(0).isNull());
  QCOMPARE(h.handler.navigateToNextLetter(true), -1);
  QCOMPARE(spy.count(), 0);
}

void TestAlphabeticNavigationHandler::emptyCollectionNameDoesNotBorrowAnotherTitle() {
  Harness h;
  h.data.subNames = {QStringLiteral("Other"), QString()};
  h.data.subcollectionIndices = {1};
  QVERIFY(h.handler.getFirstCharForIndex(0).isNull());
}

void TestAlphabeticNavigationHandler::missingFilePathIsSkippedInUnifiedOrder() {
  Harness h;
  h.data.filePaths = {QString(), QStringLiteral("/media/Beta.mp4")};
  h.data.fileNames[h.data.filePaths.at(1)] = QString();
  h.data.folderPaths << QStringLiteral("/library/Alpha");
  h.data.subNames << QStringLiteral("Anchor\nEdition");
  h.data.unifiedOrder = {1, 0, 2, 3}; // Folder, subcollection, missing path, file
  h.selection.index = 0;

  QCOMPARE(h.handler.getFirstCharForIndex(1), QChar('A'));
  QVERIFY(h.handler.getFirstCharForIndex(2).isNull());
  QCOMPARE(h.handler.getFirstCharForIndex(3), QChar('B'));
  QCOMPARE(h.handler.navigateToNextLetter(true), 3);
}

void TestAlphabeticNavigationHandler::virtualFolderUsesFolderBaseName() {
  Harness h({QStringLiteral("Alpha")});
  h.data.folderPaths << QStringLiteral("/library/Drama"); // visual index 0
  h.selection.index = 0;
  // The folder's display name is its base name ("Drama", 'D'), so from the
  // folder tile the next group is the 'A' file after it.
  QCOMPARE(h.handler.getFirstCharForIndex(0), QChar('D'));
  QCOMPARE(h.handler.navigateToNextLetter(true), 1);
}

void TestAlphabeticNavigationHandler::displayNameHashWinsOverFileBaseName() {
  Harness h({QStringLiteral("zzz_dump"), QStringLiteral("Beacon")});
  // The scraped-title hash maps the first file to "Aurora" — grouping must
  // use the display name ('A'), not the on-disk base name ('Z').
  h.data.fileNames.insert(QStringLiteral("/media/zzz_dump.mp4"), QStringLiteral("Aurora"));
  QCOMPARE(h.handler.getFirstCharForIndex(0), QChar('A'));
  h.selection.index = 0;
  QCOMPARE(h.handler.navigateToNextLetter(true), 1); // "Beacon"
}

void TestAlphabeticNavigationHandler::firstCharUppercasesAndBoundsChecks() {
  Harness h({QStringLiteral("apple")});
  QCOMPARE(h.handler.getFirstCharForIndex(0), QChar('A'));
  QVERIFY(h.handler.getFirstCharForIndex(-1).isNull());
  QVERIFY(h.handler.getFirstCharForIndex(1).isNull());
}

QTEST_GUILESS_MAIN(TestAlphabeticNavigationHandler)
#include "test_alphabeticnavigationhandler.moc"
