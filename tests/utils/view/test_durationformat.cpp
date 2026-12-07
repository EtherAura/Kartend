/**
 * @file test_durationformat.cpp
 * @brief Unit tests for DurationFormat::formatDurationMs — the compact
 * "Ns" / M:SS / H:MM:SS formatter behind the scrape dialogs' Elapsed/ETA and
 * runtime text. Pins the unit transitions, sub-second truncation, the
 * no-wrap-at-24-hours behaviour and the em dash for non-positive input.
 */

#include "durationformat.h"
#include <QByteArray>
#include <QCoreApplication>
#include <QList>
#include <QPair>
#include <QScopeGuard>
#include <QTest>
#include <QTranslator>
#include <utility>

namespace {

// Deterministic in-memory translator: no .qm file, no host locale data.
// Answers "%1 sek" only for (context, "%1s") and records every lookup it
// receives so a test can tell whether the formatter asked at all.
class RecordingTranslator : public QTranslator {
public:
  explicit RecordingTranslator(QByteArray context) : m_context(std::move(context)) {}

  QString translate(const char *context, const char *sourceText,
                    const char *disambiguation = nullptr, int n = -1) const override {
    Q_UNUSED(disambiguation);
    Q_UNUSED(n);
    const QByteArray ctx(context);
    const QByteArray src(sourceText);
    m_calls.append(qMakePair(ctx, src));
    if (ctx == m_context && src == QByteArrayLiteral("%1s")) return QStringLiteral("%1 sek");
    return QString();
  }

  bool isEmpty() const override { return false; }

  QList<QPair<QByteArray, QByteArray>> &calls() const { return m_calls; }

private:
  QByteArray m_context;
  mutable QList<QPair<QByteArray, QByteArray>> m_calls;
};

} // namespace

class TestDurationFormat : public QObject {
  Q_OBJECT

private slots:
  void nonPositiveIsEmDash();
  void subSecondTruncatesToZeroSeconds();
  void secondsOnlyBelowOneMinute();
  void oneMinuteSwitchesToMinutesSeconds();
  void lastMinuteBeforeOneHour();
  void oneHourSwitchesToHoursMinutesSeconds();
  void hoursDoNotWrapAtOneDay();
  void secondsSuffixUsesDurationFormatContext();
  void translatorForOtherContextLeavesSecondsSuffix();
};

void TestDurationFormat::nonPositiveIsEmDash() {
  QCOMPARE(DurationFormat::formatDurationMs(0), QStringLiteral("—"));
  QCOMPARE(DurationFormat::formatDurationMs(-1), QStringLiteral("—"));
}

void TestDurationFormat::subSecondTruncatesToZeroSeconds() {
  // 999 ms is positive, so no em dash, but whole seconds truncate to 0.
  QCOMPARE(DurationFormat::formatDurationMs(999), QStringLiteral("0s"));
}

void TestDurationFormat::secondsOnlyBelowOneMinute() {
  QCOMPARE(DurationFormat::formatDurationMs(1999), QStringLiteral("1s"));
  QCOMPARE(DurationFormat::formatDurationMs(59999), QStringLiteral("59s"));
}

void TestDurationFormat::oneMinuteSwitchesToMinutesSeconds() {
  QCOMPARE(DurationFormat::formatDurationMs(60000), QStringLiteral("1:00"));
  QCOMPARE(DurationFormat::formatDurationMs(61000), QStringLiteral("1:01"));
}

void TestDurationFormat::lastMinuteBeforeOneHour() {
  QCOMPARE(DurationFormat::formatDurationMs(3599999), QStringLiteral("59:59"));
}

void TestDurationFormat::oneHourSwitchesToHoursMinutesSeconds() {
  QCOMPARE(DurationFormat::formatDurationMs(3600000), QStringLiteral("1:00:00"));
  QCOMPARE(DurationFormat::formatDurationMs(3661000), QStringLiteral("1:01:01"));
}

void TestDurationFormat::hoursDoNotWrapAtOneDay() {
  // 25 hours stays in H:MM:SS; there is no day unit.
  QCOMPARE(DurationFormat::formatDurationMs(90000000), QStringLiteral("25:00:00"));
}

void TestDurationFormat::secondsSuffixUsesDurationFormatContext() {
  // Kartend-zd2lw: only the seconds-only form goes through
  // QCoreApplication::translate("DurationFormat", "%1s"); the colon forms are
  // untranslated literals by design and must not look anything up.
  RecordingTranslator translator(QByteArrayLiteral("DurationFormat"));
  {
    QVERIFY(QCoreApplication::installTranslator(&translator));
    // Removes the translator even when a QCOMPARE/QVERIFY below returns early.
    const auto removeTranslator =
        qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });

    QCOMPARE(DurationFormat::formatDurationMs(5000), QStringLiteral("5 sek"));
    QVERIFY(translator.calls().contains(
        qMakePair(QByteArrayLiteral("DurationFormat"), QByteArrayLiteral("%1s"))));

    translator.calls().clear();
    QCOMPARE(DurationFormat::formatDurationMs(61000), QStringLiteral("1:01"));
    QCOMPARE(DurationFormat::formatDurationMs(3661000), QStringLiteral("1:01:01"));
    QVERIFY2(translator.calls().isEmpty(), "colon forms must not make a translation lookup");

    QCOMPARE(DurationFormat::formatDurationMs(0), QStringLiteral("—"));
  }
  // The guard already removed it: a second removal reports it was not installed.
  QVERIFY(!QCoreApplication::removeTranslator(&translator));
  QCOMPARE(DurationFormat::formatDurationMs(5000), QStringLiteral("5s"));
}

void TestDurationFormat::translatorForOtherContextLeavesSecondsSuffix() {
  RecordingTranslator translator(QByteArrayLiteral("Other"));
  {
    QVERIFY(QCoreApplication::installTranslator(&translator));
    const auto removeTranslator =
        qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });

    QCOMPARE(DurationFormat::formatDurationMs(5000), QStringLiteral("5s"));
    // It was installed and consulted, but under the DurationFormat context it
    // has no entry, so the source text is used.
    QVERIFY(translator.calls().contains(
        qMakePair(QByteArrayLiteral("DurationFormat"), QByteArrayLiteral("%1s"))));
  }
  QVERIFY(!QCoreApplication::removeTranslator(&translator));
  QCOMPARE(DurationFormat::formatDurationMs(5000), QStringLiteral("5s"));
}

QTEST_GUILESS_MAIN(TestDurationFormat)
#include "test_durationformat.moc"
