#ifndef PRESEARCHSTATEMANAGER_H
#define PRESEARCHSTATEMANAGER_H

#include <functional>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QScrollArea>
#include <QString>
class QScrollBar;
class QWidget;
class ItemWidget;
class ScrollDataStore;
class WidgetPoolManager;
class IArtworkManager;

/**
 * @brief Manages pre-search widget state for fast search result restoration.
 *
 * When a user begins a search, this manager saves the current widget state
 * (loaded media rows, scroll position, artwork) so that exiting search can
 * instantly restore the view without reloading artwork from disk.
 */
class PreSearchStateCache : public QObject {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(PreSearchStateCache)
public:
  explicit PreSearchStateCache(QObject *parent = nullptr);
  ~PreSearchStateCache() override = default;

  /**
   * @brief Set external dependencies.
   * @param scrollArea The scroll area containing the view
   * @param gridContainer The grid container widget (for reparenting)
   */
  void setReferences(QScrollArea *scrollArea, QWidget *gridContainer);

  // ─────────────────────────────────────────────────────────────────────────
  // State Management
  // ─────────────────────────────────────────────────────────────────────────

  /**
   * @brief Check if there is saved pre-search state.
   */
  [[nodiscard]] bool hasSavedState() const { return !m_savedWidgets.isEmpty(); }

  /**
   * @brief Get saved scroll position.
   */
  [[nodiscard]] int savedScrollPosition() const { return m_savedScrollPosition; }

  /**
   * @brief Save current widget state before search.
   *
   * Moves active widgets to saved state and hides them, reparenting to
   * gridContainer so they survive virtual container cleanup.
   *
   * @param activeWidgets Current active widget map (will be cleared)
   * @param store Media backing the current view
   * @param getFilteredIndex Maps visual indices to actual indices in this view
   * @return true if state was saved, false if already had saved state or no
   * widgets
   */
  bool saveState(QHash<int, ItemWidget *> &activeWidgets, const ScrollDataStore &store,
                 const std::function<int(int)> &getFilteredIndex);

  /**
   * @brief Restore saved widget state after search exit.
   *
   * Deletes current search result widgets and restores saved widgets.
   *
   * @param activeWidgets Current search result widgets (will be cleared and
   * replaced)
   * @param store Original collection's store, possibly rebuilt with placeholders
   * @param virtualContainer Container to reparent widgets to
   * @param widgetPool Widget pool to clear (prevents double-delete)
   * @param artworkManager Artwork manager to clear references
   * @param getPositionFunc Function to get item position: (int index) -> QPoint
   * @param itemWidth Widget width
   * @param itemHeight Widget height
   * @return true if state was restored
   */
  bool restoreState(QHash<int, ItemWidget *> &activeWidgets, ScrollDataStore &store,
                    QWidget *virtualContainer, WidgetPoolManager *widgetPool,
                    IArtworkManager *artworkManager,
                    const std::function<QPoint(int)> &getPositionFunc, int itemWidth,
                    int itemHeight);

  /**
   * @brief Discard saved state without restoring.
   */
  void discardSavedState();

private:
  QPointer<QScrollArea> m_scrollArea;
  QWidget *m_gridContainer = nullptr;

  struct SavedMediaRow {
    int mediaIndex;
    QString rawPath;
    QString name;
  };
  QHash<int, ItemWidget *> m_savedWidgets;
  QList<SavedMediaRow> m_savedMediaRows;
  int m_savedScrollPosition = 0;
};

#endif // PRESEARCHSTATEMANAGER_H
