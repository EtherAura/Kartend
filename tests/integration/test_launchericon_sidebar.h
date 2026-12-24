#ifndef TEST_LAUNCHERICON_SIDEBAR_H
#define TEST_LAUNCHERICON_SIDEBAR_H

#include <QObject>

// Kartend-lthng: a launcher import with no artwork draws the installed
// launcher's icon in the sidebar. Pixel tests against the real MainWindow, with
// HOME and the XDG share roots pointed at temporary directories. The system-wide
// Flatpak export folder has a fixed path and cannot be staged; no case takes one
// of its icons for the staged art.
class TestLauncherIconSidebar : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();

  void steamImport_drawsTheInstalledIconAtTheConfiguredSize();

  // Steam installed only as a Flatpak, in a session whose XDG_DATA_DIRS does not
  // list Flatpak's export folder.
  void steamImport_drawsTheIconOfAFlatpakOnlyInstall();

  // Both earlier sources win over the launcher's icon.
  void ownArtwork_winsOverTheInstalledIcon();
  void retroArchSystem_winsOverTheInstalledIcon();

  // Rows that stay bare although an icon is installed. Each one is then
  // changed into a row that does draw it, so "nothing drawn" cannot pass
  // merely because the row never rendered.
  void rowSetToNone_staysBare();
  void switchedOffIcon_staysBare();
  void ordinaryCollectionNamedSteam_staysBare();
  void importFromAnotherLauncher_staysBare();

  // No icon installed draws nothing, and the lookup is not cached across
  // refresh passes: one installed later appears, one removed goes away.
  void missingIcon_staysBareUntilItIsInstalled();
};

#endif // TEST_LAUNCHERICON_SIDEBAR_H
