#include "kartlink.h"
#include "pathutils.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QStandardPaths>
#include <QUuid>

using ErrorUtils::ErrorCode;
using ErrorUtils::ErrorContext;

namespace KartLink {

auto isKartLinkPath(const QString &filePath) -> bool {
  return QFileInfo(filePath).suffix().compare(QLatin1String(kExtension), Qt::CaseInsensitive) == 0;
}

auto managedStubRoot() -> QString {
  const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  if (appData.isEmpty()) {
    return {};
  }
  return QDir::cleanPath(appData + QStringLiteral("/launcher-imports"));
}

auto isManagedStubPath(const QString &stubPath) -> bool {
  const QString root = managedStubRoot();
  // An unresolvable root means nothing can be proven managed. Fail CLOSED —
  // args get dropped — rather than treating "we don't know" as "trusted".
  if (root.isEmpty() || stubPath.isEmpty()) {
    return false;
  }
  // cleanPath collapses any ../ segments BEFORE the prefix test, so a crafted
  // "<root>/steam/games/../../../home/user/evil.kartlink" cannot pass as
  // managed. Same containment shape LauncherImportService's
  // removeManagedImportDirs uses for the mirror-image question.
  const QString cleaned = QDir::cleanPath(QFileInfo(stubPath).absoluteFilePath());
  return cleaned == root || cleaned.startsWith(root + QLatin1Char('/'));
}

auto read(const QString &filePath) -> ErrorUtils::Result<LinkData> {
  QFile file(filePath);
  if (!QFileInfo(filePath).isFile() || !file.open(QIODevice::ReadOnly)) {
    return ErrorContext::error(ErrorCode::FileReadError, "Cannot open shortcut stub",
                               "KartLink::read")
        .withDetails(filePath);
  }

  // Size-check before readAll, not after: the point is to never allocate the
  // body at all. Reported as a config-value problem rather than a read error
  // because the file opened fine — it is simply not a stub.
  if (file.size() > kMaxStubBytes) {
    return ErrorContext::error(ErrorCode::InvalidConfigValue, "Shortcut stub is implausibly large",
                               "KartLink::read")
        .withDetails(QString("%1: %2 bytes exceeds the %3-byte limit")
                         .arg(filePath)
                         .arg(file.size())
                         .arg(kMaxStubBytes));
  }

  QJsonParseError parseError;
  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
  if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
    return ErrorContext::error(ErrorCode::InvalidConfigValue, "Shortcut stub is not valid JSON",
                               "KartLink::read")
        .withDetails(QString("%1: %2").arg(filePath, parseError.errorString()));
  }

  const QJsonObject o = doc.object();
  LinkData data;
  data.version = o["version"].toInt(1);
  data.source = o["source"].toString();
  data.target = o["target"].toString();
  if (!data.isInstalledPort()) {
    data.target = data.target.trimmed();
  }
  data.title = o["title"].toString();
  // Optional (Kartend-4cff2); absent in every stub written before it existed.
  // Non-string members are dropped rather than stringified: a stub with a
  // malformed arg list should lose the argument, not gain "null".
  for (const auto &arg : o["args"].toArray()) {
    if (arg.isString()) {
      data.args.append(arg.toString());
    }
  }

  if (data.target.isEmpty()) {
    return ErrorContext::error(ErrorCode::InvalidConfigValue, "Shortcut stub has no launch target",
                               "KartLink::read")
        .withDetails(filePath);
  }
  return data;
}

namespace {
QByteArray serialize(const LinkData &data) {
  QJsonObject o;
  o["version"] = data.version;
  o["source"] = data.source;
  o["target"] = data.target;
  o["title"] = data.title;
  // Written only when non-empty, so the stubs of every existing source keep
  // their exact previous bytes and a re-sync doesn't rewrite them all.
  if (!data.args.isEmpty()) {
    QJsonArray args;
    for (const QString &arg : data.args) {
      args.append(arg);
    }
    o["args"] = args;
  }
  return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
}

QString portRecordPath(const QString &filePath, const QString &id) {
  const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  const QFileInfo stub(filePath);
  const QString parent = QFileInfo(stub.absolutePath()).canonicalFilePath();
  if (appData.isEmpty() || parent.isEmpty() || stub.isSymLink() || QUuid(id).isNull()) {
    return {};
  }
  const QString root = QDir(appData).filePath(QStringLiteral("installed-ports"));
  if (QFileInfo(root).isSymLink()) {
    return {};
  }
  const QByteArray key =
      (parent + QLatin1Char('/') + stub.fileName()).toUtf8() + '\0' + id.toUtf8();
  return QDir(root).filePath(
      QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex()));
}

bool writePortRecord(const QString &path, const LinkData &data) {
  const QFileInfo program(data.target);
  const QByteArray bytes = serialize(data);
  return !path.isEmpty() && program.isFile() && program.isExecutable() &&
         program.canonicalFilePath() == data.target && !QFileInfo(path).isSymLink() &&
         bytes.size() <= kMaxStubBytes && PathUtils::atomicWriteFile(path, bytes);
}

ErrorUtils::Result<LinkData> readPortRecord(const QString &path, const QString &filePath) {
  if (!path.isEmpty() && !QFileInfo(path).isSymLink()) {
    auto record = read(path);
    if (record.isOk() && record.value().isInstalledPort()) {
      return record;
    }
  }
  return ErrorContext::error(
             ErrorCode::InvalidConfigValue,
             QObject::tr("The saved installed port command is unavailable. Use Add Installed Port "
                         "to create a new entry."),
             "KartLink::readInstalledPort")
      .withDetails(filePath);
}

QString installedPortRecordPath(const QString &filePath) {
  if (isKartLinkPath(filePath)) {
    const auto marker = read(filePath);
    if (marker.isOk() && marker.value().isInstalledPort()) {
      return portRecordPath(filePath, marker.value().target);
    }
  }
  return {};
}
} // namespace

auto write(const QString &filePath, const LinkData &data) -> bool {
  return PathUtils::atomicWriteFile(filePath, serialize(data));
}

bool isInstalledPort(const QString &filePath) {
  if (!isKartLinkPath(filePath)) {
    return false;
  }
  const auto marker = read(filePath);
  return marker.isOk() && marker.value().isInstalledPort();
}

ErrorUtils::Result<LinkData> readInstalledPort(const QString &filePath) {
  return readPortRecord(installedPortRecordPath(filePath), filePath);
}

bool addInstalledPort(const QString &filePath, const QString &program, const QStringList &args) {
  if (!isKartLinkPath(filePath)) {
    return false;
  }
  const LinkData marker{2,
                        QStringLiteral("installed-port"),
                        QUuid::createUuid().toString(QUuid::WithoutBraces),
                        {},
                        {}};
  const QString recordPath = portRecordPath(filePath, marker.target);
  LinkData record = marker;
  record.target = program;
  record.args = args;
  if (!writePortRecord(recordPath, record)) {
    return false;
  }
  QFile stub(filePath);
  const QByteArray bytes = serialize(marker);
  // The collection directory may be shared. Exclusive creation refuses
  // existing files and even dangling symlinks at the destination.
  if (stub.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
    if (stub.write(bytes) == bytes.size() && stub.flush()) {
      return true;
    }
    stub.remove();
  }
  QFile::remove(recordPath);
  return false;
}

bool relinkInstalledPort(const QString &filePath, const QString &program) {
  const QString path = installedPortRecordPath(filePath);
  auto record = readPortRecord(path, filePath);
  if (record.isError()) {
    return false;
  }
  record.value().target = program;
  return writePortRecord(path, record.value());
}

bool removeInstalledPort(const QString &filePath) {
  if (!isKartLinkPath(filePath) || QFileInfo(filePath).isSymLink()) {
    return false;
  }
  const auto marker = read(filePath);
  if (marker.isError() || !marker.value().isInstalledPort()) {
    return false;
  }
  const QString recordPath = portRecordPath(filePath, marker.value().target);
  if (!QFile::remove(filePath)) {
    return false;
  }
  if (!recordPath.isEmpty()) {
    QFile::remove(recordPath);
  }
  return true;
}

} // namespace KartLink
