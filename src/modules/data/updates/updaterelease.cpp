#include "updaterelease.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>

#ifdef Q_OS_LINUX
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace KartendUpdates {
namespace {

constexpr qint64 kMaxPackageSize = 512 * 1024 * 1024;

QString assetName(Package package, const QString &version) {
  switch (package) {
  case Package::AppImage:
    return QStringLiteral("Kartend-%1-x86_64.AppImage").arg(version);
  case Package::WindowsInstaller:
    return QStringLiteral("Kartend-%1-windows-x64-setup.exe").arg(version);
  case Package::WindowsPortable:
    return QStringLiteral("Kartend-%1-windows-x64.zip").arg(version);
  case Package::Managed:
    return {};
  }
  return {};
}

} // namespace

bool hasImageHeader(const QByteArray &header) {
  return header.startsWith(QByteArrayLiteral("\x7f"
                                             "ELF")) &&
         header.mid(8, 3) == QByteArrayLiteral("AI\x02");
}

Installation Installation::current() {
#if defined(Q_OS_LINUX) && defined(Q_PROCESSOR_X86_64)
  // Another AppImage can launch Kartend and pass on both environment
  // variables. Only update an image when *our* executable is in its AppDir.
  const QString root = qEnvironmentVariable("APPDIR");
  const QString path = qEnvironmentVariable("APPIMAGE");
  if (!QDir::isAbsolutePath(root) || !QDir::isAbsolutePath(path) ||
      QFileInfo(root + QStringLiteral("/usr/bin/kartend")) !=
          QFileInfo(QCoreApplication::applicationFilePath())) {
    return {};
  }
  struct stat info{};
  if (::lstat(QFile::encodeName(path).constData(), &info) != 0) return {};
  const Installation image{Package::AppImage, path, info.st_dev, info.st_ino};
  if (image.canReplaceImage()) return image;
#elif defined(Q_OS_WIN) && defined(Q_PROCESSOR_X86_64)
  // The NSIS installer writes the 32-bit registry view, even on x64. A
  // portable copy can coexist with it and must never upgrade the other copy.
  const QSettings install(QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\EtherAura\\Kartend"),
                          QSettings::Registry32Format);
  const QString path = install.value(QStringLiteral("InstallDir")).toString();
  if (!path.isEmpty() && QFileInfo(path) == QFileInfo(QCoreApplication::applicationDirPath())) {
    return {Package::WindowsInstaller, {}};
  }
  return {Package::WindowsPortable, {}};
#endif
  return {};
}

bool Installation::canReplaceImage() const {
#ifdef Q_OS_LINUX
  // Check again before commit. Another process may already have installed
  // an update, or the user may have moved the file during the download.
  struct stat info{};
  if (package != Package::AppImage || ::lstat(QFile::encodeName(imagePath).constData(), &info) ||
      !S_ISREG(info.st_mode) || info.st_dev != device || info.st_ino != inode ||
      info.st_uid != ::geteuid() || !QFileInfo(imagePath).isExecutable() ||
      !QFileInfo(QFileInfo(imagePath).absolutePath()).isWritable()) {
    return false;
  }
  QFile file(imagePath);
  return file.open(QIODevice::ReadOnly) && hasImageHeader(file.read(kImageHeaderSize));
#else
  return false;
#endif
}

QUrl Release::notesUrl() const {
  return QUrl(QStringLiteral("https://github.com/EtherAura/Kartend/releases/tag/v%1")
                  .arg(version.toString()));
}

QUrl Release::downloadUrl() const {
  // Neither a release body nor a browser_download_url is an authority for
  // where to fetch executable code. Both path components are generated here.
  return QUrl(QStringLiteral("https://github.com/EtherAura/Kartend/releases/download/v%1/%2")
                  .arg(version.toString(), fileName));
}

std::optional<Release> parseRelease(const QByteArray &json, Package package) {
  const QJsonObject obj = QJsonDocument::fromJson(json).object();
  const QString tag = obj.value(QStringLiteral("tag_name")).toString();
  if (obj.value(QStringLiteral("draft")).toBool(true) ||
      obj.value(QStringLiteral("prerelease")).toBool(true) || !tag.startsWith(QLatin1Char('v'))) {
    return std::nullopt;
  }
  Release release;
  const QString version = tag.mid(1);
  release.version = QVersionNumber::fromString(version);
  if (release.version.segmentCount() != 3 || release.version.toString() != version) {
    return std::nullopt;
  }

  const QString name = assetName(package, version);
  if (name.isEmpty()) return release;
  static const QRegularExpression digestPattern(QStringLiteral("\\Asha256:([0-9a-fA-F]{64})\\z"));
  for (const auto &value : obj.value(QStringLiteral("assets")).toArray()) {
    const auto asset = value.toObject();
    if (asset.value(QStringLiteral("name")).toString() != name ||
        asset.value(QStringLiteral("state")).toString() != QStringLiteral("uploaded")) {
      continue;
    }
    const auto match = digestPattern.match(asset.value(QStringLiteral("digest")).toString());
    const qint64 size = asset.value(QStringLiteral("size")).toInteger();
    if (size > 0 && size <= kMaxPackageSize && match.hasMatch()) {
      release.fileName = name;
      release.size = size;
      release.sha256 = QByteArray::fromHex(match.captured(1).toLatin1());
    }
    break;
  }
  return release;
}

bool allowedRedirect(const QUrl &url) {
  return url.isValid() && url.scheme() == QStringLiteral("https") && url.userInfo().isEmpty() &&
         url.port(443) == 443 &&
         (url.host() == QStringLiteral("release-assets.githubusercontent.com") ||
          url.host() == QStringLiteral("objects.githubusercontent.com"));
}

} // namespace KartendUpdates
