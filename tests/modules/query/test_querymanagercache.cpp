// Tests for QueryManager's count/range cache generation tokens (Kartend-z8i0c).
//
// querymanagercache.cpp keys its queryUuids and sorted-items caches on two
// digests: a matching hash means the cache is still valid (fast path / hit),
// a different hash means it is stale and must be rebuilt (miss / invalidate).
// A wrong digest surfaces as stale sidebar counts that are hard to catch by
// hand, so the hashing is extracted into the pure QueryCacheHash helpers and
// its contract is locked in here. QueryManagerAbsPath exercises temp-table
// population and reuse on the worker thread.
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QTest>

#include "collectiontypes.h"
#include "querycachehash.h"

namespace {
QStringList uuids(std::initializer_list<const char *> items) {
  QStringList out;
  for (const char *s : items) out << QString::fromLatin1(s);
  return out;
}
} // namespace

class TestQueryManagerCache : public QObject {
  Q_OBJECT
private slots:
  void uuidListHash_isDeterministic();
  void uuidListHash_changesWithSize();
  void uuidListHash_changesWithFirstLastMiddle();
  void uuidListHash_emptyIsStableAndDistinct();
  void sortCacheHash_isDeterministic();
  void sortCacheHash_changesWithFilterSortAndUuids();
  void sortCacheHash_tracksFolderScope();
};

void TestQueryManagerCache::uuidListHash_isDeterministic() {
  // Same UUID set -> same token -> the cache stays valid (a hit).
  const QStringList list = uuids({"a", "b", "c"});
  QCOMPARE(QueryCacheHash::uuidListHash(list), QueryCacheHash::uuidListHash(list));
}

void TestQueryManagerCache::uuidListHash_changesWithSize() {
  // Adding a UUID must invalidate the token even when the existing entries
  // (and thus first/last/middle) are unchanged — size is folded in.
  QVERIFY(QueryCacheHash::uuidListHash(uuids({"a", "b", "c"})) !=
          QueryCacheHash::uuidListHash(uuids({"a", "b", "c", "d"})));
}

void TestQueryManagerCache::uuidListHash_changesWithFirstLastMiddle() {
  const QByteArray base = QueryCacheHash::uuidListHash(uuids({"a", "b", "c"}));
  // first / middle / last are the three positions the fast hash samples.
  QVERIFY(base != QueryCacheHash::uuidListHash(uuids({"x", "b", "c"}))); // first differs
  QVERIFY(base != QueryCacheHash::uuidListHash(uuids({"a", "x", "c"}))); // middle differs
  QVERIFY(base != QueryCacheHash::uuidListHash(uuids({"a", "b", "x"}))); // last differs
}

void TestQueryManagerCache::uuidListHash_emptyIsStableAndDistinct() {
  QCOMPARE(QueryCacheHash::uuidListHash({}), QueryCacheHash::uuidListHash({}));
  QVERIFY(QueryCacheHash::uuidListHash({}) != QueryCacheHash::uuidListHash(uuids({"a"})));
}

void TestQueryManagerCache::sortCacheHash_isDeterministic() {
  const QStringList list = uuids({"a", "b", "c"});
  QCOMPARE(QueryCacheHash::sortCacheHash(list, QStringLiteral("genre:rpg"), SortMode::NameAscending,
                                         {}, false),
           QueryCacheHash::sortCacheHash(list, QStringLiteral("genre:rpg"), SortMode::NameAscending,
                                         {}, false));
}

void TestQueryManagerCache::sortCacheHash_changesWithFilterSortAndUuids() {
  const QStringList list = uuids({"a", "b", "c"});
  const QByteArray base = QueryCacheHash::sortCacheHash(list, QStringLiteral("genre:rpg"),
                                                        SortMode::NameAscending, {}, false);

  // A different active filter must rebuild the sorted cache.
  QVERIFY(base != QueryCacheHash::sortCacheHash(list, QStringLiteral("genre:fps"),
                                                SortMode::NameAscending, {}, false));
  // A different sort order must rebuild it (positions change).
  QVERIFY(base != QueryCacheHash::sortCacheHash(list, QStringLiteral("genre:rpg"),
                                                SortMode::DateDescending, {}, false));
  // A different UUID set must rebuild it.
  QVERIFY(base != QueryCacheHash::sortCacheHash(uuids({"a", "b", "d"}), QStringLiteral("genre:rpg"),
                                                SortMode::NameAscending, {}, false));
}

void TestQueryManagerCache::sortCacheHash_tracksFolderScope() {
  const QStringList list = uuids({"a", "b", "c"});
  const auto hash = [&](const QString &filter, const QString &folder, bool rootOnly = false) {
    return QueryCacheHash::sortCacheHash(list, filter, SortMode::Random, folder, rootOnly);
  };
  QCOMPARE(hash("Nova", "Set_1"), hash("Nova", "Set_1"));
  QVERIFY(hash("Nova", "Set_1") != hash("Nova", "Set_10"));
  QVERIFY(hash({}, "Set_1") != hash({}, {}));
  QVERIFY(hash({}, {}, true) != hash({}, {}, false));
  QCOMPARE(hash({}, {}, true), hash("", "", true));

  // A delimiter in a folder or filter must not move the field boundary.
  QVERIFY(hash("bc", "a") != hash("c", "ab"));
  QVERIFY(hash("b:c", "a") != hash("c", "a:b"));
  QVERIFY(hash("a", "bc") != hash("ab", "c"));
  QVERIFY(hash("a|b", "c") != hash("a", "b|c"));
  QVERIFY(hash("a", "b\nc") != hash("a\nb", "c"));
}

QTEST_MAIN(TestQueryManagerCache)
#include "test_querymanagercache.moc"
