/**
 * @file test_datdiskcache.cpp
 * @brief DatCache keeps the `<disk>` entries of every DAT dialect (Kartend-xu36n).
 *
 * Runs the production ingest against a real on-disk sqlite cache in a temporary
 * directory: Logiqx and clrmamepro disks must survive ingest and a reopen with
 * their set name and fields in order, MAME listxml disks come back through the
 * same read with their machine's set name, and the per-rom records stay exactly
 * what parseDat returns for the same bytes.
 */

#include "datcache.h"
#include "datlookup.h"

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

namespace {

// Alpha: two dumped disks (upper-case sha1, status, merge). Beta: only nodump
// disks, one of them with a sha1. Two "Delta" games keep their own disks, in
// document order. Gamma comes last so the order is the document's, not sorted.
constexpr const char *kLogiqxXml = R"xml(<?xml version="1.0"?>
<datafile>
  <header>
    <name>Disk Cache Test</name>
  </header>
  <game name="Alpha" cloneof="AlphaParent">
    <description>Alpha</description>
    <rom name="alpha.bin" size="16" crc="12345678" sha1="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"/>
    <disk name="alpha-disc" sha1="BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB" status="BadDump" merge="alpha-parent"/>
    <disk name="alpha-disc2" sha1="cccccccccccccccccccccccccccccccccccccccc"/>
  </game>
  <game name="Beta">
    <rom name="beta.bin" size="8" crc="87654321"/>
    <disk name="beta-missing" status="nodump"/>
    <disk name="beta-nodump2" status="NoDump" sha1="4444444444444444444444444444444444444444"/>
    <rom name="beta2.bin" size="8" crc="11112222" md5="0123456789abcdef0123456789abcdef"/>
  </game>
  <game name="Delta">
    <disk name="delta-first" sha1="1111111111111111111111111111111111111111"/>
  </game>
  <game name="Delta">
    <disk name="delta-second" sha1="2222222222222222222222222222222222222222"/>
  </game>
  <game name="Gamma">
    <rom name="gamma.bin" size="4" crc="abcdef01"/>
    <disk name="gamma-ok" sha1="ffffffffffffffffffffffffffffffffffffffff" status="good"/>
  </game>
</datafile>
)xml";

// The same catalogue in clrmamepro text, with `flags nodump` as well.
constexpr const char *kCmpDat = R"cmp(clrmamepro (
	name "Disk Cache Test"
)

game (
	name "Alpha"
	cloneof "AlphaParent"
	rom ( name "alpha.bin" size 16 crc 12345678 sha1 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa )
	disk ( name "alpha-disc" sha1 BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB status BadDump merge "alpha-parent" )
	disk ( name alpha-disc2 sha1 cccccccccccccccccccccccccccccccccccccccc )
)

game (
	name "Beta"
	rom ( name "beta.bin" size 8 crc 87654321 )
	disk ( name "beta-missing" status nodump )
	disk ( name "beta-flags" flags nodump sha1 4444444444444444444444444444444444444444 )
	rom ( name "beta2.bin" size 8 crc 11112222 md5 0123456789abcdef0123456789abcdef )
)

game (
	name "Delta"
	disk ( name "delta-first" sha1 1111111111111111111111111111111111111111 )
)

game (
	name "Delta"
	disk ( name "delta-second" sha1 2222222222222222222222222222222222222222 )
)

game (
	name "Gamma"
	rom ( name "gamma.bin" size 4 crc abcdef01 )
	disk ( name "gamma-ok" sha1 ffffffffffffffffffffffffffffffffffffffff status good )
)
)cmp";

// Two MAME machines with disks, one without, and a nodump disk.
constexpr const char *kMameXml = R"xml(<?xml version="1.0"?>
<mame build="test">
  <machine name="gdgame">
    <description>GD Game</description>
    <rom name="bios.ic27" size="4" crc="89f2b1a1"/>
    <disk name="gdl-0001" sha1="BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB" merge="gdl-0001p"/>
    <disk name="gdl-missing" status="nodump"/>
  </machine>
  <machine name="plain">
    <rom name="plain.bin" size="4" crc="00000001"/>
  </machine>
  <machine name="another">
    <rom name="another.bin" size="4" crc="00000002"/>
    <disk name="another-a" sha1="dddddddddddddddddddddddddddddddddddddddd" status="baddump"/>
    <disk name="another-b" sha1="eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"/>
  </machine>
</mame>
)xml";

// A Redump / No-Intro style Logiqx DAT: roms only, no <disk>.
constexpr const char *kNoDiskXml = R"xml(<?xml version="1.0"?>
<datafile>
  <header>
    <name>Sony - PlayStation</name>
  </header>
  <game name="Some Game (USA)">
    <rom name="Some Game (USA).cue" size="100" crc="0000aaaa" md5="11111111111111111111111111111111" sha1="5555555555555555555555555555555555555555"/>
    <rom name="Some Game (USA).bin" size="2000" crc="0000bbbb" sha1="6666666666666666666666666666666666666666"/>
  </game>
</datafile>
)xml";

/// The disks expected from kLogiqxXml / kCmpDat, as "set|name|sha1|status|merge".
QStringList expectedLogiqxDisks() {
  return {
      QStringLiteral(
          "Alpha|alpha-disc|bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb|baddump|alpha-parent"),
      QStringLiteral("Alpha|alpha-disc2|cccccccccccccccccccccccccccccccccccccccc||"),
      QStringLiteral("Delta|delta-first|1111111111111111111111111111111111111111||"),
      QStringLiteral("Delta|delta-second|2222222222222222222222222222222222222222||"),
      QStringLiteral("Gamma|gamma-ok|ffffffffffffffffffffffffffffffffffffffff|good|"),
  };
}

bool writeDat(const QString &path, const char *text) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  const QByteArray bytes(text);
  return f.write(bytes) == bytes.size();
}

QString describe(const DatLookup::DatRecord &r) {
  return QStringList{r.gameName, r.romName, QString::number(r.size),
                     r.crc,      r.md5,     r.sha1,
                     r.cloneOf,  r.setId,   r.mia ? QStringLiteral("mia") : QString()}
      .join(QLatin1Char('|'));
}

} // namespace

class TestDatDiskCache : public QObject {
  Q_OBJECT

private slots:
  void init();

  void logiqxDisksRoundTripThroughReopen();
  void clrMameProDisksRoundTripThroughReopen();
  void mameDisksComeBackWithMachineSetName();
  void datWithoutDisksYieldsNone();
  void recordsMatchParseDat_data();
  void recordsMatchParseDat();
  void diskRowsFollowReingestAndClearAll();
  void previousSchemaCacheReingestsDisks();
  void readReportsFailure();

private:
  QString cachePath() const { return m_dir.filePath("datcache.sqlite"); }
  QString datPath(const char *name) const { return m_dir.filePath(QLatin1String(name)); }

  /// Every disk forEachDisk yields, as "set|name|sha1|status|merge"; `ok`
  /// receives its return value.
  static QStringList readDisks(const DatCache::Store &store, const DatCache::CachedSource &source,
                               bool *ok) {
    QStringList out;
    *ok = store.forEachDisk(source, [&out](const DatCache::CachedDisk &cd) {
      out << QStringList{cd.setName, cd.disk.name, cd.disk.sha1, cd.disk.status, cd.disk.merge}
                 .join(QLatin1Char('|'));
    });
    return out;
  }

  void checkRoundTrip(const char *fileName, const char *text, DatLookup::Dialect dialect);

  QTemporaryDir m_dir;
};

void TestDatDiskCache::init() {
  QVERIFY(m_dir.isValid());
  QFile::remove(cachePath());
  QFile::remove(cachePath() + QStringLiteral("-wal"));
  QFile::remove(cachePath() + QStringLiteral("-shm"));
}

void TestDatDiskCache::checkRoundTrip(const char *fileName, const char *text,
                                      DatLookup::Dialect dialect) {
  const QString path = datPath(fileName);
  QVERIFY(writeDat(path, text));
  {
    DatCache::Store store(cachePath());
    QVERIFY(store.isOpen());
    auto source = store.openOrIngest(path);
    QVERIFY(source.isOk());
    QCOMPARE(source.value().dialect, dialect);
    bool ok = false;
    QCOMPARE(readDisks(store, source.value(), &ok), expectedLogiqxDisks());
    QVERIFY(ok);
  }
  // Close the store, open the file again: the disks come from sqlite, not
  // from a fresh parse (peek never parses).
  DatCache::Store reopened(cachePath());
  QVERIFY(reopened.isOpen());
  const auto source = reopened.peek(path);
  QVERIFY(source.has_value());
  bool ok = false;
  QCOMPARE(readDisks(reopened, *source, &ok), expectedLogiqxDisks());
  QVERIFY(ok);
  // Non-MAME sources still have no machine rows.
  QVERIFY(reopened.machinesForSet({*source}, QStringLiteral("Alpha")).isEmpty());
}

void TestDatDiskCache::logiqxDisksRoundTripThroughReopen() {
  checkRoundTrip("disks.xml", kLogiqxXml, DatLookup::Dialect::Logiqx);
}

void TestDatDiskCache::clrMameProDisksRoundTripThroughReopen() {
  checkRoundTrip("disks.dat", kCmpDat, DatLookup::Dialect::ClrMamePro);
}

void TestDatDiskCache::mameDisksComeBackWithMachineSetName() {
  const QString path = datPath("mame.xml");
  QVERIFY(writeDat(path, kMameXml));
  const QStringList expected{
      QStringLiteral("gdgame|gdl-0001|bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb||gdl-0001p"),
      QStringLiteral("another|another-a|dddddddddddddddddddddddddddddddddddddddd|baddump|"),
      QStringLiteral("another|another-b|eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee||"),
  };
  {
    DatCache::Store store(cachePath());
    auto source = store.openOrIngest(path);
    QVERIFY(source.isOk());
    bool ok = false;
    QCOMPARE(readDisks(store, source.value(), &ok), expected);
    QVERIFY(ok);
  }
  DatCache::Store reopened(cachePath());
  const auto source = reopened.peek(path);
  QVERIFY(source.has_value());
  bool ok = false;
  QCOMPARE(readDisks(reopened, *source, &ok), expected);
  QVERIFY(ok);
  // machinesForSet keeps answering as before.
  const auto gd = reopened.machinesForSet({*source}, QStringLiteral("gdgame"));
  QCOMPARE(gd.size(), 1);
  QCOMPARE(gd[0].machine.disks.size(), 1);
  QCOMPARE(gd[0].machine.disks[0].name, QStringLiteral("gdl-0001"));
  const auto plain = reopened.machinesForSet({*source}, QStringLiteral("plain"));
  QCOMPARE(plain.size(), 1);
  QVERIFY(plain[0].machine.disks.isEmpty());
}

void TestDatDiskCache::datWithoutDisksYieldsNone() {
  const QString path = datPath("redump.xml");
  QVERIFY(writeDat(path, kNoDiskXml));
  DatCache::Store store(cachePath());
  auto source = store.openOrIngest(path);
  QVERIFY(source.isOk());
  QCOMPARE(source.value().recordCount, 2);
  bool ok = false;
  QVERIFY(readDisks(store, source.value(), &ok).isEmpty());
  QVERIFY(ok); // empty, but a complete read
}

void TestDatDiskCache::recordsMatchParseDat_data() {
  QTest::addColumn<QString>("fileName");
  QTest::addColumn<QByteArray>("bytes");
  QTest::newRow("logiqx") << QStringLiteral("disks.xml") << QByteArray(kLogiqxXml);
  QTest::newRow("clrmamepro") << QStringLiteral("disks.dat") << QByteArray(kCmpDat);
  QTest::newRow("logiqx-no-disks") << QStringLiteral("redump.xml") << QByteArray(kNoDiskXml);
}

void TestDatDiskCache::recordsMatchParseDat() {
  QFETCH(QString, fileName);
  QFETCH(QByteArray, bytes);
  const QString path = m_dir.filePath(fileName);
  QVERIFY(writeDat(path, bytes.constData()));

  auto plain = DatLookup::parseDat(bytes);
  QVERIFY(plain.isOk());
  QStringList expected;
  for (const DatLookup::DatRecord &r : plain.value()) expected << describe(r);
  QVERIFY(!expected.isEmpty());

  DatCache::Store store(cachePath());
  auto source = store.openOrIngest(path);
  QVERIFY(source.isOk());
  QCOMPARE(source.value().recordCount, static_cast<int>(expected.size()));
  // The stored rows, in insertion order, are exactly parseDat's list.
  QStringList stored;
  const QString conn = QStringLiteral("test_datdiskcache_records");
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    db.setDatabaseName(cachePath());
    QVERIFY(db.open());
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT game_name, rom_name, size, crc, md5, sha1, cloneof, setid, "
                             "mia FROM dat_records WHERE source_id = ? ORDER BY rowid"));
    q.addBindValue(source.value().id);
    QVERIFY(q.exec());
    while (q.next()) {
      stored << QStringList{q.value(0).toString(),
                            q.value(1).toString(),
                            QString::number(q.value(2).toLongLong()),
                            q.value(3).toString(),
                            q.value(4).toString(),
                            q.value(5).toString(),
                            q.value(6).toString(),
                            q.value(7).toString(),
                            q.value(8).toInt() != 0 ? QStringLiteral("mia") : QString()}
                    .join(QLatin1Char('|'));
    }
    db.close();
  }
  QSqlDatabase::removeDatabase(conn);
  QCOMPARE(stored, expected);

  // forEachRecord has no ORDER BY (its order follows sqlite's plan), so its
  // output is compared as a multiset.
  QStringList cached;
  QVERIFY(store.forEachRecord(source.value(),
                              [&cached](const DatLookup::DatRecord &r) { cached << describe(r); }));
  cached.sort();
  expected.sort();
  QCOMPARE(cached, expected);
}

void TestDatDiskCache::diskRowsFollowReingestAndClearAll() {
  const QString path = datPath("disks.xml");
  QVERIFY(writeDat(path, kLogiqxXml));
  DatCache::Store store(cachePath());
  auto first = store.openOrIngest(path);
  QVERIFY(first.isOk());

  // Replace the DAT by a disk-less one with a different mtime: the re-ingest
  // drops the old source's disk rows with it.
  const QDateTime originalMtime = QFileInfo(path).lastModified();
  auto stampAdvanced = [&]() -> bool {
    writeDat(path, kNoDiskXml);
    return QFileInfo(path).lastModified() != originalMtime;
  };
  QTRY_VERIFY_WITH_TIMEOUT(stampAdvanced(), 5000);
  auto second = store.openOrIngest(path);
  QVERIFY(second.isOk());
  QVERIFY(second.value().id != first.value().id);
  bool ok = false;
  QVERIFY(readDisks(store, second.value(), &ok).isEmpty());
  QVERIFY(ok);
  // The evicted source id has nothing left either.
  QVERIFY(readDisks(store, first.value(), &ok).isEmpty());
  QVERIFY(ok);

  // clearAll() drops the disk rows.
  const QString cmp = datPath("disks.dat");
  QVERIFY(writeDat(cmp, kCmpDat));
  auto third = store.openOrIngest(cmp);
  QVERIFY(third.isOk());
  QCOMPARE(readDisks(store, third.value(), &ok).size(), expectedLogiqxDisks().size());
  store.clearAll();
  QVERIFY(readDisks(store, third.value(), &ok).isEmpty());
  QVERIFY(ok);
}

void TestDatDiskCache::previousSchemaCacheReingestsDisks() {
  // A v7 cache (before Logiqx / clrmamepro disks were kept) is wiped on open,
  // so the DAT re-ingests and its disks appear.
  const QString path = datPath("disks.xml");
  QVERIFY(writeDat(path, kLogiqxXml));
  {
    DatCache::Store store(cachePath());
    QVERIFY(store.openOrIngest(path).isOk());
  }
  const QString conn = QStringLiteral("test_datdiskcache_v7");
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    db.setDatabaseName(cachePath());
    QVERIFY(db.open());
    QSqlQuery q(db);
    QVERIFY(q.exec(QStringLiteral("DROP TABLE dat_set_disks")));
    QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 7")));
    db.close();
  }
  QSqlDatabase::removeDatabase(conn);
  DatCache::Store reopened(cachePath());
  QVERIFY(reopened.isOpen());
  QVERIFY(!reopened.peek(path).has_value());
  auto source = reopened.openOrIngest(path);
  QVERIFY(source.isOk());
  bool ok = false;
  QCOMPARE(readDisks(reopened, source.value(), &ok), expectedLogiqxDisks());
  QVERIFY(ok);
}

void TestDatDiskCache::readReportsFailure() {
  const QString path = datPath("disks.xml");
  QVERIFY(writeDat(path, kLogiqxXml));
  DatCache::Store store(cachePath());
  auto source = store.openOrIngest(path);
  QVERIFY(source.isOk());

  // An invalid handle and a missing callback are failures, not empty reads.
  bool ok = true;
  QVERIFY(readDisks(store, DatCache::CachedSource{}, &ok).isEmpty());
  QVERIFY(!ok);
  QVERIFY(!store.forEachDisk(source.value(), {}));

  // A SELECT that fails (the table is gone underneath the open store) is
  // reported as false and never invokes the callback.
  const QString conn = QStringLiteral("test_datdiskcache_drop");
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    db.setDatabaseName(cachePath());
    QVERIFY(db.open());
    QSqlQuery q(db);
    QVERIFY(q.exec(QStringLiteral("DROP TABLE dat_set_disks")));
    db.close();
  }
  QSqlDatabase::removeDatabase(conn);
  ok = true;
  QVERIFY(readDisks(store, source.value(), &ok).isEmpty());
  QVERIFY(!ok);
}

QTEST_MAIN(TestDatDiskCache)
#include "test_datdiskcache.moc"
