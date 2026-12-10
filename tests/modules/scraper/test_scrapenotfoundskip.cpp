/**
 * @file test_scrapenotfoundskip.cpp
 * @brief Scraper::shouldSuppressNotFoundLookup — whether a stored not-found
 * stamp drops an item's provider lookup (Kartend-bb8df).
 *
 * Pure decision, no DB: every row starts from a baseline that suppresses
 * (FillMissing, whole-collection run, 30-day window, same key, one day old)
 * and changes one input, so each condition is shown flipping the result on
 * its own. Ages are built in milliseconds so the "exactly N days" boundary
 * is exact.
 */

#include <QDateTime>
#include <QTest>
#include <QTimeZone>

#include <climits>
#include <optional>

#include "scrapenotfound.h"
#include "scrapeskipdecision.h"

using Scraper::NotFoundSuppressInputs;
using Scraper::RescrapeMode;

namespace {

constexpr qint64 kDay = 24LL * 60 * 60 * 1000;
const QString kKey = QStringLiteral("systemeid=4;crc=1A2B3C4D;romnom=Unknown Hack (J).sfc");

/// Fixed UTC "now" built without the Qt::TimeSpec constructor (Qt 6.4-safe).
QDateTime nowUtc() {
  return QDateTime(QDate(2026, 12, 10), QTime(14, 0, 0, 500), QTimeZone(0)).toUTC();
}

struct Row {
  RescrapeMode mode = RescrapeMode::FillMissing;
  bool whole = true;
  int retryDays = 30;
  bool hasStamp = true;
  QString stampKey = kKey;
  QDateTime missedAt = nowUtc().addMSecs(-kDay);
  QString currentKey = kKey;
  QDateTime now = nowUtc();
};

Row aged(int retryDays, qint64 ageMs) {
  Row r;
  r.retryDays = retryDays;
  r.missedAt = nowUtc().addMSecs(-ageMs);
  return r;
}

} // namespace

Q_DECLARE_METATYPE(Row)

class TestScrapeNotFoundSkip : public QObject {
  Q_OBJECT

private slots:
  void decision_data();
  void decision();
  void stampIdentityFieldsDoNotMatter();
};

void TestScrapeNotFoundSkip::decision_data() {
  QTest::addColumn<Row>("row");
  QTest::addColumn<bool>("expected");

  QTest::newRow("baseline FillMissing suppresses") << Row{} << true;

  // Each mode.
  {
    Row r;
    r.mode = RescrapeMode::Skip;
    QTest::newRow("mode Skip suppresses") << r << true;
    r.mode = RescrapeMode::Overwrite;
    QTest::newRow("mode Overwrite looks up") << r << false;
    r.mode = RescrapeMode::UpdateChanged;
    QTest::newRow("mode UpdateChanged looks up") << r << false;
    r.mode = static_cast<RescrapeMode>(99);
    QTest::newRow("unknown mode value looks up") << r << false;
  }

  // Run scope.
  {
    Row r;
    r.whole = false;
    QTest::newRow("specific-items run retries") << r << false;
    r.mode = RescrapeMode::Skip;
    QTest::newRow("specific-items run retries under Skip") << r << false;
  }

  // retryDays values.
  {
    Row r;
    r.retryDays = 0;
    QTest::newRow("retryDays 0 retries") << r << false;
    r.retryDays = -1;
    QTest::newRow("retryDays -1 retries") << r << false;
    r.retryDays = INT_MIN;
    QTest::newRow("retryDays INT_MIN retries") << r << false;
    r.missedAt = nowUtc();
    r.retryDays = 0;
    QTest::newRow("retryDays 0 with zero age retries") << r << false;
  }

  // Age boundaries for N = 1, 30, 365.
  for (const int n : {1, 30, 365}) {
    const QByteArray p = QByteArray("retryDays ") + QByteArray::number(n);
    QTest::newRow((p + " age 0").constData()) << aged(n, 0) << true;
    QTest::newRow((p + " age just under N days").constData()) << aged(n, n * kDay - 1) << true;
    QTest::newRow((p + " age exactly N days retries").constData()) << aged(n, n * kDay) << false;
    QTest::newRow((p + " age just over N days retries").constData())
        << aged(n, n * kDay + 1) << false;
  }
  QTest::newRow("retryDays 1 age 2 days retries") << aged(1, 2 * kDay) << false;
  QTest::newRow("retryDays 365 age 364 days suppresses") << aged(365, 364 * kDay) << true;
  // No int overflow in retryDays * 24 h.
  QTest::newRow("retryDays INT_MAX age 10 years suppresses") << aged(INT_MAX, 3650 * kDay) << true;

  // Lookup key.
  {
    Row r;
    r.currentKey = QStringLiteral("systemeid=4;crc=FFFFFFFF;romnom=Unknown Hack (J).sfc");
    QTest::newRow("changed key retries") << r << false;
    r.currentKey = kKey + QStringLiteral(";md5=00");
    QTest::newRow("longer key containing stamp key retries") << r << false;
    r.currentKey = kKey.left(kKey.size() - 1);
    QTest::newRow("stamp key containing current key retries") << r << false;
    r.currentKey = kKey.toUpper();
    QTest::newRow("key differing only in case retries") << r << false;
    r.currentKey = kKey + QLatin1Char('\n');
    QTest::newRow("key with trailing newline retries") << r << false;
    r.currentKey = QString();
    QTest::newRow("empty current key retries") << r << false;
    r.stampKey = QString();
    QTest::newRow("empty current and stamp keys retry") << r << false;
    r.currentKey = QStringLiteral("");
    QTest::newRow("empty-literal current and null stamp key retry") << r << false;
  }
  {
    Row r;
    r.stampKey = QString();
    QTest::newRow("empty stamp key with real current key retries") << r << false;
  }
  {
    // A newline inside an identical key is still an exact match.
    Row r;
    r.stampKey = QStringLiteral("crc=1\nromnom=a.sfc");
    r.currentKey = QStringLiteral("crc=1\nromnom=a.sfc");
    QTest::newRow("identical key with embedded newline suppresses") << r << true;
  }

  // Stamp presence and validity.
  {
    Row r;
    r.hasStamp = false;
    QTest::newRow("no stamp looks up") << r << false;
  }
  {
    Row r;
    r.missedAt = QDateTime();
    QTest::newRow("invalid missedAt retries") << r << false;
  }
  {
    Row r;
    r.now = QDateTime();
    QTest::newRow("invalid now retries") << r << false;
  }

  // Future-dated stamps.
  {
    Row r;
    r.missedAt = nowUtc().addMSecs(1);
    QTest::newRow("stamp 1 ms in the future retries") << r << false;
    r.missedAt = nowUtc().addDays(1);
    QTest::newRow("stamp 1 day in the future retries") << r << false;
    r.missedAt = nowUtc().addYears(5);
    r.retryDays = INT_MAX;
    QTest::newRow("stamp years in the future retries even with huge window") << r << false;
  }

  // Offsets: the same instants expressed in other zones decide alike.
  {
    const QTimeZone tokyo(9 * 3600);
    const QTimeZone newYork(-5 * 3600);
    Row r;
    r.retryDays = 1;
    r.missedAt = nowUtc().addMSecs(-(kDay - 1)).toTimeZone(tokyo);
    r.now = nowUtc().toTimeZone(newYork);
    QTest::newRow("offset times just under 1 day suppress") << r << true;
    r.missedAt = nowUtc().addMSecs(-kDay).toTimeZone(tokyo);
    QTest::newRow("offset times exactly 1 day retry") << r << false;
    // Wall clock of now (-05:00) reads earlier than missedAt's (+09:00), yet
    // missedAt is the earlier instant: must not read as future-dated.
    r.missedAt = nowUtc().addMSecs(-60 * 60 * 1000).toTimeZone(tokyo);
    QTest::newRow("offset times one hour apart suppress") << r << true;
    // Same instant in both zones: age 0, suppresses.
    r.missedAt = nowUtc().toTimeZone(tokyo);
    QTest::newRow("offset times same instant suppress") << r << true;
    // missedAt later as an instant although its wall clock reads earlier.
    r.missedAt = nowUtc().addMSecs(1).toTimeZone(newYork);
    r.now = nowUtc().toTimeZone(tokyo);
    QTest::newRow("offset stamp 1 ms in the future retries") << r << false;
  }
  {
    // Local-time spec values are compared as instants too.
    Row r;
    r.retryDays = 1;
    r.missedAt = nowUtc().addMSecs(-(kDay - 1)).toLocalTime();
    QTest::newRow("local-time missedAt just under 1 day suppresses") << r << true;
    r.missedAt = nowUtc().addMSecs(-kDay).toLocalTime();
    r.now = nowUtc().toLocalTime();
    QTest::newRow("local-time both exactly 1 day retries") << r << false;
  }
}

void TestScrapeNotFoundSkip::decision() {
  QFETCH(Row, row);
  QFETCH(bool, expected);

  NotFoundSuppressInputs in;
  in.mode = row.mode;
  in.wholeCollectionRun = row.whole;
  in.retryDays = row.retryDays;
  if (row.hasStamp) {
    ScrapeNotFoundStore::Stamp s;
    s.collectionUuid = QStringLiteral("uuid-a");
    s.path = QStringLiteral("/roms/snes/Unknown Hack (J).sfc");
    s.provider = QStringLiteral("screenscraper");
    s.lookupKey = row.stampKey;
    s.missedAt = row.missedAt;
    in.stamp = s;
  }
  in.currentLookupKey = row.currentKey;
  in.now = row.now;

  QCOMPARE(Scraper::shouldSuppressNotFoundLookup(in), expected);
}

void TestScrapeNotFoundSkip::stampIdentityFieldsDoNotMatter() {
  // The caller loads the stamp for (collection, path, provider); the decision
  // reads only lookupKey and missedAt, so empty identity fields change nothing.
  NotFoundSuppressInputs in;
  in.mode = RescrapeMode::FillMissing;
  in.wholeCollectionRun = true;
  in.retryDays = 7;
  ScrapeNotFoundStore::Stamp s;
  s.lookupKey = kKey;
  s.missedAt = nowUtc().addDays(-3);
  in.stamp = s;
  in.currentLookupKey = kKey;
  in.now = nowUtc();
  QVERIFY(Scraper::shouldSuppressNotFoundLookup(in));

  // Default-constructed inputs never suppress.
  QVERIFY(!Scraper::shouldSuppressNotFoundLookup(NotFoundSuppressInputs{}));
}

QTEST_GUILESS_MAIN(TestScrapeNotFoundSkip)
#include "test_scrapenotfoundskip.moc"
