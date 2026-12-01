// Wikimedia User-Agent pin (Kartend-ylm86). Wikimedia's robot policy asks
// every client for a descriptive User-Agent that names the tool and a way to
// reach its maintainers. This drives the real WikidataLogoProvider offline —
// its Wikidata search / entity / labels hops, the Wikipedia summary hop and
// the Wikimedia Commons file fetches — and captures each outgoing request at
// ProviderBase's fetch seam, i.e. exactly the URL + raw headers production
// hands to HttpClient::get (which applies them verbatim; see
// test_httpclient.cpp). Every captured User-Agent must name Kartend, carry
// this build's version (from the VERSION file, via CMake) and the canonical
// project URL, and no personal email. The test never sets the header itself.
#include <optional>

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QUrl>

#include "collection/collectionconfig.h"
#include "providerbase.h"
#include "wikidatalogoprovider.h"

#ifndef KARTEND_TEST_EXPECTED_VERSION
#error "KARTEND_TEST_EXPECTED_VERSION must be defined by the test's CMake registration"
#endif

namespace {

const QString kProjectUrl = QStringLiteral("https://github.com/EtherAura/Kartend");

QString expectedVersion() {
  return QString::fromLatin1(KARTEND_TEST_EXPECTED_VERSION);
}

struct CapturedRequest {
  QUrl url;
  Scraper::HttpClient::RawHeaders headers;
};

/// Empty when @p headers carry exactly one User-Agent that names Kartend with
/// exactly @p version as its product version, lists @p projectUrl in its
/// comment, and holds no email or line break; otherwise why not.
QString userAgentProblem(const Scraper::HttpClient::RawHeaders &headers, const QString &version,
                         const QString &projectUrl) {
  if (version.trimmed().isEmpty()) return QStringLiteral("expected version is empty");
  QList<QByteArray> values;
  for (const auto &header : headers) {
    // Header names are case-insensitive on the wire.
    if (header.first.toLower() == QByteArrayLiteral("user-agent")) values.append(header.second);
  }
  if (values.isEmpty()) return QStringLiteral("no User-Agent header");
  if (values.size() > 1) return QStringLiteral("%1 User-Agent headers").arg(values.size());
  const QString ua = QString::fromUtf8(values.first());
  if (ua.trimmed().isEmpty()) return QStringLiteral("empty User-Agent");
  if (ua.contains(QLatin1Char('\n')) || ua.contains(QLatin1Char('\r'))) {
    return QStringLiteral("line break in User-Agent: %1").arg(ua);
  }
  // Product token must be exactly Kartend/<version>: a longer version that
  // merely contains the expected one (0.0.250 vs 0.0.25) is a mismatch.
  const QString product = ua.section(QLatin1Char(' '), 0, 0);
  if (product != QStringLiteral("Kartend/%1").arg(version)) {
    return QStringLiteral("product token '%1' is not Kartend/%2 in: %3").arg(product, version, ua);
  }
  // The project URL must be a whole element of the parenthesised comment, not
  // a prefix of some other address (a fork, a sub-path).
  const qsizetype open = ua.indexOf(QLatin1Char('('));
  const qsizetype close = ua.indexOf(QLatin1Char(')'), open + 1);
  if (open < 0 || close < 0) return QStringLiteral("no (comment) in User-Agent: %1").arg(ua);
  const QStringList parts = ua.mid(open + 1, close - open - 1).split(QLatin1Char(';'));
  bool hasUrl = false;
  for (const QString &part : parts) {
    if (part.trimmed() == projectUrl) hasUrl = true;
  }
  if (!hasUrl) return QStringLiteral("project URL %1 missing from: %2").arg(projectUrl, ua);
  if (ua.contains(QLatin1Char('@')) ||
      ua.contains(QStringLiteral("mailto:"), Qt::CaseInsensitive)) {
    return QStringLiteral("email address in User-Agent: %1").arg(ua);
  }
  return {};
}

bool isWikimediaHost(const QString &host) {
  for (const char *suffix : {"wikidata.org", "wikimedia.org", "wikipedia.org"}) {
    const QString s = QString::fromLatin1(suffix);
    if (host == s || host.endsWith(QLatin1Char('.') + s)) return true;
  }
  return false;
}

} // namespace

class TestWikimediaUserAgent : public QObject {
  Q_OBJECT
private slots:
  void cleanup();
  void checker_rejectsDeficientHeaders();
  void wikidataAndCommonsRequests_sendKartendUserAgent();
};

void TestWikimediaUserAgent::cleanup() {
  ProviderBase::setFetchFunctionForTesting({});
}

void TestWikimediaUserAgent::checker_rejectsDeficientHeaders() {
  // The checker itself must not pass a generic, empty or near-miss header,
  // otherwise the production assertions below would prove nothing.
  const QString v = expectedVersion();
  QVERIFY(!v.isEmpty());
  const auto ua = [](const QString &value) {
    return Scraper::HttpClient::RawHeaders{{QByteArrayLiteral("User-Agent"), value.toUtf8()}};
  };
  const QString good = QStringLiteral("Kartend/%1 (%2)").arg(v, kProjectUrl);
  QCOMPARE(userAgentProblem(ua(good), v, kProjectUrl), QString());
  // Header name case on the wire does not matter.
  QCOMPARE(userAgentProblem({{QByteArrayLiteral("user-agent"), good.toUtf8()}}, v, kProjectUrl),
           QString());

  const QList<Scraper::HttpClient::RawHeaders> bad = {
      {},                                                              // no header at all
      {{QByteArrayLiteral("Accept"), QByteArrayLiteral("*/*")}},       // other headers only
      ua(QString()),                                                   // empty value
      ua(QStringLiteral("   ")),                                       // blank value
      ua(QStringLiteral("Mozilla/5.0")),                               // generic browser UA
      ua(QStringLiteral("Qt/6.4.2")),                                  // generic toolkit UA
      ua(QStringLiteral("Kartend (%1)").arg(kProjectUrl)),             // no version
      ua(QStringLiteral("Kartend/0.0.0-wrong (%1)").arg(kProjectUrl)), // wrong version
      ua(QStringLiteral("Kartend/%1 (%2)").arg(v + QStringLiteral("0"), kProjectUrl)), // longer
      ua(QStringLiteral("Kartend/%1").arg(v)),                                         // no URL
      ua(QStringLiteral("Kartend/%1 (%2-fork)").arg(v, kProjectUrl)),                  // other URL
      ua(QStringLiteral("Kartend/%1 (%2/sub)").arg(v, kProjectUrl)),                   // sub-path
      ua(QStringLiteral("Kartend/%1 (%2; someone@example.org)").arg(v, kProjectUrl)),  // email
      ua(QStringLiteral("Kartend/%1 (%2)\nX-Evil: 1").arg(v, kProjectUrl)),            // line break
      {{QByteArrayLiteral("User-Agent"), good.toUtf8()},
       {QByteArrayLiteral("User-Agent"), QByteArrayLiteral("Mozilla/5.0")}}, // duplicate
  };
  for (const auto &headers : bad) {
    QVERIFY2(!userAgentProblem(headers, v, kProjectUrl).isEmpty(),
             qPrintable(headers.isEmpty() ? QStringLiteral("<no headers>")
                                          : QString::fromUtf8(headers.first().second)));
  }
  // An empty expected version must never let a header pass.
  QVERIFY(!userAgentProblem(ua(QStringLiteral("Kartend/ (%1)").arg(kProjectUrl)), QString(),
                            kProjectUrl)
               .isEmpty());
}

void TestWikimediaUserAgent::wikidataAndCommonsRequests_sendKartendUserAgent() {
  QList<CapturedRequest> captured;
  ProviderBase::setFetchFunctionForTesting(
      [&captured](const QUrl &url, const Scraper::HttpClient::RawHeaders &headers,
                  Scraper::HttpClient::ResponseCallback cb, const QStringList &) {
        captured.append({url, headers});
        const QString s = url.toString();
        if (s.contains(QStringLiteral("wbsearchentities"))) {
          cb(QByteArrayLiteral(R"({"search":[{"id":"Q900001"}]})"));
        } else if (s.contains(QStringLiteral("ids=Q900001"))) {
          // Logo + photo (two Commons files), a manufacturer (labels hop) and
          // an enwiki sitelink (Wikipedia summary hop): every Wikimedia hop.
          cb(QByteArrayLiteral(R"({"entities":{"Q900001":{
            "descriptions":{"en":{"value":"example console"}},
            "sitelinks":{"enwiki":{"title":"Example Console"}},
            "claims":{
              "P154":[{"mainsnak":{"datavalue":{"value":"Example logo.svg"}}}],
              "P18":[{"mainsnak":{"datavalue":{"value":"Example-Console.jpg"}}}],
              "P176":[{"mainsnak":{"datavalue":{"value":{"id":"Q900002"}}}}]
            }}}})"));
        } else if (s.contains(QStringLiteral("Q900002"))) {
          cb(QByteArrayLiteral(R"({"entities":{"Q900002":{"labels":{"en":{"value":"Maker"}}}}})"));
        } else if (url.host() == QStringLiteral("en.wikipedia.org")) {
          cb(QByteArrayLiteral(R"({"type":"standard","extract":"An example console."})"));
        } else if (url.host() == QStringLiteral("commons.wikimedia.org")) {
          cb(QByteArrayLiteral("<svg/>"));
        } else {
          cb(ErrorUtils::ErrorContext::error(ErrorUtils::ErrorCode::RemoteResourceNotFound,
                                             QStringLiteral("unexpected fetch: %1").arg(s),
                                             QStringLiteral("test")));
        }
      });

  CollectionConfig cfg;
  cfg.name = QStringLiteral("Example Console");
  cfg.type = QStringLiteral("Games");
  WikidataLogoProvider provider([&cfg]() -> const CollectionConfig * { return &cfg; });
  Scraper::EntityScrapeTarget target;
  target.type = Scraper::ScrapeEntityType::Collection;
  target.identity = QStringLiteral("uuid-example");

  std::optional<ErrorUtils::Result<Scraper::ScrapedItem>> result;
  provider.fetchEntity(
      target, [&result](const ErrorUtils::Result<Scraper::ScrapedItem> &r) { result = r; });
  QVERIFY(result.has_value());
  QVERIFY2(result->isOk(), qPrintable(result->isError() ? result->error().message : QString()));

  // The Commons downloads go through the provider's own media fetch, with
  // the URLs the provider itself built from the entity's claims.
  const QList<Scraper::MediaAsset> media = result->value().media;
  QCOMPARE(media.size(), 2);
  int mediaDelivered = 0;
  for (const Scraper::MediaAsset &asset : media) {
    QCOMPARE(asset.url.host(), QStringLiteral("commons.wikimedia.org"));
    provider.fetchMediaBytes(asset.url, [&mediaDelivered](ErrorUtils::Result<QByteArray> bytes) {
      if (bytes.isOk()) ++mediaDelivered;
    });
  }
  QCOMPARE(mediaDelivered, 2);

  // Every request the provider sent — and each Wikimedia service at least
  // once, so an empty capture can't pass vacuously.
  int wikidata = 0;
  int wikipedia = 0;
  int commons = 0;
  for (const CapturedRequest &req : captured) {
    const QString host = req.url.host();
    QVERIFY2(isWikimediaHost(host), qPrintable(req.url.toString()));
    if (host == QStringLiteral("www.wikidata.org")) ++wikidata;
    if (host == QStringLiteral("en.wikipedia.org")) ++wikipedia;
    if (host == QStringLiteral("commons.wikimedia.org")) ++commons;
    const QString problem = userAgentProblem(req.headers, expectedVersion(), kProjectUrl);
    QVERIFY2(problem.isEmpty(),
             qPrintable(QStringLiteral("%1: %2").arg(req.url.toString(), problem)));
  }
  QVERIFY2(wikidata >= 3, qPrintable(QString::number(wikidata))); // search, entity, labels
  QCOMPARE(wikipedia, 1);
  QCOMPARE(commons, 2);
}

QTEST_MAIN(TestWikimediaUserAgent)
#include "test_wikimedia_user_agent.moc"
