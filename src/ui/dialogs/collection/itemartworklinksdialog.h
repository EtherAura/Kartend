#ifndef ITEMARTWORKLINKSDIALOG_H
#define ITEMARTWORKLINKSDIALOG_H

#include <QDialog>
#include <QHash>
#include <QString>
#include <QStringList>

QT_BEGIN_NAMESPACE
class QPushButton;
class QTableWidget;
class QTableWidgetItem;
QT_END_NAMESPACE

/// Per-item editor for artwork override paths. Shows one row
/// per artwork type — every standard type (box, screenshot, …) plus the
/// collection's user-defined custom types — letting the user pick a file for
/// any of them. Auto-discovery is intentionally NOT exposed here: the
/// override path either points at a real file or is cleared (which removes
/// the row from `item_artwork`). Standard types fall back to the
/// `{artworkDirectory}/{type}/{baseName}.{ext}` subdirectory layout when no
/// override is set; custom types only resolve via this dialog.
///
/// The dialog operates on an in-memory snapshot. Callers feed the existing
/// override map via `setOverrides()` and read the user's edits via
/// `overrides()` after `accept()`. Persistence (insert/update/delete in the
/// `item_artwork` table) is the caller's responsibility — typically the
/// DetailsPaneManager, which knows the owning collection's UUID.
class ItemArtworkLinksDialog : public QDialog {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(ItemArtworkLinksDialog)
public:
  explicit ItemArtworkLinksDialog(QWidget *parent = nullptr);

  /// Header text shown above the table. Typically the displayed item name so
  /// the user knows which item they are editing.
  void setItemTitle(const QString &title);

  /// Provides the artwork-type rows to render. `standardTypes` carries the
  /// canonical (lowercase) ids returned by `ItemArtworkStore::standardTypes()`
  /// — each rendered with a friendly display name. `customTypes` carries the
  /// collection's user-defined ids (rendered as-is until a friendly-name
  /// registry exists).
  void setTypeRows(const QStringList &standardTypes, const QStringList &customTypes);

  /// Replaces the override path column with the supplied map (artwork type id
  /// -> absolute override path). Any types not present in the map render as
  /// blank (auto-discovery for standard types, "(none)" for custom types).
  void setOverrides(const QHash<QString, QString> &overrides);

  /// Returns the current map of artwork type id -> override path. Trimmed
  /// empty strings are dropped so the caller can compute insert/update/delete
  /// diffs against the original map. Rows still holding an auto-discovered
  /// path (untouched by the user since `setAutoResolvedPaths` was called) are
  /// also dropped — those entries should stay auto-discovered, not be frozen
  /// as overrides.
  [[nodiscard]] QHash<QString, QString> overrides() const;

  /// Visualises which type rows already resolve to a file on disk even
  /// when no DB override is set. Each entry's path is rendered in the
  /// path column in italic + muted color so the user can tell the row
  /// is "mapped (auto)" without having to remember that
  /// `{artwork}/{type}/{baseName}.ext` is the auto layout. The caller
  /// must call this AFTER `setTypeRows` + `setOverrides`; auto values
  /// only fill rows whose override column is still empty. A row keeps the
  /// look only while it shows its auto path; editing or clearing it brings
  /// the default look back.
  void setAutoResolvedPaths(const QHash<QString, QString> &autoPaths);

  /// Optional: a starting directory for the file picker. Typically the
  /// collection's artwork directory so the user lands near their existing
  /// art tree.
  void setBrowseStartDirectory(const QString &dir) { m_browseStartDir = dir; }

protected:
  // Re-stamp the muted disabled-text brush on the auto-hint rows when the
  // system palette changes at runtime (the brush is baked into each item).
  // Rows showing anything else follow the palette without help.
  void changeEvent(QEvent *event) override;

private slots:
  void onItemChanged(QTableWidgetItem *item);
  void onBrowseClicked(int row);
  void onClearClicked(int row);

private:
  void setupUi();
  void appendRow(const QString &typeId, const QString &displayLabel, bool isStandard);
  [[nodiscard]] QString currentOverrideForRow(int row) const;
  void setOverrideTextForRow(int row, const QString &path);
  /// True while the row's trimmed text is non-empty and equals the auto path
  /// for its type. Such a row is an auto hint, not an override.
  [[nodiscard]] bool rowShowsAutoPath(int row) const;
  /// The path cell's tooltip while the row is not an auto hint.
  [[nodiscard]] QString defaultPathToolTip(int row) const;
  /// Gives the path cell the auto-hint look (italic, muted, "Auto-discovered"
  /// tooltip) or the default one, as `rowShowsAutoPath()` says.
  void updateRowLook(int row);

  QTableWidget *m_table = nullptr;
  /// Set while `updateRowLook()` changes an item, so that `onItemChanged()`
  /// ignores the signals this causes.
  bool m_updatingRowLook = false;
  QString m_browseStartDir;
  /// Tracks each row's canonical type id. The label column is display-only
  /// (translatable for standard types) so we can't recover the id from it
  /// after the row is built.
  QStringList m_rowTypeIds;
  /// Whether the row is a standard type (true) or a user-defined custom type
  /// (false). Picks the path cell's default tooltip, which differs between
  /// the two.
  QList<bool> m_rowIsStandard;
  /// Snapshot of the auto-discovered path for each row, captured at
  /// `setAutoResolvedPaths` time. Decides which rows look auto-discovered,
  /// and is used in `overrides()` to skip rows the user did not touch so
  /// the auto value isn't promoted to a frozen DB override on accept.
  QHash<QString, QString> m_autoPathByType;
};

#endif // ITEMARTWORKLINKSDIALOG_H
