#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTest>

#include "dbmigrations.h"
#include "itemartwork.h"
#include "kartcompression.h"
#include "kartreader.h"
#include "kartwriter.h"

namespace {

KartWriter::WriterParams makeMinimalParams(const QString &mediaSrc, const QString &mediaName) {
  KartWriter::WriterParams p;
  // WriterParams defaults to zstd; gate on the build's actual support so
  // every test using this helper passes on the no-zstd CI leg (writeKart
  // hard-fails on "zstd requested but build lacks zstd" — caught on main
  // run 27384636695 via the path-variants rows, Kartend-1yev5).
  p.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                            : KartFormat::Compression_Zlib;
  p.uuid = "writer-uuid";
  p.name = "Writer Test";
  p.version = "1.0";
  p.collectionConfig.name = "Genesis";
  p.collectionConfig.gridLayout.gridWidth = 4;
  KartWriter::ItemSource it;
  it.mediaAbs = mediaSrc;
  it.manifestItem.mediaPath = "media/" + mediaName;
  it.manifestItem.title = "Test";
  p.items.append(it);
  return p;
}

QString writeFile(const QDir &dir, const QString &name, const QByteArray &data) {
  const QString abs = dir.absoluteFilePath(name);
  QFile f(abs);
  if (!f.open(QIODevice::WriteOnly)) {
    qFatal("writeFile: open failed: %s", qPrintable(f.errorString()));
  }
  f.write(data);
  f.close();
  return abs;
}

} // namespace

class TestKartWriter : public QObject {
  Q_OBJECT

private slots:
  void testExtensionShouldCompress();
  void testWriteAndReadBackRoundTrip();
  void testRoundTripSurvivesPathVariants_data();
  void testRoundTripSurvivesPathVariants();
  void testRoundTripWithMultipleEntryKinds();
  void testWriterRefusesMissingSourceFile();
  void testWriterStoresUncompressedWhenCompressionGrowsPayload();
  void testRoundTripStreamsMultiChunkEntry();
  void testRoundTripStoresIncompressibleMultiChunkEntry();
  void testWriterEmitsProgress();
  void testWriterCanCancel();
  // Kartend-bfvpk: writeKart only commits its QSaveFile on success, so a
  // cancelled or failed write leaves no new .kart and keeps an existing one.
  void testWriterCancelMidStreamLeavesNoOutput();
  void testWriterFailureKeepsExistingOutput();
  void testPrepareFromCollectionScansDirs();
  void testPrepareAssetRootsRoundTrip_data();
  void testPrepareAssetRootsRoundTrip();
  void testPrepareSiblingFilesRoundTrip_data();
  void testPrepareSiblingFilesRoundTrip();
  void testExtractedPayloadIsNeverExecutable();
  // Kartend-fh3ab: hand-linked artwork (item_artwork rows) travels in the
  // bundle — the sibling scan alone cannot see files linked from outside
  // the artwork directory.
  void testPrepareBundlesHandLinkedArtwork();
  // Kartend-l2lfj: link payload names are sanitized from the type string,
  // collisions are bumped, and Windows device names are prefixed — while the
  // manifest keeps every exact type.
  void testPrepareSanitizesAndDedupesArtworkLinkNames();
  // Kartend-kn1ub: media sharing a basename (Game.bin + Game.cue) resolve to
  // the same sibling artwork/video; the payload must be bundled once or the
  // extractor's duplicate-entry guard rejects the export.
  void testPrepareSharedSiblingAssetsRoundTrip();
  // Kartend-xx1g5: prepareFromCollection picks the strongest codec the build
  // supports, so an export with no caller override works without zstd.
  void testPrepareFromCollectionUsesBuildCodec();
  // Kartend-znj4y: only presets referenced by an additional launcher travel
  // in the bundle, and an exported subcollection is flattened to a root.
  void testPrepareInlinesOnlyReferencedPresets();
};

void TestKartWriter::testExtensionShouldCompress() {
  QVERIFY(KartWriter::extensionShouldCompress("foo.txt"));
  QVERIFY(KartWriter::extensionShouldCompress("foo.cfg"));
  QVERIFY(KartWriter::extensionShouldCompress("foo"));
  QVERIFY(KartWriter::extensionShouldCompress("foo.bin"));
  QVERIFY(!KartWriter::extensionShouldCompress("foo.png"));
  QVERIFY(!KartWriter::extensionShouldCompress("foo.jpg"));
  QVERIFY(!KartWriter::extensionShouldCompress("foo.MP4"));
  QVERIFY(!KartWriter::extensionShouldCompress("foo.zip"));
  QVERIFY(!KartWriter::extensionShouldCompress("foo.zst"));
}

void TestKartWriter::testWriteAndReadBackRoundTrip() {
  QTemporaryDir src;
  QByteArray rom(4096, 'X');
  for (int i = 0; i < rom.size(); ++i) rom[i] = static_cast<char>(i & 0xFF);
  const QString mediaSrc = writeFile(QDir(src.path()), "rom.bin", rom);

  auto params = makeMinimalParams(mediaSrc, "rom.bin");
  params.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                                 : KartFormat::Compression_Zlib;

  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("test.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
  QCOMPARE(rd.value().manifest.uuid, QString("writer-uuid"));

  QFile readBack(QDir(extractDir.path()).filePath("media/rom.bin"));
  QVERIFY(readBack.open(QIODevice::ReadOnly));
  QCOMPARE(readBack.readAll(), rom);
}

void TestKartWriter::testRoundTripSurvivesPathVariants_data() {
  // Kart archives carry user-named media files; the entry path is stored as
  // length-prefixed UTF-8, so names with spaces, non-ASCII letters and
  // multi-byte emoji must survive the write → extract round trip verbatim
  // (Kartend-1yev5 — these rows were previously only covered for ASCII).
  QTest::addColumn<QString>("fileName");

  QTest::newRow("spaces") << QStringLiteral("file with spaces.bin");
  QTest::newRow("leading-trailing-ish") << QStringLiteral("  padded name .bin");
  QTest::newRow("diacritics") << QStringLiteral("vidéo préférée — Übung.bin");
  QTest::newRow("cjk") << QStringLiteral("テスト動画.bin");
  QTest::newRow("emoji") << QStringLiteral("clip 🎬🎞.bin");
  QTest::newRow("mixed") << QStringLiteral("Bande-annonce nº1 — テスト 🎥.bin");
}

void TestKartWriter::testRoundTripSurvivesPathVariants() {
  QFETCH(QString, fileName);

  QTemporaryDir src;
  const QByteArray payload("path-variant payload bytes");
  const QString mediaSrc = writeFile(QDir(src.path()), fileName, payload);

  auto params = makeMinimalParams(mediaSrc, fileName);

  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("variant.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));

  // The manifest must carry the exact relative path, and the extracted file
  // must exist under it with identical bytes.
  QCOMPARE(rd.value().manifest.items.size(), 1);
  QCOMPARE(rd.value().manifest.items.first().mediaPath, QString("media/" + fileName));

  QFile readBack(QDir(extractDir.path()).filePath("media/" + fileName));
  QVERIFY2(readBack.open(QIODevice::ReadOnly), qPrintable(readBack.errorString()));
  QCOMPARE(readBack.readAll(), payload);
}

void TestKartWriter::testRoundTripWithMultipleEntryKinds() {
  QTemporaryDir src;
  QDir d(src.path());
  const QByteArray romData("rom payload bytes");
  const QByteArray artData(2048, 0x42);
  const QByteArray vidData(1024, 0x11);
  const QByteArray manData("manual contents PDF stub");
  const QString romP = writeFile(d, "g.bin", romData);
  const QString artP = writeFile(d, "g.png", artData);
  const QString vidP = writeFile(d, "g.mp4", vidData);
  const QString manP = writeFile(d, "g.txt", manData);

  KartWriter::WriterParams p;
  p.uuid = "x";
  p.name = "Multi";
  p.collectionConfig.name = "Multi";
  p.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                            : KartFormat::Compression_Zlib;
  KartWriter::ItemSource it;
  it.mediaAbs = romP;
  it.artworkAbs = artP;
  it.videoAbs = vidP;
  it.manualAbs = manP;
  it.manifestItem.mediaPath = "media/g.bin";
  it.manifestItem.artworkPath = "artwork/g.png";
  it.manifestItem.videoPath = "video/g.mp4";
  it.manifestItem.manualPath = "manual/g.txt";
  p.items.append(it);

  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("multi.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, p);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
  QCOMPARE(rd.value().files.size(), 4);

  auto readBack = [&](const QString &rel) {
    QFile f(QDir(extractDir.path()).filePath(rel));
    if (!f.open(QIODevice::ReadOnly)) {
      qFatal("readBack: %s", qPrintable(f.errorString()));
    }
    return f.readAll();
  };
  QCOMPARE(readBack("media/g.bin"), romData);
  QCOMPARE(readBack("artwork/g.png"), artData);
  QCOMPARE(readBack("video/g.mp4"), vidData);
  QCOMPARE(readBack("manual/g.txt"), manData);
}

void TestKartWriter::testWriterRefusesMissingSourceFile() {
  KartWriter::WriterParams p = makeMinimalParams("/nonexistent/path/should/not/exist.bin", "x.bin");
  QTemporaryDir outDir;
  KartWriter::Writer w;
  auto wr = w.writeKart(QDir(outDir.path()).filePath("x.kart"), p);
  QVERIFY(wr.isError());
  QVERIFY(wr.hasErrorCode(ErrorUtils::ErrorCode::FileReadError));
}

void TestKartWriter::testWriterStoresUncompressedWhenCompressionGrowsPayload() {
  QTemporaryDir src;
  QByteArray random(64, 0);
  for (int i = 0; i < random.size(); ++i) random[i] = static_cast<char>((i * 31 + 7) & 0xFF);
  const QString mediaSrc = writeFile(QDir(src.path()), "tiny.bin", random);

  auto params = makeMinimalParams(mediaSrc, "tiny.bin");
  params.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                                 : KartFormat::Compression_Zlib;

  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("tiny.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
  QFile readBack(QDir(extractDir.path()).filePath("media/tiny.bin"));
  QVERIFY(readBack.open(QIODevice::ReadOnly));
  QCOMPARE(readBack.readAll(), random);
}

void TestKartWriter::testRoundTripStreamsMultiChunkEntry() {
  // Entries larger than KartCompression::STREAM_CHUNK_SIZE cross the writer's
  // chunked hash/compress loop (with header backpatching) and the reader's
  // chunked decompress loop; verify content integrity across the whole
  // export → import pipeline with a content-hash and byte compare.
  QTemporaryDir src;
  const qsizetype targetSize = 3 * (1 << 20) + 12345; // > 3 chunks, unaligned tail
  QByteArray rom;
  rom.reserve(targetSize);
  while (rom.size() < targetSize) {
    rom.append("kart-streaming-pattern-");
  }
  rom.truncate(targetSize);
  // Position-dependent bytes so a reordered or duplicated chunk cannot pass.
  for (qsizetype i = 0; i < rom.size(); i += 4096) {
    rom[i] = static_cast<char>((i >> 12) & 0xFF);
  }
  const QString mediaSrc = writeFile(QDir(src.path()), "big.bin", rom);

  auto params = makeMinimalParams(mediaSrc, "big.bin");

  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("big.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));

  QFile readBack(QDir(extractDir.path()).filePath("media/big.bin"));
  QVERIFY(readBack.open(QIODevice::ReadOnly));
  const QByteArray extracted = readBack.readAll();
  QCOMPARE(QCryptographicHash::hash(extracted, QCryptographicHash::Sha256),
           QCryptographicHash::hash(rom, QCryptographicHash::Sha256));
  QCOMPARE(extracted, rom);
}

void TestKartWriter::testRoundTripStoresIncompressibleMultiChunkEntry() {
  // Pseudorandom data grows under compression, so a multi-chunk entry drives
  // the streamed writer's fallback: rewrite the payload region with the raw
  // bytes, truncate the compressed excess, and backpatch the compression byte
  // to Compression_None. Prove the backpatch by parsing the entry header out
  // of the finished kart, then round-trip for content integrity.
  QTemporaryDir src;
  const qsizetype targetSize = 2 * (1 << 20) + 777;
  QByteArray rom(targetSize, '\0');
  quint32 s = 0x12345678u;
  for (qsizetype i = 0; i < rom.size(); ++i) {
    s = s * 1664525u + 1013904223u;
    rom[i] = static_cast<char>(s >> 24);
  }
  const QString mediaSrc = writeFile(QDir(src.path()), "noise.bin", rom);

  auto params = makeMinimalParams(mediaSrc, "noise.bin");

  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("noise.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QFile kf(kartPath);
  QVERIFY2(kf.open(QIODevice::ReadOnly), qPrintable(kf.errorString()));
  QDataStream ds(&kf);
  ds.setByteOrder(QDataStream::LittleEndian);
  QVERIFY(kf.seek(KartFormat::MAGIC_SIZE));
  quint32 manifestLen = 0;
  ds >> manifestLen;
  QVERIFY(kf.seek(kf.pos() + manifestLen));
  quint8 flags = 0;
  quint8 comp = 0;
  quint16 pathLen = 0;
  ds >> flags >> comp >> pathLen;
  QVERIFY(kf.seek(kf.pos() + pathLen));
  quint64 origSize = 0;
  quint64 payloadSize = 0;
  ds >> origSize >> payloadSize;
  QCOMPARE(comp, static_cast<quint8>(KartFormat::Compression_None));
  QCOMPARE(origSize, static_cast<quint64>(rom.size()));
  QCOMPARE(payloadSize, static_cast<quint64>(rom.size()));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
  QFile readBack(QDir(extractDir.path()).filePath("media/noise.bin"));
  QVERIFY(readBack.open(QIODevice::ReadOnly));
  QCOMPARE(readBack.readAll(), rom);
}

void TestKartWriter::testWriterEmitsProgress() {
  QTemporaryDir src;
  QDir d(src.path());
  KartWriter::WriterParams p;
  p.uuid = "x";
  p.name = "P";
  p.collectionConfig.name = "P";
  p.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                            : KartFormat::Compression_Zlib;
  for (int i = 0; i < 3; ++i) {
    QByteArray data = QByteArray(512, static_cast<char>('a' + i));
    QString name = QString("rom%1.bin").arg(i);
    QString abs = writeFile(d, name, data);
    KartWriter::ItemSource it;
    it.mediaAbs = abs;
    it.manifestItem.mediaPath = "media/" + name;
    it.manifestItem.title = name;
    p.items.append(it);
  }

  QTemporaryDir outDir;
  KartWriter::Writer w;
  QSignalSpy spy(&w, &KartWriter::Writer::progress);
  auto wr = w.writeKart(QDir(outDir.path()).filePath("p.kart"), p);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));
  QVERIFY(spy.size() >= 3);
  QCOMPARE(spy.last().first().toDouble(), 1.0);
}

void TestKartWriter::testWriterCanCancel() {
  QTemporaryDir src;
  QDir d(src.path());
  KartWriter::WriterParams p;
  p.uuid = "x";
  p.name = "Cancel";
  p.collectionConfig.name = "Cancel";
  for (int i = 0; i < 3; ++i) {
    QByteArray data(256, 'q');
    QString name = QString("r%1.bin").arg(i);
    KartWriter::ItemSource it;
    it.mediaAbs = writeFile(d, name, data);
    it.manifestItem.mediaPath = "media/" + name;
    p.items.append(it);
  }

  QTemporaryDir outDir;
  KartWriter::Writer w;
  w.cancel();
  auto wr = w.writeKart(QDir(outDir.path()).filePath("c.kart"), p);
  QVERIFY(wr.isError());
  QVERIFY(wr.hasErrorCode(ErrorUtils::ErrorCode::OperationCancelled));
}

void TestKartWriter::testWriterCancelMidStreamLeavesNoOutput() {
  QTemporaryDir src;
  QVERIFY(src.isValid());
  QDir d(src.path());
  KartWriter::WriterParams p;
  p.uuid = "x";
  p.name = "CancelMid";
  p.collectionConfig.name = "CancelMid";
  p.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                            : KartFormat::Compression_Zlib;
  for (int i = 0; i < 3; ++i) {
    const QByteArray data(512, static_cast<char>('m' + i));
    const QString name = QString("m%1.bin").arg(i);
    const QString abs = writeFile(d, name, data);
    QFile check(abs);
    QVERIFY2(check.open(QIODevice::ReadOnly), qPrintable(check.errorString()));
    QCOMPARE(check.readAll(), data);
    KartWriter::ItemSource it;
    it.mediaAbs = abs;
    it.manifestItem.mediaPath = "media/" + name;
    it.manifestItem.title = name;
    p.items.append(it);
  }

  QTemporaryDir outDir;
  QVERIFY(outDir.isValid());
  const QString kartPath = QDir(outDir.path()).filePath("mid.kart");
  QVERIFY(!QFileInfo::exists(kartPath));

  KartWriter::Writer w;
  QSignalSpy spy(&w, &KartWriter::Writer::progress);
  // writeKart runs on this thread and emits progress synchronously after each
  // completed entry; the direct connection cancels before the second entry.
  connect(&w, &KartWriter::Writer::progress, &w, [&w]() { w.cancel(); }, Qt::DirectConnection);
  auto wr = w.writeKart(kartPath, p);
  QVERIFY(wr.isError());
  QVERIFY(wr.hasErrorCode(ErrorUtils::ErrorCode::OperationCancelled));
  QCOMPARE(spy.size(), 1);
  QVERIFY(!QFileInfo::exists(kartPath));
}

void TestKartWriter::testWriterFailureKeepsExistingOutput() {
  QTemporaryDir src;
  QVERIFY(src.isValid());
  QDir d(src.path());
  const QByteArray firstData("first source payload, intentionally valid");
  const QString firstAbs = d.absoluteFilePath("first.bin");
  {
    QFile f(firstAbs);
    QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable(f.errorString()));
    QCOMPARE(f.write(firstData), static_cast<qint64>(firstData.size()));
    f.close();
    QCOMPARE(f.error(), QFileDevice::NoError);
  }
  {
    QFile f(firstAbs);
    QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.errorString()));
    QCOMPARE(f.readAll(), firstData);
  }
  const QString missingAbs = d.absoluteFilePath("missing.bin");
  QVERIFY(!QFileInfo::exists(missingAbs));

  KartWriter::WriterParams p = makeMinimalParams(firstAbs, "first.bin");
  KartWriter::ItemSource second;
  second.mediaAbs = missingAbs;
  second.manifestItem.mediaPath = "media/missing.bin";
  second.manifestItem.title = "Missing";
  p.items.append(second);

  QTemporaryDir outDir;
  QVERIFY(outDir.isValid());
  const QString kartPath = QDir(outDir.path()).filePath("existing.kart");
  const QByteArray original("previous kart bytes that a failed write must not replace");
  {
    QFile f(kartPath);
    QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable(f.errorString()));
    QCOMPARE(f.write(original), static_cast<qint64>(original.size()));
    f.close();
    QCOMPARE(f.error(), QFileDevice::NoError);
  }
  {
    QFile f(kartPath);
    QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.errorString()));
    QCOMPARE(f.readAll(), original);
  }

  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, p);
  QVERIFY(wr.isError());
  QVERIFY(wr.hasErrorCode(ErrorUtils::ErrorCode::FileReadError));

  QFile after(kartPath);
  QVERIFY2(after.open(QIODevice::ReadOnly), qPrintable(after.errorString()));
  QCOMPARE(after.readAll(), original);
}

void TestKartWriter::testPrepareFromCollectionScansDirs() {
  QTemporaryDir root;
  QDir rootDir(root.path());
  rootDir.mkpath("media");
  rootDir.mkpath("artwork");
  rootDir.mkpath("video");
  rootDir.mkpath("manual");

  QDir mDir(rootDir.filePath("media"));
  QDir aDir(rootDir.filePath("artwork"));
  QDir vDir(rootDir.filePath("video"));
  QDir manDir(rootDir.filePath("manual"));

  writeFile(mDir, "Sonic.bin", "rom-bytes");
  writeFile(aDir, "Sonic.png", QByteArray(64, 'p'));
  writeFile(vDir, "Sonic.mp4", QByteArray(128, 'v'));
  writeFile(manDir, "Sonic.pdf", "manual-bytes");

  CollectionConfig cfg;
  cfg.name = "Genesis";
  cfg.mediaDirectory = mDir.absolutePath();
  cfg.artworkDirectory = aDir.absolutePath();
  cfg.videoDirectory = vDir.absolutePath();
  cfg.manualDirectory = manDir.absolutePath();
  cfg.extensions = {"bin"};

  auto res = KartWriter::prepareFromCollection(cfg, "u-1", {}, nullptr);
  QVERIFY2(res.isOk(), qPrintable(res.error().message));
  const auto &p = res.value();
  QCOMPARE(p.uuid, QString("u-1"));
  QCOMPARE(p.items.size(), 1);
  const auto &it = p.items.first();
  QCOMPARE(it.manifestItem.mediaPath, QString("media/Sonic.bin"));
  QCOMPARE(it.manifestItem.artworkPath, QString("artwork/Sonic.png"));
  QCOMPARE(it.manifestItem.videoPath, QString("video/Sonic.mp4"));
  QCOMPARE(it.manifestItem.manualPath, QString("manual/Sonic.pdf"));
}

void TestKartWriter::testPrepareAssetRootsRoundTrip_data() {
  QTest::addColumn<QString>("artworkDir");
  QTest::addColumn<QString>("videoDir");
  QTest::addColumn<QString>("manualDir");
  QTest::addColumn<QStringList>("expectedVideos");
  QTest::addColumn<QStringList>("expectedManuals");

  const QString none, assets("assets"), clips("clips"), guides("guides"), blank(" \t\n ");
  // Sources in media order. Only the second item has explicit matches.
  const QStringList noMatches{none, none};
  const QStringList videos{"assets/video/Game.mp4", "assets/video/GamePlus.mp4"};
  const QStringList manuals{"assets/manual/Game.pdf", "assets/manual/GamePlus.pdf"};
  const QStringList withClips{videos.first(), "clips/GamePlus.mp4"};
  const QStringList withGuides{manuals.first(), "guides/GamePlus.pdf"};
  QTest::newRow("asset-root") << assets << none << none << videos << manuals;
  QTest::newRow("no-root-match") << QString("other") << none << none << noMatches << noMatches;
  QTest::newRow("empty") << none << none << none << noMatches << noMatches;
  QTest::newRow("whitespace") << blank << blank << blank << noMatches << noMatches;
  QTest::newRow("blank-explicit") << assets << blank << blank << videos << manuals;
  QTest::newRow("explicit-and-fallback") << assets << clips << guides << withClips << withGuides;
  QTest::newRow("only-explicit-video") << assets << clips << none << withClips << manuals;
  QTest::newRow("only-explicit-manual") << assets << none << guides << videos << withGuides;
  QTest::newRow("explicit-without-root")
      << none << clips << guides << QStringList{none, withClips.last()}
      << QStringList{none, withGuides.last()};
  const QString missing("missing");
  QTest::newRow("missing-explicit") << assets << missing << missing << videos << manuals;
  const QString file("Game.png");
  QTest::newRow("file-as-root") << file << none << none << noMatches << noMatches;
  QTest::newRow("file-as-explicit") << assets << file << file << videos << manuals;
  QTest::newRow("directories-as-assets")
      << QString("folders") << none << none << noMatches << noMatches;
  QTest::newRow("directories-as-explicit-assets")
      << assets << QString("folders/video") << QString("folders/manual") << videos << manuals;
#ifdef Q_OS_UNIX
  QTest::newRow("linked-root") << QString("linked") << none << none << videos << manuals;
  const QString linkedFile("linked-file");
  QTest::newRow("link-to-file") << assets << linkedFile << linkedFile << videos << manuals;
#endif
}

void TestKartWriter::testPrepareAssetRootsRoundTrip() {
  QFETCH(QString, artworkDir);
  QFETCH(QString, videoDir);
  QFETCH(QString, manualDir);
  QFETCH(QStringList, expectedVideos);
  QFETCH(QStringList, expectedManuals);

  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QDir dir(root.path());
  const auto restoreCwd =
      qScopeGuard([previous = QDir::currentPath()] { QVERIFY(QDir::setCurrent(previous)); });
  QVERIFY(QDir::setCurrent(root.path()));

  // Each file contains its own relative path, so same-named decoys have distinct bytes.
  QStringList files{"media/Game.bin",
                    "media/GamePlus.bin",
                    "Game.png",
                    "Game.mp4",
                    "Game.pdf",
                    "video/Game.mp4",
                    "manual/Game.pdf",
                    "other/video/Game 3.mp4",
                    "other/manual/Game 3.pdf",
                    "assets/video/Game.mp4",
                    "assets/manual/Game.pdf",
                    "assets/video/GamePlus.mp4",
                    "assets/manual/GamePlus.pdf",
                    "clips/GamePlus.mp4",
                    "guides/GamePlus.pdf"};
#ifdef Q_OS_UNIX
  // A whitespace-only directory can really exist on Unix.
  files << " \t\n /Game.png" << " \t\n /Game.mp4" << " \t\n /Game.pdf"
        << " \t\n /video/Game.mp4" << " \t\n /manual/Game.pdf";
#endif
  for (const QString &path : std::as_const(files)) {
    QVERIFY(dir.mkpath(QFileInfo(path).path()));
    writeFile(dir, path, path.toUtf8());
  }
  QVERIFY(dir.mkpath("folders/video/Game.mp4"));
  QVERIFY(dir.mkpath("folders/manual/Game.pdf"));
#ifdef Q_OS_UNIX
  if (artworkDir == "linked") {
    QVERIFY(QFile::link(dir.filePath("assets"), dir.filePath("linked")));
  }
  if (videoDir == "linked-file") {
    QVERIFY(QFile::link(dir.filePath("Game.png"), dir.filePath("linked-file")));
  }
#endif
  const auto configuredPath = [&dir](const QString &path) {
    return path.trimmed().isEmpty() ? path : dir.filePath(path);
  };
  CollectionConfig cfg;
  cfg.name = "Test";
  cfg.extensions = {"bin"};
  cfg.mediaDirectory = dir.filePath("media");
  cfg.artworkDirectory = configuredPath(artworkDir);
  cfg.videoDirectory = configuredPath(videoDir);
  cfg.manualDirectory = configuredPath(manualDir);

  auto prepared = KartWriter::prepareFromCollection(cfg, "asset-roots", {});
  QVERIFY2(prepared.isOk(), qPrintable(prepared.error().message));
  QCOMPARE(prepared.value().items.size(), 2);
  const QString kartPath = dir.filePath("assets.kart");
  KartWriter::Writer writer;
  auto written = writer.writeKart(kartPath, prepared.value());
  QVERIFY2(written.isOk(), qPrintable(written.error().message));
  QTemporaryDir output;
  QVERIFY(output.isValid());
  KartReader::Extractor extractor;
  auto extracted = extractor.extractTo(kartPath, output.path());
  QVERIFY2(extracted.isOk(), qPrintable(extracted.error().message));
  const auto &items = extracted.value().manifest.items;
  QCOMPARE(items.size(), 2);
  int expectedCount = 2; // media
  for (int i = 0; i < items.size(); ++i) {
    const auto &item = items.at(i);
    const auto &source = prepared.value().items.at(i);
    QVERIFY(source.artworkAbs.isEmpty());
    QVERIFY(item.artworkPath.isEmpty());
    QCOMPARE(source.videoAbs.isEmpty(), expectedVideos.at(i).isEmpty());
    QCOMPARE(source.manualAbs.isEmpty(), expectedManuals.at(i).isEmpty());
    QCOMPARE(item.videoPath, source.manifestItem.videoPath);
    QCOMPARE(item.manualPath, source.manifestItem.manualPath);
    const auto checkAsset = [&](const QString &reference, const QString &prefix,
                                const QString &expected) {
      if (expected.isEmpty()) {
        QVERIFY(reference.isEmpty());
        return;
      }
      ++expectedCount;
      QCOMPARE(reference, prefix + QFileInfo(expected).fileName());
      QFile file(output.filePath(reference));
      QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.errorString()));
      QCOMPARE(file.readAll(), expected.toUtf8());
    };
    checkAsset(item.videoPath, "video/", expectedVideos.at(i));
    checkAsset(item.manualPath, "manual/", expectedManuals.at(i));
  }
  QCOMPARE(extracted.value().files.size(), expectedCount);
}

void TestKartWriter::testPrepareSiblingFilesRoundTrip_data() {
  QTest::addColumn<QString>("firstMatch");
  QTest::addColumn<bool>("hasFallback");
  QTest::addColumn<bool>("selectFirst");

  QTest::newRow("directory-with-fallback") << QString("directory") << true << false;
  QTest::newRow("directory-only") << QString("directory") << false << false;
  QTest::newRow("two-files-in-extension-order") << QString("file") << true << true;
#ifdef Q_OS_UNIX
  // QFile::link creates filesystem symlinks on Unix.
  QTest::newRow("symlink-to-file") << QString("file-link") << true << true;
  QTest::newRow("symlink-to-directory") << QString("directory-link") << true << false;
  QTest::newRow("dangling-symlink") << QString("dangling-link") << true << false;
#endif
}

void TestKartWriter::testPrepareSiblingFilesRoundTrip() {
  QFETCH(QString, firstMatch);
  QFETCH(bool, hasFallback);
  QFETCH(bool, selectFirst);

  QTemporaryDir root;
  QVERIFY(root.isValid());
  const QDir dir(root.path());
  QVERIFY(dir.mkdir("media"));
  QVERIFY(dir.mkdir("artwork"));
  QVERIFY(dir.mkdir("video"));
  QVERIFY(dir.mkdir("target-folder"));
  writeFile(dir, "media/Sonic.bin", "rom-bytes");

  struct Asset {
    QString first;
    QString fallback;
    QByteArray bytes;
    QString KartWriter::ItemSource::*source;
    QString KartManifest::Item::*reference;
  };
  const Asset assets[] = {
      {"artwork/Sonic.png", "artwork/Sonic.jpg", QByteArray(64, 'a'),
       &KartWriter::ItemSource::artworkAbs, &KartManifest::Item::artworkPath},
      {"video/Sonic.mp4", "video/Sonic.webm", QByteArray(128, 'v'),
       &KartWriter::ItemSource::videoAbs, &KartManifest::Item::videoPath},
  };
  for (const auto &asset : assets) {
    if (firstMatch == "directory") {
      QVERIFY(dir.mkdir(asset.first));
    } else if (firstMatch == "file") {
      writeFile(dir, asset.first, asset.bytes);
    } else {
      QString target = dir.filePath("missing-target");
      if (firstMatch == "file-link") {
        target = writeFile(dir, asset.first + ".target", asset.bytes);
      } else if (firstMatch == "directory-link") {
        target = dir.filePath("target-folder");
      }
      const QString link = dir.filePath(asset.first);
      QVERIFY(QFile::link(target, link));
      QVERIFY(QFileInfo(link).isSymLink());
    }
    if (hasFallback) {
      writeFile(dir, asset.fallback, selectFirst ? QByteArray("unused fallback") : asset.bytes);
    }
  }

  CollectionConfig cfg;
  cfg.name = "Genesis";
  cfg.mediaDirectory = dir.filePath("media");
  cfg.artworkDirectory = dir.filePath("artwork");
  cfg.videoDirectory = dir.filePath("video");
  cfg.extensions = {"bin"};

  auto prepared = KartWriter::prepareFromCollection(cfg, "sibling-files", {}, nullptr);
  QVERIFY2(prepared.isOk(), qPrintable(prepared.error().message));
  QCOMPARE(prepared.value().items.size(), 1);
  const auto &item = prepared.value().items.first();

  const QString kartPath = dir.filePath("sibling-files.kart");
  for (const auto &asset : assets) {
    const QString expected = selectFirst ? asset.first : hasFallback ? asset.fallback : QString();
    QCOMPARE(item.manifestItem.*asset.reference, expected);
    QCOMPARE(item.*asset.source, expected.isEmpty() ? QString() : dir.filePath(expected));
  }
  KartWriter::Writer writer;
  auto written = writer.writeKart(kartPath, prepared.value());
  QVERIFY2(written.isOk(), qPrintable(written.error().message));

  QTemporaryDir extractedDir;
  QVERIFY(extractedDir.isValid());
  KartReader::Extractor extractor;
  auto extracted = extractor.extractTo(kartPath, extractedDir.path());
  QVERIFY2(extracted.isOk(), qPrintable(extracted.error().message));
  QCOMPARE(extracted.value().manifest.items.size(), 1);
  const auto &extractedItem = extracted.value().manifest.items.first();
  for (const auto &asset : assets) {
    const QString &reference = extractedItem.*asset.reference;
    QCOMPARE(reference, item.manifestItem.*asset.reference);
    if (!reference.isEmpty()) {
      QFile file(QDir(extractedDir.path()).filePath(reference));
      QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.errorString()));
      QCOMPARE(file.readAll(), asset.bytes);
    }
  }
}

// Security regression (Kartend-f8y08): a hostile .kart can name one of its own
// bundled payloads as the collection's launcherPath. What actually blocks that
// today is LaunchManager::validateLauncherPath refusing a non-executable
// launcher — the GUI import path does NOT run the in-tree launcher check that
// importKartHeadless does. That makes "extraction never grants the exec bit" a
// load-bearing security property rather than an incidental one, so pin it here:
// if extraction ever starts restoring permissions (e.g. to support a bundled
// helper script) this test must fail and force the in-tree check to be wired up
// on the GUI path first.
void TestKartWriter::testExtractedPayloadIsNeverExecutable() {
#ifndef Q_OS_UNIX
  QSKIP("POSIX permission bits");
#else
  QTemporaryDir src;
  const QString mediaSrc = writeFile(QDir(src.path()), "payload.bin", QByteArray(64, 'Z'));
  // Author side: mark the SOURCE executable — the shape a malicious bundle
  // would ship. The extracted copy must not inherit it.
  QVERIFY(QFile::setPermissions(mediaSrc, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                                              QFile::ReadUser | QFile::WriteUser | QFile::ExeUser));
  QVERIFY(QFileInfo(mediaSrc).isExecutable());

  auto params = makeMinimalParams(mediaSrc, "payload.bin");
  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("exec.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));

  const QFileInfo extracted(QDir(extractDir.path()).filePath("media/payload.bin"));
  QVERIFY(extracted.exists());
  QVERIFY2(!extracted.isExecutable(),
           "extracted .kart payload must never be executable — the launcher "
           "exec-bit check is what currently blocks a self-bundled launcher");
#endif
}

void TestKartWriter::testPrepareBundlesHandLinkedArtwork() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  QDir rootDir(root.path());
  rootDir.mkpath("media");
  rootDir.mkpath("artwork");
  rootDir.mkpath("elsewhere"); // deliberately OUTSIDE the artwork directory

  QDir mDir(rootDir.filePath("media"));
  QDir eDir(rootDir.filePath("elsewhere"));
  const QString mediaAbs = writeFile(mDir, "Sonic.bin", "rom-bytes");
  const QByteArray coverBytes(96, 'c');
  const QString coverAbs = writeFile(eDir, "hand-picked cover.png", coverBytes);

  CollectionConfig cfg;
  cfg.name = "Genesis";
  cfg.mediaDirectory = mDir.absolutePath();
  cfg.artworkDirectory = rootDir.filePath("artwork");
  cfg.extensions = {"bin"};

  const QString conn = "fh3ab-writer";
  QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", conn);
  db.setDatabaseName(":memory:");
  QVERIFY(db.open());
  {
    // Same seed as test_kartmerge's openMemoryDb: migrations assume the
    // base tables the DatabaseManager bootstraps.
    QSqlQuery q(db);
    q.exec("CREATE TABLE collections (id INTEGER PRIMARY KEY, name TEXT)");
    q.exec("CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT, path TEXT, "
           "last_modified TEXT)");
  }
  DbMigrations::applySchemaMigrations(db, "test");

  // A live hand link plus a dead one (file long gone) — only the live link
  // may be bundled; the dead link resolves to nothing in the UI and must
  // resolve to nothing here too instead of failing the export.
  ItemArtworkStore::ItemArtwork live;
  live.collectionUuid = "w-uuid";
  live.path = mediaAbs;
  live.artworkType = "front";
  live.manualPath = coverAbs;
  QVERIFY(ItemArtworkStore::save(db, live).isOk());
  ItemArtworkStore::ItemArtwork dead = live;
  dead.artworkType = "box";
  dead.manualPath = rootDir.filePath("elsewhere/deleted-long-ago.png");
  QVERIFY(ItemArtworkStore::save(db, dead).isOk());

  auto res = KartWriter::prepareFromCollection(cfg, "w-uuid", {}, &db);
  QVERIFY2(res.isOk(), qPrintable(res.error().message));
  QCOMPARE(res.value().items.size(), 1);
  const auto &item = res.value().items.first();
  QCOMPARE(item.manifestItem.artworkLinks.size(), 1);
  QCOMPARE(item.manifestItem.artworkLinks.first().type, QString("front"));
  QCOMPARE(item.manifestItem.artworkLinks.first().path, QString("item_artwork/0/front.png"));
  QCOMPARE(item.artworkLinkAbs, QStringList{coverAbs});

  // The payload really travels: write the bundle, extract it, and find the
  // cover bytes at the manifest-declared path with the links intact.
  auto params = res.value();
  params.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                                 : KartFormat::Compression_Zlib;
  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("links.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
  QFile extracted(QDir(extractDir.path()).filePath("item_artwork/0/front.png"));
  QVERIFY(extracted.open(QIODevice::ReadOnly));
  QCOMPARE(extracted.readAll(), coverBytes);
  QCOMPARE(rd.value().manifest.items.first().artworkLinks, item.manifestItem.artworkLinks);

  db.close();
  db = QSqlDatabase();
  QSqlDatabase::removeDatabase(conn);
}

void TestKartWriter::testPrepareSanitizesAndDedupesArtworkLinkNames() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  QDir rootDir(root.path());
  rootDir.mkpath("media");
  rootDir.mkpath("artwork");
  rootDir.mkpath("elsewhere");

  QDir mDir(rootDir.filePath("media"));
  QDir eDir(rootDir.filePath("elsewhere"));
  const QString mediaAbs = writeFile(mDir, "Sonic.bin", "rom-bytes");

  // Distinct, deterministic payloads of distinct sizes: a swapped or dropped
  // link cannot pass the byte-for-byte comparison below.
  auto fixtureBytes = [](int size, int seed) {
    QByteArray bytes(size, '\0');
    for (int i = 0; i < size; ++i) bytes[i] = static_cast<char>((i * 7 + seed) & 0xFF);
    return bytes;
  };
  struct Fixture {
    QString type;
    QString expectedPath;
    QByteArray bytes;
    QString abs;
  };
  QList<Fixture> fixtures = {
      {"Front Cover", "item_artwork/0/front_cover.png", fixtureBytes(101, 11), {}},
      {"front_cover", "item_artwork/0/2-front_cover.png", fixtureBytes(157, 53), {}},
      {"CON", "item_artwork/0/t_con.png", fixtureBytes(211, 97), {}},
  };
  for (int i = 0; i < fixtures.size(); ++i) {
    fixtures[i].abs = writeFile(eDir, QStringLiteral("link-%1.png").arg(i), fixtures[i].bytes);
  }

  CollectionConfig cfg;
  cfg.name = "Genesis";
  cfg.mediaDirectory = mDir.absolutePath();
  cfg.artworkDirectory = rootDir.filePath("artwork");
  cfg.extensions = {"bin"};

  // Real on-disk SQLite file, migrated the way the app migrates it.
  QTemporaryDir dbDir;
  QVERIFY(dbDir.isValid());
  const QString conn = "l2lfj-writer";
  {
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", conn);
    db.setDatabaseName(QDir(dbDir.path()).filePath("kartend.db"));
    QVERIFY(db.open());
    {
      // Same seed as testPrepareBundlesHandLinkedArtwork: migrations assume
      // the base tables the DatabaseManager bootstraps.
      QSqlQuery q(db);
      QVERIFY(q.exec("CREATE TABLE collections (id INTEGER PRIMARY KEY, name TEXT)"));
      QVERIFY(q.exec("CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT, "
                     "path TEXT, last_modified TEXT)"));
    }
    DbMigrations::applySchemaMigrations(db, "test");

    for (const Fixture &f : fixtures) {
      ItemArtworkStore::ItemArtwork row;
      row.collectionUuid = "l2lfj-uuid";
      row.path = mediaAbs;
      row.artworkType = f.type;
      row.manualPath = f.abs;
      QVERIFY(ItemArtworkStore::save(db, row).isOk());
    }

    auto res = KartWriter::prepareFromCollection(cfg, "l2lfj-uuid", {}, &db);
    QVERIFY2(res.isOk(), qPrintable(res.error().message));
    QCOMPARE(res.value().items.size(), 1);
    const auto &item = res.value().items.first();
    const auto &links = item.manifestItem.artworkLinks;
    QCOMPARE(links.size(), fixtures.size());
    QCOMPARE(item.artworkLinkAbs.size(), fixtures.size());
    for (int i = 0; i < fixtures.size(); ++i) {
      QCOMPARE(links.at(i).type, fixtures.at(i).type);
      QCOMPARE(links.at(i).path, fixtures.at(i).expectedPath);
      QCOMPARE(item.artworkLinkAbs.at(i), fixtures.at(i).abs);
    }

    auto params = res.value();
    params.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                                   : KartFormat::Compression_Zlib;
    QTemporaryDir outDir;
    const QString kartPath = QDir(outDir.path()).filePath("names.kart");
    KartWriter::Writer w;
    auto wr = w.writeKart(kartPath, params);
    QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

    QTemporaryDir extractDir;
    KartReader::Extractor r;
    auto rd = r.extractTo(kartPath, extractDir.path());
    QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
    QCOMPARE(rd.value().manifest.items.size(), 1);
    const auto &readLinks = rd.value().manifest.items.first().artworkLinks;
    QCOMPARE(readLinks.size(), fixtures.size());
    for (int i = 0; i < fixtures.size(); ++i) {
      QCOMPARE(readLinks.at(i).type, fixtures.at(i).type);
      QCOMPARE(readLinks.at(i).path, fixtures.at(i).expectedPath);
      QFile extracted(QDir(extractDir.path()).filePath(fixtures.at(i).expectedPath));
      QVERIFY2(extracted.open(QIODevice::ReadOnly), qPrintable(fixtures.at(i).expectedPath));
      QCOMPARE(extracted.readAll(), fixtures.at(i).bytes);
    }

    db.close();
  }
  QSqlDatabase::removeDatabase(conn);
}

void TestKartWriter::testPrepareSharedSiblingAssetsRoundTrip() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  QDir rootDir(root.path());
  rootDir.mkpath("media");
  rootDir.mkpath("artwork");
  rootDir.mkpath("video");
  rootDir.mkpath("manual");

  QDir mDir(rootDir.filePath("media"));
  QDir aDir(rootDir.filePath("artwork"));
  QDir vDir(rootDir.filePath("video"));
  QDir manDir(rootDir.filePath("manual"));
  writeFile(mDir, "Game.bin", "bin-bytes");
  writeFile(mDir, "Game.cue", "cue-bytes");
  const QByteArray artBytes(64, 'p');
  const QByteArray videoBytes(128, 'v');
  const QByteArray manualBytes("manual-bytes");
  writeFile(aDir, "Game.png", artBytes);
  writeFile(vDir, "Game.mp4", videoBytes);
  writeFile(manDir, "Game.pdf", manualBytes);

  CollectionConfig cfg;
  cfg.name = "PSX";
  cfg.mediaDirectory = mDir.absolutePath();
  cfg.artworkDirectory = aDir.absolutePath();
  cfg.videoDirectory = vDir.absolutePath();
  cfg.manualDirectory = manDir.absolutePath();
  cfg.extensions = {"bin", "cue"};

  auto res = KartWriter::prepareFromCollection(cfg, "kn1ub-uuid", {}, nullptr);
  QVERIFY2(res.isOk(), qPrintable(res.error().message));
  auto params = res.value();
  QCOMPARE(params.items.size(), 2);
  // Both items keep the shared manifest references.
  for (const KartWriter::ItemSource &it : params.items) {
    QCOMPARE(it.manifestItem.artworkPath, QString("artwork/Game.png"));
    QCOMPARE(it.manifestItem.videoPath, QString("video/Game.mp4"));
    QCOMPARE(it.manifestItem.manualPath, QString("manual/Game.pdf"));
  }

  params.preferredCompression = KartCompression::zstdAvailable() ? KartFormat::Compression_Zstd
                                                                 : KartFormat::Compression_Zlib;
  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("shared.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));

  QFile art(QDir(extractDir.path()).filePath("artwork/Game.png"));
  QVERIFY(art.open(QIODevice::ReadOnly));
  QCOMPARE(art.readAll(), artBytes);
  QFile video(QDir(extractDir.path()).filePath("video/Game.mp4"));
  QVERIFY(video.open(QIODevice::ReadOnly));
  QCOMPARE(video.readAll(), videoBytes);
  QFile manual(QDir(extractDir.path()).filePath("manual/Game.pdf"));
  QVERIFY(manual.open(QIODevice::ReadOnly));
  QCOMPARE(manual.readAll(), manualBytes);

  int artCount = 0;
  int videoCount = 0;
  int manualCount = 0;
  for (const KartReader::ExtractedFile &f : rd.value().files) {
    if (f.relPath == "artwork/Game.png") ++artCount;
    if (f.relPath == "video/Game.mp4") ++videoCount;
    if (f.relPath == "manual/Game.pdf") ++manualCount;
  }
  QCOMPARE(artCount, 1);
  QCOMPARE(videoCount, 1);
  QCOMPARE(manualCount, 1);
  QCOMPARE(rd.value().files.size(), 5); // two media + one each of artwork/video/manual
  QCOMPARE(rd.value().manifest.items.size(), 2);
  for (const KartManifest::Item &mi : rd.value().manifest.items) {
    QCOMPARE(mi.artworkPath, QString("artwork/Game.png"));
    QCOMPARE(mi.videoPath, QString("video/Game.mp4"));
    QCOMPARE(mi.manualPath, QString("manual/Game.pdf"));
  }
}

void TestKartWriter::testPrepareFromCollectionUsesBuildCodec() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  QDir rootDir(root.path());
  rootDir.mkpath("media");
  QDir mDir(rootDir.filePath("media"));
  // Compressible, so the entry really goes through the chosen codec instead
  // of falling back to Compression_None.
  QByteArray rom(8192, '\0');
  for (int i = 0; i < rom.size(); ++i) rom[i] = static_cast<char>((i / 64) & 0xFF);
  writeFile(mDir, "Codec.bin", rom);

  CollectionConfig cfg;
  cfg.name = "Codec";
  cfg.mediaDirectory = mDir.absolutePath();
  cfg.extensions = {"bin"};

  auto res = KartWriter::prepareFromCollection(cfg, "xx1g5-uuid", {}, nullptr);
  QVERIFY2(res.isOk(), qPrintable(res.error().message));
  const auto &params = res.value();
  QCOMPARE(params.items.size(), 1);
  QCOMPARE(params.preferredCompression, KartCompression::zstdAvailable()
                                            ? KartFormat::Compression_Zstd
                                            : KartFormat::Compression_Zlib);

  // No codec override: the params go to the writer exactly as production
  // callers pass them.
  QTemporaryDir outDir;
  const QString kartPath = QDir(outDir.path()).filePath("codec.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
  QFile readBack(QDir(extractDir.path()).filePath("media/Codec.bin"));
  QVERIFY(readBack.open(QIODevice::ReadOnly));
  QCOMPARE(readBack.readAll(), rom);
}

void TestKartWriter::testPrepareInlinesOnlyReferencedPresets() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  QDir rootDir(root.path());
  rootDir.mkpath("media");
  QDir mDir(rootDir.filePath("media"));
  writeFile(mDir, "Preset.bin", QByteArray("preset-rom"));

  CollectionConfig cfg;
  cfg.name = "Presets";
  cfg.mediaDirectory = mDir.absolutePath();
  cfg.extensions = {"bin"};
  cfg.parentCollectionIndex = 3;
  cfg.isSubcollection = true;
  cfg.additionalParentNames = {"X"};
  LauncherConfig extra;
  extra.name = "Extra";
  extra.presetId = "p1";
  cfg.launcher.additionalLaunchers.append(extra);

  LauncherPreset p1;
  p1.id = "p1";
  p1.name = "Preset One";
  p1.launcherPath = "/opt/fake/one";
  LauncherPreset p2;
  p2.id = "p2";
  p2.name = "Preset Two";
  p2.launcherPath = "/opt/fake/two";

  auto res = KartWriter::prepareFromCollection(cfg, "znj4y-uuid", {p1, p2}, nullptr);
  QVERIFY2(res.isOk(), qPrintable(res.error().message));
  const auto &params = res.value();
  QCOMPARE(params.launchers.size(), 1);
  QCOMPARE(params.launchers.first(), p1);
  QCOMPARE(params.collectionConfig.parentCollectionIndex, -1);
  QCOMPARE(params.collectionConfig.isSubcollection, false);
  QVERIFY(params.collectionConfig.additionalParentNames.isEmpty());

  QTemporaryDir outDir;
  QVERIFY(outDir.isValid());
  const QString kartPath = QDir(outDir.path()).filePath("presets.kart");
  KartWriter::Writer w;
  auto wr = w.writeKart(kartPath, params);
  QVERIFY2(wr.isOk(), qPrintable(wr.error().message));

  QTemporaryDir extractDir;
  QVERIFY(extractDir.isValid());
  KartReader::Extractor r;
  auto rd = r.extractTo(kartPath, extractDir.path());
  QVERIFY2(rd.isOk(), qPrintable(rd.error().message));
  const QList<LauncherPreset> &persisted = rd.value().manifest.launchers;
  QCOMPARE(persisted.size(), 1);
  QCOMPARE(persisted.first(), p1);
}

QTEST_MAIN(TestKartWriter)
#include "test_kartwriter.moc"
