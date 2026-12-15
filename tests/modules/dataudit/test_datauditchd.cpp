// DAT audit of MAME CHD disks (Kartend-xu36n): a .chd is identified by the
// combined SHA-1 in its fixed header, never by hashing the whole file, and the
// DAT's <disk> entries take part in Have / WrongName / Unknown / Corrupt /
// Missing and per-source completeness like ROMs. Real temp files, a real
// on-disk SQLite DAT cache and a real on-disk file hash cache; no DB mocking.

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtEndian>
#include <QTest>

#include "datauditcatalogue.h"
#include "datauditrunner.h"
#include "dataudittypes.h"
#include "datcache.h"
#include "dbmigrations.h"
#include "romhasher.h"

using DatAudit::AuditOptions;
using DatAudit::AuditOutput;
using DatAudit::AuditRow;
using DatAudit::Catalogue;
using DatAudit::Status;

namespace {

const QString kDiskSha1 = QStringLiteral("0123456789abcdef0123456789abcdef01234567");
const QString kExtraSha1 = QStringLiteral("89abcdef0123456789abcdef0123456789abcdef");
const QString kStraySha1 = QStringLiteral("fedcba9876543210fedcba9876543210fedcba98");
const QByteArray kRomA = QByteArrayLiteral("ROMDATA-gdgame");
const QByteArray kRomB = QByteArrayLiteral("ROMDATA-other");

bool writeBytes(const QString &path, const QByteArray &bytes) {
  QDir().mkpath(QFileInfo(path).path());
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) {
    return false;
  }
  const bool ok = f.write(bytes) == bytes.size();
  f.close();
  return ok;
}

QByteArray chdPrefix(quint32 length, quint32 version) {
  QByteArray b("MComprHD");
  char be[4];
  qToBigEndian<quint32>(length, be);
  b.append(be, 4);
  qToBigEndian<quint32>(version, be);
  b.append(be, 4);
  return b;
}

// A 124-byte v5 header carrying `combinedSha1` at offset 84, then a few KB of
// payload, so the whole-file SHA-1 differs from the header's identity.
QByteArray chdV5(const QString &combinedSha1) {
  QByteArray b = chdPrefix(124, 5);
  b.append(QByteArray(124 - b.size(), '\0'));
  const QByteArray sha = QByteArray::fromHex(combinedSha1.toLatin1());
  b.replace(84, sha.size(), sha);
  for (int i = 0; i < 4096; ++i) {
    b.append(static_cast<char>(i * 7 + 3));
  }
  return b;
}

QByteArray chdV3() {
  QByteArray b = chdPrefix(120, 3);
  b.append(QByteArray(120 - b.size(), '\x11'));
  b.append(QByteArray(2048, 'z'));
  return b;
}

QByteArray chdTruncated() {
  QByteArray b = chdPrefix(124, 5);
  b.append(QByteArray(20, '\x22')); // 36 bytes: the header stops short
  return b;
}

QString wholeSha1(const QByteArray &bytes) {
  return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

// Real ROM hashes, through the same hasher the audit uses.
QString romAttrs(const QTemporaryDir &dir, const QByteArray &bytes) {
  const QString p = dir.filePath(QStringLiteral("stage.bin"));
  if (!writeBytes(p, bytes)) {
    return {};
  }
  auto r = RomHasher::hashFile(p);
  QFile::remove(p);
  if (r.isError()) {
    return {};
  }
  return QStringLiteral("size=\"%1\" crc=\"%2\" md5=\"%3\" sha1=\"%4\"")
      .arg(r.value().size)
      .arg(r.value().crc, r.value().md5, r.value().sha1);
}

// MAME listxml: gdgame has a ROM and a dumped disk; other has a ROM, a nodump
// disk and a disk whose name already ends in ".chd".
QString writeMameDat(const QTemporaryDir &dir) {
  const QString xml =
      QStringLiteral("<?xml version=\"1.0\"?>\n<mame build=\"test\">\n"
                     "  <machine name=\"gdgame\">\n"
                     "    <description>GD Game</description>\n"
                     "    <rom name=\"gdgame.bin\" %1/>\n"
                     "    <disk name=\"gdl-0001\" sha1=\"%3\"/>\n"
                     "  </machine>\n"
                     "  <machine name=\"other\">\n"
                     "    <description>Other</description>\n"
                     "    <rom name=\"other.bin\" %2/>\n"
                     "    <disk name=\"other-nodump\" status=\"nodump\"/>\n"
                     "    <disk name=\"extra.chd\" sha1=\"%4\"/>\n"
                     "  </machine>\n"
                     "</mame>\n")
          .arg(romAttrs(dir, kRomA), romAttrs(dir, kRomB), kDiskSha1.toUpper(), kExtraSha1);
  const QString p = dir.filePath(QStringLiteral("mame.xml"));
  return writeBytes(p, xml.toUtf8()) ? p : QString();
}

QString writeLogiqxDat(const QTemporaryDir &dir) {
  const QString xml = QStringLiteral("<?xml version=\"1.0\"?>\n<datafile>\n"
                                     "  <header><name>Redump-ish</name></header>\n"
                                     "  <game name=\"Disc\">\n"
                                     "    <rom name=\"Disc.bin\" %1/>\n"
                                     "  </game>\n"
                                     "</datafile>\n")
                          .arg(romAttrs(dir, kRomA));
  const QString p = dir.filePath(QStringLiteral("redump.dat"));
  return writeBytes(p, xml.toUtf8()) ? p : QString();
}

Catalogue catalogueFor(const QTemporaryDir &dir, const QString &datPath, QStringList *failed) {
  DatCache::Store cache(dir.filePath(QStringLiteral("datcache.sqlite")));
  if (!cache.isOpen()) {
    return {};
  }
  return DatAudit::buildCatalogue(cache, {datPath}, failed);
}

AuditOutput audit(const Catalogue &cat, const QString &root, const QString &datPath,
                  QSqlDatabase *hashDb = nullptr) {
  AuditOptions opts;
  opts.scanRoots = {root};
  opts.datPaths = {datPath};
  return DatAudit::run(cat, opts, hashDb, nullptr, nullptr);
}

const AuditRow *rowByFile(const AuditOutput &out, const QString &actualName) {
  for (const AuditRow &r : out.rows) {
    if (r.status != Status::Missing && r.actualName == actualName) {
      return &r;
    }
  }
  return nullptr;
}

QStringList missingNames(const AuditOutput &out) {
  QStringList names;
  for (const AuditRow &r : out.rows) {
    if (r.status == Status::Missing) {
      names.append(r.expectedName);
    }
  }
  return names;
}

} // namespace

class TestDatAuditChd : public QObject {
  Q_OBJECT

private slots:
  void catalogueCarriesDumpedDisks();
  void correctChdIsHaveFromHeaderOnly();
  void renamedChdIsWrongName();
  void unmatchedChdIsUnknown();
  void zeroIdentityChdIsUnknownNotCorrupt();
  void v3AndTruncatedChdAreCorrupt();
  void oldVersionChdsCarryTheirReason();
  void absentChdIsMissingAndSourceIncomplete();
  void nodumpDiskIsNotExpected();
  void chdWithoutDiskDatsIsWholeFileHashed();
};

void TestDatAuditChd::catalogueCarriesDumpedDisks() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  QVERIFY(!dat.isEmpty());
  QStringList failed;
  const Catalogue cat = catalogueFor(dir, dat, &failed);
  QVERIFY(failed.isEmpty());
  QVERIFY(cat.hasDiskRecords());
  QCOMPARE(cat.size(), 4); // 2 ROMs + 2 dumped disks; the nodump disk is absent

  const int disk = cat.matchByHash(QString(), QString(), kDiskSha1);
  QVERIFY(disk >= 0);
  QCOMPARE(cat.record(disk).romName, QStringLiteral("gdl-0001.chd"));
  QVERIFY(cat.record(disk).crc.isEmpty());
  QVERIFY(cat.record(disk).md5.isEmpty());
  // Same set identity as the machine's ROM, so it groups with it.
  const int rom = cat.matchByName(QStringLiteral("gdgame.bin"));
  QVERIFY(rom >= 0);
  QCOMPARE(cat.record(disk).gameName, cat.record(rom).gameName);
  QCOMPARE(cat.record(disk).setId, cat.record(rom).setId);

  // A disk name that already ends in .chd is not doubled.
  const int extra = cat.matchByHash(QString(), QString(), kExtraSha1);
  QVERIFY(extra >= 0);
  QCOMPARE(cat.record(extra).romName, QStringLiteral("extra.chd"));

  // Empty hashes never match anything.
  QCOMPARE(cat.matchByHash(QString(), QString(), QString()), -1);
}

void TestDatAuditChd::correctChdIsHaveFromHeaderOnly() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  const QByteArray chd = chdV5(kDiskSha1);
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/gdgame.bin"), kRomA));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/gdl-0001.chd"), chd));

  // A real on-disk file hash cache: the CHD must be neither read from nor
  // written to it.
  const QString conn = QStringLiteral("test_datauditchd_hashcache");
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
    db.setDatabaseName(dir.filePath(QStringLiteral("hashcache.sqlite")));
    QVERIFY(db.open());
    {
      QSqlQuery q(db);
      QVERIFY(
          q.exec(QStringLiteral("CREATE TABLE collections (id INTEGER PRIMARY KEY, name TEXT)")));
      QVERIFY(q.exec(QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT, "
                                    "path TEXT, last_modified TEXT)")));
    }
    DbMigrations::applySchemaMigrations(db, conn);

    const AuditOutput out = audit(cat, root, dat, &db);
    const AuditRow *row = rowByFile(out, QStringLiteral("gdl-0001.chd"));
    QVERIFY(row != nullptr);
    QCOMPARE(row->status, Status::Have);
    QCOMPARE(row->sha1, kDiskSha1);
    QVERIFY(row->sha1 != wholeSha1(chd)); // proves no whole-file hash
    QVERIFY(row->crc.isEmpty());
    QVERIFY(row->md5.isEmpty());
    QCOMPARE(row->size, static_cast<qint64>(chd.size()));
    QCOMPARE(row->expectedName, QStringLiteral("gdl-0001.chd"));
    QVERIFY(row->detail.isEmpty());
    QVERIFY(!missingNames(out).contains(QStringLiteral("gdl-0001.chd")));

    QSqlQuery q(db);
    QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM file_hash_cache WHERE path LIKE '%.chd'")));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toInt(), 0);
    QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM file_hash_cache")));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toInt(), 1); // the ROM only

    db.close();
  }
  QSqlDatabase::removeDatabase(conn);
}

void TestDatAuditChd::renamedChdIsWrongName() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/disc.chd"), chdV5(kDiskSha1)));
  // Upper-case extension is still read by header.
  QVERIFY(writeBytes(root + QStringLiteral("/other/EXTRA.CHD"), chdV5(kExtraSha1)));

  const AuditOutput out = audit(cat, root, dat);
  const AuditRow *row = rowByFile(out, QStringLiteral("disc.chd"));
  QVERIFY(row != nullptr);
  QCOMPARE(row->status, Status::WrongName);
  QCOMPARE(row->expectedName, QStringLiteral("gdl-0001.chd"));
  QCOMPARE(row->sha1, kDiskSha1);
  QVERIFY(row->detail.isEmpty());

  const AuditRow *upper = rowByFile(out, QStringLiteral("EXTRA.CHD"));
  QVERIFY(upper != nullptr);
  QCOMPARE(upper->status, Status::WrongName);
  QCOMPARE(upper->sha1, kExtraSha1);
  QVERIFY(upper->detail.isEmpty());
  QVERIFY(!missingNames(out).contains(QStringLiteral("gdl-0001.chd")));
}

void TestDatAuditChd::unmatchedChdIsUnknown() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/stray.chd"), chdV5(kStraySha1)));

  const AuditOutput out = audit(cat, root, dat);
  const AuditRow *row = rowByFile(out, QStringLiteral("stray.chd"));
  QVERIFY(row != nullptr);
  QCOMPARE(row->status, Status::Unknown);
  QCOMPARE(row->sha1, kStraySha1);
  QVERIFY(row->detail.isEmpty());
  QVERIFY(missingNames(out).contains(QStringLiteral("gdl-0001.chd")));
}

void TestDatAuditChd::zeroIdentityChdIsUnknownNotCorrupt() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/blank.chd"),
                     chdV5(QStringLiteral("0000000000000000000000000000000000000000"))));

  const AuditOutput out = audit(cat, root, dat);
  const AuditRow *row = rowByFile(out, QStringLiteral("blank.chd"));
  QVERIFY(row != nullptr);
  QCOMPARE(row->status, Status::Unknown);
  QVERIFY(row->sha1.isEmpty());
  QVERIFY(row->detail.isEmpty());
}

void TestDatAuditChd::v3AndTruncatedChdAreCorrupt() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/gdl-0001.chd"), chdV3()));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/short.chd"), chdTruncated()));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/empty.chd"), QByteArray()));
  QByteArray wrongTag = chdV5(kDiskSha1);
  wrongTag[0] = 'X';
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/tag.chd"), wrongTag));

  const AuditOutput out = audit(cat, root, dat);
  for (const QString &name : {QStringLiteral("gdl-0001.chd"), QStringLiteral("short.chd"),
                              QStringLiteral("empty.chd"), QStringLiteral("tag.chd")}) {
    const AuditRow *row = rowByFile(out, name);
    QVERIFY2(row != nullptr, qPrintable(name));
    QVERIFY2(row->status == Status::Corrupt, qPrintable(name));
    QVERIFY2(row->sha1.isEmpty(), qPrintable(name));
  }
  // A corrupt file does not satisfy the disk.
  QVERIFY(missingNames(out).contains(QStringLiteral("gdl-0001.chd")));

  // Each Corrupt CHD row says why: the v3 one that chdman conversion fixes it,
  // the damaged ones that the header is not valid — and the two differ.
  const AuditRow *v3Row = rowByFile(out, QStringLiteral("gdl-0001.chd"));
  QVERIFY(v3Row != nullptr);
  const QString v3Detail = v3Row->detail;
  QCOMPARE(v3Detail,
           QStringLiteral("Old CHD format version; needs converting with chdman")); // untranslated
  const QString invalid = QStringLiteral(
      "Not a valid CHD header (wrong tag, unsupported version, bad length or truncated)");
  for (const QString &name :
       {QStringLiteral("short.chd"), QStringLiteral("empty.chd"), QStringLiteral("tag.chd")}) {
    const AuditRow *row = rowByFile(out, name);
    QVERIFY2(row != nullptr, qPrintable(name));
    QCOMPARE(row->detail, invalid);
    QVERIFY2(row->detail != v3Detail, qPrintable(name));
    QVERIFY2(!row->detail.contains(QStringLiteral("chdman")), qPrintable(name));
  }
}

void TestDatAuditChd::oldVersionChdsCarryTheirReason() {
  // v1 / v2 (unsupported) and a v3 header declaring a v5 length are not valid
  // headers, not conversion candidates; a v4 header is matched directly.
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  QByteArray v1 = chdPrefix(76, 1);
  v1.append(QByteArray(76 - v1.size() + 512, '\x33'));
  QByteArray v2 = chdPrefix(80, 2);
  v2.append(QByteArray(80 - v2.size() + 512, '\x44'));
  QByteArray v3Bad = chdPrefix(124, 3);
  v3Bad.append(QByteArray(124 - v3Bad.size() + 512, '\x55'));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/v1.chd"), v1));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/v2.chd"), v2));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/v3bad.chd"), v3Bad));
  // A v3 file with a longer name that contains the canonical one.
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/gdl-0001.chd.chd"), chdV3()));

  const AuditOutput out = audit(cat, root, dat);
  const QString invalid = QStringLiteral(
      "Not a valid CHD header (wrong tag, unsupported version, bad length or truncated)");
  for (const QString &name :
       {QStringLiteral("v1.chd"), QStringLiteral("v2.chd"), QStringLiteral("v3bad.chd")}) {
    const AuditRow *row = rowByFile(out, name);
    QVERIFY2(row != nullptr, qPrintable(name));
    QVERIFY2(row->status == Status::Corrupt, qPrintable(name));
    QCOMPARE(row->detail, invalid);
  }
  const AuditRow *longer = rowByFile(out, QStringLiteral("gdl-0001.chd.chd"));
  QVERIFY(longer != nullptr);
  QCOMPARE(longer->status, Status::Corrupt);
  QCOMPARE(longer->detail, QStringLiteral("Old CHD format version; needs converting with chdman"));
  // No Missing row carries a reason.
  for (const AuditRow &r : out.rows) {
    if (r.status == Status::Missing) {
      QVERIFY2(r.detail.isEmpty(), qPrintable(r.expectedName));
    }
  }
}

void TestDatAuditChd::absentChdIsMissingAndSourceIncomplete() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  QVERIFY(writeBytes(root + QStringLiteral("/gdgame/gdgame.bin"), kRomA));
  QVERIFY(writeBytes(root + QStringLiteral("/other/other.bin"), kRomB));
  QVERIFY(writeBytes(root + QStringLiteral("/other/extra.chd"), chdV5(kExtraSha1)));

  const AuditOutput out = audit(cat, root, dat);
  const AuditRow *rom = rowByFile(out, QStringLiteral("gdgame.bin"));
  QVERIFY(rom != nullptr);
  QCOMPARE(rom->status, Status::Have);

  QCOMPARE(missingNames(out), QStringList{QStringLiteral("gdl-0001.chd")});
  for (const AuditRow &r : out.rows) {
    if (r.status == Status::Missing) {
      QCOMPARE(r.gameName, rom->gameName); // reported under the machine
      QCOMPARE(r.sha1, kDiskSha1);
    }
  }
  QCOMPARE(out.summary.perSource.size(), 1);
  QCOMPARE(out.summary.perSource.at(0).total, 4);
  QCOMPARE(out.summary.perSource.at(0).present, 3);
  QCOMPARE(out.summary.perSource.at(0).missing, 1);
}

void TestDatAuditChd::nodumpDiskIsNotExpected() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeMameDat(dir);
  const Catalogue cat = catalogueFor(dir, dat, nullptr);
  const QString root = dir.filePath(QStringLiteral("roms"));
  QVERIFY(writeBytes(root + QStringLiteral("/other/other.bin"), kRomB));
  QVERIFY(writeBytes(root + QStringLiteral("/other/extra.chd"), chdV5(kExtraSha1)));

  const AuditOutput out = audit(cat, root, dat);
  for (const QString &name : missingNames(out)) {
    QVERIFY2(!name.contains(QStringLiteral("nodump")), qPrintable(name));
  }
  QVERIFY(!missingNames(out).contains(QStringLiteral("extra.chd")));
  QVERIFY(!missingNames(out).contains(QStringLiteral("other.bin")));
}

void TestDatAuditChd::chdWithoutDiskDatsIsWholeFileHashed() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString dat = writeLogiqxDat(dir);
  QVERIFY(!dat.isEmpty());
  QStringList failed;
  const Catalogue cat = catalogueFor(dir, dat, &failed);
  QVERIFY(failed.isEmpty());
  QVERIFY(!cat.hasDiskRecords());

  const QString root = dir.filePath(QStringLiteral("roms"));
  const QByteArray chd = chdV5(kDiskSha1);
  QVERIFY(writeBytes(root + QStringLiteral("/Disc.chd"), chd));
  QVERIFY(writeBytes(root + QStringLiteral("/bad.chd"), chdTruncated()));

  const AuditOutput out = audit(cat, root, dat);
  const AuditRow *row = rowByFile(out, QStringLiteral("Disc.chd"));
  QVERIFY(row != nullptr);
  QCOMPARE(row->sha1, wholeSha1(chd));
  QVERIFY(!row->crc.isEmpty());
  QCOMPARE(row->status, Status::Unknown);
  // A short header is not inspected here either: it is hashed like any file.
  const AuditRow *bad = rowByFile(out, QStringLiteral("bad.chd"));
  QVERIFY(bad != nullptr);
  QCOMPARE(bad->status, Status::Unknown);
  QCOMPARE(bad->sha1, wholeSha1(chdTruncated()));
  // Without disk DATs the header is never read, so no CHD reason either.
  QVERIFY(bad->detail.isEmpty());
  QVERIFY(row->detail.isEmpty());
}

QTEST_MAIN(TestDatAuditChd)
#include "test_datauditchd.moc"
