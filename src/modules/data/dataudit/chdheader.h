#ifndef CHDHEADER_H
#define CHDHEADER_H

#include <QString>
#include <QtGlobal>

class QIODevice;

/// Fixed-header reader for MAME CHD disk images (Kartend-xu36n).
///
/// A MAME listxml <disk sha1> is the CHD combined raw+metadata SHA-1, which
/// the v4 and v5 fixed headers already carry, so a CHD can be identified
/// without reading (let alone hashing) its multi-GB payload. This is a quick
/// identification from the header, not a check that the file is intact. The
/// reader only ever looks at the fixed header: at most 124 bytes, never the
/// map, the metadata or the hunks, and it never allocates from a declared
/// length.
///
/// Common prefix (big-endian): 0..8 tag "MComprHD", 8..12 header length,
/// 12..16 version. Tag, version and length are all checked strictly.
///
/// v5 (124 bytes): 32..40 logical bytes, 56..60 hunk bytes, 60..64 unit
/// bytes, 64..84 raw SHA-1, 84..104 combined SHA-1, 104..124 parent SHA-1
/// (all zero without a parent).
///
/// v4 (108 bytes): 48..68 combined SHA-1, 88..108 raw SHA-1. Only the two
/// hashes are read for v4; logicalBytes, hunkBytes, unitBytes and parentSha1
/// stay at their defaults (0 / empty) because v4 lays those fields out
/// differently from v5 and nothing needs them yet. A v4 file is matched
/// directly; it does not need conversion to be identified.
///
/// Legacy v3 headers are 120 bytes and need chdman conversion, so they are
/// recognised but never yield an identity.
namespace DatAudit {

enum class ChdHeaderStatus {
  Ok,              ///< Complete v4/v5 header; combinedSha1 is the identity.
  NoIdentity,      ///< Complete v4/v5 header whose combined SHA-1 is all
                   ///< zero (e.g. an uncompressed v5 file): nothing to match.
  NeedsConversion, ///< Complete, correctly sized v3 header.
  Malformed,       ///< Wrong tag, unsupported version, bad length, truncated.
  Unreadable,      ///< File cannot be opened, or the device read failed.
};

/// Fixed CHD header lengths per supported version (bytes).
inline constexpr quint32 kChdV3HeaderLength = 120;
inline constexpr quint32 kChdV4HeaderLength = 108;
inline constexpr quint32 kChdV5HeaderLength = 124;

struct ChdHeader {
  ChdHeaderStatus status = ChdHeaderStatus::Unreadable;
  /// Version and declared header length from the 16-byte prefix; 0 when the
  /// prefix itself could not be read.
  quint32 version = 0;
  quint32 headerLength = 0;
  /// Set only for status Ok (v4 or v5). Lowercase hex, the AuditRow
  /// convention. Empty for every other status, NoIdentity included, so a
  /// non-Ok header can never match by identity.
  QString combinedSha1;
  QString rawSha1;
  /// v5 Ok only; empty when the parent SHA-1 is all zero, and always empty
  /// for v4.
  QString parentSha1;
  /// v5 Ok only; 0 for v4 and every other status.
  quint64 logicalBytes = 0;
  quint32 hunkBytes = 0;
  quint32 unitBytes = 0;

  [[nodiscard]] bool hasParent() const { return !parentSha1.isEmpty(); }
};

/// Read the fixed header from the device's current position. The device
/// must be open for reading; at most 124 bytes are consumed.
[[nodiscard]] ChdHeader readChdHeader(QIODevice &device);

/// Open `path` read-only and read its fixed header.
[[nodiscard]] ChdHeader readChdHeader(const QString &path);

} // namespace DatAudit

#endif // CHDHEADER_H
