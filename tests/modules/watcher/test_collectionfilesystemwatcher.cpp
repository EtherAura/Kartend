#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFutureWatcher>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QtTest/QtTest>

#include "collectionfilesystemwatcher.h"

namespace {

void touch(const QString &path) {
  QFile f(path);
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write("x");
  f.close();
}

QString makeDir(const QString &parent, const QString &name) {
  const QString p = parent + QDir::separator() + name;
  QDir().mkpath(p);
  return p;
}

class TestCollectionFilesystemWatcher : public QObject {
  Q_OBJECT
private slots:
  void enumerate_emptyInput_returnsEmpty();
  void enumerate_nonExistent_returnsEmpty();
  void enumerate_singleDir_returnsItself();
  void enumerate_nestedTree_visitsAllSubdirs();
  void enumerate_sortedAscending();
  void configure_disabledCollection_isNotWatched();
  void configure_enabledCollection_watchesEveryDir();
  void configure_reconfigure_removesStaleWatches();
  void configure_supersededConfigure_onlyNewestDirsWatched();
  void sharedRoot_data();
  void sharedRoot();
  void nestedRoots_data();
  void nestedRoots();
  void nestedRoots_failedRegistrationIsRetried();
  void directoryChanged_burstCoalescesIntoSingleRescan();
  void directoryChanged_newNestedSubdirsBecomeWatched();
  void replacedSubfolder();
  void sharedSubfolderReplacement_data();
  void sharedSubfolderReplacement();
};

void TestCollectionFilesystemWatcher::enumerate_emptyInput_returnsEmpty() {
  QCOMPARE(CollectionFilesystemWatcher::enumerateWatchableSubdirs(""), QStringList{});
  QCOMPARE(CollectionFilesystemWatcher::enumerateWatchableSubdirs("   "), QStringList{});
}

void TestCollectionFilesystemWatcher::enumerate_nonExistent_returnsEmpty() {
  const QString bogus = QDir::tempPath() + "/__kartend_nonexistent__/zzz";
  QCOMPARE(CollectionFilesystemWatcher::enumerateWatchableSubdirs(bogus), QStringList{});
}

void TestCollectionFilesystemWatcher::enumerate_singleDir_returnsItself() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  const QStringList dirs = CollectionFilesystemWatcher::enumerateWatchableSubdirs(td.path());
  QCOMPARE(dirs.size(), 1);
  QCOMPARE(QFileInfo(dirs.first()).canonicalFilePath(), QFileInfo(td.path()).canonicalFilePath());
}

void TestCollectionFilesystemWatcher::enumerate_nestedTree_visitsAllSubdirs() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  makeDir(td.path(), "a");
  makeDir(td.path(), "a/b");
  makeDir(td.path(), "a/b/c");
  makeDir(td.path(), "d");
  touch(td.path() + "/file.txt"); // files should be ignored

  const QStringList dirs = CollectionFilesystemWatcher::enumerateWatchableSubdirs(td.path());
  // root + a + a/b + a/b/c + d = 5 directories
  QCOMPARE(dirs.size(), 5);
}

void TestCollectionFilesystemWatcher::enumerate_sortedAscending() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  makeDir(td.path(), "zz");
  makeDir(td.path(), "aa");
  makeDir(td.path(), "mm");
  const QStringList dirs = CollectionFilesystemWatcher::enumerateWatchableSubdirs(td.path());
  QStringList sorted = dirs;
  std::sort(sorted.begin(), sorted.end());
  QCOMPARE(dirs, sorted);
}

void TestCollectionFilesystemWatcher::configure_disabledCollection_isNotWatched() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  makeDir(td.path(), "sub");

  CollectionConfig cfg;
  cfg.name = "C";
  cfg.mediaDirectory = td.path();
  cfg.watchFilesystem = false;

  CollectionFilesystemWatcher w;
  w.configure({cfg});
  QVERIFY(w.watchedPaths().isEmpty());
}

void TestCollectionFilesystemWatcher::configure_enabledCollection_watchesEveryDir() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  makeDir(td.path(), "a");
  makeDir(td.path(), "a/b");

  CollectionConfig cfg;
  cfg.name = "C";
  cfg.mediaDirectory = td.path();
  cfg.watchFilesystem = true;

  CollectionFilesystemWatcher w;
  w.configure({cfg});

  // configure() registers the root synchronously; the subdirectory walk runs
  // on the worker pool and its result is applied when the event loop spins.
  QCOMPARE(w.watchedPaths().size(), 1);
  // root + a + a/b = 3
  QTRY_COMPARE_WITH_TIMEOUT(w.watchedPaths().size(), 3, 15000);
}

void TestCollectionFilesystemWatcher::configure_reconfigure_removesStaleWatches() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  makeDir(td.path(), "sub");

  CollectionConfig cfg;
  cfg.name = "C";
  cfg.mediaDirectory = td.path();
  cfg.watchFilesystem = true;

  CollectionFilesystemWatcher w;
  w.configure({cfg});
  QVERIFY(!w.watchedPaths().isEmpty());
  // Let the async registration walk land first so the reconfigure below
  // tears down a fully-registered watch set, not just the root.
  QTRY_COMPARE_WITH_TIMEOUT(w.watchedPaths().size(), 2, 15000);

  // Flip the toggle off and reconfigure — every watch should disappear.
  cfg.watchFilesystem = false;
  w.configure({cfg});
  QVERIFY(w.watchedPaths().isEmpty());
}

// Back-to-back configures: A's registration walk may still be in flight when
// B's configure tears the layout down. The generation guard must drop A's
// result when it lands — only B's tree may end up watched.
void TestCollectionFilesystemWatcher::configure_supersededConfigure_onlyNewestDirsWatched() {
  QTemporaryDir tdA;
  QTemporaryDir tdB;
  QVERIFY(tdA.isValid());
  QVERIFY(tdB.isValid());
  makeDir(tdA.path(), "a1");
  makeDir(tdB.path(), "b1");
  makeDir(tdB.path(), "b1/b2");

  CollectionConfig cfgA;
  cfgA.name = "A";
  cfgA.mediaDirectory = tdA.path();
  cfgA.watchFilesystem = true;

  CollectionConfig cfgB;
  cfgB.name = "B";
  cfgB.mediaDirectory = tdB.path();
  cfgB.watchFilesystem = true;

  CollectionFilesystemWatcher w;
  w.configure({cfgA});
  w.configure({cfgB});

  // root + b1 + b1/b2 = 3
  QTRY_COMPARE_WITH_TIMEOUT(w.watchedPaths().size(), 3, 15000);
  // Settle a moment so a stale walk result from the superseded configure had
  // a chance to land (and be dropped) before the watch set is judged.
  QTest::qWait(100);
  const QStringList dirs = w.watchedPaths();
  QCOMPARE(dirs.size(), 3);
  const QString rootB = QFileInfo(tdB.path()).absoluteFilePath();
  for (const QString &d : dirs) {
    QVERIFY2(d.startsWith(rootB),
             qPrintable(QStringLiteral("dir from superseded configure still watched: %1").arg(d)));
  }
}

void checkSharedDirectory(bool nested, bool reverse) {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  const QString root = makeDir(td.path(), "games");
  const QString overlap = nested ? makeDir(root, "arcade") : root;
  const QString unrelated = makeDir(td.path(), "games-extra");

  CollectionConfig first;
  first.name = "Games";
  first.mediaDirectory = root;
  first.watchFilesystem = true;
  CollectionConfig second = first;
  second.name = "Games copy";
  second.mediaDirectory = overlap;
  CollectionConfig other = first;
  other.name = "Other";
  other.mediaDirectory = unrelated;
  QList<CollectionConfig> collections{first, second, other};
  if (reverse) collections.swapItemsAt(0, 1);

  constexpr int debounceMs = 200;
  QSet<int> rescanned;
  CollectionFilesystemWatcher w;
  w.setDebounceMs(debounceMs);
  w.setRescanCallback([&](int index) { rescanned.insert(index); });
  QTest::failOnWarning(QRegularExpression("Failed to watch"));
  w.configure(collections);

  // Roots register synchronously. Each walk's child watcher is deleted after
  // its result is applied, so this also waits for the parent to join the
  // nested watch even when the nested root was already in watchedPaths().
  QTRY_VERIFY_WITH_TIMEOUT(!w.findChild<QFutureWatcherBase *>(), 15000);
  QCOMPARE(w.watchedPaths().size(), nested ? 3 : 2);
  QVERIFY(rescanned.isEmpty());

  touch(overlap + "/first.txt");
  const QSet<int> both{0, 1};
  QTRY_COMPARE(rescanned, both);
  QTest::qWait(3 * debounceMs);
  QCOMPARE(rescanned, both);

  // Swapping the order also exercises each collection as the sole survivor.
  collections[0].watchFilesystem = false;
  rescanned.clear();
  w.configure(collections);
  QTRY_VERIFY_WITH_TIMEOUT(!w.findChild<QFutureWatcherBase *>(), 15000);
  QCOMPARE(w.watchedPaths().size(), nested && reverse ? 3 : 2);
  QVERIFY(rescanned.isEmpty());

  touch(overlap + "/second.txt");
  const QSet<int> remaining{1};
  QTRY_COMPARE(rescanned, remaining);
  QTest::qWait(3 * debounceMs);
  QCOMPARE(rescanned, remaining);
}

void TestCollectionFilesystemWatcher::sharedRoot_data() {
  QTest::addColumn<bool>("reverse");
  QTest::newRow("original-first") << false;
  QTest::newRow("copy-first") << true;
}

void TestCollectionFilesystemWatcher::sharedRoot() {
  QFETCH(bool, reverse);
  checkSharedDirectory(false, reverse);
}

void TestCollectionFilesystemWatcher::nestedRoots_data() {
  QTest::addColumn<bool>("reverse");
  QTest::newRow("parent-first") << false;
  QTest::newRow("nested-first") << true;
}

void TestCollectionFilesystemWatcher::nestedRoots() {
  QFETCH(bool, reverse);
  checkSharedDirectory(true, reverse);
}

void TestCollectionFilesystemWatcher::nestedRoots_failedRegistrationIsRetried() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  CollectionConfig parent;
  parent.name = "Games";
  parent.mediaDirectory = makeDir(td.path(), "games");
  parent.watchFilesystem = true;
  CollectionConfig nested = parent;
  nested.name = "Arcade";
  nested.mediaDirectory = makeDir(parent.mediaDirectory, "arcade");
  makeDir(parent.mediaDirectory, "sports");
  const QString incoming = makeDir(parent.mediaDirectory, "incoming");
  const QString parked = td.filePath("parked");

  CollectionFilesystemWatcher w;
  w.setDebounceMs(200);
  w.configure({parent, nested});
  // Finish enumeration without processing the queued results. Move the
  // unwatched directory away before Qt tries to register it for the first time.
  QVERIFY(QThreadPool::globalInstance()->waitForDone(15000));
  QVERIFY(QDir().rename(incoming, parked));
  // Only sports and incoming need watches. Arcade already has one.
  QTest::ignoreMessage(QtWarningMsg,
                       QRegularExpression("Failed to watch 1 of 2 directories.*incoming"));
  QTRY_VERIFY_WITH_TIMEOUT(!w.findChild<QFutureWatcherBase *>(), 15000);
  QCOMPARE(w.watchedPaths().size(), 3);

  QTest::failOnWarning(QRegularExpression("Failed to watch"));
  QVERIFY(QDir().rename(parked, incoming));
  touch(parent.mediaDirectory + "/new.txt");
  QTRY_VERIFY_WITH_TIMEOUT(w.watchedPaths().contains(QFileInfo(incoming).absoluteFilePath()),
                           15000);
  QCOMPARE(w.watchedPaths().size(), 4);
}

// Kartend-309nh.2: the reconcile tree walk moved off the per-event GUI-thread
// path — it now runs once per debounce window, on a QtConcurrent worker, and
// the rescan callback fires after the reconciled watch set has been applied.
// A burst of mutations inside the window must therefore produce exactly one
// rescan and leave every new subdirectory watched.
void TestCollectionFilesystemWatcher::directoryChanged_burstCoalescesIntoSingleRescan() {
  QTemporaryDir td;
  QVERIFY(td.isValid());

  CollectionConfig cfg;
  cfg.name = "C";
  cfg.mediaDirectory = td.path();
  cfg.watchFilesystem = true;

  CollectionFilesystemWatcher w;
  // Short enough to keep the test quick. NOTE this is deliberately far below
  // the production default (2000 ms, collectionfilesystemwatcher.h) and
  // nothing in the app ever calls setDebounceMs — so this narrow window is a
  // test artifact, not shipped behaviour. That matters for what we assert
  // below (Kartend-4gahs).
  const int debounceMs = 500;
  w.setDebounceMs(debounceMs);
  int rescans = 0;
  int lastIndex = -1;
  w.setRescanCallback([&](int idx) {
    ++rescans;
    lastIndex = idx;
  });
  w.configure({cfg});
  QCOMPARE(w.watchedPaths().size(), 1);

  // Burst: several mutations in quick succession — one directoryChanged per
  // mutation on the root — must coalesce into a single walk + rescan.
  makeDir(td.path(), "a");
  makeDir(td.path(), "b");
  makeDir(td.path(), "c");
  touch(td.path() + "/file.txt");

  // Wait for the burst to produce a rescan, then settle well past the
  // debounce window so any straggler batch has landed before we judge the
  // count — no trailing timer or deferred walk may still be pending.
  QTRY_VERIFY_WITH_TIMEOUT(rescans >= 1, 15000);
  QTest::qWait(3 * debounceMs);

  QCOMPARE(lastIndex, 0);
  // The reconcile walk completed before the rescan fired, so the new subdirs
  // are already watched: root + a + b + c.
  QCOMPARE(w.watchedPaths().size(), 4);

  // The contract is COALESCING — four mutations must not produce four
  // rescans — not an exact count. Asserting == 1 encoded an inotify
  // assumption: Linux delivers the burst immediately, so one 500 ms window
  // catches all of it. macOS FSEvents batches on its own ~1 s schedule and
  // can split a burst across two windows, producing 2. That is the debounce
  // behaving correctly on a chunkier event source, not a regression — and it
  // does not reach users, because production's 2000 ms window is wider than
  // FSEvents' latency. Kartend-4gahs: this assertion failed on ~25% of macOS
  // CI legs while the code under test was untouched.
  QVERIFY2(
      rescans >= 1 && rescans < 4,
      qPrintable(QStringLiteral("expected 4 mutations to coalesce, got %1 rescans").arg(rescans)));
}

// Subdirectories created below a directory that was itself just created (so
// its parent was not yet watched when the mutation happened) must still be
// picked up by the debounced re-walk, and the reconciled watches must be
// live — a later mutation inside the new subtree triggers another rescan.
void TestCollectionFilesystemWatcher::directoryChanged_newNestedSubdirsBecomeWatched() {
  QTemporaryDir td;
  QVERIFY(td.isValid());

  CollectionConfig cfg;
  cfg.name = "C";
  cfg.mediaDirectory = td.path();
  cfg.watchFilesystem = true;

  CollectionFilesystemWatcher w;
  w.setDebounceMs(200);
  int rescans = 0;
  w.setRescanCallback([&](int) { ++rescans; });
  w.configure({cfg});
  QCOMPARE(w.watchedPaths().size(), 1);

  // Only the root emits an event here — "a" is not watched yet when "a/b" is
  // created — but the full re-walk must find both.
  makeDir(td.path(), "a");
  makeDir(td.path(), "a/b");
  QTRY_COMPARE_WITH_TIMEOUT(w.watchedPaths().size(), 3, 15000);
  QTRY_VERIFY_WITH_TIMEOUT(rescans >= 1, 15000);

  // The reconciled watch on "a/b" must be live: mutating it triggers a fresh
  // debounce cycle and another rescan.
  const int rescansBefore = rescans;
  makeDir(td.path(), "a/b/c");
  QTRY_VERIFY_WITH_TIMEOUT(rescans > rescansBefore, 15000);
  QTRY_COMPARE_WITH_TIMEOUT(w.watchedPaths().size(), 4, 15000);
}

void TestCollectionFilesystemWatcher::replacedSubfolder() {
  QTemporaryDir td;
  QVERIFY(td.isValid());
  const QString child = td.filePath("child");
  QVERIFY(QDir().mkdir(child));

  CollectionConfig cfg;
  cfg.name = "Games";
  cfg.mediaDirectory = td.path();
  cfg.watchFilesystem = true;

  constexpr int debounceMs = 200;
  int rescans = 0;
  QElapsedTimer sinceRescan;
  CollectionFilesystemWatcher w;
  w.setDebounceMs(debounceMs);
  w.setRescanCallback([&](int) {
    ++rescans;
    sinceRescan.start();
  });
  QTest::failOnWarning(QRegularExpression("Failed to watch"));
  w.configure({cfg});
  QTRY_VERIFY_WITH_TIMEOUT(w.watchedPaths().contains(child), 15000);
  QCOMPARE(rescans, 0);

  // Replace the directory before Qt can deliver the deletion. The old watch
  // can still be listed until that event and the resulting rescan arrive.
  QVERIFY(QDir().rmdir(child));
  QVERIFY(QDir().mkdir(child));
  QTRY_VERIFY_WITH_TIMEOUT(rescans > 0, 15000);
  QTRY_VERIFY_WITH_TIMEOUT(w.watchedPaths().contains(child), 15000);

  // Wait for a quiet period after the last batch of replacement events.
  QTRY_VERIFY_WITH_TIMEOUT(sinceRescan.elapsed() >= 3 * debounceMs, 15000);
  const int rescansBefore = rescans;
  const QString grandchild = td.filePath("child/grandchild");
  QVERIFY(QDir().mkdir(grandchild));
  QTRY_VERIFY_WITH_TIMEOUT(rescans > rescansBefore, 15000);
  QTRY_VERIFY_WITH_TIMEOUT(w.watchedPaths().contains(grandchild), 15000);
}

void TestCollectionFilesystemWatcher::sharedSubfolderReplacement_data() {
  QTest::addColumn<QString>("name");
  QTest::addColumn<QString>("siblingReplacement");
  QTest::newRow("removed") << QStringLiteral("child") << QString{};
  QTest::newRow("file") << QStringLiteral("child") << QStringLiteral("file");
#ifdef Q_OS_UNIX
  QTest::newRow("symlink") << QStringLiteral("child\nfolder") << QStringLiteral("symlink");
#endif
}

void TestCollectionFilesystemWatcher::sharedSubfolderReplacement() {
  QFETCH(QString, name);
  QFETCH(QString, siblingReplacement);
  QTemporaryDir td;
  QVERIFY(td.isValid());
  const QString child = td.filePath(name);
  const QString sibling = child + "-extra";
  QVERIFY(QDir().mkdir(child));
  QVERIFY(QDir().mkdir(sibling));

  CollectionConfig first;
  first.name = "Games";
  first.mediaDirectory = td.path();
  first.watchFilesystem = true;
  CollectionConfig second = first;
  second.name = "Games copy";

  QSet<int> rescanned;
  CollectionFilesystemWatcher w;
  w.setDebounceMs(200);
  w.setRescanCallback([&](int index) { rescanned.insert(index); });
  QTest::failOnWarning(QRegularExpression("Failed to watch"));
  w.configure({first, second});
  QTRY_VERIFY_WITH_TIMEOUT(!w.findChild<QFutureWatcherBase *>(), 15000);
  const QStringList original{td.path(), child, sibling};
  QCOMPARE(w.watchedPaths(), original);
  QVERIFY(rescanned.isEmpty());

  // Both owners need the new child watch. The old sibling must be forgotten.
  QVERIFY(QDir().rmdir(child));
  QVERIFY(QDir().mkdir(child));
  QVERIFY(QDir().rmdir(sibling));
  if (siblingReplacement == "file") touch(sibling);
  if (siblingReplacement == "symlink") {
    QVERIFY(QFile::link(child, sibling));
    QVERIFY(QFileInfo(sibling).isSymLink());
  }
  const QSet<int> both{0, 1};
  QTRY_COMPARE_WITH_TIMEOUT(rescanned, both, 15000);
  const QStringList remaining{td.path(), child};
  QTRY_COMPARE_WITH_TIMEOUT(w.watchedPaths(), remaining, 15000);

  rescanned.clear();
  touch(child + "/new.txt");
  QTRY_COMPARE_WITH_TIMEOUT(rescanned, both, 15000);
}

} // namespace

QTEST_MAIN(TestCollectionFilesystemWatcher)
#include "test_collectionfilesystemwatcher.moc"
