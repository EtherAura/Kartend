// Unit tests for HasheousLookupResponse (Kartend-fgd5k) — the pure parser for
// the Lookup/ByHash reply body. No network. Every sample reply here is written
// by hand from the shape the issue describes; none is a recorded server reply,
// so these lock how Kartend reads that shape, not what Hasheous really sends.
#include <QtTest/QtTest>

#include "errorutils.h"
#include "hasheouslookupresponse.h"

using ErrorUtils::ErrorCode;
using HasheousLookupResponse::MetadataLink;
using HasheousLookupResponse::Reply;
using HasheousLookupResponse::Signature;

namespace {

// Hand-written, see the note at the top. "TOSEC" stands before "NoIntros" on
// purpose: the parser returns the sources sorted by key. The URLs use JSON's
// "\/" escape because moc takes two slashes for a comment even inside a raw
// string and then misses the Q_OBJECT class below.
const QByteArray kFullReply = R"json({
  "id": 4711,
  "name": "Example Quest",
  "platform": {"name": "Example System"},
  "signatures": {
    "TOSEC": [
      {
        "game": {"name": "Example Quest (1991)(Example Soft)", "description": "TOSEC entry",
                 "system": "Example Mega System", "id": "t-77", "year": "1991"},
        "rom": {"name": "Example Quest (1991)(Example Soft).bin", "size": "524288",
                "crc": "0BADF00D", "md5": "md5-tosec", "sha1": "sha1-tosec",
                "sha256": "sha256-tosec", "signatureSource": "TOSEC"}
      }
    ],
    "NoIntros": [
      {
        "game": {"name": "Example Quest (World)", "description": "First entry",
                 "system": "Example - System", "id": 12345},
        "rom": {"name": "Example Quest (World).bin", "size": 1048576,
                "crc": "deadbeef", "md5": "md5-a", "sha1": "sha1-a", "sha256": "sha256-a",
                "signatureSource": "NoIntros", "status": "verified"}
      },
      {
        "game": {"name": "Example Quest (Rev 1)", "description": "Second entry",
                 "system": "Example - System", "id": 12346},
        "rom": {"name": "Example Quest (Rev 1).bin", "size": 1048577,
                "crc": "cafebabe", "md5": "md5-b", "sha1": "sha1-b", "sha256": "sha256-b",
                "signatureSource": "NoIntros"}
      }
    ]
  },
  "metadata": [
    {"source": "IGDB", "id": "example-quest", "immutableId": 1942, "status": "Mapped",
     "matchMethod": "Automatic", "link": "https:\/\/example.invalid/igdb/example-quest"},
    {"source": "TheGamesDb", "id": 88, "immutableId": "88", "status": "NotMapped",
     "matchMethod": "NoMatch", "link": "https:\/\/example.invalid/tgdb/88"}
  ]
})json";

// Parse a body that must be accepted, failing the test when it is not.
Reply parsed(const QByteArray &body) {
  const auto result = HasheousLookupResponse::parseBody(body);
  [&] { QVERIFY2(result.isOk(), qPrintable(result.error().userFacingSummary())); }();
  return result.valueOr(Reply{});
}

// A reply with one signature whose game.id and rom.size, and one metadata link
// whose id and immutableId, are the JSON text @p value.
QByteArray replyWithValue(const QByteArray &value) {
  return R"({"signatures":{"S":[{"game":{"id":)" + value + R"(},"rom":{"size":)" + value +
         R"(}}]},"metadata":[{"id":)" + value + R"(,"immutableId":)" + value + "}]}";
}

} // namespace

class TestHasheousLookupResponse : public QObject {
  Q_OBJECT
private slots:
  void init();
  void fullReply();
  void ids_data();
  void ids();
  void romSize_data();
  void romSize();
  void absentRomSizeIsMinusOne();
  void unusableFieldsStayEmpty_data();
  void unusableFieldsStayEmpty();
  void unusableContainersAreEmpty_data();
  void unusableContainersAreEmpty();
  void badElementKeepsItsNeighbours();
  void badSourceKeepsItsNeighbours();
  void stringsAreCopiedVerbatim();
  void metadataLinksFromSource();
  void emptyReplyIsSuccess_data();
  void emptyReplyIsSuccess();
  void malformedBodyIsAnError_data();
  void malformedBodyIsAnError();
  void everyTruncationIsAnError();
};

void TestHasheousLookupResponse::init() {
  // The parser logs nothing, whatever it is fed.
  QTest::failOnWarning(QRegularExpression(QStringLiteral(".*")));
}

void TestHasheousLookupResponse::fullReply() {
  const Reply reply = parsed(kFullReply);
  QCOMPARE(reply.name, QStringLiteral("Example Quest"));

  QCOMPARE(reply.signatures.size(), 3);
  const Signature &first = reply.signatures.at(0);
  QCOMPARE(first.source, QStringLiteral("NoIntros"));
  QCOMPARE(first.game.name, QStringLiteral("Example Quest (World)"));
  QCOMPARE(first.game.description, QStringLiteral("First entry"));
  QCOMPARE(first.game.system, QStringLiteral("Example - System"));
  QCOMPARE(first.game.id, QStringLiteral("12345"));
  QCOMPARE(first.rom.name, QStringLiteral("Example Quest (World).bin"));
  QCOMPARE(first.rom.size, qint64(1048576));
  QCOMPARE(first.rom.crc, QStringLiteral("deadbeef"));
  QCOMPARE(first.rom.md5, QStringLiteral("md5-a"));
  QCOMPARE(first.rom.sha1, QStringLiteral("sha1-a"));
  QCOMPARE(first.rom.sha256, QStringLiteral("sha256-a"));
  QCOMPARE(first.rom.signatureSource, QStringLiteral("NoIntros"));

  const Signature &second = reply.signatures.at(1);
  QCOMPARE(second.source, QStringLiteral("NoIntros"));
  QCOMPARE(second.game.name, QStringLiteral("Example Quest (Rev 1)"));
  QCOMPARE(second.game.description, QStringLiteral("Second entry"));
  QCOMPARE(second.game.system, QStringLiteral("Example - System"));
  QCOMPARE(second.game.id, QStringLiteral("12346"));
  QCOMPARE(second.rom.name, QStringLiteral("Example Quest (Rev 1).bin"));
  QCOMPARE(second.rom.size, qint64(1048577));
  QCOMPARE(second.rom.crc, QStringLiteral("cafebabe"));
  QCOMPARE(second.rom.md5, QStringLiteral("md5-b"));
  QCOMPARE(second.rom.sha1, QStringLiteral("sha1-b"));
  QCOMPARE(second.rom.sha256, QStringLiteral("sha256-b"));
  QCOMPARE(second.rom.signatureSource, QStringLiteral("NoIntros"));

  const Signature &third = reply.signatures.at(2);
  QCOMPARE(third.source, QStringLiteral("TOSEC"));
  QCOMPARE(third.game.name, QStringLiteral("Example Quest (1991)(Example Soft)"));
  QCOMPARE(third.game.description, QStringLiteral("TOSEC entry"));
  QCOMPARE(third.game.system, QStringLiteral("Example Mega System"));
  QCOMPARE(third.game.id, QStringLiteral("t-77"));
  QCOMPARE(third.rom.name, QStringLiteral("Example Quest (1991)(Example Soft).bin"));
  QCOMPARE(third.rom.size, qint64(524288));
  QCOMPARE(third.rom.crc, QStringLiteral("0BADF00D"));
  QCOMPARE(third.rom.md5, QStringLiteral("md5-tosec"));
  QCOMPARE(third.rom.sha1, QStringLiteral("sha1-tosec"));
  QCOMPARE(third.rom.sha256, QStringLiteral("sha256-tosec"));
  QCOMPARE(third.rom.signatureSource, QStringLiteral("TOSEC"));

  QCOMPARE(reply.metadata.size(), 2);
  const MetadataLink &igdb = reply.metadata.at(0);
  QCOMPARE(igdb.source, QStringLiteral("IGDB"));
  QCOMPARE(igdb.id, QStringLiteral("example-quest"));
  QCOMPARE(igdb.immutableId, QStringLiteral("1942"));
  QCOMPARE(igdb.status, QStringLiteral("Mapped"));
  QCOMPARE(igdb.matchMethod, QStringLiteral("Automatic"));
  QCOMPARE(igdb.link, QStringLiteral("https://example.invalid/igdb/example-quest"));
  const MetadataLink &other = reply.metadata.at(1);
  QCOMPARE(other.source, QStringLiteral("TheGamesDb"));
  QCOMPARE(other.id, QStringLiteral("88"));
  QCOMPARE(other.immutableId, QStringLiteral("88"));
  QCOMPARE(other.status, QStringLiteral("NotMapped"));
  QCOMPARE(other.matchMethod, QStringLiteral("NoMatch"));
  QCOMPARE(other.link, QStringLiteral("https://example.invalid/tgdb/88"));
}

void TestHasheousLookupResponse::ids_data() {
  QTest::addColumn<QByteArray>("json");
  QTest::addColumn<QString>("expected");
  QTest::newRow("string") << QByteArray(R"("1942")") << "1942";
  QTest::newRow("integer") << QByteArray("1942") << "1942";
  QTest::newRow("zero") << QByteArray("0") << "0";
  QTest::newRow("one") << QByteArray("1") << "1";
  QTest::newRow("negative") << QByteArray("-7") << "-7";
  QTest::newRow("slug") << QByteArray(R"("example-quest")") << "example-quest";
  QTest::newRow("leading zeros") << QByteArray(R"("007")") << "007";
  QTest::newRow("empty string") << QByteArray(R"("")") << "";
  // Seven digits and up are where a detour through double prints an exponent,
  // and 2^53 + 1 is the first integer a double cannot hold.
  QTest::newRow("ten million") << QByteArray("10000000") << "10000000";
  QTest::newRow("beyond double") << QByteArray("9007199254740993") << "9007199254740993";
  QTest::newRow("qint64 max") << QByteArray("9223372036854775807") << "9223372036854775807";
  // No exact qint64: empty, never a rounded and therefore wrong id.
  QTest::newRow("beyond qint64") << QByteArray("18446744073709551615") << "";
  QTest::newRow("fraction") << QByteArray("19.42") << "";
  QTest::newRow("null") << QByteArray("null") << "";
  QTest::newRow("bool") << QByteArray("true") << "";
  QTest::newRow("array") << QByteArray("[1942]") << "";
  QTest::newRow("object") << QByteArray(R"({"id":1942})") << "";
}

void TestHasheousLookupResponse::ids() {
  QFETCH(QByteArray, json);
  QFETCH(QString, expected);
  const Reply reply = parsed(replyWithValue(json));
  QCOMPARE(reply.signatures.size(), 1);
  QCOMPARE(reply.signatures.at(0).game.id, expected);
  QCOMPARE(reply.metadata.size(), 1);
  QCOMPARE(reply.metadata.at(0).id, expected);
  QCOMPARE(reply.metadata.at(0).immutableId, expected);
}

void TestHasheousLookupResponse::romSize_data() {
  QTest::addColumn<QByteArray>("json");
  QTest::addColumn<qint64>("expected");
  QTest::newRow("number") << QByteArray("1048576") << qint64(1048576);
  QTest::newRow("numeric string") << QByteArray(R"("1048576")") << qint64(1048576);
  QTest::newRow("zero") << QByteArray("0") << qint64(0);
  QTest::newRow("zero string") << QByteArray(R"("0")") << qint64(0);
  QTest::newRow("above 4 GiB") << QByteArray("8589934593") << qint64(8589934593);
  QTest::newRow("string above 4 GiB") << QByteArray(R"("8589934593")") << qint64(8589934593);
  QTest::newRow("null") << QByteArray("null") << qint64(-1);
  QTest::newRow("bool") << QByteArray("true") << qint64(-1);
  QTest::newRow("array") << QByteArray("[1]") << qint64(-1);
  QTest::newRow("object") << QByteArray("{}") << qint64(-1);
  QTest::newRow("negative") << QByteArray("-5") << qint64(-1);
  QTest::newRow("negative string") << QByteArray(R"("-5")") << qint64(-1);
  QTest::newRow("fraction") << QByteArray("10.5") << qint64(-1);
  QTest::newRow("beyond qint64") << QByteArray("18446744073709551615") << qint64(-1);
  QTest::newRow("string beyond qint64") << QByteArray(R"("18446744073709551615")") << qint64(-1);
  QTest::newRow("empty string") << QByteArray(R"("")") << qint64(-1);
  QTest::newRow("text") << QByteArray(R"("1024 bytes")") << qint64(-1);
  QTest::newRow("grouped digits") << QByteArray(R"("1,024")") << qint64(-1);
}

void TestHasheousLookupResponse::romSize() {
  QFETCH(QByteArray, json);
  QFETCH(qint64, expected);
  const Reply reply = parsed(replyWithValue(json));
  QCOMPARE(reply.signatures.size(), 1);
  QCOMPARE(reply.signatures.at(0).rom.size, expected);
}

void TestHasheousLookupResponse::absentRomSizeIsMinusOne() {
  const Reply reply = parsed(R"({"signatures":{"S":[{"rom":{"name":"a.bin"}},{"game":{}}]}})");
  QCOMPARE(reply.signatures.size(), 2);
  QCOMPARE(reply.signatures.at(0).rom.name, QStringLiteral("a.bin"));
  QCOMPARE(reply.signatures.at(0).rom.size, qint64(-1));
  // No rom object at all.
  QCOMPARE(reply.signatures.at(1).rom.size, qint64(-1));
}

void TestHasheousLookupResponse::unusableFieldsStayEmpty_data() {
  QTest::addColumn<QByteArray>("body");
  const auto everyField = [](const QByteArray &v) -> QByteArray {
    return R"({"name":)" + v + R"(,"signatures":{"S":[{"game":{"name":)" + v +
           R"(,"description":)" + v + R"(,"system":)" + v + R"(,"id":)" + v +
           R"(},"rom":{"name":)" + v + R"(,"size":)" + v + R"(,"crc":)" + v + R"(,"md5":)" + v +
           R"(,"sha1":)" + v + R"(,"sha256":)" + v + R"(,"signatureSource":)" + v +
           R"(}}]},"metadata":[{"source":)" + v + R"(,"id":)" + v + R"(,"immutableId":)" + v +
           R"(,"status":)" + v + R"(,"matchMethod":)" + v + R"(,"link":)" + v + "}]}";
  };
  QTest::newRow("null") << everyField("null");
  QTest::newRow("bool") << everyField("true");
  QTest::newRow("fraction") << everyField("1.5");
  QTest::newRow("array") << everyField(R"(["x"])");
  QTest::newRow("object") << everyField(R"({"x":"y"})");
  QTest::newRow("absent") << QByteArray(
      R"({"signatures":{"S":[{"game":{},"rom":{}}]},"metadata":[{}]})");
  QTest::newRow("game and rom absent")
      << QByteArray(R"({"signatures":{"S":[{}]},"metadata":[{}]})");
  QTest::newRow("game and rom null")
      << QByteArray(R"({"signatures":{"S":[{"game":null,"rom":null}]},"metadata":[{}]})");
  QTest::newRow("game and rom wrongly typed")
      << QByteArray(R"({"signatures":{"S":[{"game":"x","rom":["x"]}]},"metadata":[{}]})");
}

void TestHasheousLookupResponse::unusableFieldsStayEmpty() {
  QFETCH(QByteArray, body);
  const Reply reply = parsed(body);
  QCOMPARE(reply.name, QString());
  QCOMPARE(reply.signatures.size(), 1);
  const Signature &signature = reply.signatures.at(0);
  QCOMPARE(signature.source, QStringLiteral("S"));
  QCOMPARE(signature.game.name, QString());
  QCOMPARE(signature.game.description, QString());
  QCOMPARE(signature.game.system, QString());
  QCOMPARE(signature.game.id, QString());
  QCOMPARE(signature.rom.name, QString());
  QCOMPARE(signature.rom.size, qint64(-1));
  QCOMPARE(signature.rom.crc, QString());
  QCOMPARE(signature.rom.md5, QString());
  QCOMPARE(signature.rom.sha1, QString());
  QCOMPARE(signature.rom.sha256, QString());
  QCOMPARE(signature.rom.signatureSource, QString());
  QCOMPARE(reply.metadata.size(), 1);
  const MetadataLink &link = reply.metadata.at(0);
  QCOMPARE(link.source, QString());
  QCOMPARE(link.id, QString());
  QCOMPARE(link.immutableId, QString());
  QCOMPARE(link.status, QString());
  QCOMPARE(link.matchMethod, QString());
  QCOMPARE(link.link, QString());
}

void TestHasheousLookupResponse::unusableContainersAreEmpty_data() {
  QTest::addColumn<QByteArray>("json");
  QTest::newRow("null") << QByteArray("null");
  QTest::newRow("bool") << QByteArray("false");
  QTest::newRow("number") << QByteArray("3");
  QTest::newRow("string") << QByteArray(R"("x")");
  QTest::newRow("empty array") << QByteArray("[]");
  QTest::newRow("empty object") << QByteArray("{}");
}

void TestHasheousLookupResponse::unusableContainersAreEmpty() {
  QFETCH(QByteArray, json);
  // The name beside the unusable containers still arrives.
  const Reply reply =
      parsed(R"({"name":"Kept","signatures":)" + json + R"(,"metadata":)" + json + "}");
  QCOMPARE(reply.name, QStringLiteral("Kept"));
  QVERIFY(reply.signatures.isEmpty());
  QVERIFY(reply.metadata.isEmpty());
}

void TestHasheousLookupResponse::badElementKeepsItsNeighbours() {
  for (const char *bad : {"null", "7", "\"text\"", "true", "[{\"game\":{\"name\":\"inner\"}}]"}) {
    const QByteArray element(bad);
    const Reply reply = parsed(R"({"signatures":{"S":[{"game":{"name":"one"}},)" + element +
                               R"(,{"game":{"name":"two"}}]},"metadata":[{"id":"1"},)" + element +
                               R"(,{"id":"2"}]})");
    QCOMPARE(reply.signatures.size(), 2);
    QCOMPARE(reply.signatures.at(0).game.name, QStringLiteral("one"));
    QCOMPARE(reply.signatures.at(1).game.name, QStringLiteral("two"));
    QCOMPARE(reply.metadata.size(), 2);
    QCOMPARE(reply.metadata.at(0).id, QStringLiteral("1"));
    QCOMPARE(reply.metadata.at(1).id, QStringLiteral("2"));
  }
}

void TestHasheousLookupResponse::badSourceKeepsItsNeighbours() {
  const Reply reply = parsed(R"({"signatures":{
    "A":[{"game":{"system":"one"}}],
    "B":null,
    "C":{"game":{"system":"not in an array"}},
    "D":[],
    "E":[{"game":{"system":"two"}}]}})");
  QCOMPARE(reply.signatures.size(), 2);
  QCOMPARE(reply.signatures.at(0).source, QStringLiteral("A"));
  QCOMPARE(reply.signatures.at(0).game.system, QStringLiteral("one"));
  QCOMPARE(reply.signatures.at(1).source, QStringLiteral("E"));
  QCOMPARE(reply.signatures.at(1).game.system, QStringLiteral("two"));
}

void TestHasheousLookupResponse::stringsAreCopiedVerbatim() {
  // Case, surrounding whitespace, a newline, markup and non-ASCII all survive.
  const Reply reply = parsed(R"({"name":" Pok\u00e9mon\n&amp; <b>Co</b> ","signatures":{" s ":[
    {"game":{"id":" 12 "},"rom":{"sha1":" Da39A3 "}}]},
    "metadata":[{"source":" IGDB ","id":"1\n2"}]})");
  QCOMPARE(reply.name, QStringLiteral(" Pok\u00e9mon\n&amp; <b>Co</b> "));
  QCOMPARE(reply.signatures.size(), 1);
  QCOMPARE(reply.signatures.at(0).source, QStringLiteral(" s "));
  QCOMPARE(reply.signatures.at(0).game.id, QStringLiteral(" 12 "));
  QCOMPARE(reply.signatures.at(0).rom.sha1, QStringLiteral(" Da39A3 "));
  QCOMPARE(reply.metadata.size(), 1);
  QCOMPARE(reply.metadata.at(0).source, QStringLiteral(" IGDB "));
  QCOMPARE(reply.metadata.at(0).id, QStringLiteral("1\n2"));
}

void TestHasheousLookupResponse::metadataLinksFromSource() {
  using HasheousLookupResponse::metadataLinksFrom;
  // "IGDBv2" contains the name asked for, and the last link has no source.
  const Reply reply = parsed(R"({"metadata":[
    {"source":"IGDB","id":3},
    {"source":"TheGamesDb","id":9},
    {"source":"igdb","id":1},
    {"source":"IGDBv2","id":8},
    {"source":"Igdb","id":2},
    {"id":7}]})");
  for (const QString &name :
       {QStringLiteral("IGDB"), QStringLiteral("igdb"), QStringLiteral("iGdB")}) {
    const QList<MetadataLink> links = metadataLinksFrom(reply, name);
    QCOMPARE(links.size(), 3);
    QCOMPARE(links.at(0).id, QStringLiteral("3"));
    QCOMPARE(links.at(1).id, QStringLiteral("1"));
    QCOMPARE(links.at(2).id, QStringLiteral("2"));
    // The link keeps the source as the reply wrote it.
    QCOMPARE(links.at(1).source, QStringLiteral("igdb"));
  }
  QVERIFY(metadataLinksFrom(reply, QStringLiteral("RetroAchievements")).isEmpty());
  QVERIFY(metadataLinksFrom(reply, QStringLiteral("IGD")).isEmpty());
  QVERIFY(metadataLinksFrom(reply, QString()).isEmpty());
  QVERIFY(metadataLinksFrom(Reply{}, QStringLiteral("IGDB")).isEmpty());
}

void TestHasheousLookupResponse::emptyReplyIsSuccess_data() {
  QTest::addColumn<QByteArray>("body");
  QTest::newRow("empty object") << QByteArray("{}");
  QTest::newRow("surrounding whitespace") << QByteArray("\r\n {} \n");
  QTest::newRow("empty containers") << QByteArray(R"({"signatures":{},"metadata":[]})");
  QTest::newRow("unknown fields only") << QByteArray(R"({"title":"Not Found","status":404})");
}

void TestHasheousLookupResponse::emptyReplyIsSuccess() {
  QFETCH(QByteArray, body);
  const auto result = HasheousLookupResponse::parseBody(body);
  QVERIFY(result.isOk());
  QCOMPARE(result.value().name, QString());
  QVERIFY(result.value().signatures.isEmpty());
  QVERIFY(result.value().metadata.isEmpty());
}

void TestHasheousLookupResponse::malformedBodyIsAnError_data() {
  QTest::addColumn<QByteArray>("body");
  QTest::newRow("null bytes") << QByteArray();
  QTest::newRow("empty") << QByteArray("");
  QTest::newRow("whitespace") << QByteArray(" \r\n\t");
  QTest::newRow("html") << QByteArray("<html>BODY-MARKER</html>");
  QTest::newRow("text") << QByteArray("BODY-MARKER");
  QTest::newRow("truncated") << QByteArray(R"({"name":"BODY-MARKER","signatures":{"S":[)");
  QTest::newRow("truncated in a string") << QByteArray(R"({"name":"BODY-MARKER)");
  QTest::newRow("missing comma") << QByteArray(R"({"name":"BODY-MARKER" "id":1})");
  QTest::newRow("garbage at end") << QByteArray(R"({"name":"x"} BODY-MARKER)");
  QTest::newRow("invalid utf-8") << QByteArray("{\"name\":\"BODY-MARKER\xff\"}");
  QTest::newRow("top-level array") << QByteArray(R"([{"name":"BODY-MARKER"}])");
  QTest::newRow("top-level string") << QByteArray(R"("BODY-MARKER")");
  QTest::newRow("top-level number") << QByteArray("404");
  QTest::newRow("top-level null") << QByteArray("null");
}

void TestHasheousLookupResponse::malformedBodyIsAnError() {
  QFETCH(QByteArray, body);
  const auto result = HasheousLookupResponse::parseBody(body);
  QVERIFY(result.isError());
  QVERIFY(result.hasErrorCode(ErrorCode::NetworkRequestFailed));
  QVERIFY(!result.error().message.isEmpty());
  // Neither the message nor any other text of the error carries the body.
  const QString text =
      result.error().message + result.error().details + result.error().userFacingSummary();
  QVERIFY2(!text.contains(QStringLiteral("BODY-MARKER")), qPrintable(text));
  const QString bodyText = QString::fromUtf8(body).trimmed();
  QVERIFY2(bodyText.isEmpty() || !text.contains(bodyText), qPrintable(text));
}

void TestHasheousLookupResponse::everyTruncationIsAnError() {
  // The reply ends with its closing brace, so no shorter prefix is complete.
  for (qsizetype length = 0; length < kFullReply.size(); ++length) {
    const auto result = HasheousLookupResponse::parseBody(kFullReply.left(length));
    QVERIFY2(result.hasErrorCode(ErrorCode::NetworkRequestFailed),
             qPrintable(QString::number(length)));
    QVERIFY(!result.error().userFacingSummary().contains(QStringLiteral("Example")));
  }
}

QTEST_MAIN(TestHasheousLookupResponse)
#include "test_hasheouslookupresponse.moc"
