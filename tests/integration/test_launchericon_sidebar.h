#ifndef TEST_LAUNCHERICON_SIDEBAR_H
#define TEST_LAUNCHERICON_SIDEBAR_H

#include <QObject>

// Kartend-lthng: a launcher import with no artwork draws the installed
// launcher's icon in the sidebar. Pixel tests against the real MainWindow, with
// the XDG share roots pointed at temporary directories so that the icons this
// machine has installed never take part.
class TestLauncherIconSidebar : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();

  void steamImport_drawsTheInstalledIconAtTheConfiguredSize();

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
