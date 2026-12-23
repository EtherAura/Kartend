// Tests for ArtworkCandidates::rank — pure string ranking, no filesystem.
#include <QList>
#include <QObject>
#include <QStringList>
#include <QTest>

#include "artworkcandidates.h"
#include "artworkutils.h"

namespace {

QStringList pathsOf(const QList<ArtworkCandidates::Candidate> &candidates) {
  QStringList out;
  for (const auto &candidate : candidates) {
    out.append(candidate.path);
  }
  return out;
}

QList<int> scoresOf(const QList<ArtworkCandidates::Candidate> &candidates) {
  QList<int> out;
  for (const auto &candidate : candidates) {
    out.append(candidate.score);
  }
  return out;
}

} // namespace

class TestArtworkCandidates : public QObject {
  Q_OBJECT
private slots:
  void emptyInputs_returnEmpty();
  void nonImageFiles_filteredOut();
  void rankedByFuzzyScoreDescending();
  void differingScores_bestFirst();
  void tiedScores_keepInputOrder();
  void manyTiedScores_keepInputOrder();
  void maxResultsHonored();
  void looksLikeImage_caseInsensitive();
  void baseMatchKey_followsPlatformCaseSensitivity();
};

void TestArtworkCandidates::emptyInputs_returnEmpty() {
  QVERIFY(ArtworkCandidates::rank("", {"/art/a.png"}, 5).isEmpty());
  QVERIFY(ArtworkCandidates::rank("alpha", {}, 5).isEmpty());
  QVERIFY(ArtworkCandidates::rank("alpha", {"/art/a.png"}, 0).isEmpty());
}

void TestArtworkCandidates::nonImageFiles_filteredOut() {
  // Only image-extension files should reach the ranker — random .txt /
  // .pdf / .mp4 entries from the same directory are dropped.
  QStringList files{"/art/cover.png", "/art/notes.txt", "/art/sample.pdf"};
  const auto out = ArtworkCandidates::rank("cover", files, 10);
  QCOMPARE(out.size(), 1);
  QCOMPARE(out.first().path, QStringLiteral("/art/cover.png"));
}

void TestArtworkCandidates::rankedByFuzzyScoreDescending() {
  QStringList files{"/art/concert-hall.png", "/art/concert.png", "/art/something-else.png"};
  // "concert" matches both concert* files and they tie: the score stops at
  // the last matched query character, so the "-hall" tail costs nothing and
  // the exact name is not preferred. The tie keeps the input order.
  // Differing scores are covered by differingScores_bestFirst.
  const auto out = ArtworkCandidates::rank("concert", files, 10);
  QCOMPARE(out.size(), 2);
  QCOMPARE(scoresOf(out), (QList<int>{72, 72}));
  QCOMPARE(pathsOf(out), (QStringList{"/art/concert-hall.png", "/art/concert.png"}));
}

void TestArtworkCandidates::differingScores_bestFirst() {
  // Worst match first, so neither an ascending sort nor the unsorted input
  // gives the expected order.
  const QStringList files{"/art/cxover.png", "/art/xcover.png", "/art/cover.png"};
  const auto out = ArtworkCandidates::rank("cover", files, 10);
  QCOMPARE(pathsOf(out), (QStringList{"/art/cover.png", "/art/xcover.png", "/art/cxover.png"}));
  QCOMPARE(scoresOf(out), (QList<int>{50, 45, 40}));

  // The cut keeps the best scores, not the first inputs.
  const auto top = ArtworkCandidates::rank("cover", files, 2);
  QCOMPARE(pathsOf(top), (QStringList{"/art/cover.png", "/art/xcover.png"}));
  QCOMPARE(scoresOf(top), (QList<int>{50, 45}));
}

void TestArtworkCandidates::tiedScores_keepInputOrder() {
  const QStringList files{"/art/b/cover.png", "/art/a/cover.jpg"};
  const auto out = ArtworkCandidates::rank("cover", files, 10);
  QCOMPARE(scoresOf(out), (QList<int>{50, 50}));
  QCOMPARE(pathsOf(out), files);

  const QStringList reversed{"/art/a/cover.jpg", "/art/b/cover.png"};
  QCOMPARE(pathsOf(ArtworkCandidates::rank("cover", reversed, 10)), reversed);
}

void TestArtworkCandidates::manyTiedScores_keepInputOrder() {
  // std::sort implementations fall back to an insertion sort on short ranges,
  // which keeps ties in order by accident. Only a longer list tells it apart
  // from std::stable_sort.
  constexpr int count = 64;
  QStringList files;
  QStringList reversed;
  for (int i = 0; i < count; ++i) {
    const QString path = QStringLiteral("/art/%1/cover.png").arg(i, 2, 10, QLatin1Char('0'));
    files.append(path);
    reversed.prepend(path);
  }
  QCOMPARE(pathsOf(ArtworkCandidates::rank("cover", files, count)), files);
  QCOMPARE(pathsOf(ArtworkCandidates::rank("cover", reversed, count)), reversed);
}

void TestArtworkCandidates::maxResultsHonored() {
  // All four tie on "a", so the cut keeps the first two inputs.
  QStringList files{"/art/a.png", "/art/aa.png", "/art/aaa.png", "/art/aaaa.png"};
  const auto out = ArtworkCandidates::rank("a", files, 2);
  QCOMPARE(out.size(), 2);
  QCOMPARE(pathsOf(out), (QStringList{"/art/a.png", "/art/aa.png"}));
}

void TestArtworkCandidates::looksLikeImage_caseInsensitive() {
  QVERIFY(ArtworkCandidates::looksLikeImage("/art/cover.PNG"));
  QVERIFY(ArtworkCandidates::looksLikeImage("/art/cover.Jpeg"));
  QVERIFY(!ArtworkCandidates::looksLikeImage("/art/cover.txt"));
  QVERIFY(!ArtworkCandidates::looksLikeImage("/art/cover"));
}

void TestArtworkCandidates::baseMatchKey_followsPlatformCaseSensitivity() {
  // Artwork basename matching folds case per the platform's default filesystem
  // (Kartend-58ddn): case-insensitive on Windows / macOS, exact on Linux so
  // genuinely distinct files (Title vs title) don't collide on one cover.
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
  QCOMPARE(ArtworkUtils::baseMatchKey(QStringLiteral("Title")), QStringLiteral("title"));
  QCOMPARE(ArtworkUtils::baseMatchKey(QStringLiteral("Title")),
           ArtworkUtils::baseMatchKey(QStringLiteral("title")));
#else
  QCOMPARE(ArtworkUtils::baseMatchKey(QStringLiteral("Title")), QStringLiteral("Title"));
  QVERIFY(ArtworkUtils::baseMatchKey(QStringLiteral("Title")) !=
          ArtworkUtils::baseMatchKey(QStringLiteral("title")));
#endif
}

QTEST_MAIN(TestArtworkCandidates)
#include "test_artworkcandidates.moc"
