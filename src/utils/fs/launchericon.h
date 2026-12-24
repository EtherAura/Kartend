#ifndef KARTEND_UTILS_FS_LAUNCHERICON_H
#define KARTEND_UTILS_FS_LAUNCHERICON_H

#include <QString>
#include <QStringList>

/// The icon an installed launcher ships for itself, for a collection imported
/// from it (Kartend-lthng). Lookup only: nothing is bundled, copied or cached.
namespace LauncherIcon {

/// The `share` roots to look for a launcher's icon in: DesktopEntryFile::
/// defaultShareRoots() in its order, then the FlatpakLibrary::
/// defaultExportRoots() it does not list already. A session's XDG_DATA_DIRS need
/// not name Flatpak's export folders, and a launcher installed only as a Flatpak
/// has its icon nowhere else. Empty on Windows.
[[nodiscard]] QStringList defaultShareRoots();

/// Icon file of the launcher behind `importSource` (a CollectionConfig::
/// importSource id) under the given `share` roots, or an empty string.
///
/// Tries the launcher's native icon name, then its Flatpak application id, each
/// through DesktopEntryFile::findIcon, so sizes and root order follow its rules.
/// Production callers pass defaultShareRoots() above.
///
/// Empty when that launcher has no icon installed, and always for the ids that
/// name a mechanism rather than a launcher (xdg, esde, esfolder) and for unknown
/// or blank ids. No generic icon is ever substituted.
[[nodiscard]] QString findInstalled(const QString &importSource, const QStringList &shareRoots);

} // namespace LauncherIcon

#endif
