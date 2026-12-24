// Per-item editor for artwork override paths.
#include "itemartworklinksdialog.h"

#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QVariant>
#include <QVBoxLayout>

#include "itemartwork.h"

namespace {
constexpr int kColumnLabel = 0;
constexpr int kColumnPath = 1;
constexpr int kColumnBrowse = 2;
constexpr int kColumnClear = 3;
} // namespace

ItemArtworkLinksDialog::ItemArtworkLinksDialog(QWidget *parent) : QDialog(parent) {
  setupUi();
}

void ItemArtworkLinksDialog::setupUi() {
  setWindowTitle(tr("Artwork links"));
  resize(640, 360);

  auto *layout = new QVBoxLayout(this);

  auto *header = new QLabel(this);
  header->setObjectName("artworkLinksHeader");
  header->setWordWrap(true);
  header->setText(tr("Pick a file for any artwork type. Clearing the path falls back to "
                     "auto-discovery for standard types; custom types stay hidden until a file "
                     "is set."));
  layout->addWidget(header);

  m_table = new QTableWidget(0, 4, this);
  m_table->setHorizontalHeaderLabels({tr("Type"), tr("Override path"), QString(), QString()});
  m_table->horizontalHeader()->setSectionResizeMode(kColumnLabel, QHeaderView::ResizeToContents);
  m_table->horizontalHeader()->setSectionResizeMode(kColumnPath, QHeaderView::Stretch);
  m_table->horizontalHeader()->setSectionResizeMode(kColumnBrowse, QHeaderView::ResizeToContents);
  m_table->horizontalHeader()->setSectionResizeMode(kColumnClear, QHeaderView::ResizeToContents);
  m_table->verticalHeader()->setVisible(false);
  m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
  // Row label and the browse/clear buttons are display-only / action cells;
  // the path column accepts direct edits so users can paste an existing
  // absolute path without needing to round-trip through a file picker.
  m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::SelectedClicked |
                           QAbstractItemView::EditKeyPressed | QAbstractItemView::AnyKeyPressed);
  connect(m_table, &QTableWidget::itemChanged, this, &ItemArtworkLinksDialog::onItemChanged);
  layout->addWidget(m_table, /*stretch=*/1);

  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void ItemArtworkLinksDialog::setItemTitle(const QString &title) {
  if (auto *header = findChild<QLabel *>("artworkLinksHeader")) {
    if (title.isEmpty()) {
      header->setText(tr("Pick a file for any artwork type."));
    } else {
      header->setText(tr("Artwork links for: %1").arg(title));
    }
  }
}

void ItemArtworkLinksDialog::setTypeRows(const QStringList &standardTypes,
                                         const QStringList &customTypes) {
  m_table->setRowCount(0);
  m_rowTypeIds.clear();
  m_rowIsStandard.clear();
  for (const QString &type : standardTypes) {
    QString display = ItemArtworkStore::standardTypeDisplayName(type);
    if (display.isEmpty()) {
      display = type;
    }
    appendRow(type, display, /*isStandard=*/true);
  }
  for (const QString &type : customTypes) {
    appendRow(type, type, /*isStandard=*/false);
  }
}

void ItemArtworkLinksDialog::appendRow(const QString &typeId, const QString &displayLabel,
                                       bool isStandard) {
  const int row = m_table->rowCount();
  m_table->insertRow(row);
  m_rowTypeIds.append(typeId);
  m_rowIsStandard.append(isStandard);

  auto *labelItem = new QTableWidgetItem(displayLabel);
  labelItem->setFlags(labelItem->flags() & ~Qt::ItemIsEditable);
  if (!isStandard) {
    labelItem->setToolTip(tr("Custom type — only resolves via this dialog (no auto-discovery)."));
  }
  m_table->setItem(row, kColumnLabel, labelItem);

  auto *pathItem = new QTableWidgetItem(QString());
  pathItem->setToolTip(defaultPathToolTip(row));
  m_table->setItem(row, kColumnPath, pathItem);

  auto *browseBtn = new QToolButton(m_table);
  browseBtn->setText(tr("Browse…"));
  browseBtn->setToolTip(tr("Pick an artwork file"));
  connect(browseBtn, &QToolButton::clicked, this, [this, row]() { onBrowseClicked(row); });
  m_table->setCellWidget(row, kColumnBrowse, browseBtn);

  auto *clearBtn = new QToolButton(m_table);
  clearBtn->setText(tr("Clear"));
  clearBtn->setToolTip(tr("Remove the override and restore default behaviour"));
  connect(clearBtn, &QToolButton::clicked, this, [this, row]() { onClearClicked(row); });
  m_table->setCellWidget(row, kColumnClear, clearBtn);
}

void ItemArtworkLinksDialog::setOverrides(const QHash<QString, QString> &overrides) {
  for (int row = 0; row < m_rowTypeIds.size(); ++row) {
    const QString &typeId = m_rowTypeIds.at(row);
    const QString path = overrides.value(typeId);
    setOverrideTextForRow(row, path);
  }
}

QHash<QString, QString> ItemArtworkLinksDialog::overrides() const {
  QHash<QString, QString> out;
  for (int row = 0; row < m_rowTypeIds.size(); ++row) {
    const QString &typeId = m_rowTypeIds.at(row);
    const QString text = currentOverrideForRow(row).trimmed();
    if (text.isEmpty()) {
      continue;
    }
    // A row whose value still matches the auto-discovered path is
    // treated as "no override" — promoting it to a DB override would
    // freeze the path and stop future auto-discovery from following
    // file renames inside `{artwork}/{type}/`.
    if (rowShowsAutoPath(row)) {
      continue;
    }
    out.insert(typeId, text);
  }
  return out;
}

void ItemArtworkLinksDialog::setAutoResolvedPaths(const QHash<QString, QString> &autoPaths) {
  m_autoPathByType = autoPaths;
  for (int row = 0; row < m_rowTypeIds.size(); ++row) {
    const QString &typeId = m_rowTypeIds.at(row);
    QTableWidgetItem *item = m_table->item(row, kColumnPath);
    if (!item) {
      continue;
    }
    // Only auto-fill rows that don't already carry a real override —
    // we don't want to overwrite a saved path with the auto hint.
    if (!item->text().trimmed().isEmpty()) {
      continue;
    }
    const QString autoPath = autoPaths.value(typeId);
    if (autoPath.isEmpty()) {
      continue;
    }
    item->setText(autoPath);
  }
  // The new map can also change the look of rows whose text stayed the same.
  for (int row = 0; row < m_rowTypeIds.size(); ++row) {
    updateRowLook(row);
  }
}

bool ItemArtworkLinksDialog::rowShowsAutoPath(int row) const {
  const QString text = currentOverrideForRow(row).trimmed();
  return !text.isEmpty() && m_autoPathByType.value(m_rowTypeIds.value(row)) == text;
}

QString ItemArtworkLinksDialog::defaultPathToolTip(int row) const {
  return m_rowIsStandard.value(row) ? tr("Leave empty to auto-discover from {artworkDirectory}/%1/")
                                          .arg(m_rowTypeIds.value(row))
                                    : tr("Leave empty to hide this custom type from the gallery.");
}

void ItemArtworkLinksDialog::updateRowLook(int row) {
  QTableWidgetItem *item = m_table->item(row, kColumnPath);
  if (!item || row >= m_rowTypeIds.size()) {
    return; // the row is still being built
  }
  // Every setter below emits itemChanged again. The view needs those signals
  // to repaint, so they stay on and onItemChanged() ignores them instead.
  const QScopedValueRollback<bool> updating(m_updatingRowLook, true);
  if (rowShowsAutoPath(row)) {
    QFont f = item->font();
    f.setItalic(true);
    item->setFont(f);
    // Use the disabled-text role so the auto hint adapts to the
    // active palette (dark / light) instead of a fixed gray.
    item->setForeground(palette().brush(QPalette::Disabled, QPalette::Text));
    item->setToolTip(tr("Auto-discovered from %1. Edit to override.")
                         .arg(m_autoPathByType.value(m_rowTypeIds.at(row))));
    return;
  }
  // Drop the item's own font and foreground so the row follows the table's
  // font and the palette. A row without them is left alone: a data change
  // would make the view reload an open editor and lose what is being typed.
  for (const int role : {Qt::FontRole, Qt::ForegroundRole}) {
    if (item->data(role).isValid()) {
      item->setData(role, QVariant());
    }
  }
  item->setToolTip(defaultPathToolTip(row));
}

void ItemArtworkLinksDialog::onItemChanged(QTableWidgetItem *item) {
  if (m_updatingRowLook || item->column() != kColumnPath) {
    return;
  }
  updateRowLook(item->row());
}

void ItemArtworkLinksDialog::changeEvent(QEvent *event) {
  QDialog::changeEvent(event);
  // The auto-hint rows bake palette(Disabled, Text) as a concrete brush, so
  // they need the new palette's one. All other rows carry no foreground of
  // their own and follow the palette by themselves.
  if (event->type() == QEvent::PaletteChange && m_table) {
    for (int row = 0; row < m_table->rowCount(); ++row) {
      updateRowLook(row);
    }
  }
}

QString ItemArtworkLinksDialog::currentOverrideForRow(int row) const {
  if (row < 0 || row >= m_table->rowCount()) {
    return {};
  }
  QTableWidgetItem *item = m_table->item(row, kColumnPath);
  return item ? item->text() : QString();
}

void ItemArtworkLinksDialog::setOverrideTextForRow(int row, const QString &path) {
  if (row < 0 || row >= m_table->rowCount()) {
    return;
  }
  if (auto *item = m_table->item(row, kColumnPath)) {
    item->setText(path);
  }
}

void ItemArtworkLinksDialog::onBrowseClicked(int row) {
  if (row < 0 || row >= m_table->rowCount()) {
    return;
  }
  QString startDir = currentOverrideForRow(row);
  if (!startDir.isEmpty()) {
    startDir = QFileInfo(startDir).absolutePath();
  }
  if (startDir.isEmpty()) {
    startDir = m_browseStartDir;
  }
  // Image-only filter mirrors ArtworkUtils' supported extensions plus a
  // permissive "Any file" fallback so the user can still pick something
  // unusual (e.g. a converted .tga) without us blocking it here. The
  // gallery renders whatever QPixmap can decode at runtime.
  const QString filters = tr("Image files (*.png *.jpg *.jpeg *.bmp *.gif *.webp);;Any file (*)");
  const QString chosen =
      QFileDialog::getOpenFileName(this, tr("Select artwork file"), startDir, filters);
  if (chosen.isEmpty()) {
    return;
  }
  setOverrideTextForRow(row, chosen);
}

void ItemArtworkLinksDialog::onClearClicked(int row) {
  setOverrideTextForRow(row, QString());
}
