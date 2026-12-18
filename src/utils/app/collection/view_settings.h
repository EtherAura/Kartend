#ifndef KARTEND_UTILS_APP_COLLECTION_VIEW_SETTINGS_H
#define KARTEND_UTILS_APP_COLLECTION_VIEW_SETTINGS_H

// Leaf struct peeled out of GeneralSettings (Kartend-q1w6). Sort + list
// column widths, collection-categorization filters, the View menu chrome
// toggles (menubar/toolbar/status bar/fullscreen), and the placeholder-title
// overlay.

#include <QString>

#include "../collectiontypes.h" // SortMode

struct ViewSettings {
  SortMode sortMode = SortMode::NameAscending; // Current sort mode
  bool excludeSubfoldersFromSort = false;      // Exclude subfolders/subcollections from sorting
  int listCollectionColumnWidth = 150;         // Collection column width in list view
  int listArtworkColumnWidth = 32;             // Artwork column width in list view
  // User-visible label matching CollectionConfig::type (with parent-chain
  // inheritance); empty means "show all types".
  QString collectionTypeFilter;
  // Collapses every subcollection tile out of the current view regardless of
  // type, leaving only media items.
  bool hideSubcollectionTiles = false;
  // When an item falls back to placeholder art, draw the item's title text
  // on top of the placeholder. Pairs well with hideTitles=on so the title
  // only appears where it adds information.
  bool showTitleInPlaceholder = false;
  // View-mode toggles (F10 / F8 / F11). Defaults match the original .ui
  // "all visible, not fullscreen" state.
  bool showMenuBar = true;
  bool showToolbar = true;
  bool touchMode = false;
  /// View → Show Status Bar (user request 2026-11-21). The bar itself is
  /// created lazily by the first status message, so `true` means "show it
  /// once there is something to say", not "always reserve the strip".
  bool showStatusBar = true;
  /// Scrollbars stay hidden until the pointer is over their area (user
  /// request 2026-08-18). Applies to the item grid, the collection tree
  /// and the details pane; keyboard/gamepad scrolling is unaffected since
  /// only the bar's visibility changes, never the scrolling itself.
  bool scrollbarsOnHoverOnly = false;
  /// Show the collection name / breadcrumb path in the toolbar (user
  /// request 2026-08-18). Off hides both the title and the subfolder path,
  /// leaving the toolbar to its controls.
  ///
  /// Defaults OFF (user request 2026-08-22). The window title already names
  /// the collection, and the navigation sidebar shows where you are in the
  /// hierarchy, so the toolbar copy was a third statement of the same thing.
  /// Anyone who had it on keeps it: the key is written to the config, so only
  /// installs with no value stored take this default.
  bool showToolbarBreadcrumbs = false;
  bool fullscreen = false;
  // Defaulted memberwise equality — keeps GeneralSettings::operator== and the
  // settings dirty-check field-complete automatically (Kartend-6oqat).
  bool operator==(const ViewSettings &) const = default;
};

#endif // KARTEND_UTILS_APP_COLLECTION_VIEW_SETTINGS_H
