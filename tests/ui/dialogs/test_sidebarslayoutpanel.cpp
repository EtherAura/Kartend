// SidebarsLayoutPanel, System Icon group (Kartend-ygcn2).
//
// Icon sets cover different systems, so a collection's saved system is often
// missing from the set on show. The panel used to leave the combo on its
// "None" row in that case and save an empty name. These tests drive the real
// panel (never shown) against a miniature assets tree and check the values
// save() writes into the working collection.
//
// They also cover the saved SET going missing (the collection must fall back
// to Automatic, not to the set of the collection shown before it) and what a
// listener of changed() sees after Detect.

#include "sidebarslayoutpanel.h"

#include "collection/collectionconfig.h"
#include "collection/generalsettings.h"
#include "settingsmodel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPushButton>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

class TestSidebarsLayoutPanel : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();

  void assetsTree_offersSetsWithDifferentSystems();

  void loadSave_unlistedSystem_isUnchanged_data();
  void loadSave_unlistedSystem_isUnchanged();
  void loadSave_withoutRetroArch_keepsSystem();
  void setWithTheSystem_selectsItsRow();
  void setChanges_keepSystemAtEveryStep();
  void subjectChanges_keepSystemAtEveryStep();
  void pickedNoneOrArtwork_isNotUndone_data();
  void pickedNoneOrArtwork_isNotUndone();
  void loadingAnotherCollection_dropsTheUnlistedSystem();
  void clear_dropsTheUnlistedSystem();
  void autoDetectedFlag_followsPicksNotSetChanges();
  void detect_replacesAnUnlistedSystem();
  void detect_withoutAMatch_keepsTheUnlistedSystem();
  void typedTextThatMatchesNoRow_keepsTheUnlistedSystem();
  void statusMessage_namesTheMissingSystem();

  void savedSetNotOffered_showsAutomatic_data();
  void savedSetNotOffered_showsAutomatic();
  void savedSetNotOffered_listsTheAutomaticSetsSystems_data();
  void savedSetNotOffered_listsTheAutomaticSetsSystems();
  void setRemovedFromDisk_showsAutomatic();
  void clear_endsOnAutomatic_data();
  void clear_endsOnAutomatic();
  void subjectChange_keepsASetThatStaysEligible();
  void detect_announcesTheFinalState_data();
  void detect_announcesTheFinalState();
  void detect_thatChangesNothing_isSilent_data();
  void detect_thatChangesNothing_isSilent();

private:
  void writeSystem(const QString &pack, const QString &system);

  QTemporaryDir m_dir;
  QString m_assets;
};

namespace {

constexpr int kNoneRow = 0;
constexpr int kArtworkRow = 1;
constexpr int kAutomaticRow = 0; // in the list of sets

QString gameBoy() {
  return QStringLiteral("Nintendo - Game Boy");
}
QString gameBoyAdvance() {
  return QStringLiteral("Nintendo - Game Boy Advance");
}
QString superNintendo() {
  return QStringLiteral("Nintendo - Super Nintendo Entertainment System");
}
QString genesis() {
  return QStringLiteral("Sega - Mega Drive - Genesis");
}

// The sets. The first three are controller sets, the last two console sets;
// "Automatic" resolves to monochrome and systematic respectively.
QString monochrome() {
  return QStringLiteral("monochrome");
}
QString flatui() {
  return QStringLiteral("flatui");
}
QString pixel() {
  return QStringLiteral("pixel");
}
QString systematic() {
  return QStringLiteral("systematic");
}
QString dotArt() {
  return QStringLiteral("dot-art");
}

SystemIconSettings icon(const QString &system, const QString &set, bool autoDetected = false) {
  SystemIconSettings out;
  out.enabled = true;
  out.systemName = system;
  out.packOverride = set;
  out.systemAutoDetected = autoDetected;
  return out;
}

SystemIconSettings icon(const QString &system, const QString &set, SystemIconSubject subject) {
  SystemIconSettings out = icon(system, set);
  out.subject = subject;
  return out;
}

struct Fixture {
  QList<CollectionConfig> cols;
  int idx = 0;
  GeneralSettings general;
  SettingsModel model;
  SidebarsLayoutPanel panel;

  Fixture(const QString &assets, const QList<SystemIconSettings> &icons) {
    for (const SystemIconSettings &entry : icons) {
      CollectionConfig c;
      c.name = QStringLiteral("Games");
      c.systemIcon = entry;
      cols.append(c);
    }
    general.launchers.retroarchConfigPath = assets;
    model.workingCollections = &cols;
    model.currentIndex = &idx;
    model.generalSettings = &general;
    panel.setModel(&model);
    panel.load();
  }

  QComboBox *combo(const char *name) const {
    return panel.findChild<QComboBox *>(QString::fromLatin1(name));
  }
  QComboBox *sets() const { return combo("systemIconPackComboBox"); }
  QComboBox *systems() const { return combo("systemIconSystemComboBox"); }
  QComboBox *subjects() const { return combo("systemIconSubjectComboBox"); }
  QString status() const {
    return panel.findChild<QLabel *>(QStringLiteral("systemIconStatusLabel"))->text();
  }
  void clickDetect() const {
    panel.findChild<QPushButton *>(QStringLiteral("systemIconDetectButton"))->click();
  }

  void chooseSet(const QString &id) const {
    const int row = sets()->findData(id);
    QVERIFY2(row >= 0, qPrintable(id + QStringLiteral(" is not offered")));
    sets()->setCurrentIndex(row);
  }
  void chooseSubject(SystemIconSubject subject) const {
    subjects()->setCurrentIndex(static_cast<int>(subject));
  }
  void switchTo(int collection) {
    idx = collection;
    panel.load();
  }
  bool lists(const QString &system) const { return systems()->findData(system) >= 0; }
  /// The systems on offer, without the None and artwork rows.
  QStringList listedSystems() const {
    QStringList out;
    for (int i = kArtworkRow + 1; i < systems()->count(); ++i)
      out << systems()->itemData(i).toString();
    return out;
  }
  void verifyShowsAutomatic() const {
    QCOMPARE(sets()->currentIndex(), kAutomaticRow);
    QCOMPARE(sets()->currentText(), sets()->itemText(kAutomaticRow));
    QVERIFY(sets()->currentData().toString().isEmpty());
  }

  /// What save() writes for the current collection.
  SystemIconSettings saved() {
    panel.save();
    return cols.at(idx).systemIcon;
  }
};

} // namespace

void TestSidebarsLayoutPanel::writeSystem(const QString &pack, const QString &system) {
  const QString dir = m_assets + QStringLiteral("/xmb/") + pack + QStringLiteral("/png/");
  QVERIFY(QDir().mkpath(dir));
  QImage image(1, 1, QImage::Format_ARGB32);
  image.fill(Qt::white);
  // A set only lists a system that has its "-content" companion too.
  QVERIFY(image.save(dir + system + QStringLiteral(".png")));
  QVERIFY(image.save(dir + system + QStringLiteral("-content.png")));
}

void TestSidebarsLayoutPanel::initTestCase() {
  QVERIFY(m_dir.isValid());
  // An override that resolves to nothing falls back to the standard RetroArch
  // locations. Point those into the sandbox, so that running this binary by
  // hand never reads a real install either.
  const QByteArray home = m_dir.filePath(QStringLiteral("home")).toLocal8Bit();
  for (const char *name : {"HOME", "USERPROFILE", "APPDATA", "XDG_CONFIG_HOME", "XDG_CONFIG_DIRS"})
    qputenv(name, home);

  m_assets = m_dir.filePath(QStringLiteral("assets"));
  writeSystem(monochrome(), gameBoy());
  writeSystem(monochrome(), genesis());
  writeSystem(flatui(), gameBoy());
  writeSystem(flatui(), superNintendo());
  writeSystem(pixel(), gameBoyAdvance());
  writeSystem(systematic(), gameBoy());
  writeSystem(dotArt(), gameBoy());
  writeSystem(dotArt(), genesis());

  // Neither of these is a set, though a saved value may name them.
  const QString root = m_assets + QStringLiteral("/xmb/");
  QVERIFY(QDir().mkpath(root + QStringLiteral("empty-set/png")));
  QFile file(root + QStringLiteral("a-file"));
  QVERIFY(file.open(QIODevice::WriteOnly));
}

void TestSidebarsLayoutPanel::assetsTree_offersSetsWithDifferentSystems() {
  Fixture f(m_assets, {icon(QString(), QString())});
  QStringList offered;
  for (int i = 0; i < f.sets()->count(); ++i) offered << f.sets()->itemData(i).toString();
  QCOMPARE(offered, (QStringList{QString(), flatui(), monochrome(), pixel()}));

  f.chooseSet(monochrome());
  QVERIFY(f.lists(genesis()) && f.lists(gameBoy()) && !f.lists(superNintendo()));
  f.chooseSet(flatui());
  QVERIFY(!f.lists(genesis()) && f.lists(gameBoy()) && f.lists(superNintendo()));
  f.chooseSet(pixel());
  QVERIFY(!f.lists(genesis()) && !f.lists(gameBoy()) && f.lists(gameBoyAdvance()));
}

void TestSidebarsLayoutPanel::loadSave_unlistedSystem_isUnchanged_data() {
  QTest::addColumn<QString>("system");
  QTest::addColumn<QString>("set");
  QTest::newRow("named set") << genesis() << flatui();
  QTest::newRow("automatic set") << superNintendo() << QString();
  QTest::newRow("part of a listed name") << gameBoy() << pixel();
  QTest::newRow("longer than a listed name")
      << gameBoyAdvance() + QStringLiteral(" (e-Reader)") << pixel();
  QTest::newRow("listed name in another case") << gameBoyAdvance().toLower() << pixel();
  QTest::newRow("same text as the None row") << QStringLiteral("None (no icon)") << pixel();
  QTest::newRow("newline inside") << QStringLiteral("Sega -\nSaturn") << pixel();
  QTest::newRow("spaces around") << QStringLiteral(" Sega - Saturn ") << pixel();
  QTest::newRow("percent sign") << QStringLiteral("Sega %1 %n") << pixel();
}

void TestSidebarsLayoutPanel::loadSave_unlistedSystem_isUnchanged() {
  QFETCH(QString, system);
  QFETCH(QString, set);
  const SystemIconSettings before = icon(system, set);
  Fixture f(m_assets, {before});
  QVERIFY(!f.lists(system));
  // The whole group, not only the name: a difference here is also what makes
  // the dialog ask about unsaved changes when nothing was edited.
  QVERIFY(f.saved() == before);
  QCOMPARE(f.systems()->lineEdit()->text(), system);

  // Loading what was just saved is just as harmless.
  f.panel.load();
  QCOMPARE(f.saved().systemName, system);
}

void TestSidebarsLayoutPanel::loadSave_withoutRetroArch_keepsSystem() {
  const QString empty = m_dir.filePath(QStringLiteral("no-retroarch"));
  QVERIFY(QDir().mkpath(empty));
  Fixture f(empty, {icon(genesis(), QString(), true)});
  QCOMPARE(f.sets()->count(), 1);
  QVERIFY(!f.lists(genesis()));
  QVERIFY(f.saved() == icon(genesis(), QString(), true));

  // RetroArch turns up again: the name finds its row.
  f.general.launchers.retroarchConfigPath = m_assets;
  f.panel.load();
  QCOMPARE(f.systems()->currentData().toString(), genesis());
  QCOMPARE(f.saved().systemName, genesis());
}

void TestSidebarsLayoutPanel::setWithTheSystem_selectsItsRow() {
  Fixture f(m_assets, {icon(genesis(), flatui())});
  f.chooseSet(monochrome());
  QCOMPARE(f.systems()->currentIndex(), f.systems()->findData(genesis()));
  QCOMPARE(f.systems()->currentData().toString(), genesis());
  QCOMPARE(f.systems()->currentText(), genesis());
  const SystemIconSettings saved = f.saved();
  QCOMPARE(saved.systemName, genesis());
  QCOMPARE(saved.packOverride, monochrome());
  QVERIFY(!saved.useCollectionArtwork);
}

void TestSidebarsLayoutPanel::setChanges_keepSystemAtEveryStep() {
  // Once saving at every step, once only at the end: save() must not be what
  // keeps the name alive.
  for (const bool saveEachStep : {true, false}) {
    Fixture f(m_assets, {icon(genesis(), monochrome())});
    QCOMPARE(f.systems()->currentData().toString(), genesis());
    for (const QString &set : {flatui(), pixel(), monochrome(), pixel(), flatui()}) {
      f.chooseSet(set);
      QCOMPARE(f.lists(genesis()), set == monochrome());
      QCOMPARE(f.systems()->currentText(), genesis());
      if (saveEachStep) {
        QCOMPARE(f.saved().systemName, genesis());
        QCOMPARE(f.saved().packOverride, set);
      }
    }
    QCOMPARE(f.saved().systemName, genesis());
    f.chooseSet(monochrome());
    QCOMPARE(f.systems()->currentData().toString(), genesis());
    QCOMPARE(f.saved().systemName, genesis());
  }
}

void TestSidebarsLayoutPanel::subjectChanges_keepSystemAtEveryStep() {
  // Super Nintendo is only in flatui, a controller set, so Console drops that
  // set from the list and no console set has the system.
  for (const bool saveEachStep : {true, false}) {
    Fixture f(m_assets, {icon(superNintendo(), flatui())});
    QCOMPARE(f.systems()->currentData().toString(), superNintendo());
    for (const SystemIconSubject subject :
         {SystemIconSubject::Console, SystemIconSubject::Content, SystemIconSubject::Console,
          SystemIconSubject::Controller}) {
      f.chooseSubject(subject);
      QVERIFY(!f.lists(superNintendo()));
      QCOMPARE(f.systems()->currentText(), superNintendo());
      if (saveEachStep) {
        QCOMPARE(f.saved().systemName, superNintendo());
        QCOMPARE(f.saved().subject, subject);
      }
    }
    QCOMPARE(f.saved().systemName, superNintendo());
    f.chooseSet(flatui());
    QCOMPARE(f.systems()->currentData().toString(), superNintendo());
    QCOMPARE(f.saved().systemName, superNintendo());
  }

  // Loaded unlisted, and the subject change brings in a set that has it.
  Fixture f(m_assets, {icon(genesis(), pixel())});
  f.chooseSubject(SystemIconSubject::Content);
  QCOMPARE(f.saved().systemName, genesis());
  f.chooseSubject(SystemIconSubject::Console);
  f.chooseSet(dotArt());
  QCOMPARE(f.systems()->currentData().toString(), genesis());
  QCOMPARE(f.saved().systemName, genesis());
}

void TestSidebarsLayoutPanel::pickedNoneOrArtwork_isNotUndone_data() {
  QTest::addColumn<QString>("startSet");
  QTest::addColumn<int>("row");
  QTest::newRow("None, system unlisted") << flatui() << kNoneRow;
  QTest::newRow("None, system listed") << monochrome() << kNoneRow;
  QTest::newRow("artwork, system unlisted") << flatui() << kArtworkRow;
  QTest::newRow("artwork, system listed") << monochrome() << kArtworkRow;
}

void TestSidebarsLayoutPanel::pickedNoneOrArtwork_isNotUndone() {
  QFETCH(QString, startSet);
  QFETCH(int, row);
  Fixture f(m_assets, {icon(genesis(), startSet, true)});
  QSignalSpy changed(&f.panel, &SidebarsLayoutPanel::changed);

  f.systems()->setCurrentIndex(row);
  // The dialog only notices the edit through this signal.
  QCOMPARE(changed.count(), 1);
  const auto verifySaved = [&f, row]() {
    const SystemIconSettings saved = f.saved();
    QVERIFY(saved.systemName.isEmpty());
    QCOMPARE(saved.useCollectionArtwork, row == kArtworkRow);
    QVERIFY(!saved.systemAutoDetected);
    QCOMPARE(f.systems()->currentIndex(), row);
    QCOMPARE(f.systems()->currentText(), f.systems()->itemText(row));
  };
  verifySaved();
  for (const QString &set : {pixel(), monochrome(), flatui(), monochrome()}) {
    f.chooseSet(set);
    verifySaved();
  }
  f.chooseSubject(SystemIconSubject::Console);
  verifySaved();
  f.chooseSet(dotArt());
  verifySaved();
  f.panel.load();
  verifySaved();
}

void TestSidebarsLayoutPanel::loadingAnotherCollection_dropsTheUnlistedSystem() {
  SystemIconSettings artwork = icon(QString(), pixel());
  artwork.useCollectionArtwork = true;
  const QString saturn = QStringLiteral("Sega - Saturn");
  Fixture f(m_assets, {icon(genesis(), pixel()), icon(QString(), pixel()), icon(saturn, pixel()),
                       artwork, icon(gameBoyAdvance(), pixel())});
  const auto verifyRow = [&f](int row) {
    QCOMPARE(f.systems()->currentIndex(), row);
    QCOMPARE(f.systems()->currentText(), f.systems()->itemText(row));
  };

  // Each one is entered straight from the collection with the unlisted name.
  f.switchTo(1);
  verifyRow(kNoneRow);
  QVERIFY(f.saved() == icon(QString(), pixel()));
  f.chooseSet(monochrome()); // has the FIRST collection's system
  verifyRow(kNoneRow);
  QVERIFY(f.saved().systemName.isEmpty());

  f.switchTo(0);
  f.switchTo(2);
  QCOMPARE(f.systems()->currentText(), saturn);
  QCOMPARE(f.saved().systemName, saturn);

  f.switchTo(0);
  f.switchTo(3);
  verifyRow(kArtworkRow);
  QVERIFY(f.saved() == artwork);

  f.switchTo(0);
  f.switchTo(4);
  QCOMPARE(f.systems()->currentData().toString(), gameBoyAdvance());
  QCOMPARE(f.saved().systemName, gameBoyAdvance());

  // And the first still has its own.
  f.switchTo(0);
  QCOMPARE(f.systems()->currentText(), genesis());
  QVERIFY(f.saved() == icon(genesis(), pixel()));
}

void TestSidebarsLayoutPanel::clear_dropsTheUnlistedSystem() {
  Fixture f(m_assets, {icon(genesis(), pixel()), icon(QString(), QString())});
  f.panel.clear();
  QCOMPARE(f.systems()->currentIndex(), kNoneRow);
  QCOMPARE(f.systems()->currentText(), f.systems()->itemText(kNoneRow));
  QVERIFY(f.status().isEmpty());

  // Neither another set nor a save without a load() brings it back.
  f.chooseSet(monochrome());
  QCOMPARE(f.systems()->currentIndex(), kNoneRow);
  f.idx = 1;
  QVERIFY(f.saved().systemName.isEmpty());
}

void TestSidebarsLayoutPanel::autoDetectedFlag_followsPicksNotSetChanges() {
  for (const bool flag : {true, false}) {
    Fixture f(m_assets, {icon(genesis(), flatui(), flag)});
    QCOMPARE(f.saved().systemAutoDetected, flag);
    for (const QString &set : {pixel(), monochrome(), flatui()}) {
      f.chooseSet(set);
      QCOMPARE(f.saved().systemAutoDetected, flag);
    }
    f.chooseSubject(SystemIconSubject::Console);
    QCOMPARE(f.saved().systemAutoDetected, flag);
    QCOMPARE(f.saved().systemName, genesis());

    // A pick by the user, from the unlisted state.
    f.systems()->setCurrentIndex(f.systems()->findData(gameBoy()));
    QVERIFY(!f.saved().systemAutoDetected);
    QCOMPARE(f.saved().systemName, gameBoy());
  }
}

void TestSidebarsLayoutPanel::detect_replacesAnUnlistedSystem() {
  Fixture f(m_assets, {icon(genesis(), flatui())});
  f.cols[0].name = QStringLiteral("Game Boy");
  f.clickDetect();
  QCOMPARE(f.saved().systemName, gameBoy());
  QVERIFY(f.saved().systemAutoDetected);

  // The detected system is now the one carried along, flag included.
  f.chooseSet(pixel());
  QVERIFY(!f.lists(gameBoy()));
  QCOMPARE(f.saved().systemName, gameBoy());
  QVERIFY(f.saved().systemAutoDetected);
}

void TestSidebarsLayoutPanel::detect_withoutAMatch_keepsTheUnlistedSystem() {
  Fixture f(m_assets, {icon(genesis(), flatui())});
  // Names the saved system, which this set does not have: Detect only offers
  // what the set can draw.
  f.cols[0].name = QStringLiteral("Genesis");
  f.clickDetect();
  QVERIFY(f.saved() == icon(genesis(), flatui()));
  QCOMPARE(f.systems()->currentText(), genesis());
}

void TestSidebarsLayoutPanel::typedTextThatMatchesNoRow_keepsTheUnlistedSystem() {
  // The field is a search box. An abandoned search has never replaced a listed
  // system, and must not replace an unlisted one.
  for (const QString &set : {monochrome(), flatui()}) {
    Fixture f(m_assets, {icon(genesis(), set)});
    QLineEdit *edit = f.systems()->lineEdit();
    QVERIFY(edit);
    QTest::keyClick(edit, Qt::Key_Return);
    QCOMPARE(f.saved().systemName, genesis());

    for (const QString &typed : {QStringLiteral("zzz"), QString()}) {
      edit->selectAll();
      QTest::keyClick(edit, Qt::Key_Delete);
      QTest::keyClicks(edit, typed);
      QTest::keyClick(edit, Qt::Key_Return);
      QCOMPARE(edit->text(), typed);
      QCOMPARE(f.saved().systemName, genesis());
    }
    f.chooseSet(pixel());
    QCOMPARE(edit->text(), genesis());
    QCOMPARE(f.saved().systemName, genesis());
  }
}

void TestSidebarsLayoutPanel::statusMessage_namesTheMissingSystem() {
  Fixture f(m_assets, {icon(genesis(), flatui())});
  QVERIFY2(f.status().contains(genesis()), qPrintable(f.status()));
  f.chooseSet(monochrome());
  QVERIFY2(f.status().isEmpty(), qPrintable(f.status()));
  f.chooseSet(pixel());
  QVERIFY2(f.status().contains(genesis()), qPrintable(f.status()));
  f.chooseSubject(SystemIconSubject::Console);
  QVERIFY2(f.status().contains(genesis()), qPrintable(f.status()));

  // Only for an icon that is switched on, and only while a system is chosen.
  auto *enabled = f.panel.findChild<QCheckBox *>(QStringLiteral("systemIconEnabledCheckBox"));
  QVERIFY(enabled);
  enabled->setChecked(false);
  QVERIFY(f.status().isEmpty());
  QCOMPARE(f.saved().systemName, genesis());
  enabled->setChecked(true);
  QVERIFY(f.status().contains(genesis()));
  f.systems()->setCurrentIndex(kNoneRow);
  QVERIFY(f.status().isEmpty());
}

void TestSidebarsLayoutPanel::savedSetNotOffered_showsAutomatic_data() {
  // `first` always names a set that `second`'s subject offers too: that is the
  // set which used to stay selected.
  QTest::addColumn<SystemIconSettings>("first");
  QTest::addColumn<SystemIconSettings>("second");
  const SystemIconSettings controller = icon(gameBoy(), flatui());
  const auto missing = [](const QString &set) { return icon(genesis(), set, true); };
  QTest::newRow("not installed") << controller << missing(QStringLiteral("retrosystem"));
  QTest::newRow("longer than an installed name") << controller << missing(flatui() + "-old");
  QTest::newRow("part of an installed name") << controller << missing(QStringLiteral("flat"));
  QTest::newRow("installed name in another case") << controller << missing(flatui().toUpper());
  QTest::newRow("newline inside") << controller << missing(flatui() + "\n" + pixel());
  QTest::newRow("folder without icons") << controller << missing(QStringLiteral("empty-set"));
  QTest::newRow("file instead of a folder") << controller << missing(QStringLiteral("a-file"));
  QTest::newRow("system not in the automatic set either")
      << controller << icon(superNintendo(), QStringLiteral("retrosystem"));
  QTest::newRow("filtered out by the subject")
      << icon(gameBoy(), dotArt(), SystemIconSubject::Console)
      << icon(gameBoy(), monochrome(), SystemIconSubject::Console);
  QTest::newRow("filtered out, first shows media")
      << icon(gameBoy(), dotArt(), SystemIconSubject::Content)
      << icon(genesis(), monochrome(), SystemIconSubject::Console);
  QTest::newRow("console set under Controller")
      << controller << icon(genesis(), dotArt(), SystemIconSubject::Controller);
  QTest::newRow("not installed, media")
      << icon(gameBoy(), dotArt(), SystemIconSubject::Content)
      << icon(genesis(), QStringLiteral("retrosystem"), SystemIconSubject::Content);
}

void TestSidebarsLayoutPanel::savedSetNotOffered_showsAutomatic() {
  QFETCH(SystemIconSettings, first);
  QFETCH(SystemIconSettings, second);
  SystemIconSettings expected = second;
  expected.packOverride.clear();

  Fixture f(m_assets, {first, second});
  QCOMPARE(f.sets()->currentData().toString(), first.packOverride);

  f.switchTo(1);
  QCOMPARE(f.sets()->findData(second.packOverride), -1);
  f.verifyShowsAutomatic();
  // Everything else the collection had is untouched, its system included.
  QVERIFY(f.saved() == expected);
  QCOMPARE(f.saved().systemName, second.systemName);

  // The first collection still has its own set, and passing through it again
  // does not hand it to the second.
  f.switchTo(0);
  QCOMPARE(f.sets()->currentData().toString(), first.packOverride);
  QVERIFY(f.saved() == first);
  f.switchTo(1);
  f.verifyShowsAutomatic();
  QVERIFY(f.saved() == expected);
}

void TestSidebarsLayoutPanel::savedSetNotOffered_listsTheAutomaticSetsSystems_data() {
  QTest::addColumn<SystemIconSubject>("subject");
  QTest::addColumn<QString>("firstSet");
  QTest::addColumn<QStringList>("firstSystems");
  QTest::addColumn<QString>("secondSet");
  QTest::addColumn<QStringList>("automaticSystems");
  const QStringList inFlatui{gameBoy(), superNintendo()};
  const QStringList inMonochrome{gameBoy(), genesis()};
  QTest::newRow("Controller") << SystemIconSubject::Controller << flatui() << inFlatui << dotArt()
                              << inMonochrome;
  QTest::newRow("Console") << SystemIconSubject::Console << dotArt()
                           << QStringList{gameBoy(), genesis()} << monochrome()
                           << QStringList{gameBoy()};
  QTest::newRow("Content") << SystemIconSubject::Content << flatui() << inFlatui
                           << QStringLiteral("retrosystem") << inMonochrome;
}

void TestSidebarsLayoutPanel::savedSetNotOffered_listsTheAutomaticSetsSystems() {
  QFETCH(SystemIconSubject, subject);
  QFETCH(QString, firstSet);
  QFETCH(QStringList, firstSystems);
  QFETCH(QString, secondSet);
  QFETCH(QStringList, automaticSystems);
  Fixture f(m_assets, {icon(gameBoy(), firstSet, subject), icon(gameBoy(), secondSet, subject)});
  QCOMPARE(f.listedSystems(), firstSystems);
  f.switchTo(1);
  QCOMPARE(f.listedSystems(), automaticSystems);
  QCOMPARE(f.systems()->currentData().toString(), gameBoy());
  QVERIFY2(f.status().isEmpty(), qPrintable(f.status()));
}

void TestSidebarsLayoutPanel::setRemovedFromDisk_showsAutomatic() {
  // One collection, and its set goes away between two visits: here the stale
  // selection is the collection's own.
  const QString other = QStringLiteral("only-here");
  writeSystem(other, superNintendo());
  Fixture f(m_assets, {icon(superNintendo(), other), icon(gameBoy(), flatui())});
  QCOMPARE(f.sets()->currentData().toString(), other);
  QVERIFY(QDir(m_assets + QStringLiteral("/xmb/") + other).removeRecursively());
  f.panel.load();
  f.verifyShowsAutomatic();
  QVERIFY(f.saved() == icon(superNintendo(), QString()));

  f.switchTo(1);
  QCOMPARE(f.saved().packOverride, flatui());
}

void TestSidebarsLayoutPanel::clear_endsOnAutomatic_data() {
  QTest::addColumn<SystemIconSettings>("shown");
  QTest::newRow("controller set") << icon(gameBoyAdvance(), pixel());
  QTest::newRow("controller set, system unlisted") << icon(genesis(), flatui());
  QTest::newRow("console set") << icon(genesis(), dotArt(), SystemIconSubject::Console);
  QTest::newRow("shown for media") << icon(gameBoy(), flatui(), SystemIconSubject::Content);
  QTest::newRow("already automatic") << icon(gameBoy(), QString());
}

void TestSidebarsLayoutPanel::clear_endsOnAutomatic() {
  QFETCH(SystemIconSettings, shown);
  Fixture f(m_assets, {shown, SystemIconSettings{}});
  QCOMPARE(f.sets()->currentData().toString(), shown.packOverride);
  f.panel.clear();
  f.verifyShowsAutomatic();
  QCOMPARE(f.listedSystems(), (QStringList{gameBoy(), genesis()}));
  f.idx = 1;
  QVERIFY(f.saved() == SystemIconSettings{});
}

void TestSidebarsLayoutPanel::subjectChange_keepsASetThatStaysEligible() {
  Fixture f(m_assets,
            {icon(gameBoy(), flatui()), icon(gameBoy(), dotArt(), SystemIconSubject::Console),
             icon(gameBoy(), QStringLiteral("retrosystem"))});
  const auto verifySet = [&f](const QString &set) {
    QCOMPARE(f.sets()->currentData().toString(), set);
    QCOMPARE(f.saved().packOverride, set);
  };
  f.chooseSubject(SystemIconSubject::Content); // offers every set
  verifySet(flatui());
  QVERIFY(f.lists(superNintendo()));
  f.chooseSubject(SystemIconSubject::Controller);
  verifySet(flatui());
  f.chooseSubject(SystemIconSubject::Console);
  verifySet(QString());

  f.switchTo(1);
  f.chooseSubject(SystemIconSubject::Content);
  verifySet(dotArt());
  f.chooseSubject(SystemIconSubject::Console);
  verifySet(dotArt());
  f.chooseSubject(SystemIconSubject::Controller);
  verifySet(QString());

  // Fallen back to Automatic: no subject brings another collection's set in.
  f.switchTo(2);
  for (const SystemIconSubject subject :
       {SystemIconSubject::Content, SystemIconSubject::Console, SystemIconSubject::Controller}) {
    f.chooseSubject(subject);
    verifySet(QString());
  }
}

void TestSidebarsLayoutPanel::detect_announcesTheFinalState_data() {
  QTest::addColumn<SystemIconSettings>("before");
  QTest::newRow("row already selected") << icon(gameBoy(), flatui(), false);
  QTest::newRow("row already selected, automatic set") << icon(gameBoy(), QString(), false);
  QTest::newRow("another row, picked by hand") << icon(superNintendo(), flatui(), false);
  QTest::newRow("another row, detected before") << icon(superNintendo(), flatui(), true);
  QTest::newRow("None") << icon(QString(), flatui(), false);
  QTest::newRow("unlisted system") << icon(genesis(), flatui(), true);
  SystemIconSettings artwork = icon(QString(), flatui());
  artwork.useCollectionArtwork = true;
  QTest::newRow("artwork") << artwork;
  SystemIconSettings off = icon(gameBoy(), flatui(), true);
  off.enabled = false;
  QTest::newRow("only switched off") << off;
  off.systemName = superNintendo();
  off.systemAutoDetected = false;
  QTest::newRow("another row and switched off") << off;
}

void TestSidebarsLayoutPanel::detect_announcesTheFinalState() {
  QFETCH(SystemIconSettings, before);
  SystemIconSettings expected = before;
  expected.enabled = true;
  expected.systemName = gameBoy();
  expected.useCollectionArtwork = false;
  expected.systemAutoDetected = true;

  QList<SystemIconSettings> announced;
  Fixture f(m_assets, {before});
  f.cols[0].name = QStringLiteral("Game Boy");
  // The dialog does the same: it saves on changed() and compares the result.
  connect(&f.panel, &SidebarsLayoutPanel::changed, &f.panel,
          [&f, &announced]() { announced.append(f.saved()); });
  // The button is off while the icon is; the rows with the icon switched off
  // cover the handler's own switching on.
  f.panel.findChild<QPushButton *>(QStringLiteral("systemIconDetectButton"))->setEnabled(true);
  f.clickDetect();

  QVERIFY(!announced.isEmpty());
  QCOMPARE(announced.last().systemName, gameBoy());
  QVERIFY(announced.last().systemAutoDetected);
  QVERIFY(announced.last().enabled);
  QVERIFY(announced.last() == expected);
  QVERIFY(f.saved() == expected);
  QCOMPARE(f.systems()->currentText(), gameBoy());
  QVERIFY2(f.status().isEmpty(), qPrintable(f.status()));

  // A pick after that is the user's again, and is announced as such. Which
  // other system there is to pick depends on the set shown.
  const QStringList listed = f.listedSystems();
  QVERIFY(!listed.isEmpty());
  const QString picked = listed.last();
  QVERIFY(picked != gameBoy());
  f.systems()->setCurrentIndex(f.systems()->findData(picked));
  QCOMPARE(announced.last().systemName, picked);
  QVERIFY(!announced.last().systemAutoDetected);
}

void TestSidebarsLayoutPanel::detect_thatChangesNothing_isSilent_data() {
  QTest::addColumn<QString>("name");
  QTest::addColumn<SystemIconSettings>("before");
  const QString noMatch = QStringLiteral("Holiday Photos");
  QTest::newRow("no match, picked by hand") << noMatch << icon(gameBoy(), flatui(), false);
  QTest::newRow("no match, detected before") << noMatch << icon(gameBoy(), flatui(), true);
  QTest::newRow("no match, unlisted system") << noMatch << icon(genesis(), flatui(), false);
  QTest::newRow("no match, None") << noMatch << icon(QString(), QString(), false);
  QTest::newRow("empty name") << QString() << icon(gameBoy(), flatui(), false);
  QTest::newRow("same answer as before")
      << QStringLiteral("Game Boy") << icon(gameBoy(), flatui(), true);
}

void TestSidebarsLayoutPanel::detect_thatChangesNothing_isSilent() {
  QFETCH(QString, name);
  QFETCH(SystemIconSettings, before);
  Fixture f(m_assets, {before});
  f.cols[0].name = name;
  QSignalSpy changed(&f.panel, &SidebarsLayoutPanel::changed);
  f.clickDetect();
  QCOMPARE(changed.count(), 0);
  QVERIFY(f.saved() == before);

  // Nor with no collection selected.
  f.idx = -1;
  f.clickDetect();
  QCOMPARE(changed.count(), 0);
}

QTEST_MAIN(TestSidebarsLayoutPanel)
#include "test_sidebarslayoutpanel.moc"
