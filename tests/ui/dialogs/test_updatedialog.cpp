#include "../../support/updatenetwork.h"
#include "updatedialog.h"
#include "updateservice.h"

#include <QCheckBox>
#include <QDateTime>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

namespace {
using State = UpdateService::State;

QPushButton *checkButton(UpdateDialog &dialog) {
  for (auto *button : dialog.findChildren<QPushButton *>()) {
    if (button->text() == QStringLiteral("Check Now")) return button;
  }
  return nullptr;
}

const auto kCurrent =
    QByteArrayLiteral(R"({"tag_name":"v1.0.0","draft":false,"prerelease":false})");
const auto kNew = QByteArrayLiteral(R"({"tag_name":"v1.0.1","draft":false,"prerelease":false})");
} // namespace

class TestUpdateDialog : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() { QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0")); }
  void manualCheckDoesNotOptIn();
  void automaticChecksAreThrottled();
  void updateInstructionsFitAfterCheck();
  void backgroundResult_data();
  void backgroundResult();
};

void TestUpdateDialog::manualCheckDoesNotOptIn() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QSettings settings(dir.filePath(QStringLiteral("updates.ini")), QSettings::IniFormat);
  UpdateNetwork network;
  UpdateService service({}, &network);
  UpdateDialog dialog(nullptr, &service, &settings);
  dialog.show();
  QCoreApplication::processEvents();
  auto *automatic = dialog.findChild<QCheckBox *>();
  QVERIFY(automatic);
  QVERIFY(!automatic->isChecked());
  QCOMPARE(network.requests, 0);
  auto *check = checkButton(dialog);
  QVERIFY(check);
  check->click();
  QCOMPARE(network.requests, 1);
  QVERIFY(check->isHidden());
  network.respond(kCurrent);
  QCOMPARE(service.state(), State::Current);
  QVERIFY(!automatic->isChecked());
  QVERIFY(!check->isHidden());
  check->click();
  dialog.reject();
  QVERIFY(network.reply->isFinished());
  QCOMPARE(service.state(), State::Idle);
  QVERIFY(!dialog.isVisible());
}

void TestUpdateDialog::updateInstructionsFitAfterCheck() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QSettings settings(dir.filePath(QStringLiteral("updates.ini")), QSettings::IniFormat);
  UpdateNetwork network;
  UpdateService service({}, &network);
  UpdateDialog dialog(nullptr, &service, &settings);
  dialog.show();
  QCoreApplication::processEvents();
  service.check();
  network.respond(kNew);
  QCoreApplication::processEvents();
  QLabel *message = nullptr;
  for (auto *label : dialog.findChildren<QLabel *>()) {
    if (label->text().contains(QStringLiteral("1.0.1"))) message = label;
  }
  QVERIFY(message);
  QVERIFY(message->wordWrap());
  QVERIFY(message->height() >= message->heightForWidth(message->width()));
}

void TestUpdateDialog::automaticChecksAreThrottled() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("updates.ini"));
  UpdateNetwork network;
  {
    QSettings settings(path, QSettings::IniFormat);
    UpdateService service({}, &network);
    UpdateDialog dialog(nullptr, &service, &settings);
    dialog.show();
    auto *automatic = dialog.findChild<QCheckBox *>();
    QVERIFY(automatic);
    automatic->click();
    QTRY_COMPARE(network.requests, 1);
    network.reply->finish(503);
    QCOMPARE(service.state(), State::Failed);
  }
  {
    QSettings settings(path, QSettings::IniFormat);
    UpdateService service({}, &network);
    UpdateDialog dialog(nullptr, &service, &settings);
    QCoreApplication::processEvents();
    QCOMPARE(network.requests, 1);
    auto *automatic = dialog.findChild<QCheckBox *>();
    QVERIFY(automatic);
    QVERIFY(automatic->isChecked());
    // Even a failed automatic check is throttled. Manual retry remains available.
    dialog.show();
    auto *check = checkButton(dialog);
    QVERIFY(check);
    check->click();
    QCOMPARE(network.requests, 2);
    network.respond(kCurrent);
    automatic->click();
    QVERIFY(!settings.value(QStringLiteral("Updates/automatic")).toBool());
  }
}

void TestUpdateDialog::backgroundResult_data() {
  QTest::addColumn<QByteArray>("body");
  QTest::addColumn<bool>("showUpdate");
  QTest::newRow("current stays quiet") << kCurrent << false;
  QTest::newRow("failure stays quiet") << QByteArrayLiteral("invalid") << false;
  QTest::newRow("newer release") << kNew << true;
}

void TestUpdateDialog::backgroundResult() {
  QFETCH(QByteArray, body);
  QFETCH(bool, showUpdate);
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QSettings settings(dir.filePath(QStringLiteral("updates.ini")), QSettings::IniFormat);
  settings.setValue(QStringLiteral("Updates/automatic"), true);
  settings.setValue(QStringLiteral("Updates/lastCheck"),
                    QDateTime::currentSecsSinceEpoch() - 86401);
  UpdateNetwork network;
  UpdateService service({}, &network);
  UpdateDialog dialog(nullptr, &service, &settings);
  QVERIFY(!dialog.isVisible());
  QTRY_COMPARE(network.requests, 1);
  network.respond(body);
  QCOMPARE(dialog.isVisible(), showUpdate);
  QCOMPARE(network.requests, 1);
}

QTEST_MAIN(TestUpdateDialog)
#include "test_updatedialog.moc"
