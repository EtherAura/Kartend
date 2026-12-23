#ifndef QUERYHELPERS_H
#define QUERYHELPERS_H

#include "collectiontypes.h"
#include "searchqueryparser.h"

#include <QString>
#include <QVariant>
#include <QVector>

struct FolderBrowsingOptions;

// Pure helpers extracted from QueryManager so SQL/FTS pre-processing and
// alphabetical sort-priority rules can be unit-tested without instantiating
// QueryManager (which owns a QSqlDatabase + worker-thread state).
//
// See bd for the broader extraction effort.
namespace QueryHelpers {

// Builds an FTS5 prefix query from a raw user search string.
//
// - Trims and sanitizes the input by collapsing any non-alphanumeric/
//   underscore runs to spaces.
// - Splits on whitespace, appends '*' to each token (prefix match), and
//   joins with " AND ".
// - Returns an empty string when the input is blank or fully-sanitized away.
[[nodiscard]] auto buildFtsPrefixQuery(const QString &raw) -> QString;

// Returns the human-readable display name for a file base name by replacing
// underscores with spaces and collapsing extra whitespace.
[[nodiscard]] auto displayNameForBase(const QString &baseName) -> QString;

// Returns the alphabetical sort priority bucket for a string's first
// character. Lower priorities sort first (ascending order).
//
// Buckets:
//   0 - Bracketed text starting with '[' or '('
//   1 - Other punctuation/symbol prefixes
//   2 - Digits (or apostrophe-prefixed digit, e.g. "'89")
//   3 - Letters, empty strings, or apostrophe-prefixed letters
[[nodiscard]] auto characterSortPriority(const QString &text) -> int;

// Returns the ORDER BY clause for a given SortMode.
//
//   useSortPrefix=true emits the `sort_<col>` aliases used in the
//     deduplicated GROUP BY queries (fetchItemsRange) where MIN(name) etc.
//     are aliased to avoid SQLite's "no such column" error.
//   useSortPrefix=false emits the bare `<col>` references used in non-
//     aliased queries (fetchItemPosition, fetchItemCount).
//   withLimitOffset=true appends ` LIMIT ? OFFSET ?` for paginated queries.
//
// The collection_uuid column is never sort-aliased — it's the grouping key,
// so its name is the same in both styles.
//
// SortModes that don't have a dedicated SQL ORDER BY (NameAscending,
// ArtworkFirst, ArtworkLast, Random) fall through to alphabetical ascending
// since artwork-presence and randomness are handled by sorted_items_cache,
// not by SQL ORDER BY.
[[nodiscard]] auto orderByForSortMode(SortMode mode, bool useSortPrefix, bool withLimitOffset)
    -> QString;

// Returns a comma-separated placeholder list for SQL `IN (...)` clauses.
//
//   placeholderList(0) -> ""           (caller is expected to handle empty)
//   placeholderList(1) -> "?"
//   placeholderList(3) -> "?, ?, ?"
//
// Note: this is the bare list, no parentheses. For the temp-table-aware
// `EXISTS (SELECT ...) | IN (?, ?, ...)` switch, see
// QueryManager::buildUuidFilterClause which decides between the two forms
// based on uuid count vs SQLite's variable bind limit.
[[nodiscard]] auto placeholderList(int n) -> QString;

// The effective folder restriction shared by counts, ranges and the sorted cache.
// An empty subfolder can mean either the root alone or the entire collection.
struct FolderScope {
  QString subfolder;
  bool rootOnly = false;

  [[nodiscard]] QString clause(bool joined = false) const;
  [[nodiscard]] QString likePattern() const;
};

[[nodiscard]] auto folderScope(const FolderBrowsingOptions &options, const QString &freeText,
                               const QString &tokenSql) -> FolderScope;

/// Result of compiling a SearchQuery into SQL fragments.
///
/// `sql` is a concatenated string of " AND ..." clauses (always leading with
/// a space + AND so it can be appended directly to an existing WHERE chain).
/// `binds` is the parallel list of values to addBindValue() in order. The
/// shape matches both fetch paths (range + count) so the same compiled
/// fragments can be plugged in either place.
struct SearchTokenClauses {
  QString sql;
  QVector<QVariant> binds;
};

/// Compiles the per-token portion of a SearchQueryParser::SearchQuery into
/// SQL clauses + bind values. `itemsTableAlias` is the qualifier used on
/// columns from the items table in the surrounding SELECT (use empty string
/// when items columns appear unqualified). The tag / favorite tokens build
/// correlated subqueries that join against item_metadata / playlist_items.
[[nodiscard]] auto buildSearchTokenClauses(const SearchQueryParser::SearchQuery &query,
                                           const QString &itemsTableAlias) -> SearchTokenClauses;

} // namespace QueryHelpers

#endif // QUERYHELPERS_H
