#ifndef DATABASESCHEMA_H
#define DATABASESCHEMA_H

#include <QString>

class QSqlDatabase;

namespace DatabaseSchema {

// Names belong to a single owner thread. Only registry access is serialized.
// The caller opens, uses and closes the handle on that thread.
[[nodiscard]] QSqlDatabase registerConnection(const QString &name);
[[nodiscard]] QSqlDatabase lookupConnection(const QString &name);
void removeConnection(const QString &name);

bool openConnection(QSqlDatabase &db, const QString &dbPath);

void applyConnectionPragmas(QSqlDatabase &db);

void createTables(QSqlDatabase &db);

void createIndexes(QSqlDatabase &db);

} // namespace DatabaseSchema

#endif
