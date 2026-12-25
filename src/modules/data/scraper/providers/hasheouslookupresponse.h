#ifndef HASHEOUSLOOKUPRESPONSE_H
#define HASHEOUSLOOKUPRESPONSE_H

#include "errorutils.h"

#include <QByteArray>
#include <QList>
#include <QString>

/// Pure, offline parser for the JSON body Hasheous' Lookup/ByHash endpoint
/// replies with (Kartend-fgd5k). Only the body: the HTTP status belongs to the
/// request layer, a later slice. That includes the 404 Hasheous answers when it
/// knows no signature for the hashes, so do not pass such a body here.
namespace HasheousLookupResponse {

/// The game a signature database lists for the hash. `system` is the platform
/// name as that database writes it.
struct Game {
  QString name;
  QString description;
  QString system;
  QString id;
};

/// The ROM entry the hash matched.
struct Rom {
  QString name;
  qint64 size = -1; ///< Bytes; -1 when absent or unusable, as in RomHasher::Result.
  QString crc;
  QString md5;
  QString sha1;
  QString sha256;
  QString signatureSource;
};

/// One entry of the reply's `signatures` object.
struct Signature {
  QString source; ///< The key the entry was listed under.
  Game game;
  Rom rom;
};

/// One entry of the reply's `metadata` array: the game's id at another service.
struct MetadataLink {
  QString source;
  QString id;
  QString immutableId;
  QString status;
  QString matchMethod;
  QString link;
};

struct Reply {
  QString name;
  /// Grouped by source, the sources sorted by key (a JSON object has no order
  /// of its own); entries of one source keep the reply's order.
  QList<Signature> signatures;
  QList<MetadataLink> metadata; ///< In reply order.
};

/// Parse the body of a successful lookup. Strings are copied verbatim. An id
/// may be a JSON string or an integer; an integer becomes its plain decimal
/// digits, and a number that is not an exact 64-bit integer leaves the id
/// empty rather than wrong. An absent, null or wrongly typed field stays
/// empty, an array element that is not an object is skipped, and unknown
/// fields are ignored. An object with neither signatures nor metadata is a
/// successful, empty reply.
///
/// Fails with NetworkRequestFailed (the code for a malformed reply) when the
/// body is empty, is not valid JSON, or is not an object at the top level. The
/// error never carries any of the body.
///
/// Reentrant: reads only the const input, keeps call-local state and logs
/// nothing, so it is safe to call from any thread.
[[nodiscard]] ErrorUtils::Result<Reply> parseBody(const QByteArray &body);

/// The metadata links of @p source (such as "IGDB"), compared
/// case-insensitively, in reply order. An empty @p source names no source and
/// yields nothing.
///
/// Such a link is a hint, not proof: Hasheous may link a game of the same name
/// on another platform. Do not use its id until the caller has matched the
/// platform, Signature::game.system, against the collection's.
[[nodiscard]] QList<MetadataLink> metadataLinksFrom(const Reply &reply, const QString &source);

} // namespace HasheousLookupResponse

#endif // HASHEOUSLOOKUPRESPONSE_H
