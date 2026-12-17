// On-Apply persistence for ScrapeResultDialog. Pure file-IO + DB-call
// orchestration so it stays testable with a fake IDatabaseManager and
// a temp-dir artworkDirectory.
#include "scrapepersistence.h"

#include "extensionutils.h"

#include <optional>

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QString>
#include <QStringList>

#include <QUrl>

#include <QDebug>
#include <QLoggingCategory>

#include "idatabasemanager.h"
#include "itemartwork.h"
#include "itemmetadata.h"
#include "pathutils.h"

#include <QSqlDatabase>

// Default to warning — the qCDebug lines below fire once per item
// during a scrape (50K-item batches produce 50K+ stderr writes, each
// a synchronous main-thread flush, which freezes the UI). Opt in via
// `KARTEND_LOG_RULES=kartend.scrape.debug=true` when diagnosing.
Q_LOGGING_CATEGORY(lcScrape, "kartend.scrape", QtWarningMsg)

namespace Scraper {

namespace {

// Defense-in-depth (Kartend-xncf / Kartend-xhbt): asset.type becomes a
// subdirectory and asset.scopeKey a filename below. Both originate from remote
// provider responses, so refuse to build a path from anything that isn't a
// single safe component. The guard now lives in PathUtils::isSafePathComponent,
// shared with the ScreenScraper parser so it can't drift between them
// (Kartend-2mol7).

bool writeBytesAtomically(const QString &filePath, const QByteArray &bytes) {
  // Thin seam over PathUtils::atomicWriteFile (Kartend-7dq4h) — identical
  // semantics to the hand-rolled QSaveFile + parent-fsync this replaced.
  // Kept as a named local function because the scrape write paths cite it
  // for the metadata sidecar, where partial JSON is worse than a corrupt
  // thumbnail and would fail to parse on the next load (Kartend-z2bh1).
  return PathUtils::atomicWriteFile(filePath, bytes);
}

bool isStandardArtworkType(const QString &type) {
  return ItemArtworkStore::isStandardType(type);
}

// MediaKind + kindForType moved to scrapertypes.h (Kartend-jjyst.1) so the
// providers (per-kind Content-Type prefix / size cap) and the skip-decision
// coverage index share the same classification as this file's write router.

/// Content-sniffed extension for a video payload whose URL carried no
/// usable suffix. Magic-number checks for the containers in
/// ExtensionUtils::videoBaseExtensions(); empty when unrecognised.
QString sniffedVideoExtension(const QByteArray &bytes) {
  // EBML header → Matroska family; the DocType string a few bytes in
  // distinguishes WebM from generic MKV.
  if (bytes.startsWith(QByteArrayLiteral("\x1A\x45\xDF\xA3"))) {
    return bytes.left(64).contains("webm") ? QStringLiteral("webm") : QStringLiteral("mkv");
  }
  // ISO BMFF: 4-byte box size, then "ftyp" + major brand. QuickTime
  // brands ("qt  ") → .mov; everything else (isom / mp4x / avc1 / m4v
  // variants) is close enough to MP4 that .mp4 is the honest name.
  if (bytes.size() >= 12 && bytes.mid(4, 4) == QByteArrayLiteral("ftyp")) {
    return bytes.mid(8, 2) == QByteArrayLiteral("qt") ? QStringLiteral("mov")
                                                      : QStringLiteral("mp4");
  }
  if (bytes.startsWith(QByteArrayLiteral("RIFF")) && bytes.mid(8, 4) == QByteArrayLiteral("AVI ")) {
    return QStringLiteral("avi");
  }
  return {};
}

/// Content-sniffed extension for a manual payload whose URL carried no
/// usable suffix. Covers the kDocExts whitelist; empty when unrecognised.
QString sniffedManualExtension(const QByteArray &bytes) {
  if (bytes.startsWith(QByteArrayLiteral("%PDF"))) return QStringLiteral("pdf");
  if (bytes.startsWith(QByteArrayLiteral("AT&TFORM"))) return QStringLiteral("djvu");
  if (bytes.startsWith(QByteArrayLiteral("Rar!"))) return QStringLiteral("cbr");
  if (bytes.startsWith(QByteArrayLiteral("PK\x03\x04"))) {
    // EPUB mandates a stored first entry named "mimetype" containing
    // "application/epub+zip", so the string appears verbatim in the
    // leading bytes; any other zip-with-pages is treated as CBZ.
    return bytes.left(256).contains("epub+zip") ? QStringLiteral("epub") : QStringLiteral("cbz");
  }
  return {};
}

/// Picks the on-disk extension for a written asset. Honours the URL
/// suffix when present so an MP4 stays MP4 and a WebM stays WebM. For
/// asset URLs without a recognisable extension the payload bytes are
/// content-sniffed before falling back to the per-kind default —
/// Steam's store CDN serves extension-less background URLs with WebP
/// bytes, which the bare default used to name `.png` (Kartend-aiws7).
QString extensionForAsset(const QUrl &url, MediaKind kind, const QByteArray &bytes) {
  // QUrl::path() preserves the URL-decoded path including any
  // querystring-free trailing segment — exactly the part QFileInfo
  // can suffix-extract from. Filtered through a short whitelist so a
  // pathological `.../foo.php` URL doesn't end up as a ".php" file.
  const QString rawExt = QFileInfo(url.path()).suffix().toLower();
  // Image/video whitelists come from the shared ExtensionUtils tables so the
  // extensions this writer keeps are exactly the ones the artwork/video
  // lookup (and the isDecodableImagePath decode gate) will accept later.
  // kDocExts stays local: manuals are a scraper-only asset kind with no
  // shared lookup path.
  static const QSet<QString> kImageExts(ExtensionUtils::imageBaseExtensions().begin(),
                                        ExtensionUtils::imageBaseExtensions().end());
  static const QSet<QString> kVideoExts(ExtensionUtils::videoBaseExtensions().begin(),
                                        ExtensionUtils::videoBaseExtensions().end());
  static const QSet<QString> kDocExts{"pdf", "epub", "cbz", "cbr", "djvu"};
  switch (kind) {
  case MediaKind::Image:
    // Kartend-g1g30: the suffix-then-sniff rule moved to ExtensionUtils so
    // the launcher-import cover fetch uses the very same logic. Behaviour is
    // unchanged — whitelisted URL suffix first, QImageReader sniff second,
    // "png" last — and ScrapePersistence's own cases still pin it.
    return ExtensionUtils::imageExtensionForBytes(url.path(), bytes);
  case MediaKind::Video: {
    if (kVideoExts.contains(rawExt)) return rawExt;
    const QString sniffed = sniffedVideoExtension(bytes);
    return sniffed.isEmpty() ? QStringLiteral("mp4") : sniffed;
  }
  case MediaKind::Manual: {
    if (kDocExts.contains(rawExt)) return rawExt;
    const QString sniffed = sniffedManualExtension(bytes);
    return sniffed.isEmpty() ? QStringLiteral("pdf") : sniffed;
  }
  }
  Q_UNREACHABLE();
}

// Bound scraped customFields so a pathological response can't bloat the DB row
// + sidecar: at most kMaxCustomFields entries, the key + value each truncated
// to a sane length. Defensive — a legitimate scrape carries a handful of short
// fields. Keys are sorted so the surviving subset is deterministic when the
// input exceeds the count cap (Kartend-mk792).
constexpr int kMaxCustomFields = 64;
constexpr int kMaxCustomFieldKeyLen = 128;
constexpr int kMaxCustomFieldValueLen = 4096;

QHash<QString, QString> capCustomFields(const QHash<QString, QString> &fields) {
  QStringList keys = fields.keys();
  keys.sort();
  QHash<QString, QString> capped;
  for (const QString &rawKey : keys) {
    if (capped.size() >= kMaxCustomFields) {
      break;
    }
    const QString key = rawKey.trimmed();
    if (key.isEmpty()) {
      continue;
    }
    capped.insert(key.left(kMaxCustomFieldKeyLen),
                  fields.value(rawKey).left(kMaxCustomFieldValueLen));
  }
  return capped;
}

QString mergeCustomFields(const QString &existingJson, const QHash<QString, QString> &additions) {
  // Parse existing customFields JSON (may be empty), merge additions
  // (additions win), serialise back. Keeps user-entered keys that the scrape
  // didn't touch. Additions are capped first so a pathological scrape response
  // can't bloat the row.
  QJsonObject merged;
  if (!existingJson.trimmed().isEmpty()) {
    const auto doc = QJsonDocument::fromJson(existingJson.toUtf8());
    if (doc.isObject()) {
      merged = doc.object();
    }
  }
  const QHash<QString, QString> capped = capCustomFields(additions);
  for (auto it = capped.constBegin(); it != capped.constEnd(); ++it) {
    merged.insert(it.key(), it.value());
  }
  if (merged.isEmpty()) {
    return {};
  }
  return QString::fromUtf8(QJsonDocument(merged).toJson(QJsonDocument::Compact));
}

} // namespace

QSet<QString> handLinkedArtworkTypes(IDatabaseManager *databaseManager,
                                     const QString &collectionUuid, const QString &sourcePath,
                                     const QString &artworkDirectory) {
  QSet<QString> protectedTypes;
  if (!databaseManager || collectionUuid.isEmpty() || sourcePath.isEmpty()) {
    return protectedTypes;
  }
  const QDir artRoot(artworkDirectory);
  for (const auto &row : databaseManager->loadItemArtwork(collectionUuid, sourcePath)) {
    if (row.artworkType.isEmpty() || row.manualPath.isEmpty()) {
      continue;
    }
    // Same rule resolveCoverPath uses to decide a link still counts: the file
    // has to be there. A link whose image the user deleted protects nothing.
    if (!QFileInfo::exists(row.manualPath)) {
      continue;
    }
    // Inside the directory this scrape writes into, so it is the scrape's own
    // previous output rather than a hand-picked file — see the header for why
    // presence of a row cannot decide this on its own.
    if (!artworkDirectory.isEmpty()) {
      const QString owned = QDir::cleanPath(artRoot.absoluteFilePath(row.artworkType));
      const QString linked = QDir::cleanPath(QFileInfo(row.manualPath).absolutePath());
      if (linked == owned) {
        continue;
      }
    }
    protectedTypes.insert(row.artworkType);
  }
  return protectedTypes;
}

MediaWriteResult writeMediaFiles(const QString &artworkDirectory, const QString &baseName,
                                 const QList<PendingMediaWrite> &media, RescrapeMode rescrapeMode,
                                 const std::shared_ptr<std::atomic<bool>> &cancelToken,
                                 const QSet<QString> &protectedTypes) {
  MediaWriteResult result;
  // Per-asset re-scrape gate. Returns true if the destFile should be
  // written; false if the existing file already satisfies the policy.
  // For UpdateChanged the gate also reports back which of the two
  // (existing/new) the disk should hold — comparing raw bytes catches
  // both content changes AND simple re-encodes (a re-scraped JPEG
  // saved at a different quality will look "changed" — desired).
  // Reason channel for the per-asset gate. nullopt = "write it";
  // non-empty = "skip with this human-readable reason" so the
  // surrounding loop can record it in firstFailures alongside the
  // mediaSkipped counter. Otherwise the caller saw N skipped with no
  // explanation — for the common FillMissing case that's the entire
  // point of the run (don't redo existing files), and the user
  // deserves to see that explicitly rather than a silent counter.
  auto evaluateAsset = [rescrapeMode](const QString &destFile,
                                      const QByteArray &incoming) -> std::optional<QString> {
    if (rescrapeMode == RescrapeMode::Overwrite) return std::nullopt;
    QFileInfo fi(destFile);
    if (!fi.exists()) return std::nullopt;
    if (rescrapeMode == RescrapeMode::FillMissing) {
      return QStringLiteral("FillMissing — kept existing file at %1").arg(destFile);
    }
    // UpdateChanged: byte-compare the existing file against the incoming
    // payload. Different sizes can't be equal, so reject on size() first and
    // skip the read entirely — the common re-scrape case, where the old code
    // read the whole existing copy (e.g. a 30 MB video) into RAM just to find a
    // guaranteed mismatch, multiplied by scan concurrency (Kartend-h1e8d).
    if (fi.size() != incoming.size()) return std::nullopt;
    QFile f(destFile);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt; // can't read = treat as missing
    // Same size: stream-compare in 64 KB blocks against the already-in-RAM
    // incoming payload so we never hold a second full copy of a large asset.
    qint64 offset = 0;
    while (!f.atEnd()) {
      const QByteArray block = f.read(64 * 1024);
      if (block.isEmpty()) return std::nullopt; // read error → treat as changed
      if (offset + block.size() > incoming.size() ||
          block != QByteArray::fromRawData(incoming.constData() + offset, block.size())) {
        return std::nullopt; // differs → write
      }
      offset += block.size();
    }
    if (offset == incoming.size()) {
      return QStringLiteral("UpdateChanged — bytes match existing file at %1").arg(destFile);
    }
    return std::nullopt;
  };

  // ── Media writes ─────────────────────────────────────────────────
  // Single-root layout: everything lives under {artworkDirectory}/.
  // The on-disk subdir is derived from the asset's MediaKind:
  //   image → <type>/   ("front", the cross-provider primary-cover tag,
  //                      is a standard type of its own and gets front/)
  //   video → video/
  //   manual → manual/
  // File extensions are inferred from each asset's source URL with
  // a per-kind whitelist, content-sniffing the payload when the URL
  // carries no usable suffix (default png / mp4 / pdf). No copy is made
  // at the flat artwork root — the grid tile and details-pane preview
  // resolve the primary cover straight from the typed subdirectories
  // (see ArtworkUtils::findArtworkForFile).

  // Genuine per-asset failures go to BOTH lists: firstFailures (the
  // human-readable reason channel paired with mediaSkipped) and
  // writeFailures (the failure-only list the batch summary folds in, kept
  // apart from benign rescrape-policy skips, Kartend-jjyst.4).
  auto recordFailure = [&result](const QString &reason) {
    if (result.firstFailures.size() < kMaxReportedFailures) {
      result.firstFailures.append(reason);
    }
    if (result.writeFailures.size() < kMaxReportedFailures) {
      result.writeFailures.append(reason);
    }
  };

  if (!media.isEmpty() && (artworkDirectory.isEmpty() || baseName.isEmpty()) &&
      !(cancelToken && cancelToken->load(std::memory_order_acquire))) {
    result.mediaSkipped = static_cast<int>(media.size());
    recordFailure(artworkDirectory.isEmpty()
                      ? QCoreApplication::translate(
                            "ScraperPersistence",
                            "Set an artwork directory for this collection to save media.")
                      : QCoreApplication::translate("ScraperPersistence",
                                                    "Cannot save media without an item name."));
    return result;
  }

  if (!artworkDirectory.isEmpty() && !baseName.isEmpty()) {
    const QDir artRoot(artworkDirectory);
    for (const auto &write : media) {
      // Cooperative cancel (Kartend-vi76q): the owning runner was cancelled
      // or is being destroyed — stop before the next asset so its teardown
      // drain isn't blocked behind multi-MB writes nobody will consume.
      if (cancelToken && cancelToken->load(std::memory_order_acquire)) {
        break;
      }
      if (write.bytes.isEmpty() || write.asset.type.isEmpty()) {
        ++result.mediaSkipped;
        recordFailure(QStringLiteral("%1: empty bytes or type").arg(write.asset.type));
        continue;
      }
      // A cover the user linked by hand outranks a scraped one, in EVERY
      // rescrape mode — Overwrite included, which is the default and so the
      // mode nearly every scrape actually runs in (Kartend-yibgw). Checked
      // ahead of the rescrape gate because that gate keys on the destination
      // file, and a link usually points somewhere else entirely: by the time
      // evaluateAsset saw "no file there", the user's choice was already lost
      // for any type whose row this write would then replace.
      if (protectedTypes.contains(write.asset.type)) {
        // A benign policy skip, exactly like the rescrape-gate ones below:
        // firstFailures is the human-readable reason channel, writeFailures is
        // for genuine I/O failures the batch summary counts. This is not one.
        ++result.mediaSkipped;
        if (result.firstFailures.size() < kMaxReportedFailures) {
          result.firstFailures.append(
              QStringLiteral("%1: kept the cover you linked by hand").arg(write.asset.type));
        }
        continue;
      }
      const MediaKind kind = kindForType(write.asset.type);
      const QString ext = extensionForAsset(write.asset.url, kind, write.bytes);

      // Per-kind subdirectory name under artworkDirectory. "front"
      // is the cross-provider primary-cover tag and is a standard
      // gallery type in its own right — files at `{artwork}/front/`
      // surface in the sidebar gallery as "Front Cover".
      QString subdir;
      switch (kind) {
      case MediaKind::Video:
        subdir = QStringLiteral("video");
        break;
      case MediaKind::Manual:
        subdir = QStringLiteral("manual");
        break;
      case MediaKind::Image:
        subdir = write.asset.type;
        break;
      }
      // Defense-in-depth (Kartend-xncf): never let a remote-derived
      // subdirectory escape artworkDirectory. The hardcoded video/manual names
      // are safe; this matters for the Image case where subdir == asset.type.
      if (!PathUtils::isSafePathComponent(subdir)) {
        ++result.mediaSkipped;
        recordFailure(QStringLiteral("%1: unsafe media subdirectory").arg(write.asset.type));
        continue;
      }
      // Group/Company-scoped assets land in `_shared/` and use the
      // scope key (groupid / companyid) as the filename. This stops
      // the same theme-background or publisher-logo from being
      // duplicated once per game that happens to share the group.
      // Per-game assets keep the current layout.
      const bool sharedScope = kind == MediaKind::Image &&
                               write.asset.scope != Scraper::MediaScope::Game &&
                               !write.asset.scopeKey.isEmpty();
      // Defense-in-depth (Kartend-xhbt): a shared scopeKey becomes the filename
      // below; refuse it if it isn't a single safe component so it can't
      // traverse out of the _shared/ directory.
      if (sharedScope && !PathUtils::isSafePathComponent(write.asset.scopeKey)) {
        ++result.mediaSkipped;
        recordFailure(QStringLiteral("%1: unsafe shared scope key").arg(write.asset.type));
        continue;
      }
      const QString destDir = sharedScope ? artRoot.filePath(QStringLiteral("_shared/") + subdir)
                                          : artRoot.filePath(subdir);
      if (!QDir().mkpath(destDir)) {
        ++result.mediaSkipped;
        recordFailure(QStringLiteral("%1: could not create %2").arg(write.asset.type, destDir));
        continue;
      }
      // Shared filename: `<scope>_<scopeKey>.<ext>`. Per-game keeps
      // `{baseName}.{ext}`.
      const QString sharedScopePrefix = Scraper::sharedScopePrefix(write.asset.scope);
      const QString destFile =
          sharedScope ? QDir(destDir).filePath(sharedScopePrefix + write.asset.scopeKey +
                                               QLatin1Char('.') + ext)
                      : QDir(destDir).filePath(baseName + QLatin1Char('.') + ext);
      if (auto reason = evaluateAsset(destFile, write.bytes); reason.has_value()) {
        // Existing asset satisfies the active re-scrape policy
        // (FillMissing → file present; UpdateChanged → bytes match).
        // Still counts as "handled" so the user gets accurate
        // mediaWritten + mediaSkipped totals. Reason gets recorded
        // in firstFailures so the dialog can surface it to the user
        // instead of an opaque "N skipped".
        ++result.mediaSkipped;
        result.existingPaths.append(destFile);
        if (result.firstFailures.size() < kMaxReportedFailures) {
          result.firstFailures.append(QStringLiteral("%1: %2").arg(write.asset.type, *reason));
        }
        continue;
      }
      if (!writeBytesAtomically(destFile, write.bytes)) {
        ++result.mediaSkipped;
        recordFailure(QStringLiteral("%1: write failed (%2)").arg(write.asset.type, destFile));
        continue;
      }
      ++result.mediaWritten;
      result.writtenPaths.append(destFile);
      // One-line diagnostic for the scrape pipeline so the user can
      // verify what's being written + where by setting
      // `QT_LOGGING_RULES=kartend.scrape.debug=true`. Includes the
      // raw asset type (pre-kindForType) so unexpected provider tags
      // are visible.
      const char *kindLabel = kind == MediaKind::Video    ? "video"
                              : kind == MediaKind::Manual ? "manual"
                                                          : "image";
      qCDebug(lcScrape) << "wrote" << kindLabel << "type=" << write.asset.type
                        << "bytes=" << write.bytes.size() << "->" << destFile;

      if (kind == MediaKind::Image) {
        // Non-standard typed artwork (e.g. MusicBrainz "back") needs
        // an item_artwork row pointing at the file; otherwise the
        // sidebar gallery's standard-type discovery skips it.
        // Standard types (front / box / screenshot / title /
        // marquee / fanart / logo) are auto-discovered by
        // subdirectory and don't need a row. Collected here; the
        // DB phase (saveScrapedMetadata) persists the rows — this
        // function stays thread-safe and DB-free.
        if (!isStandardArtworkType(write.asset.type)) {
          result.nonStandardArtwork.append({write.asset.type, destFile});
        }
      }
      // Video / Manual: no item_artwork row. The details pane's
      // video preview and manual button discover the file by
      // basename under {artworkDirectory}/video|manual/.
    }
  }

  return result;
}

SidecarWriteOutcome writeMetadataSidecar(const QString &artworkDirectory, const QString &baseName,
                                         const ScrapedItem &scraped, RescrapeMode rescrapeMode) {
  if (artworkDirectory.isEmpty() || baseName.isEmpty()) {
    return SidecarWriteOutcome::Skipped;
  }
  // A bare title is the minimum worth writing. An empty title also
  // covers the "user opted out of metadata" case — the batch runner
  // strips every text field in that mode, so the item arrives blank.
  if (scraped.title.trimmed().isEmpty()) {
    return SidecarWriteOutcome::Skipped;
  }

  const QString dir = QDir(artworkDirectory).filePath(QStringLiteral("metadata"));
  if (!QDir().mkpath(dir)) {
    qCWarning(lcScrape) << "metadata sidecar: could not create" << dir;
    return SidecarWriteOutcome::Failed;
  }
  const QString path = QDir(dir).filePath(baseName + QStringLiteral(".json"));

  // FillMissing keeps an existing sidecar untouched; Overwrite and
  // UpdateChanged regenerate it (a derived file — re-deriving it is
  // cheaper than a byte compare).
  if (rescrapeMode == RescrapeMode::FillMissing && QFileInfo::exists(path)) {
    return SidecarWriteOutcome::Skipped;
  }

  QJsonObject obj;
  const auto put = [&obj](const QString &key, const QString &value) {
    const QString trimmed = value.trimmed();
    if (!trimmed.isEmpty()) {
      obj.insert(key, trimmed);
    }
  };
  put(QStringLiteral("title"), scraped.title);
  put(QStringLiteral("description"), scraped.description);
  put(QStringLiteral("genre"), scraped.genre);
  put(QStringLiteral("developer"), scraped.developer);
  put(QStringLiteral("publisher"), scraped.publisher);
  put(QStringLiteral("releaseDate"), scraped.releaseDate);
  put(QStringLiteral("contentRating"), scraped.contentRating);
  put(QStringLiteral("players"), scraped.players);
  put(QStringLiteral("source"), scraped.sourceProviderId);
  if (scraped.runtimeSeconds >= 0) {
    obj.insert(QStringLiteral("runtimeSeconds"), scraped.runtimeSeconds);
  }
  // tagsJson is already a JSON array string — inline it as an array
  // rather than a quoted string so the sidecar stays readable.
  if (!scraped.tagsJson.trimmed().isEmpty()) {
    const QJsonDocument tagsDoc = QJsonDocument::fromJson(scraped.tagsJson.toUtf8());
    if (tagsDoc.isArray()) {
      obj.insert(QStringLiteral("tags"), tagsDoc.array());
    }
  }
  if (!scraped.customFields.isEmpty()) {
    QJsonObject custom;
    const QHash<QString, QString> capped = capCustomFields(scraped.customFields);
    for (auto it = capped.constBegin(); it != capped.constEnd(); ++it) {
      const QString trimmed = it.value().trimmed();
      if (!trimmed.isEmpty()) {
        custom.insert(it.key(), trimmed);
      }
    }
    if (!custom.isEmpty()) {
      obj.insert(QStringLiteral("customFields"), custom);
    }
  }

  if (!writeBytesAtomically(path, QJsonDocument(obj).toJson(QJsonDocument::Indented))) {
    qCWarning(lcScrape) << "metadata sidecar: write failed" << path;
    return SidecarWriteOutcome::Failed;
  }
  qCDebug(lcScrape) << "wrote metadata sidecar ->" << path;
  return SidecarWriteOutcome::Written;
}

namespace {

/// Pure merge: existing × scraped → merged. Shared between the
/// IDatabaseManager-backed save path and the worker-thread direct path
/// so both stay byte-for-byte compatible. "Pick non-empty" preserves
/// user-entered values when the scrape returns an empty slot;
/// customFields merge with scrape-wins for shared keys.
ItemMetadataStore::ItemMetadata mergeScrapedIntoExisting(ItemMetadataStore::ItemMetadata existing,
                                                         const QString &collectionUuid,
                                                         const QString &sourcePath,
                                                         const ScrapedItem &scraped) {
  auto pickNonEmpty = [](const QString &candidate, const QString &fallback) {
    return candidate.trimmed().isEmpty() ? fallback : candidate;
  };
  existing.collectionUuid = collectionUuid;
  existing.path = sourcePath;
  existing.title = pickNonEmpty(scraped.title, existing.title);
  existing.description = pickNonEmpty(scraped.description, existing.description);
  existing.genre = pickNonEmpty(scraped.genre, existing.genre);
  existing.developer = pickNonEmpty(scraped.developer, existing.developer);
  existing.publisher = pickNonEmpty(scraped.publisher, existing.publisher);
  existing.releaseDate = pickNonEmpty(scraped.releaseDate, existing.releaseDate);
  existing.contentRating = pickNonEmpty(scraped.contentRating, existing.contentRating);
  existing.players = pickNonEmpty(scraped.players, existing.players);
  if (scraped.runtimeSeconds >= 0) {
    existing.runtimeSeconds = scraped.runtimeSeconds;
  }
  existing.tags = pickNonEmpty(scraped.tagsJson, existing.tags);
  existing.customFields = mergeCustomFields(existing.customFields, scraped.customFields);
  if (!scraped.sourceProviderId.isEmpty()) {
    existing.source = scraped.sourceProviderId;
  }
  // Known-absent media accumulation + pruning (Kartend-kihyx). Carry forward the
  // existing row's known-absent set, add the types the provider was asked for on
  // this run but returned nothing for (scraped.mediaAbsentThisRun), then drop any
  // type the provider DID return an asset for — so a provider that later starts
  // supplying a type stops being treated as absent. Prune against the full
  // returned union (not just the wanted set) and dedup, lowercase. Because both
  // save paths load `existing` first, accumulation across runs falls out of this
  // load-modify-store without any runner-side bookkeeping.
  //
  // Exception (Kartend-jjyst.1): a returned type whose byte-fetch FAILED this
  // run (scraped.mediaFetchFailedThisRun) is not satisfied — pruning its marker
  // would flip the item back to unskippable and re-chase (and re-fail) the same
  // download every FillMissing run. Keep the marker until a fetch succeeds.
  QSet<QString> returnedTypes;
  for (const MediaAsset &m : scraped.media) {
    if (m.url.isValid()) returnedTypes.insert(m.type.toLower());
  }
  QSet<QString> failedTypes;
  for (const QString &t : scraped.mediaFetchFailedThisRun) failedTypes.insert(t.toLower());
  QStringList mergedAbsent = existing.mediaAbsent;
  mergedAbsent += scraped.mediaAbsentThisRun;
  QStringList prunedAbsent;
  QSet<QString> seenAbsent;
  for (const QString &t : mergedAbsent) {
    const QString lower = t.toLower();
    if (seenAbsent.contains(lower)) continue;
    if (returnedTypes.contains(lower) && !failedTypes.contains(lower)) continue;
    seenAbsent.insert(lower);
    prunedAbsent.append(lower);
  }
  existing.mediaAbsent = prunedAbsent;
  return existing;
}

} // namespace

bool saveScrapedMetadata(IDatabaseManager *databaseManager, const QString &collectionUuid,
                         const QString &sourcePath, const ScrapedItem &scraped,
                         const NonStandardArtworkList &nonStandardArtwork) {
  if (!databaseManager) return false;

  // Save one item_artwork row per non-standard write the file phase
  // recorded. Standard types (front/box/screenshot/...) are auto-
  // discovered by subdirectory and skip this list. Failures inside
  // saveItemArtwork are logged via DatabaseManager's error channel —
  // we don't fail the metadata save on them.
  for (const auto &entry : nonStandardArtwork) {
    ItemArtworkStore::ItemArtwork row;
    row.collectionUuid = collectionUuid;
    row.path = sourcePath;
    row.artworkType = entry.first;
    row.manualPath = entry.second;
    databaseManager->saveItemArtwork(row);
  }

  if (collectionUuid.isEmpty() || sourcePath.isEmpty()) return false;

  auto existing = databaseManager->loadItemMetadata(collectionUuid, sourcePath);
  const auto merged =
      mergeScrapedIntoExisting(std::move(existing), collectionUuid, sourcePath, scraped);
  return databaseManager->saveItemMetadata(merged);
}

bool saveScrapedMetadataDirect(QSqlDatabase &db, const QString &collectionUuid,
                               const QString &sourcePath, const ScrapedItem &scraped,
                               const NonStandardArtworkList &nonStandardArtwork) {
  if (!db.isValid() || !db.isOpen()) return false;

  // Same artwork-row pass as the IDatabaseManager path. Failures are
  // logged via ErrorUtils inside ItemArtworkStore::save and don't fail
  // the overall write — partial artwork rows are better than dropping
  // the whole metadata save for one bad row.
  for (const auto &entry : nonStandardArtwork) {
    ItemArtworkStore::ItemArtwork row;
    row.collectionUuid = collectionUuid;
    row.path = sourcePath;
    row.artworkType = entry.first;
    row.manualPath = entry.second;
    auto res = ItemArtworkStore::save(db, row);
    if (res.isError()) {
      ErrorUtils::logError(res.error());
    }
  }

  if (collectionUuid.isEmpty() || sourcePath.isEmpty()) return false;

  auto existingResult = ItemMetadataStore::load(db, collectionUuid, sourcePath);
  ItemMetadataStore::ItemMetadata existing;
  if (existingResult.isError()) {
    ErrorUtils::logError(existingResult.error());
    // Fall through with an empty stub so a transient read failure
    // doesn't drop the scraped data on the floor — the merge will
    // treat every existing field as empty and save scrape-as-is.
    existing.collectionUuid = collectionUuid;
    existing.path = sourcePath;
  } else {
    existing = existingResult.value();
  }

  const auto merged =
      mergeScrapedIntoExisting(std::move(existing), collectionUuid, sourcePath, scraped);
  auto saveResult = ItemMetadataStore::save(db, merged);
  if (saveResult.isError()) {
    ErrorUtils::logError(saveResult.error());
    return false;
  }
  return true;
}

ApplyResult applyScrapedItem(IDatabaseManager *databaseManager, const QString &collectionUuid,
                             const QString &sourcePath, const QString &artworkDirectory,
                             const QString &baseName, const ScrapedItem &scraped,
                             const QList<PendingMediaWrite> &media, RescrapeMode rescrapeMode) {
  // Synchronous composer for callers that don't need the phases
  // split (the right-click single-item path + the test suite).
  // BatchScrapeRunner uses the underlying primitives directly so the
  // file-I/O phase can run on a worker thread.
  const MediaWriteResult writes = writeMediaFiles(
      artworkDirectory, baseName, media, rescrapeMode, /*cancelToken=*/{},
      handLinkedArtworkTypes(databaseManager, collectionUuid, sourcePath, artworkDirectory));
  const bool sidecarWritten = writeMetadataSidecar(artworkDirectory, baseName, scraped,
                                                   rescrapeMode) == SidecarWriteOutcome::Written;
  ApplyResult result;
  result.mediaWritten = writes.mediaWritten;
  result.mediaSkipped = writes.mediaSkipped;
  result.mediaUpToDate = static_cast<int>(writes.existingPaths.size());
  result.writtenPaths = writes.writtenPaths;
  result.firstFailures = writes.firstFailures;
  result.writeFailures = writes.writeFailures;
  result.sidecarWritten = sidecarWritten;
  result.metadataSaved = saveScrapedMetadata(databaseManager, collectionUuid, sourcePath, scraped,
                                             writes.nonStandardArtwork);
  return result;
}

} // namespace Scraper
