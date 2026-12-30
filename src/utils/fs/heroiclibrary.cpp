#include "heroiclibrary.h"
#include "pathutils.h"

#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QUrl>

namespace HeroicLibrary {

namespace {

Q_LOGGING_CATEGORY(lcHeroicLibrary, "kartend.heroiclibrary", QtInfoMsg)

/// One library cache file and the top-level key its game array hangs off.
/// Heroic writes these through two different store helpers, which is why the
/// key is not the same for every runner.
struct CacheFile {
  const char *relativePath;
  const char *arrayKey;
  const char *defaultRunner;
};

const QList<CacheFile> &cacheFiles() {
  static const QList<CacheFile> kFiles = {
      {"store_cache/legendary_library.json", "library", "legendary"},
      {"store_cache/gog_library.json", "games", "gog"},
      {"store_cache/nile_library.json", "library", "nile"},
      {"sideload_apps/library.json", "games", "sideload"},
  };
  return kFiles;
}

/// The runners installedGames hands on, exactly as Heroic writes them
/// (case-sensitive). Every other value is skipped on purpose.
bool isKnownRunner(const QString &runner) {
  for (const CacheFile &cache : cacheFiles()) {
    if (runner == QLatin1String(cache.defaultRunner)) {
      return true;
    }
  }
  return false;
}

QJsonArray readGameArray(const QString &filePath, const char *arrayKey) {
  QFile file(filePath);
  if (!file.open(QIODevice::ReadOnly)) {
    return {};
  }
  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
  if (!doc.isObject()) {
    return {};
  }
  return doc.object().value(QLatin1String(arrayKey)).toArray();
}

/// Per-game edits the user made in Heroic (title, card and cover art),
/// keyed by appName with no runner namespace (Kartend-5jk77). Heroic 2.22
/// keeps them in their own electron-store file rather than in the library
/// caches, and drops an entry once every field is cleared. Missing, unreadable
/// or malformed means "no edits", never "no games".
QJsonObject readOverrides(const QString &configDir) {
  QFile file(configDir + QStringLiteral("/store/game-overrides.json"));
  if (!file.open(QIODevice::ReadOnly)) {
    return {};
  }
  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
  if (!doc.isObject()) {
    return {};
  }
  return doc.object().value(QStringLiteral("overrides")).toObject();
}

/// Whether the cover fetch would actually accept @p url. A user-edited art
/// field can point anywhere, and the importer only fetches HTTPS from the
/// stores' own art hosts and from the one host Heroic's SteamGridDB picker
/// uses (cdn2.steamgriddb.com, not the whole domain — Kartend-vqltk), so an
/// override outside that is unusable and must not displace store art that
/// would have downloaded.
///
/// MIRRORS LauncherImportService::coverHostAllowlist("heroic") and
/// HttpClient's https-only, dot-boundary host match — utils/ cannot include
/// either (check-layering.py). Keep the list in step with that function;
/// this copy only narrows what the reader prefers and grants no fetch.
bool isSupportedCoverUrl(const QString &url) {
  const QUrl parsed(url);
  if (!parsed.isValid() || parsed.scheme() != QLatin1String("https")) {
    return false;
  }
  const QString host = parsed.host();
  for (const char *suffix : {"epicgames.com", "unrealengine.com", "gog.com", "gog-statics.com",
                             "media-amazon.com", "cdn2.steamgriddb.com"}) {
    const QString allowed = QLatin1String(suffix);
    if (host.compare(allowed, Qt::CaseInsensitive) == 0) {
      return true;
    }
    const QString dotSuffix = QLatin1Char('.') + allowed;
    if (host.size() > dotSuffix.size() && host.endsWith(dotSuffix, Qt::CaseInsensitive)) {
      return true;
    }
  }
  return false;
}

/// Epic URLs carry a literal "{ext}" that Heroic substitutes at use time;
/// left in place it is a 404. jpg is what Heroic itself picks.
QString substituteExt(QString url) {
  url.replace(QLatin1String("{ext}"), QLatin1String("jpg"));
  return url;
}

/// The user's custom art when the fetch can use it: portrait first, then
/// wide. Empty when neither edit is a supported URL, so the caller keeps the
/// store art.
QString editedCoverUrl(const QJsonObject &edits) {
  for (const QString &key : {QStringLiteral("art_square"), QStringLiteral("art_cover")}) {
    const QString candidate = substituteExt(edits.value(key).toString().trimmed());
    if (isSupportedCoverUrl(candidate)) {
      return candidate;
    }
  }
  return {};
}

/// Art Heroic happens to have on disk. Two opportunistic probes, both cheap:
/// the icon it downloads when the user creates a desktop shortcut, and — for
/// GOG — the icon the installer itself drops in the game folder. Everything
/// else in a Heroic library entry is a remote URL.
QString localIcon(const QString &configDir, const QString &appName, const QString &runner,
                  const QString &installPath) {
  if (runner == QLatin1String("gog") && !installPath.isEmpty()) {
    // Kartend-9guwj: installPath is an ABSOLUTE path straight out of Heroic's
    // JSON, so isSafePathComponent does not apply — Heroic legitimately installs
    // games anywhere. What is refused is a ".." segment, which is the only way a
    // crafted value resolves somewhere other than where it reads like it points.
    // This does NOT (and cannot) stop a JSON that simply names a different real
    // directory: that value is the trust boundary of "Heroic's own config
    // describes Heroic's own installs", and the probe still only reads a file
    // named exactly support/icon.png beneath it.
    const QStringList segments = QString(installPath)
                                     .replace(QLatin1Char('\\'), QLatin1Char('/'))
                                     .split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (!segments.contains(QLatin1String(".."))) {
      const QString nativeIcon = installPath + QStringLiteral("/support/icon.png");
      if (QFileInfo::exists(nativeIcon)) {
        return nativeIcon;
      }
    }
  }
  // Kartend-9guwj: appName comes from Heroic's JSON and is interpolated as a
  // single path COMPONENT, so a value like "../../../../home/user/Pictures/x"
  // would have made this probe read (and the importer then copy in as cover art)
  // a file the user never chose to share. Same treatment steamappinfo.cpp
  // already gives its library_assets_full relative paths.
  if (!PathUtils::isSafePathComponent(appName)) {
    return {};
  }
  // Heroic writes .jpg for the default (art_square) icon and .png when it
  // found a transparent one.
  for (const QString &suffix : {QStringLiteral(".png"), QStringLiteral(".jpg")}) {
    const QString candidate = configDir + QStringLiteral("/icons/") + appName + suffix;
    if (QFileInfo::exists(candidate)) {
      return candidate;
    }
  }
  return {};
}

} // namespace

auto defaultConfigDir() -> QString {
  const QStringList candidates = {
      QDir::homePath() + QStringLiteral("/.config/heroic"),
      QDir::homePath() + QStringLiteral("/.var/app/com.heroicgameslauncher.hgl/config/heroic"),
  };
  for (const QString &dir : candidates) {
    for (const CacheFile &cache : cacheFiles()) {
      if (QFileInfo::exists(dir + QLatin1Char('/') + QLatin1String(cache.relativePath))) {
        return dir;
      }
    }
  }
  return {};
}

auto installedGames(const QString &configDir) -> QList<Game> {
  QList<Game> games;
  if (configDir.isEmpty()) {
    return games;
  }
  QStringList seenAppNames;
  const QJsonObject overrides = readOverrides(configDir);
  for (const CacheFile &cache : cacheFiles()) {
    const QJsonArray entries = readGameArray(
        configDir + QLatin1Char('/') + QLatin1String(cache.relativePath), cache.arrayKey);
    for (const auto &value : entries) {
      const QJsonObject entry = value.toObject();
      if (!entry.value(QStringLiteral("is_installed")).toBool()) {
        continue;
      }
      Game game;
      game.appName = entry.value(QStringLiteral("app_name")).toString();
      game.title = entry.value(QStringLiteral("title")).toString();
      game.runner = entry.value(QStringLiteral("runner")).toString();
      if (game.runner.isEmpty()) {
        game.runner = QLatin1String(cache.defaultRunner);
      }
      if (game.appName.isEmpty()) {
        continue;
      }
      // Kartend-hbghw: a runner Kartend does not know (Heroic 3.0's Steam and
      // itch.io stores, or anything newer) would otherwise go straight into a
      // heroic:// launch link nobody checked. Skip it before it reserves its
      // appName, so a known-runner entry with the same id still comes in.
      if (!isKnownRunner(game.runner)) {
        qCInfo(lcHeroicLibrary).nospace() << "Skipping installed Heroic game " << game.appName
                                          << " with unsupported runner " << game.runner;
        continue;
      }
      if (seenAppNames.contains(game.appName)) {
        continue;
      }
      if (game.title.isEmpty()) {
        game.title = game.appName;
      }
      seenAppNames.append(game.appName);
      // Portrait first — the grid is portrait — then the wide fallback.
      game.coverUrl = entry.value(QStringLiteral("art_square")).toString();
      if (game.coverUrl.isEmpty()) {
        game.coverUrl = entry.value(QStringLiteral("art_cover")).toString();
      }
      game.coverUrl = substituteExt(game.coverUrl);
      // The user's edits in Heroic win where they are usable. Each field is
      // independent: a title edit applies even when the edited art does not.
      const QJsonObject edits = overrides.value(game.appName).toObject();
      const QString editedTitle = edits.value(QStringLiteral("title")).toString().trimmed();
      if (!editedTitle.isEmpty()) {
        game.title = editedTitle;
      }
      const QString editedCover = editedCoverUrl(edits);
      if (!editedCover.isEmpty()) {
        game.coverUrl = editedCover;
      }
      const QJsonObject install = entry.value(QStringLiteral("install")).toObject();
      game.iconPath = localIcon(configDir, game.appName, game.runner,
                                install.value(QStringLiteral("install_path")).toString());
      games.append(game);
    }
  }
  std::sort(games.begin(), games.end(),
            [](const Game &a, const Game &b) { return a.title.localeAwareCompare(b.title) < 0; });
  return games;
}

auto launchUri(const Game &game) -> QString {
  const auto encode = [](const QString &value) {
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
  };
  return QStringLiteral("heroic://launch?appName=%1&runner=%2")
      .arg(encode(game.appName), encode(game.runner));
}

} // namespace HeroicLibrary
