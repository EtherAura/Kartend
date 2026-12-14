/**
 * @file test_datdiskparsing.cpp
 * @brief `<disk>` parsing in the Logiqx and clrmamepro DAT dialects (Kartend-xu36n).
 *
 * Calls the production entry points on synthetic DATs: the disk-aware parsers
 * must read each game's dumped disks with the MAME listxml drop rules and leave
 * the per-rom records exactly as the records-only parsers return them.
 */

#include "datlookup.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTest>

namespace {

// Alpha: rom + an uppercase-sha1 disk with status/merge + a plain lowercase
// disk. Beta: roms with only nodump disks (one without sha1). Gamma: malformed
// disks around one good one. Two "Delta" games keep their own disks. A game
// without a name contributes no disk entry.
constexpr const char *kLogiqxXml = R"xml(<?xml version="1.0"?>
<datafile>
  <header>
    <name>Disk Test</name>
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
    <rom name="beta2.bin" size="8" crc="11112222"/>
  </game>
  <game name="Gamma">
    <rom name="gamma.bin" size="4" crc="abcdef01"/>
    <disk name="short" sha1="ddddddddddddddddddddddddddddddddddddddd"/>
    <disk name="nonhex" sha1="gggggggggggggggggggggggggggggggggggggggg"/>
    <disk name="" sha1="eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"/>
    <disk sha1="eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"/>
    <disk name="nosha"/>
    <disk name="gamma-ok" sha1=" ffffffffffffffffffffffffffffffffffffffff " status="good"/>
  </game>
  <game name="Delta">
    <disk name="delta-first" sha1="1111111111111111111111111111111111111111"/>
  </game>
  <game name="Delta">
    <disk name="delta-second" sha1="2222222222222222222222222222222222222222"/>
  </game>
  <game name="">
    <disk name="orphan" sha1="3333333333333333333333333333333333333333"/>
  </game>
</datafile>
)xml";

// The same catalogue in clrmamepro text, plus `flags nodump`, upper-case keys,
// and nested blocks that must stay skipped.
constexpr const char *kCmpDat = R"cmp(clrmamepro (
	name "Disk Test"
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
	rom ( name "beta2.bin" size 8 crc 11112222 )
)

game (
	name "Gamma"
	rom ( name "gamma.bin" size 4 crc abcdef01 )
	disk ( name "short" sha1 ddddddddddddddddddddddddddddddddddddddd )
	disk ( name "nonhex" sha1 gggggggggggggggggggggggggggggggggggggggg )
	disk ( name "" sha1 eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee )
	disk ( sha1 eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee )
	disk ( name "nosha" )
	sample ( name "s.wav" )
	DISK ( NAME "gamma-ok" SHA1 ffffffffffffffffffffffffffffffffffffffff STATUS Good )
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
	disk ( name "orphan" sha1 3333333333333333333333333333333333333333 )
)
)cmp";

constexpr const char *kMameXml = R"xml(<?xml version="1.0"?>
<mame build="test">
  <machine name="gdgame">
    <description>GD Game</description>
    <rom name="bios.ic27" size="4" crc="89f2b1a1"/>
    <disk name="gdl-0001" sha1="BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB" merge="gdl-0001p"/>
    <disk name="gdl-missing" status="nodump"/>
  </machine>
</mame>
)xml";

/// "setId: name|sha1|status|merge; …" per set, in order — one comparable value.
QStringList describeSets(const QList<DatLookup::DatSetDisks> &sets) {
  QStringList out;
  for (const DatLookup::DatSetDisks &s : sets) {
    QStringList disks;
    for (const DatLookup::MameDisk &d : s.disks) {
      disks << QStringList{d.name, d.sha1, d.status, d.merge}.join(QLatin1Char('|'));
    }
    out << s.setId + QStringLiteral(": ") + disks.join(QStringLiteral("; "));
  }
  return out;
}

/// Every DatRecord field, one string per record.
QStringList describeRecords(const QList<DatLookup::DatRecord> &records) {
  QStringList out;
  for (const DatLookup::DatRecord &r : records) {
    out << QStringList{r.gameName, r.romName, QString::number(r.size),
                       r.crc,      r.md5,     r.sha1,
                       r.cloneOf,  r.setId,   r.mia ? QStringLiteral("mia") : QString()}
               .join(QLatin1Char('|'));
  }
  return out;
}

const QStringList kExpectedSets = {
    QStringLiteral(
        "Alpha: alpha-disc|bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb|baddump|alpha-parent; "
        "alpha-disc2|cccccccccccccccccccccccccccccccccccccccc||"),
    QStringLiteral("Gamma: gamma-ok|ffffffffffffffffffffffffffffffffffffffff|good|"),
    QStringLiteral("Delta: delta-first|1111111111111111111111111111111111111111||"),
    QStringLiteral("Delta: delta-second|2222222222222222222222222222222222222222||"),
};

const QStringList kExpectedRomNames = {
    QStringLiteral("alpha.bin"),
    QStringLiteral("beta.bin"),
    QStringLiteral("beta2.bin"),
    QStringLiteral("gamma.bin"),
};

QStringList romNames(const QList<DatLookup::DatRecord> &records) {
  QStringList out;
  for (const DatLookup::DatRecord &r : records) out << r.romName;
  return out;
}

/// A one-game DAT whose single disk has a `len`-character name.
QByteArray logiqxWithDiskName(qsizetype len) {
  return QByteArrayLiteral("<?xml version=\"1.0\"?>\n<datafile><game name=\"G\">"
                           "<rom name=\"g.bin\" crc=\"12345678\"/><disk name=\"") +
         QByteArray(len, 'x') +
         QByteArrayLiteral("\" sha1=\"1111111111111111111111111111111111111111\"/>"
                           "</game></datafile>\n");
}

QByteArray cmpWithDiskName(qsizetype len) {
  return QByteArrayLiteral("game (\n\tname \"G\"\n\trom ( name \"g.bin\" crc 12345678 )\n"
                           "\tdisk ( name \"") +
         QByteArray(len, 'x') +
         QByteArrayLiteral("\" sha1 1111111111111111111111111111111111111111 )\n)\n");
}

} // namespace

class TestDatDiskParsing : public QObject {
  Q_OBJECT

private slots:
  void logiqxReadsDisksPerGame();
  void logiqxRecordsMatchRecordsOnlyParser();
  void logiqxOverlongDiskNameDropped();
  void logiqxErrorsUnchanged();
  void cmpReadsDisksPerGame();
  void cmpRecordsMatchRecordsOnlyParser();
  void cmpOverlongDiskNameDropped();
  void cmpErrorsUnchanged();
  void mameListXmlStillYieldsDisks();
};

void TestDatDiskParsing::logiqxReadsDisksPerGame() {
  auto parsed = DatLookup::parseLogiqxDatWithDisks(QByteArray(kLogiqxXml));
  QVERIFY(parsed.isOk());
  // Good disks read back (uppercase sha1 / status normalised, merge verbatim);
  // nodump (with or without sha1), short / non-hex / missing sha1 and empty
  // or absent names dropped; Beta (nodump only) and the nameless game absent;
  // the two Delta games each keep their own disk.
  QCOMPARE(describeSets(parsed.value().sets), kExpectedSets);
  // The nodump disks did not stop Beta's roms (before and after them).
  QCOMPARE(romNames(parsed.value().records), kExpectedRomNames);
}

void TestDatDiskParsing::logiqxRecordsMatchRecordsOnlyParser() {
  const QByteArray xml(kLogiqxXml);
  auto parsed = DatLookup::parseLogiqxDatWithDisks(xml);
  auto plain = DatLookup::parseLogiqxDat(xml);
  auto dispatched = DatLookup::parseDat(xml);
  QVERIFY(parsed.isOk());
  QVERIFY(plain.isOk());
  QVERIFY(dispatched.isOk());
  QCOMPARE(describeRecords(parsed.value().records), describeRecords(plain.value()));
  QCOMPARE(describeRecords(dispatched.value()), describeRecords(plain.value()));
  QCOMPARE(plain.value().size(), qsizetype(4));
  QCOMPARE(plain.value()[0].setId, QStringLiteral("Alpha"));
  QCOMPARE(plain.value()[0].cloneOf, QStringLiteral("AlphaParent"));
}

void TestDatDiskParsing::logiqxOverlongDiskNameDropped() {
  auto atCap = DatLookup::parseLogiqxDatWithDisks(logiqxWithDiskName(4096));
  QVERIFY(atCap.isOk());
  QCOMPARE(atCap.value().sets.size(), qsizetype(1));
  QCOMPARE(atCap.value().sets[0].disks[0].name.size(), qsizetype(4096));

  auto over = DatLookup::parseLogiqxDatWithDisks(logiqxWithDiskName(4097));
  QVERIFY(over.isOk());
  QVERIFY(over.value().sets.isEmpty());
  QCOMPARE(romNames(over.value().records), QStringList{QStringLiteral("g.bin")});
}

void TestDatDiskParsing::logiqxErrorsUnchanged() {
  // Truncated (no closing root) and malformed XML fail in both entry points.
  QByteArray truncated(kLogiqxXml);
  truncated.truncate(truncated.indexOf("</datafile>"));
  QVERIFY(!DatLookup::parseLogiqxDat(truncated).isOk());
  QVERIFY(!DatLookup::parseLogiqxDatWithDisks(truncated).isOk());

  const QByteArray broken("<?xml version=\"1.0\"?><datafile><game name=\"A\"><disk name=");
  QVERIFY(!DatLookup::parseLogiqxDat(broken).isOk());
  QVERIFY(!DatLookup::parseLogiqxDatWithDisks(broken).isOk());

  auto empty = DatLookup::parseLogiqxDatWithDisks(QByteArray("<datafile></datafile>"));
  QVERIFY(empty.isOk());
  QVERIFY(empty.value().records.isEmpty());
  QVERIFY(empty.value().sets.isEmpty());
}

void TestDatDiskParsing::cmpReadsDisksPerGame() {
  auto parsed = DatLookup::parseClrMameProDatWithDisks(QByteArray(kCmpDat));
  QVERIFY(parsed.isOk());
  // Same expectations as the Logiqx fixture; here `flags nodump` also skips a
  // disk that carries a sha1, and upper-case keys read like lower-case ones.
  QCOMPARE(describeSets(parsed.value().sets), kExpectedSets);
  QCOMPARE(romNames(parsed.value().records), kExpectedRomNames);
}

void TestDatDiskParsing::cmpRecordsMatchRecordsOnlyParser() {
  const QByteArray dat(kCmpDat);
  auto parsed = DatLookup::parseClrMameProDatWithDisks(dat);
  auto plain = DatLookup::parseClrMameProDat(dat);
  auto dispatched = DatLookup::parseDat(dat);
  QVERIFY(parsed.isOk());
  QVERIFY(plain.isOk());
  QVERIFY(dispatched.isOk());
  QCOMPARE(describeRecords(parsed.value().records), describeRecords(plain.value()));
  QCOMPARE(describeRecords(dispatched.value()), describeRecords(plain.value()));
  QCOMPARE(plain.value().size(), qsizetype(4));
  QCOMPARE(plain.value()[0].setId, QStringLiteral("Alpha"));
  QCOMPARE(plain.value()[0].cloneOf, QStringLiteral("AlphaParent"));
}

void TestDatDiskParsing::cmpOverlongDiskNameDropped() {
  auto atCap = DatLookup::parseClrMameProDatWithDisks(cmpWithDiskName(4096));
  QVERIFY(atCap.isOk());
  QCOMPARE(atCap.value().sets.size(), qsizetype(1));
  QCOMPARE(atCap.value().sets[0].disks[0].name.size(), qsizetype(4096));

  auto over = DatLookup::parseClrMameProDatWithDisks(cmpWithDiskName(4097));
  QVERIFY(over.isOk());
  QVERIFY(over.value().sets.isEmpty());
  QCOMPARE(romNames(over.value().records), QStringList{QStringLiteral("g.bin")});
}

void TestDatDiskParsing::cmpErrorsUnchanged() {
  // A file cut inside a disk block is unbalanced: both entry points refuse it.
  QByteArray truncated(kCmpDat);
  truncated.truncate(truncated.indexOf("alpha-disc2"));
  QVERIFY(!DatLookup::parseClrMameProDat(truncated).isOk());
  QVERIFY(!DatLookup::parseClrMameProDatWithDisks(truncated).isOk());

  // A disk keyword without a block is a plain key, not a disk.
  auto bare = DatLookup::parseClrMameProDatWithDisks(
      QByteArray("game ( name \"A\" disk \"x\" rom ( name \"a.bin\" crc 12345678 ) )\n"));
  QVERIFY(bare.isOk());
  QVERIFY(bare.value().sets.isEmpty());
  QCOMPARE(romNames(bare.value().records), QStringList{QStringLiteral("a.bin")});
}

void TestDatDiskParsing::mameListXmlStillYieldsDisks() {
  auto parsed = DatLookup::parseMameListXmlWithMachines(QByteArray(kMameXml));
  QVERIFY(parsed.isOk());
  QCOMPARE(parsed.value().machines.size(), qsizetype(1));
  const QList<DatLookup::MameDisk> &disks = parsed.value().machines[0].disks;
  QCOMPARE(disks.size(), qsizetype(1));
  QCOMPARE(disks[0].name, QStringLiteral("gdl-0001"));
  QCOMPARE(disks[0].sha1, QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
  QCOMPARE(disks[0].merge, QStringLiteral("gdl-0001p"));
  QCOMPARE(parsed.value().records.size(), qsizetype(1));
}

QTEST_MAIN(TestDatDiskParsing)
#include "test_datdiskparsing.moc"
