#include "../../support/updatenetwork.h"
#include "updateservice.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_LINUX
#include <sys/stat.h>
#endif

namespace {
using namespace KartendUpdates;
using State = UpdateService::State;

const auto kImageName = QStringLiteral("Kartend-0.0.10-x86_64.AppImage");
const auto kImageHeader = QByteArrayLiteral("\x7f"
                                            "ELF\x02\x01\x01\x00"
                                            "AI\x02");
const auto kPayload = kImageHeader + QByteArrayLiteral("downloaded package");
#ifdef Q_OS_LINUX
const auto kOriginal = kImageHeader + QByteArrayLiteral("original image");
#endif

QJsonObject asset(const QString &name, const QByteArray &payload = kPayload) {
  const auto digest = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
  return {
      {QStringLiteral("name"), name},
      {QStringLiteral("state"), QStringLiteral("uploaded")},
      {QStringLiteral("size"), payload.size()},
      {QStringLiteral("digest"), QStringLiteral("sha256:") + QString::fromLatin1(digest)},
      {QStringLiteral("browser_download_url"), QStringLiteral("https://example.org/unrelated")}};
}

QByteArray metadata(const QString &tag = QStringLiteral("v0.0.10"), const QJsonArray &assets = {}) {
  return QJsonDocument(QJsonObject{{QStringLiteral("draft"), false},
                                   {QStringLiteral("prerelease"), false},
                                   {QStringLiteral("tag_name"), tag},
                                   {QStringLiteral("assets"), assets}})
      .toJson();
}

#ifdef Q_OS_LINUX
QByteArray readFile(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return {};
  return file.readAll();
}
#endif

} // namespace

class TestUpdateService : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() { QCoreApplication::setApplicationVersion(QStringLiteral("0.0.9")); }
  void acceptsOnlyStableVersions();
  void selectsOnlyVerifiedPlatformAssets();
  void redirectsStayOnGitHub();
  void checksAreBoundedAndCancellable();
#ifdef Q_OS_LINUX
  void replaceAppImage_data();
  void replaceAppImage();
#endif
};

void TestUpdateService::acceptsOnlyStableVersions() {
  for (const QString &tag :
       {QStringLiteral("0.0.10"), QStringLiteral("v0.0"), QStringLiteral("v1.2.3.4"),
        QStringLiteral("v0.0.10-beta"), QStringLiteral("v1.2.3/other"), QStringLiteral("v0.00.1"),
        QStringLiteral("v2.0.9999999999999")}) {
    QVERIFY(!parseRelease(metadata(tag), Package::Managed));
  }
  for (const auto &data :
       {QByteArrayLiteral("not JSON"), QByteArrayLiteral(R"({"tag_name":"v1.0.0"})"),
        QByteArrayLiteral(R"({"tag_name":"v1.0.0","draft":true,"prerelease":false})"),
        QByteArrayLiteral(R"({"tag_name":"v1.0.0","draft":false,"prerelease":true})")}) {
    QVERIFY(!parseRelease(data, Package::Managed));
  }
  UpdateNetwork network;
  UpdateService service({}, &network);
  service.check();
  network.respond(metadata());
  QCOMPARE(service.state(), State::Available);
  QCOMPARE(service.release().notesUrl(),
           QUrl(QStringLiteral("https://github.com/EtherAura/Kartend/releases/tag/v0.0.10")));
  service.download();
  QCOMPARE(network.requests, 1); // No self-install on a package-managed system.
  for (const auto &tag : {QStringLiteral("v0.0.9"), QStringLiteral("v0.0.8")}) {
    service.check();
    network.respond(metadata(tag));
    QCOMPARE(service.state(), State::Current);
  }
}

void TestUpdateService::selectsOnlyVerifiedPlatformAssets() {
  const auto installer = QStringLiteral("Kartend-0.0.10-windows-x64-setup.exe");
  const auto zip = QStringLiteral("Kartend-0.0.10-windows-x64.zip");
  const QByteArray json =
      metadata(QStringLiteral("v0.0.10"), {asset(kImageName + QStringLiteral(".sha256")),
                                           asset(zip), asset(kImageName), asset(installer)});
  const auto image = parseRelease(json, Package::AppImage);
  QVERIFY(image);
  QCOMPARE(image->downloadUrl(),
           QUrl(QStringLiteral("https://github.com/EtherAura/Kartend/releases/download/v0.0.10/"
                               "Kartend-0.0.10-x86_64.AppImage")));
  QCOMPARE(parseRelease(json, Package::WindowsInstaller)->fileName, installer);
  QCOMPARE(parseRelease(json, Package::WindowsPortable)->fileName, zip);
  QVERIFY(parseRelease(json, Package::Managed)->fileName.isEmpty());
  QVERIFY(parseRelease(metadata(), Package::AppImage)->fileName.isEmpty());

  auto invalid = asset(kImageName);
  invalid.insert(QStringLiteral("size"), 1024 * 1024 * 1024);
  QVERIFY(parseRelease(metadata(QStringLiteral("v0.0.10"), {invalid}), Package::AppImage)
              ->fileName.isEmpty());
  invalid = asset(kImageName);
  invalid.insert(QStringLiteral("digest"), QStringLiteral("sha256:abc"));
  QVERIFY(parseRelease(metadata(QStringLiteral("v0.0.10"), {invalid}), Package::AppImage)
              ->fileName.isEmpty());
}

void TestUpdateService::redirectsStayOnGitHub() {
  QVERIFY(
      allowedRedirect(QUrl(QStringLiteral("https://release-assets.githubusercontent.com/id?q=x"))));
  for (const auto &url :
       {QStringLiteral("http://release-assets.githubusercontent.com/id"),
        QStringLiteral("https://release-assets.githubusercontent.com.fake.example/id"),
        QStringLiteral("https://user@objects.githubusercontent.com/id"),
        QStringLiteral("https://objects.githubusercontent.com:444/id"),
        QStringLiteral("file:///download")}) {
    QVERIFY(!allowedRedirect(QUrl(url)));
  }
}

void TestUpdateService::checksAreBoundedAndCancellable() {
  UpdateNetwork network;
  UpdateService service({}, &network);
  QCOMPARE(network.requests, 0);
  service.check();
  service.check();
  QCOMPARE(network.requests, 1);
  QCOMPARE(network.reply->url(),
           QUrl(QStringLiteral("https://api.github.com/repos/EtherAura/Kartend/releases/latest")));
  QVERIFY(network.reply->request().transferTimeout() > 0);
  service.cancel();
  QCOMPARE(service.state(), State::Idle);
  QVERIFY(network.reply->isFinished());
  service.check();
  network.reply->finish(403);
  QCOMPARE(service.state(), State::Failed);
  service.check();
  network.reply->send(QByteArray(1024 * 1024 + 1, 'x'));
  QCOMPARE(service.state(), State::Failed);
  QVERIFY(network.reply->isFinished());
  service.check();
  network.respond(metadata());
  QCOMPARE(service.state(), State::Available);
}

#ifdef Q_OS_LINUX
void TestUpdateService::replaceAppImage_data() {
  QTest::addColumn<QString>("outcome");
  for (const auto *name : {"success", "corrupt", "short", "oversize", "cancel", "changed",
                           "redirect", "wrong format"}) {
    QTest::newRow(name) << QString::fromLatin1(name);
  }
}

void TestUpdateService::replaceAppImage() {
  QFETCH(QString, outcome);
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString path = dir.filePath(QStringLiteral("My Kartend.AppImage"));
  QFile original(path);
  QVERIFY(original.open(QIODevice::WriteOnly));
  QCOMPARE(original.write(kOriginal), kOriginal.size());
  original.close();
  QVERIFY(original.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
  struct stat info{};
  QCOMPARE(::stat(QFile::encodeName(path).constData(), &info), 0);
  const Installation installation{Package::AppImage, path, info.st_dev, info.st_ino};
  QVERIFY(installation.canReplaceImage());
  UpdateNetwork network;
  UpdateService service(installation, &network);
  service.check();
  const auto payload = outcome == QStringLiteral("wrong format")
                           ? QByteArrayLiteral("incorrect release package")
                           : kPayload;
  network.respond(metadata(QStringLiteral("v0.0.10"), {asset(kImageName, payload)}));
  QCOMPARE(service.state(), State::Available);
  service.download();
  QCOMPARE(service.state(), State::Downloading);
  QCOMPARE(network.reply->url(), service.release().downloadUrl());
  network.reply->send(payload.left(3));
  QCOMPARE(readFile(path), kOriginal);
  if (outcome == QStringLiteral("cancel")) {
    service.cancel();
    QCOMPARE(service.state(), State::Available);
  } else if (outcome == QStringLiteral("redirect")) {
    emit network.reply->redirected(QUrl(QStringLiteral("https://example.org/wrong")));
  } else if (outcome == QStringLiteral("oversize")) {
    network.reply->send(payload);
  } else {
    if (outcome == QStringLiteral("changed")) {
      QVERIFY(original.rename(path + QStringLiteral(".old")));
      QVERIFY(original.copy(path));
    }
    if (outcome != QStringLiteral("short")) {
      auto rest = payload.mid(3);
      if (outcome == QStringLiteral("corrupt")) rest[rest.size() - 1] = 'X';
      network.reply->send(rest);
    }
    network.reply->finish();
  }
  if (outcome == QStringLiteral("success")) {
    QCOMPARE(service.state(), State::Complete);
    QCOMPARE(readFile(path), kPayload);
    QVERIFY(QFileInfo(path).isExecutable());
    QVERIFY(!QFileInfo(path).permission(QFile::WriteOther));
  } else {
    if (outcome != QStringLiteral("cancel")) QCOMPARE(service.state(), State::Failed);
    QCOMPARE(readFile(path), kOriginal);
  }
}
#endif

QTEST_GUILESS_MAIN(TestUpdateService)
#include "test_updateservice.moc"
