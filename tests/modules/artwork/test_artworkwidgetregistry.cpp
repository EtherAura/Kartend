// Tests for ArtworkWidgetRegistry::enqueuePending — the same-(widget,path)
// coalesce + kMaxPending FIFO cap that bounds the pending-artwork queue during
// scroll storms. The suppressed-requeue path in ArtworkManager::applyResultsToUi
// funnels through enqueuePending so it inherits both. The enqueuePending tests
// use a null QPointer and path strings, so those tests need no real ItemWidget.
// The destruction test uses real widgets to exercise QObject teardown.
#include "artworkmanager.h" // ArtworkInfo
#include "artworkwidgetregistry.h"
#include "itemwidget.h"

#include <optional>
#include <QObject>
#include <QString>
#include <QTest>

class TestArtworkWidgetRegistry : public QObject {
  Q_OBJECT
private slots:
  void enqueuePending_coalescesDuplicateWidgetPath();
  void enqueuePending_distinctPathsAreKept();
  void enqueuePending_capsAtKMaxPendingWithFifoEviction();
  void destroyedWidget_clearsOnlyItsEntries();
};

void TestArtworkWidgetRegistry::enqueuePending_coalescesDuplicateWidgetPath() {
  ArtworkWidgetRegistry registry;
  ArtworkInfo info;
  info.mediaItem = nullptr;
  info.artworkPath = QStringLiteral("/art/a.png");

  registry.enqueuePending(info);
  registry.enqueuePending(info); // identical (widget,path) — coalesced away
  QCOMPARE(registry.pendingCount(), 1);
}

void TestArtworkWidgetRegistry::enqueuePending_distinctPathsAreKept() {
  ArtworkWidgetRegistry registry;
  ArtworkInfo a;
  a.mediaItem = nullptr;
  a.artworkPath = QStringLiteral("/art/a.png");
  ArtworkInfo b = a;
  b.artworkPath = QStringLiteral("/art/b.png");

  registry.enqueuePending(a);
  registry.enqueuePending(b);
  QCOMPARE(registry.pendingCount(), 2);
}

void TestArtworkWidgetRegistry::enqueuePending_capsAtKMaxPendingWithFifoEviction() {
  ArtworkWidgetRegistry registry;
  // Distinct paths (so nothing coalesces) well past the cap; pendingCount must
  // clamp to kMaxPending via FIFO eviction of the oldest entries.
  const int n = ArtworkWidgetRegistry::kMaxPending + 50;
  for (int i = 0; i < n; ++i) {
    ArtworkInfo info;
    info.mediaItem = nullptr;
    info.artworkPath = QStringLiteral("/art/%1.png").arg(i);
    registry.enqueuePending(info);
  }
  QCOMPARE(registry.pendingCount(), ArtworkWidgetRegistry::kMaxPending);
}

void TestArtworkWidgetRegistry::destroyedWidget_clearsOnlyItsEntries() {
  ArtworkWidgetRegistry registry;
  std::optional<ItemWidget> tile;
  auto *original = &tile.emplace();
  ItemWidget survivor;
  const auto originalPath = QStringLiteral("/art/a.png");
  const auto survivorPath = QStringLiteral("/art/b.png");

  registry.track(original);
  registry.track(&survivor);
  registry.markLoaded(original, originalPath);
  registry.markLoaded(&survivor, survivorPath);

  ArtworkInfo originalRequest;
  originalRequest.mediaItem = original;
  originalRequest.artworkPath = originalPath;
  registry.enqueuePending(originalRequest);
  ArtworkInfo survivorRequest;
  survivorRequest.mediaItem = &survivor;
  survivorRequest.artworkPath = survivorPath;
  registry.enqueuePending(survivorRequest);
  QCOMPARE(registry.pendingCount(), 2);
  QVERIFY(registry.isLoaded(original));
  QCOMPARE(registry.pathFor(original), originalPath);

  tile.reset();
  QCOMPARE(registry.pendingCount(), 1);
  QVERIFY(registry.isPendingFor(&survivor, survivorPath));
  QVERIFY(registry.isLoaded(&survivor));
  QCOMPARE(registry.pathFor(&survivor), survivorPath);

  auto *replacement = &tile.emplace();
  QCOMPARE(replacement, original);
  registry.track(replacement);
  QVERIFY(!registry.isLoaded(replacement));
  QVERIFY(!registry.hasArtworkFor(replacement));
  QVERIFY(registry.pathFor(replacement).isEmpty());
  QVERIFY(!registry.isPendingFor(replacement, originalPath));

  // A pending guard may already be null by the time destruction cleanup runs.
  ArtworkInfo expiredRequest;
  expiredRequest.artworkPath = originalPath;
  registry.enqueuePending(expiredRequest);
  QCOMPARE(registry.pendingCount(), 2);
  tile.reset();
  QCOMPARE(registry.pendingCount(), 1);
  QVERIFY(registry.isPendingFor(&survivor, survivorPath));
}

QTEST_MAIN(TestArtworkWidgetRegistry)
#include "test_artworkwidgetregistry.moc"
