// Unit coverage for PlaylistMenuController — the playlist actions reachable
// from the right-click context menu: add-to-playlist (existing or new),
// smart-playlist create/edit round-trips, rename / delete-with-confirmation,
// and the JSON/M3U import/export flows. The controller issues no SQL of its
// own; it orchestrates IPlaylistManager + the owner-supplied dialog runners,
// so it is exercised against a capturing IPlaylistManager double plus stubbed
// DialogRunners. The overwrite tests also drive the real message box offscreen.

#include <functional>
#include <optional>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QMessageBox>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include "applicationcontext.h"
#include "collection/collectionconfig.h"
#include "errorutils.h"
#include "iplaylistmanager.h"
#include "playlistmenucontroller.h"
#include "smartfilter.h"

namespace {

enum class Destination { Missing, File, Directory, Symlink, DanglingSymlink };

/// Capturing IPlaylistManager double: every mutation records its arguments;
/// return values are caller-configurable so both the success and error paths
/// can be driven. Loaders replay configured data.
class FakePlaylistManager : public IPlaylistManager {
public:
  bool initialize() override { return true; }

  ErrorUtils::Result<QString> createPlaylist(const QString &name,
                                             const QString &parentCollectionUuid = QString(),
                                             const QString &reservedKind = QString()) override {
    Q_UNUSED(parentCollectionUuid)
    Q_UNUSED(reservedKind)
    createdNames.append(name);
    if (failCreate) {
      return ErrorUtils::ErrorContext::error(ErrorUtils::ErrorCode::DatabaseQueryFailed,
                                             QStringLiteral("forced create failure"),
                                             QStringLiteral("FakePlaylistManager"));
    }
    return QStringLiteral("pl-new");
  }

  ErrorUtils::Result<QString>
  createSmartPlaylist(const QString &name, const SmartFilter::FilterSet &filterSet,
                      const QString &parentCollectionUuid = QString()) override {
    Q_UNUSED(parentCollectionUuid)
    createdSmartNames.append(name);
    lastSmartFilterSet = filterSet;
    if (failCreateSmart) {
      return ErrorUtils::ErrorContext::error(ErrorUtils::ErrorCode::DatabaseQueryFailed,
                                             QStringLiteral("forced smart-create failure"),
                                             QStringLiteral("FakePlaylistManager"));
    }
    return QStringLiteral("pl-smart");
  }

  bool updateSmartFilter(const QString &id, const SmartFilter::FilterSet &filterSet) override {
    updatedFilterIds.append(id);
    lastSmartFilterSet = filterSet;
    return updateFilterResult;
  }

  [[nodiscard]] ErrorUtils::Result<SmartFilter::FilterSet>
  loadSmartFilter(const QString &id) const override {
    Q_UNUSED(id)
    if (failLoadFilter) {
      return ErrorUtils::ErrorContext::error(ErrorUtils::ErrorCode::DatabaseQueryFailed,
                                             QStringLiteral("forced filter-load failure"),
                                             QStringLiteral("FakePlaylistManager"));
    }
    return storedFilterSet;
  }

  bool renamePlaylist(const QString &id, const QString &newName) override {
    renames.append({id, newName});
    return true;
  }

  bool deletePlaylist(const QString &id) override {
    deletedIds.append(id);
    return deleteResult;
  }

  bool addItem(const QString &playlistId, const QString &sourceCollectionUuid,
               const QString &sourcePath) override {
    addedItems.append({playlistId, sourceCollectionUuid, sourcePath});
    return true;
  }

  bool removeItem(const QString &playlistId, const QString &sourceCollectionUuid,
                  const QString &sourcePath) override {
    removedItems.append({playlistId, sourceCollectionUuid, sourcePath});
    return true;
  }

  [[nodiscard]] QList<PlaylistRow> loadAll() const override { return rows; }
  [[nodiscard]] QList<PlaylistItemRef> loadItems(const QString &) const override { return {}; }
  [[nodiscard]] bool containsItem(const QString &, const QString &,
                                  const QString &) const override {
    return false;
  }

  [[nodiscard]] ErrorUtils::Result<int> exportToJson(const QString &playlistId,
                                                     const QString &outPath) const override {
    exportedJsonPaths.append(outPath);
    Q_UNUSED(playlistId)
    if (failExport) {
      return ErrorUtils::ErrorContext::error(ErrorUtils::ErrorCode::FileWriteError,
                                             QStringLiteral("forced export failure"),
                                             QStringLiteral("FakePlaylistManager"));
    }
    return 3;
  }

  [[nodiscard]] ErrorUtils::Result<int> exportToM3U(const QString &playlistId,
                                                    const QString &outPath) const override {
    exportedM3uPaths.append(outPath);
    Q_UNUSED(playlistId)
    if (failExport) {
      return ErrorUtils::ErrorContext::error(ErrorUtils::ErrorCode::FileWriteError,
                                             QStringLiteral("forced M3U export failure"),
                                             QStringLiteral("FakePlaylistManager"));
    }
    return 2;
  }

  [[nodiscard]] ErrorUtils::Result<QString> importFromJson(const QString &inPath,
                                                           const QString &nameOverride = QString(),
                                                           int *outSkipped = nullptr) override {
    Q_UNUSED(nameOverride)
    if (outSkipped) {
      *outSkipped = 0;
    }
    importedJsonPaths.append(inPath);
    return QStringLiteral("pl-imported-json");
  }

  [[nodiscard]] ErrorUtils::Result<QString> importFromM3U(const QString &inPath,
                                                          const QString &playlistName,
                                                          int *outSkipped = nullptr,
                                                          int *outAmbiguous = nullptr) override {
    importedM3uPaths.append(inPath);
    importedM3uNames.append(playlistName);
    if (outSkipped) {
      *outSkipped = m3uSkipped;
    }
    if (outAmbiguous) {
      *outAmbiguous = 0;
    }
    return QStringLiteral("pl-imported-m3u");
  }

  QString ensureFavoritesPlaylist(const QString & = QStringLiteral("Favorites")) override {
    return QStringLiteral("pl-fav");
  }
  [[nodiscard]] QString favoritesPlaylistId() const override { return QStringLiteral("pl-fav"); }

  struct ItemCall {
    QString playlistId;
    QString uuid;
    QString path;
  };
  struct RenameCall {
    QString id;
    QString name;
  };

  // Configurable behavior.
  bool failCreate = false;
  bool failCreateSmart = false;
  bool failLoadFilter = false;
  bool updateFilterResult = true;
  bool deleteResult = true;
  bool failExport = false;
  int m3uSkipped = 0;
  QList<PlaylistRow> rows;
  SmartFilter::FilterSet storedFilterSet{SmartFilter::MatchMode::All, {SmartFilter::Filter{}}};

  // Captured calls.
  QStringList createdNames;
  QStringList createdSmartNames;
  QStringList updatedFilterIds;
  SmartFilter::FilterSet lastSmartFilterSet;
  QList<RenameCall> renames;
  QStringList deletedIds;
  QList<ItemCall> addedItems;
  QList<ItemCall> removedItems;
  mutable QStringList exportedJsonPaths;
  mutable QStringList exportedM3uPaths;
  QStringList importedJsonPaths;
  QStringList importedM3uPaths;
  QStringList importedM3uNames;
};

/// One fully-wired controller + capturing collaborators per test slot.
/// The dialog runners are pre-stubbed to canned answers so no modal opens;
/// individual tests overwrite them before acting.
struct Harness {
  FakePlaylistManager playlists;
  ApplicationContext ctx;
  QList<CollectionConfig> collections;
  int currentIndex = 0;
  PlaylistMenuController controller;

  QStringList warnings;
  QString lastWarningMessage;
  QStringList infos;

  Harness() {
    ctx.managers.playlistManager = &playlists;

    PlaylistMenuControllerSetup setup;
    setup.ctx = &ctx;
    setup.collections = &collections;
    setup.currentCollectionIndex = &currentIndex;
    setup.dialogs.warn = [this](const QString &title, const QString &message) {
      warnings << title;
      lastWarningMessage = message;
    };
    setup.dialogs.info = [this](const QString &title, const QString &) { infos << title; };
    setup.dialogs.confirm = [](const QString &, const QString &) { return true; };
    setup.dialogs.confirmOverwrite = [](const QString &) { return true; };
    setup.dialogs.getText = [](const QString &, const QString &,
                               const QString &) -> std::optional<QString> { return std::nullopt; };
    setup.dialogs.getOpenFileName = [](const QString &, const QString &, const QString &) {
      return QString();
    };
    setup.dialogs.getSaveFileName = [](const QString &, const QString &, const QString &) {
      return QString();
    };
    m_setup = setup;
    controller.setupReferences(m_setup);
  }

  /// Re-applies the setup after a test tweaks a runner (setupReferences
  /// copies the DialogRunners by value, so edits must be pushed through).
  void rewire() { controller.setupReferences(m_setup); }

  PlaylistMenuControllerSetup m_setup;
};

} // namespace

class TestPlaylistMenuController : public QObject {
  Q_OBJECT
public:
  static void initMain() { qputenv("QT_QPA_PLATFORM", "offscreen"); }

private slots:
  // addItemToNewPlaylist
  void newPlaylistCancelledCreatesNothing();
  void newPlaylistBlankNameCreatesNothing();
  void newPlaylistCreatesAndAddsFirstItem();
  void newPlaylistCreateFailureAddsNoItem();

  // addItemToPlaylist
  void addItemGuardsEmptyIds();
  void addItemForwardsTriple();

  // renamePlaylistDialog
  void renameCancelledDoesNothing();
  void renameUnchangedNameDoesNothing();
  void renameForwardsNewName();

  // deletePlaylistConfirm
  void deleteDeclinedKeepsPlaylist();
  void deleteConfirmedDeletes();

  // exportPlaylistToFile
  void exportCancelledExportsNothing();
  void exportAppendsMissingJsonExtension();
  void exportKeepsExistingExtensionCaseInsensitive();
  void exportOverwriteConfirmation_data();
  void exportOverwriteConfirmation();
  void exportM3uShowsLossyInteropNote();
  void exportFailureWarns();
  void exportM3uFailureWarns();

  // importPlaylistFromFile
  void importSniffsJsonByExtension();
  void importDefaultsToM3uForOtherExtensions();
  void importM3uReportsSkippedEntries();

  // smart playlists
  void smartCreateCancelledCreatesNothing();
  void smartCreateForwardsNameAndFilter();
  void smartCreateFailureWarns();
  void smartEditLoadFailureWarnsAndSkipsDialog();
  void smartEditUpdatesFilterAndRenamesOnNameChange();
  void smartEditKeepsNameWhenUnchanged();
};

// ------------------------------ addItemToNewPlaylist ------------------------

void TestPlaylistMenuController::newPlaylistCancelledCreatesNothing() {
  Harness h; // default getText returns nullopt (cancel)
  h.controller.addItemToNewPlaylist(QStringLiteral("uuid-a"), QStringLiteral("/m/a.mp4"));
  QVERIFY(h.playlists.createdNames.isEmpty());
  QVERIFY(h.playlists.addedItems.isEmpty());
}

void TestPlaylistMenuController::newPlaylistBlankNameCreatesNothing() {
  Harness h;
  h.m_setup.dialogs.getText = [](const QString &, const QString &,
                                 const QString &) -> std::optional<QString> {
    return QStringLiteral("   "); // accepted but whitespace-only
  };
  h.rewire();
  h.controller.addItemToNewPlaylist(QStringLiteral("uuid-a"), QStringLiteral("/m/a.mp4"));
  QVERIFY(h.playlists.createdNames.isEmpty());
}

void TestPlaylistMenuController::newPlaylistCreatesAndAddsFirstItem() {
  Harness h;
  h.m_setup.dialogs.getText = [](const QString &, const QString &,
                                 const QString &) -> std::optional<QString> {
    return QStringLiteral("Road Trip");
  };
  h.rewire();
  h.controller.addItemToNewPlaylist(QStringLiteral("uuid-a"), QStringLiteral("/m/a.mp4"));
  QCOMPARE(h.playlists.createdNames, QStringList{QStringLiteral("Road Trip")});
  QCOMPARE(h.playlists.addedItems.size(), 1);
  QCOMPARE(h.playlists.addedItems[0].playlistId, QStringLiteral("pl-new"));
  QCOMPARE(h.playlists.addedItems[0].uuid, QStringLiteral("uuid-a"));
  QCOMPARE(h.playlists.addedItems[0].path, QStringLiteral("/m/a.mp4"));
}

void TestPlaylistMenuController::newPlaylistCreateFailureAddsNoItem() {
  Harness h;
  h.playlists.failCreate = true;
  h.m_setup.dialogs.getText = [](const QString &, const QString &,
                                 const QString &) -> std::optional<QString> {
    return QStringLiteral("Doomed");
  };
  h.rewire();
  h.controller.addItemToNewPlaylist(QStringLiteral("uuid-a"), QStringLiteral("/m/a.mp4"));
  QCOMPARE(h.playlists.createdNames.size(), 1);
  QVERIFY(h.playlists.addedItems.isEmpty());
}

// ------------------------------ addItemToPlaylist ---------------------------

void TestPlaylistMenuController::addItemGuardsEmptyIds() {
  Harness h;
  h.controller.addItemToPlaylist(QString(), QStringLiteral("uuid-a"), QStringLiteral("/m/a.mp4"));
  h.controller.addItemToPlaylist(QStringLiteral("pl-1"), QStringLiteral("uuid-a"), QString());
  QVERIFY(h.playlists.addedItems.isEmpty());
}

void TestPlaylistMenuController::addItemForwardsTriple() {
  Harness h;
  h.controller.addItemToPlaylist(QStringLiteral("pl-1"), QStringLiteral("uuid-a"),
                                 QStringLiteral("/m/a.mp4"));
  QCOMPARE(h.playlists.addedItems.size(), 1);
  QCOMPARE(h.playlists.addedItems[0].playlistId, QStringLiteral("pl-1"));
}

// ------------------------------ renamePlaylistDialog ------------------------

void TestPlaylistMenuController::renameCancelledDoesNothing() {
  Harness h; // default getText cancels
  h.controller.renamePlaylistDialog(QStringLiteral("pl-1"), QStringLiteral("Old"));
  QVERIFY(h.playlists.renames.isEmpty());
}

void TestPlaylistMenuController::renameUnchangedNameDoesNothing() {
  Harness h;
  h.m_setup.dialogs.getText = [](const QString &, const QString &,
                                 const QString &initial) -> std::optional<QString> {
    return initial; // user hit OK without editing
  };
  h.rewire();
  h.controller.renamePlaylistDialog(QStringLiteral("pl-1"), QStringLiteral("Old"));
  QVERIFY(h.playlists.renames.isEmpty());
}

void TestPlaylistMenuController::renameForwardsNewName() {
  Harness h;
  h.m_setup.dialogs.getText = [](const QString &, const QString &,
                                 const QString &) -> std::optional<QString> {
    return QStringLiteral("New Name");
  };
  h.rewire();
  h.controller.renamePlaylistDialog(QStringLiteral("pl-1"), QStringLiteral("Old"));
  QCOMPARE(h.playlists.renames.size(), 1);
  QCOMPARE(h.playlists.renames[0].id, QStringLiteral("pl-1"));
  QCOMPARE(h.playlists.renames[0].name, QStringLiteral("New Name"));
}

// ------------------------------ deletePlaylistConfirm -----------------------

void TestPlaylistMenuController::deleteDeclinedKeepsPlaylist() {
  Harness h;
  h.m_setup.dialogs.confirm = [](const QString &, const QString &) { return false; };
  h.rewire();
  h.controller.deletePlaylistConfirm(QStringLiteral("pl-1"), QStringLiteral("Mixtape"));
  QVERIFY(h.playlists.deletedIds.isEmpty());
}

void TestPlaylistMenuController::deleteConfirmedDeletes() {
  Harness h; // default confirm returns true
  h.controller.deletePlaylistConfirm(QStringLiteral("pl-1"), QStringLiteral("Mixtape"));
  QCOMPARE(h.playlists.deletedIds, QStringList{QStringLiteral("pl-1")});
}

// ------------------------------ exportPlaylistToFile ------------------------

void TestPlaylistMenuController::exportCancelledExportsNothing() {
  Harness h; // default getSaveFileName returns empty (cancel)
  h.controller.exportPlaylistToFile(QStringLiteral("pl-1"), QStringLiteral("Mix"), /*asJson=*/true);
  QVERIFY(h.playlists.exportedJsonPaths.isEmpty());
  QVERIFY(h.playlists.exportedM3uPaths.isEmpty());
}

void TestPlaylistMenuController::exportAppendsMissingJsonExtension() {
  Harness h;
  h.m_setup.dialogs.getSaveFileName = [](const QString &, const QString &, const QString &) {
    return QStringLiteral("/tmp/kart_pl_export/mix");
  };
  h.rewire();
  h.controller.exportPlaylistToFile(QStringLiteral("pl-1"), QStringLiteral("Mix"), /*asJson=*/true);
  QCOMPARE(h.playlists.exportedJsonPaths,
           QStringList{QStringLiteral("/tmp/kart_pl_export/mix.json")});
  QCOMPARE(h.infos.size(), 1); // completion dialog
}

void TestPlaylistMenuController::exportKeepsExistingExtensionCaseInsensitive() {
  Harness h;
  h.m_setup.dialogs.getSaveFileName = [](const QString &, const QString &, const QString &) {
    return QStringLiteral("/tmp/kart_pl_export/mix.JSON");
  };
  h.rewire();
  h.controller.exportPlaylistToFile(QStringLiteral("pl-1"), QStringLiteral("Mix"), /*asJson=*/true);
  QCOMPARE(h.playlists.exportedJsonPaths,
           QStringList{QStringLiteral("/tmp/kart_pl_export/mix.JSON")});
}

void TestPlaylistMenuController::exportOverwriteConfirmation_data() {
  QTest::addColumn<bool>("asJson");
  QTest::addColumn<QString>("chosenName");
  QTest::addColumn<QString>("finalName");
  QTest::addColumn<Destination>("destination");
  QTest::addColumn<QMessageBox::StandardButton>("answer"); // NoButton means no prompt expected.
  QTest::addColumn<bool>("useFallback");

  for (bool json : {true, false}) {
    const QString ext = json ? QStringLiteral(".json") : QStringLiteral(".m3u");
    const QString mixed = json ? QStringLiteral("mix.JsOn") : QStringLiteral("mix.m3U");
    const auto add = [json](const char *name, const QString &chosen, const QString &finalName,
                            Destination destination, QMessageBox::StandardButton answer,
                            bool useFallback = false) {
      QTest::addRow("%s-%s", json ? "json" : "m3u", name)
          << json << chosen << finalName << destination << answer << useFallback;
    };
    const QString mix = QStringLiteral("mix");
    add("decline", mix, mix + ext, Destination::File, QMessageBox::No);
    add("accept", mix, mix + ext, Destination::File, QMessageBox::Yes);
    add("new", mix, mix + ext, Destination::Missing, QMessageBox::NoButton);
    add("mixed-case", mixed, mixed, Destination::File, QMessageBox::NoButton);
    const QString longer = mix + ext + QStringLiteral(".bak");
    add("longer", longer, longer + ext, Destination::File, QMessageBox::No);
    add("directory", mix, mix + ext, Destination::Directory, QMessageBox::No);
#ifdef Q_OS_UNIX
    add("symlink", mix, mix + ext, Destination::Symlink, QMessageBox::No);
    add("dangling-symlink", mix, mix + ext, Destination::DanglingSymlink, QMessageBox::No);
    const QString newline = QStringLiteral("my\nmix");
    add("newline", newline, newline + ext, Destination::File, QMessageBox::No);
    const QString markup = QStringLiteral("mix<b>");
    add("markup-decline", markup, markup + ext, Destination::File, QMessageBox::No);
    add("markup-accept", markup, markup + ext, Destination::File, QMessageBox::Yes);
    add("markup-fallback", markup, markup + ext, Destination::File, QMessageBox::No, true);
#endif
  }
}

void TestPlaylistMenuController::exportOverwriteConfirmation() {
  QFETCH(bool, asJson);
  QFETCH(QString, chosenName);
  QFETCH(QString, finalName);
  QFETCH(Destination, destination);
  QFETCH(QMessageBox::StandardButton, answer);
  QFETCH(bool, useFallback);

  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString chosen = dir.filePath(chosenName);
  const QString path = dir.filePath(finalName);
  const QString target = dir.filePath(QStringLiteral("target"));
  const QByteArray original = QByteArrayLiteral("original playlist\n");
  QFile file(destination == Destination::File ? path : target);
  if (destination == Destination::File || destination == Destination::Symlink) {
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write(original), original.size());
    file.close();
  }
  if (destination == Destination::Symlink || destination == Destination::DanglingSymlink) {
    QVERIFY(QFile::link(target, path));
    QVERIFY(QFileInfo(path).isSymLink());
  } else if (destination == Destination::Directory) {
    QVERIFY(QDir().mkdir(path));
  }
  if (chosen != path) {
    QVERIFY(!QFileInfo::exists(chosen));
  }

  Harness h;
  h.m_setup.dialogs.getSaveFileName = [&](const QString &, const QString &, const QString &) {
    return chosen;
  };
  int otherConfirmations = 0;
  h.m_setup.dialogs.confirm = [&](const QString &, const QString &) {
    ++otherConfirmations;
    return false;
  };
  QStringList promptedPaths;
  if (useFallback) {
    h.m_setup.dialogs.confirmOverwrite = {};
  } else {
    h.m_setup.dialogs.confirmOverwrite = [&](const QString &destinationPath) {
      promptedPaths << destinationPath;
      return PlaylistMenuController::confirmFileOverwrite(nullptr, destinationPath);
    };
  }
  h.rewire();

  // Inspect the actual box inside exec() and answer it even if an assertion will fail.
  QTimer responder;
  QStringList messages;
  Qt::TextFormat format = Qt::AutoText;
  QMessageBox::StandardButtons buttons;
  QMessageBox::StandardButton defaultButton = QMessageBox::NoButton;
  connect(&responder, &QTimer::timeout, this, [&] {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (!box) {
      return;
    }
    messages << box->text();
    format = box->textFormat();
    buttons = box->standardButtons();
    defaultButton = box->standardButton(box->defaultButton());
    if (auto *button = box->button(answer)) {
      button->click();
    } else {
      box->reject();
    }
  });
  responder.start(0);
  h.controller.exportPlaylistToFile(QStringLiteral("pl-1"), QStringLiteral("Mix"), asJson);
  responder.stop();

  const bool expectPrompt = answer != QMessageBox::NoButton;
  QCOMPARE(otherConfirmations, 0);
  QCOMPARE(promptedPaths, expectPrompt && !useFallback ? QStringList{path} : QStringList{});
  QCOMPARE(messages.size(), expectPrompt ? 1 : 0);
  if (expectPrompt) {
    QCOMPARE(format, Qt::PlainText);
    QVERIFY(messages.first().contains(path));
    QCOMPARE(buttons, QMessageBox::Yes | QMessageBox::No);
    QCOMPARE(defaultButton, QMessageBox::No);
  }
  const bool exported = answer != QMessageBox::No;
  QCOMPARE(h.playlists.exportedJsonPaths, exported && asJson ? QStringList{path} : QStringList{});
  QCOMPARE(h.playlists.exportedM3uPaths, exported && !asJson ? QStringList{path} : QStringList{});
  QCOMPARE(h.infos.size(), exported ? 1 : 0);
  QVERIFY(h.warnings.isEmpty());
  if (!exported) {
    if (destination == Destination::File || destination == Destination::Symlink) {
      QVERIFY(file.open(QIODevice::ReadOnly));
      QCOMPARE(file.readAll(), original);
    }
    if (destination == Destination::Symlink || destination == Destination::DanglingSymlink) {
      QVERIFY(QFileInfo(path).isSymLink());
      QCOMPARE(QFileInfo::exists(target), destination == Destination::Symlink);
    } else if (destination == Destination::Directory) {
      QVERIFY(QFileInfo(path).isDir());
    }
  }
}

void TestPlaylistMenuController::exportM3uShowsLossyInteropNote() {
  Harness h;
  h.m_setup.dialogs.getSaveFileName = [](const QString &, const QString &, const QString &) {
    return QStringLiteral("/tmp/kart_pl_export/mix.m3u");
  };
  QString infoBody;
  h.m_setup.dialogs.info = [&infoBody](const QString &, const QString &text) { infoBody = text; };
  h.rewire();
  h.controller.exportPlaylistToFile(QStringLiteral("pl-1"), QStringLiteral("Mix"),
                                    /*asJson=*/false);
  QCOMPARE(h.playlists.exportedM3uPaths,
           QStringList{QStringLiteral("/tmp/kart_pl_export/mix.m3u")});
  // The M3U completion dialog must carry the lossy-round-trip note
  // (Kartend-o84pt) pointing at the JSON format.
  QVERIFY(infoBody.contains(QStringLiteral("M3U")));
  QVERIFY(infoBody.contains(QStringLiteral(".json")));
}

void TestPlaylistMenuController::exportFailureWarns() {
  Harness h;
  h.playlists.failExport = true;
  h.m_setup.dialogs.getSaveFileName = [](const QString &, const QString &, const QString &) {
    return QStringLiteral("/tmp/kart_pl_export/mix.json");
  };
  h.rewire();
  h.controller.exportPlaylistToFile(QStringLiteral("pl-1"), QStringLiteral("Mix"), /*asJson=*/true);
  QCOMPARE(h.warnings.size(), 1);
  QVERIFY(h.infos.isEmpty());
}

void TestPlaylistMenuController::exportM3uFailureWarns() {
  Harness h;
  h.playlists.failExport = true;
  const QString path = QStringLiteral("/tmp/kart_pl_export/road trip.m3u");
  h.m_setup.dialogs.getSaveFileName = [path](const QString &, const QString &, const QString &) {
    return path;
  };
  h.rewire();
  h.controller.exportPlaylistToFile(QStringLiteral("pl-1"), QStringLiteral("Mix"),
                                    /*asJson=*/false);
  QCOMPARE(h.playlists.exportedM3uPaths, QStringList{path});
  QVERIFY(h.playlists.exportedJsonPaths.isEmpty());
  QCOMPARE(h.warnings, QStringList{QStringLiteral("Export Failed")});
  QCOMPARE(h.lastWarningMessage, QStringLiteral("forced M3U export failure"));
  QVERIFY(h.infos.isEmpty());
}

// ------------------------------ importPlaylistFromFile ----------------------

void TestPlaylistMenuController::importSniffsJsonByExtension() {
  Harness h;
  h.m_setup.dialogs.getOpenFileName = [](const QString &, const QString &, const QString &) {
    return QStringLiteral("/tmp/kart_pl_import/list.json");
  };
  h.rewire();
  h.controller.importPlaylistFromFile();
  QCOMPARE(h.playlists.importedJsonPaths,
           QStringList{QStringLiteral("/tmp/kart_pl_import/list.json")});
  QVERIFY(h.playlists.importedM3uPaths.isEmpty());
}

void TestPlaylistMenuController::importDefaultsToM3uForOtherExtensions() {
  // Unusual extensions (e.g. .pls) at least try the path-per-line parser
  // instead of failing out; the playlist name defaults to the file base name.
  Harness h;
  h.m_setup.dialogs.getOpenFileName = [](const QString &, const QString &, const QString &) {
    return QStringLiteral("/tmp/kart_pl_import/oldies.pls");
  };
  h.rewire();
  h.controller.importPlaylistFromFile();
  QCOMPARE(h.playlists.importedM3uPaths,
           QStringList{QStringLiteral("/tmp/kart_pl_import/oldies.pls")});
  QCOMPARE(h.playlists.importedM3uNames, QStringList{QStringLiteral("oldies")});
  QVERIFY(h.playlists.importedJsonPaths.isEmpty());
}

void TestPlaylistMenuController::importM3uReportsSkippedEntries() {
  Harness h;
  h.playlists.m3uSkipped = 4;
  h.m_setup.dialogs.getOpenFileName = [](const QString &, const QString &, const QString &) {
    return QStringLiteral("/tmp/kart_pl_import/mix.m3u");
  };
  QString infoBody;
  h.m_setup.dialogs.info = [&infoBody](const QString &, const QString &text) { infoBody = text; };
  h.rewire();
  h.controller.importPlaylistFromFile();
  // The single completion dialog surfaces the skipped count so the user
  // knows the imported playlist may be shorter than the source.
  QVERIFY(infoBody.contains(QStringLiteral("4")));
}

// ------------------------------ smart playlists -----------------------------

void TestPlaylistMenuController::smartCreateCancelledCreatesNothing() {
  Harness h;
  h.m_setup.runSmartPlaylistDialog =
      [](const QString &, const std::optional<SmartFilter::FilterSet> &,
         const SmartPlaylistCollectionEntries &) -> std::optional<SmartPlaylistEdit> {
    return std::nullopt;
  };
  h.rewire();
  h.controller.createSmartPlaylistDialog();
  QVERIFY(h.playlists.createdSmartNames.isEmpty());
}

void TestPlaylistMenuController::smartCreateForwardsNameAndFilter() {
  Harness h;
  h.m_setup.runSmartPlaylistDialog =
      [](const QString &, const std::optional<SmartFilter::FilterSet> &,
         const SmartPlaylistCollectionEntries &) -> std::optional<SmartPlaylistEdit> {
    SmartPlaylistEdit edit;
    edit.name = QStringLiteral("Recent Reels");
    SmartFilter::Filter rule;
    rule.kind = SmartFilter::Kind::ByDateAdded;
    rule.days = 14;
    edit.filterSet.rules = {rule};
    return edit;
  };
  h.rewire();
  h.controller.createSmartPlaylistDialog();
  QCOMPARE(h.playlists.createdSmartNames, QStringList{QStringLiteral("Recent Reels")});
  QCOMPARE(h.playlists.lastSmartFilterSet.rules.size(), 1);
  QCOMPARE(h.playlists.lastSmartFilterSet.rules[0].kind, SmartFilter::Kind::ByDateAdded);
  QCOMPARE(h.playlists.lastSmartFilterSet.rules[0].days, 14);
  QVERIFY(h.warnings.isEmpty());
}

void TestPlaylistMenuController::smartCreateFailureWarns() {
  Harness h;
  h.playlists.failCreateSmart = true;
  h.m_setup.runSmartPlaylistDialog =
      [](const QString &, const std::optional<SmartFilter::FilterSet> &,
         const SmartPlaylistCollectionEntries &) -> std::optional<SmartPlaylistEdit> {
    SmartPlaylistEdit edit;
    edit.name = QStringLiteral("Doomed");
    return edit;
  };
  h.rewire();
  h.controller.createSmartPlaylistDialog();
  QCOMPARE(h.warnings.size(), 1);
}

void TestPlaylistMenuController::smartEditLoadFailureWarnsAndSkipsDialog() {
  Harness h;
  h.playlists.failLoadFilter = true;
  bool dialogRan = false;
  h.m_setup.runSmartPlaylistDialog =
      [&dialogRan](const QString &, const std::optional<SmartFilter::FilterSet> &,
                   const SmartPlaylistCollectionEntries &) -> std::optional<SmartPlaylistEdit> {
    dialogRan = true;
    return std::nullopt;
  };
  h.rewire();
  h.controller.editSmartPlaylistDialog(QStringLiteral("pl-smart"), QStringLiteral("Recent"));
  QCOMPARE(h.warnings.size(), 1);
  QVERIFY(!dialogRan);
  QVERIFY(h.playlists.updatedFilterIds.isEmpty());
}

void TestPlaylistMenuController::smartEditUpdatesFilterAndRenamesOnNameChange() {
  Harness h;
  h.m_setup.runSmartPlaylistDialog =
      [](const QString &, const std::optional<SmartFilter::FilterSet> &,
         const SmartPlaylistCollectionEntries &) -> std::optional<SmartPlaylistEdit> {
    SmartPlaylistEdit edit;
    edit.name = QStringLiteral("Renamed");
    SmartFilter::Filter rule;
    rule.kind = SmartFilter::Kind::TopPlayed;
    edit.filterSet.rules = {rule};
    return edit;
  };
  h.rewire();
  h.controller.editSmartPlaylistDialog(QStringLiteral("pl-smart"), QStringLiteral("Recent"));
  QCOMPARE(h.playlists.updatedFilterIds, QStringList{QStringLiteral("pl-smart")});
  QCOMPARE(h.playlists.lastSmartFilterSet.rules.size(), 1);
  QCOMPARE(h.playlists.lastSmartFilterSet.rules[0].kind, SmartFilter::Kind::TopPlayed);
  QCOMPARE(h.playlists.renames.size(), 1);
  QCOMPARE(h.playlists.renames[0].name, QStringLiteral("Renamed"));
}

void TestPlaylistMenuController::smartEditKeepsNameWhenUnchanged() {
  Harness h;
  h.m_setup.runSmartPlaylistDialog =
      [](const QString &currentName, const std::optional<SmartFilter::FilterSet> &,
         const SmartPlaylistCollectionEntries &) -> std::optional<SmartPlaylistEdit> {
    SmartPlaylistEdit edit;
    edit.name = currentName; // unchanged
    SmartFilter::Filter rule;
    rule.kind = SmartFilter::Kind::NeverPlayed;
    edit.filterSet.rules = {rule};
    return edit;
  };
  h.rewire();
  h.controller.editSmartPlaylistDialog(QStringLiteral("pl-smart"), QStringLiteral("Recent"));
  QCOMPARE(h.playlists.updatedFilterIds.size(), 1);
  QVERIFY(h.playlists.renames.isEmpty());
}

QTEST_MAIN(TestPlaylistMenuController)
#include "test_playlistmenucontroller.moc"
