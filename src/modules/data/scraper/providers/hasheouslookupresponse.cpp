#include "hasheouslookupresponse.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

#include <optional>

using ErrorUtils::ErrorCode;
using ErrorUtils::ErrorContext;

namespace HasheousLookupResponse {

namespace {

/// The exact integer @p value holds, or nullopt for any other type and for a
/// number with a fraction or outside qint64.
std::optional<qint64> exactInteger(const QJsonValue &value) {
  // toInteger() reports "not an integer" only through its default, so ask with
  // two different defaults: they agree only when the value itself was returned.
  const qint64 number = value.toInteger(0);
  if (number != value.toInteger(1)) return std::nullopt;
  return number;
}

QString idFrom(const QJsonValue &value) {
  if (value.isString()) return value.toString();
  const std::optional<qint64> number = exactInteger(value);
  return number ? QString::number(*number) : QString();
}

qint64 sizeFrom(const QJsonValue &value) {
  std::optional<qint64> size;
  if (value.isString()) {
    bool ok = false;
    const qint64 number = value.toString().toLongLong(&ok);
    if (ok) size = number;
  } else {
    size = exactInteger(value);
  }
  return size && *size >= 0 ? *size : -1;
}

Game gameFrom(const QJsonObject &object) {
  Game game;
  game.name = object.value(QStringLiteral("name")).toString();
  game.description = object.value(QStringLiteral("description")).toString();
  game.system = object.value(QStringLiteral("system")).toString();
  game.id = idFrom(object.value(QStringLiteral("id")));
  return game;
}

Rom romFrom(const QJsonObject &object) {
  Rom rom;
  rom.name = object.value(QStringLiteral("name")).toString();
  rom.size = sizeFrom(object.value(QStringLiteral("size")));
  rom.crc = object.value(QStringLiteral("crc")).toString();
  rom.md5 = object.value(QStringLiteral("md5")).toString();
  rom.sha1 = object.value(QStringLiteral("sha1")).toString();
  rom.sha256 = object.value(QStringLiteral("sha256")).toString();
  rom.signatureSource = object.value(QStringLiteral("signatureSource")).toString();
  return rom;
}

QList<Signature> signaturesFrom(const QJsonObject &bySource) {
  QList<Signature> signatures;
  for (auto it = bySource.constBegin(); it != bySource.constEnd(); ++it) {
    const QJsonArray entries = it.value().toArray();
    for (const auto &entry : entries) {
      if (!entry.isObject()) continue;
      const QJsonObject object = entry.toObject();
      Signature signature;
      signature.source = it.key();
      signature.game = gameFrom(object.value(QStringLiteral("game")).toObject());
      signature.rom = romFrom(object.value(QStringLiteral("rom")).toObject());
      signatures.append(signature);
    }
  }
  return signatures;
}

QList<MetadataLink> metadataFrom(const QJsonArray &entries) {
  QList<MetadataLink> links;
  for (const auto &entry : entries) {
    if (!entry.isObject()) continue;
    const QJsonObject object = entry.toObject();
    MetadataLink link;
    link.source = object.value(QStringLiteral("source")).toString();
    link.id = idFrom(object.value(QStringLiteral("id")));
    link.immutableId = idFrom(object.value(QStringLiteral("immutableId")));
    link.status = object.value(QStringLiteral("status")).toString();
    link.matchMethod = object.value(QStringLiteral("matchMethod")).toString();
    link.link = object.value(QStringLiteral("link")).toString();
    links.append(link);
  }
  return links;
}

} // namespace

ErrorUtils::Result<Reply> parseBody(const QByteArray &body) {
  QJsonParseError parseError{};
  const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
  if (parseError.error != QJsonParseError::NoError) {
    // errorString() is one of Qt's fixed texts, never a part of the body.
    return ErrorContext::error(ErrorCode::NetworkRequestFailed,
                               QStringLiteral("The Hasheous lookup reply is not valid JSON"),
                               QStringLiteral("HasheousLookupResponse::parseBody"))
        .withDetails(parseError.errorString());
  }
  if (!doc.isObject()) {
    return ErrorContext::error(ErrorCode::NetworkRequestFailed,
                               QStringLiteral("The Hasheous lookup reply is not a JSON object"),
                               QStringLiteral("HasheousLookupResponse::parseBody"));
  }

  const QJsonObject root = doc.object();
  Reply reply;
  reply.name = root.value(QStringLiteral("name")).toString();
  reply.signatures = signaturesFrom(root.value(QStringLiteral("signatures")).toObject());
  reply.metadata = metadataFrom(root.value(QStringLiteral("metadata")).toArray());
  return reply;
}

QList<MetadataLink> metadataLinksFrom(const Reply &reply, const QString &source) {
  QList<MetadataLink> links;
  if (source.isEmpty()) return links;
  for (const MetadataLink &link : reply.metadata) {
    if (link.source.compare(source, Qt::CaseInsensitive) == 0) links.append(link);
  }
  return links;
}

} // namespace HasheousLookupResponse
