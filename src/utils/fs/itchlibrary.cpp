#include "itchlibrary.h"

#include <algorithm>
#include <atomic>

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QUrl>

using ErrorUtils::ErrorCode;
using ErrorUtils::ErrorContext;

namespace ItchLibrary {

namespace {

QString databasePath(const QString &configDir) {
  return configDir + QStringLiteral("/db/butler.db");
}

/// itch classifies every page it hosts; only some of them are games. An empty
/// or unknown classification is kept — a cave exists because the user
/// installed something, and a missing metadata row is not evidence against it.
bool isGameClassification(const QString &classification) {
  if (classification.isEmpty()) {
    return true;
  }
  return classification == QLatin1String("game") || classification == QLatin1String("game_mod");
}

} // namespace

auto defaultConfigDir() -> QString {
  return defaultConfigDir(QDir::homePath());
}

auto defaultConfigDir(const QString &homeDir) -> QString {
  if (homeDir.isEmpty()) {
    return {};
  }
  const QDir home(homeDir);
  const QStringList candidates = {
      home.filePath(QStringLiteral(".config/itch")),
      home.filePath(QStringLiteral(".var/app/io.itch.itch/config/itch")),
  };
  for (const QString &dir : candidates) {
    if (QFileInfo(databasePath(dir)).isFile()) {
      return dir;
    }
  }
  return {};
}

auto installedGames(const QString &configDir) -> ErrorUtils::Result<QList<Game>> {
  const QString dbPath = databasePath(configDir);
  if (!QFileInfo::exists(dbPath)) {
    return ErrorContext::error(ErrorCode::FileNotFound, "itch database not found",
                               "ItchLibrary::installedGames")
        .withDetails(dbPath);
  }

  // Unique connection name per call: this can run concurrently from the
  // startup-sync worker while the GUI thread probes availability, and
  // QSqlDatabase connection names are process-global.
  static std::atomic<int> connectionCounter{0};
  const QString connectionName =
      QStringLiteral("itch_butler_%1").arg(connectionCounter.fetch_add(1));

  QList<Game> games;
  QString errorMessage;
  ErrorCode errorCode = ErrorCode::Success;
  {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    db.setDatabaseName(dbPath);
    db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
    if (!db.open()) {
      errorCode = ErrorCode::DatabaseConnectionFailed;
      errorMessage = db.lastError().text();
    } else {
      // Two SELECT * reads and an in-memory join rather than one SQL join:
      // butler is a moving target that has renamed and added columns across
      // versions, so naming columns up front would reject databases that are
      // perfectly readable, and record-index lookups degrade per column
      // instead (mirrors LutrisLibrary).
      struct GameMeta {
        QString title;
        QString classification;
        QString coverUrl;
      };
      QHash<QString, GameMeta> metaById;
      QSqlQuery gamesQuery(db);
      if (gamesQuery.exec(QStringLiteral("SELECT * FROM games"))) {
        const QSqlRecord record = gamesQuery.record();
        const int idCol = record.indexOf(QStringLiteral("id"));
        const int titleCol = record.indexOf(QStringLiteral("title"));
        const int classCol = record.indexOf(QStringLiteral("classification"));
        const int stillCol = record.indexOf(QStringLiteral("still_cover_url"));
        const int coverCol = record.indexOf(QStringLiteral("cover_url"));
        while (idCol >= 0 && gamesQuery.next()) {
          GameMeta meta;
          meta.title = titleCol >= 0 ? gamesQuery.value(titleCol).toString() : QString();
          meta.classification = classCol >= 0 ? gamesQuery.value(classCol).toString() : QString();
          // still_cover_url is populated only for games whose cover is
          // animated; the plain cover_url is the usual one.
          meta.coverUrl = stillCol >= 0 ? gamesQuery.value(stillCol).toString() : QString();
          if (meta.coverUrl.isEmpty() && coverCol >= 0) {
            meta.coverUrl = gamesQuery.value(coverCol).toString();
          }
          metaById.insert(gamesQuery.value(idCol).toString(), meta);
        }
      }

      QSqlQuery cavesQuery(db);
      if (!cavesQuery.exec(QStringLiteral("SELECT * FROM caves"))) {
        errorCode = ErrorCode::DatabaseQueryFailed;
        errorMessage = cavesQuery.lastError().text();
      } else {
        const QSqlRecord record = cavesQuery.record();
        const int idCol = record.indexOf(QStringLiteral("id"));
        const int gameIdCol = record.indexOf(QStringLiteral("game_id"));
        const int folderCol = record.indexOf(QStringLiteral("install_folder_name"));
        if (idCol < 0) {
          errorCode = ErrorCode::DatabaseQueryFailed;
          errorMessage = QStringLiteral("caves table lacks an id column");
        } else {
          while (cavesQuery.next()) {
            Game game;
            game.caveId = cavesQuery.value(idCol).toString();
            if (game.caveId.isEmpty()) {
              continue;
            }
            const GameMeta metadata = gameIdCol >= 0
                                          ? metaById.value(cavesQuery.value(gameIdCol).toString())
                                          : GameMeta{};
            if (!isGameClassification(metadata.classification)) {
              continue;
            }
            game.title = metadata.title;
            game.coverUrl = metadata.coverUrl;
            if (game.title.isEmpty() && folderCol >= 0) {
              // Better than the cave's uuid when the metadata row is gone.
              game.title = cavesQuery.value(folderCol).toString();
            }
            if (game.title.isEmpty()) {
              continue;
            }
            games.append(game);
          }
        }
      }
      db.close();
    }
  }
  // The QSqlDatabase handle must be out of scope before the connection is
  // removed, or Qt warns about a connection still in use.
  QSqlDatabase::removeDatabase(connectionName);

  if (errorCode != ErrorCode::Success) {
    return ErrorContext::error(errorCode, "Cannot read the itch database",
                               "ItchLibrary::installedGames")
        .withDetails(QString("%1: %2").arg(dbPath, errorMessage));
  }
  std::sort(games.begin(), games.end(),
            [](const Game &a, const Game &b) { return a.title.localeAwareCompare(b.title) < 0; });
  return games;
}

auto launchUri(const Game &game) -> QString {
  // Kartend-9guwj: caveId comes raw from butler.db, so it is percent-encoded
  // before interpolation — a value containing '?', '#' or '/' would otherwise
  // reshape the URI into a different path, query or fragment. The sibling
  // HeroicLibrary::launchUri already encoded its interpolated values; these two
  // adjacent functions simply disagreed.
  return QStringLiteral("itch://caves/") +
         QString::fromLatin1(QUrl::toPercentEncoding(game.caveId)) + QStringLiteral("/launch");
}

} // namespace ItchLibrary
