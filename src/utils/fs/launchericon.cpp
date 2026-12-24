#include "launchericon.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>

#include "desktopentry.h"
#include "flatpaklibrary.h"

namespace LauncherIcon {

namespace {

/// Icon names per import source, in the order they are tried. The keys are the
/// LauncherImportService::kSource… ids, spelled out because utils/ cannot include
/// a modules/ header; the unit test looks them up through those constants.
///
/// Flatpak has no application id of its own to try: the tool is not an app.
auto iconNames(const QString &importSource) -> QStringList {
  static const QHash<QString, QStringList> kIconNames = {
      {QStringLiteral("steam"),
       {QStringLiteral("steam"), QStringLiteral("com.valvesoftware.Steam")}},
      {QStringLiteral("flatpak"), {QStringLiteral("flatpak")}},
      {QStringLiteral("lutris"), {QStringLiteral("lutris"), QStringLiteral("net.lutris.Lutris")}},
      {QStringLiteral("heroic"),
       {QStringLiteral("heroic"), QStringLiteral("com.heroicgameslauncher.hgl")}},
      {QStringLiteral("itch"), {QStringLiteral("itch"), QStringLiteral("io.itch.itch")}},
      {QStringLiteral("bottles"),
       {QStringLiteral("bottles"), QStringLiteral("com.usebottles.bottles")}},
  };
  return kIconNames.value(importSource.trimmed());
}

} // namespace

auto defaultShareRoots() -> QStringList {
#ifdef Q_OS_WIN
  // Flatpak and the XDG menu are Linux desktop concepts; see
  // DesktopEntryFile::defaultShareRoots().
  return {};
#else
  // Already cleaned and free of duplicates.
  QStringList roots = DesktopEntryFile::defaultShareRoots();
  const QStringList exportRoots = FlatpakLibrary::defaultExportRoots();
  for (const QString &exportRoot : exportRoots) {
    const QString root = QDir::cleanPath(exportRoot);
    if (!roots.contains(root)) {
      roots.append(root);
    }
  }
  return roots;
#endif
}

auto findInstalled(const QString &importSource, const QStringList &shareRoots) -> QString {
  const QStringList names = iconNames(importSource);
  for (const QString &name : names) {
    const QString path = DesktopEntryFile::findIcon(name, shareRoots);
    // findIcon only tests existence, which a directory of that name passes too.
    if (!path.isEmpty() && QFileInfo(path).isFile()) {
      return path;
    }
  }
  return {};
}

} // namespace LauncherIcon
