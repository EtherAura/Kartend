// SidebarsLayoutPanel, System Icon group (Kartend-ygcn2).
//
// Icon sets cover different systems, so a collection's saved system is often
// missing from the set on show. The panel used to leave the combo on its
// "None" row in that case and save an empty name. These tests drive the real
// panel (never shown) against a miniature assets tree and check the values
// save() writes into the working collection.

#include "sidebarslayoutpanel.h"

#include "collection/collectionconfig.h"
#include "collection/generalsettings.h"
#include "settingsmodel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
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

private:
  void writeSystem(const QString &pack, const QString &system);

  QTemporaryDir m_dir;
  QString m_assets;
};

namespace {

constexpr int kNoneRow = 0;
constexpr int kArtworkRow = 1;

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

QTEST_MAIN(TestSidebarsLayoutPanel)
#include "test_sidebarslayoutpanel.moc"
