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
#include <QCoreApplication>
#include <QEvent>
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
  void destroyedWidget_whileRegistryAlive_isNoLongerReported();
  void deferredDeleteWidget_whileRegistryAlive_isNoLongerReported();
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

void TestArtworkWidgetRegistry::destroyedWidget_whileRegistryAlive_isNoLongerReported() {
  // The registry outlives the widget: its destroyed handler runs after
  // ~ItemWidget, while the object is only a QWidget. Under ASan/UBSan the
  // cleanup must not downcast or call into it.
  ArtworkWidgetRegistry registry;
  std::optional<ItemWidget> tile;
  auto *widget = &tile.emplace();
  const auto path = QStringLiteral("/art/c.png");

  registry.track(widget);
  registry.markLoaded(widget, path);
  ArtworkInfo request;
  request.mediaItem = widget;
  request.artworkPath = path;
  registry.enqueuePending(request);
  QVERIFY(registry.isLoaded(widget));
  QVERIFY(registry.hasArtworkFor(widget));
  QVERIFY(registry.isPendingFor(widget, path));
  QCOMPARE(registry.loadedEntries().size(), 1);
  QCOMPARE(registry.loadedEntries().first().first, widget);
  QCOMPARE(registry.loadedEntries().first().second, path);

  tile.reset();
  QCOMPARE(registry.pendingCount(), 0);
  QVERIFY(registry.loadedEntries().isEmpty());
  QVERIFY(registry.takePending().isEmpty());

  // Same storage, so the same address: nothing may be reported for it.
  auto *replacement = &tile.emplace();
  QCOMPARE(replacement, widget);
  QVERIFY(!registry.isLoaded(replacement));
  QVERIFY(!registry.hasArtworkFor(replacement));
  QVERIFY(registry.pathFor(replacement).isEmpty());
  QVERIFY(!registry.isPendingFor(replacement, path));
  QVERIFY(registry.loadedEntries().isEmpty());
}

void TestArtworkWidgetRegistry::deferredDeleteWidget_whileRegistryAlive_isNoLongerReported() {
  ArtworkWidgetRegistry registry;
  ItemWidget survivor;
  auto *doomed = new ItemWidget();
  const auto path = QStringLiteral("/art/d.png");
  const auto survivorPath = QStringLiteral("/art/e.png");

  registry.track(doomed);
  registry.track(&survivor);
  registry.markLoaded(doomed, path);
  registry.markLoaded(&survivor, survivorPath);
  ArtworkInfo request;
  request.mediaItem = doomed;
  request.artworkPath = path;
  registry.enqueuePending(request);
  QCOMPARE(registry.loadedEntries().size(), 2);

  doomed->deleteLater();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

  QCOMPARE(registry.pendingCount(), 0);
  const auto entries = registry.loadedEntries();
  QCOMPARE(entries.size(), 1);
  QCOMPARE(entries.first().first, &survivor);
  QCOMPARE(entries.first().second, survivorPath);
  QVERIFY(registry.isLoaded(&survivor));
  QVERIFY(registry.hasArtworkFor(&survivor));
}

QTEST_MAIN(TestArtworkWidgetRegistry)
#include "test_artworkwidgetregistry.moc"
