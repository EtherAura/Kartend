// Headless ShortcutsDialog rendering: the six help sections, the
// keybinding-text rendering sourced from the host IMainWindow's live
// GeneralSettings (custom key, unbound-gamepad fallback, artwork-cycle
// modifier label), the useHomeView-gated row, and the showEvent repopulate
// path (clear + rebuild, no duplicated sections). The host is a minimal
// QWidget + IMainWindow fake so the dialog's dynamic_cast<IMainWindow *>
// (parent()) resolves; the parentless case pins the defaults fallback.

#include "collection/collectionconfig.h"
#include "collection/generalsettings.h"
#include "imainwindow.h"
#include "shortcutsdialog.h"

#include <QCoreApplication>
#include <QGroupBox>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLocale>
#include <QTest>

namespace {

/// Minimal IMainWindow host: only generalSettings() matters to the dialog;
/// everything else is inert.
class FakeMainWindow : public QWidget, public IMainWindow {
public:
  QList<CollectionConfig> collectionsList;
  GeneralSettings settings;

  [[nodiscard]] const QList<CollectionConfig> &collections() const override {
    return collectionsList;
  }
  void updateWindowTitleForCollection(int) override {}
  void openScraperDialog(int, const QString &) override {}
  void openEntityScraperDialog(int) override {}
  void openDatAuditForCollection(const CollectionConfig &) override {}
  [[nodiscard]] DatAuditStatus datAuditStatusForCollection(const QString &) override { return {}; }
  [[nodiscard]] GeneralSettings &generalSettings() override { return settings; }
  [[nodiscard]] const GeneralSettings &generalSettings() const override { return settings; }
  [[nodiscard]] ApplicationManager *applicationManager() const override { return nullptr; }
  void applyGlobalUiFontFromSettings() override {}
  void applyMarqueeSettings() override {}
  void applyToolbarCustomization() override {}
  void applyPixmapCacheBudget(int) override {}
};

bool hasLabelWithText(const QWidget &root, const QString &text) {
  const auto labels = root.findChildren<QLabel *>();
  for (const auto *l : labels) {
    if (l->text() == text) {
      return true;
    }
  }
  return false;
}

QStringList groupBoxTitles(const QWidget &root) {
  QStringList titles;
  const auto boxes = root.findChildren<QGroupBox *>();
  titles.reserve(boxes.size());
  for (const auto *b : boxes) {
    titles << b->title();
  }
  return titles;
}

QStringList shortcutLabelsFor(const QWidget &root, const QString &sectionTitle,
                              const QString &description) {
  QStringList keys;
  for (const auto *box : root.findChildren<QGroupBox *>()) {
    if (box->title() != sectionTitle) {
      continue;
    }
    const auto *section = box->layout();
    for (int i = 0; i < section->count(); ++i) {
      const auto *container = section->itemAt(i)->widget();
      const auto *row = container ? container->layout() : nullptr;
      if (!row || row->count() != 2) {
        continue;
      }
      const auto *key = qobject_cast<QLabel *>(row->itemAt(0)->widget());
      const auto *label = qobject_cast<QLabel *>(row->itemAt(1)->widget());
      if (key && label && label->text() == description) {
        keys << key->text();
      }
    }
  }
  return keys;
}

} // namespace

class TestShortcutsDialog : public QObject {
  Q_OBJECT

private slots:
  void initTestCase() { QLocale::setDefault(QLocale::c()); }
  void rendersAllSectionsWithoutHost();
  void rendersDefaultNavigationAndSearchShortcuts_data();
  void rendersDefaultNavigationAndSearchShortcuts();
  void rendersCollectionTreeShortcuts();
  void rendersGridColumnShortcuts();
  void rendersConfiguredBindingsFromHost();
  void gamepadRowsReflectBindingAndUnbound();
  void homeViewRowGatedOnStartupSetting();
  void artworkCycleModifierLabelFollowsSetting();
  void showEventRepopulatesWithoutDuplicating();
};

void TestShortcutsDialog::rendersAllSectionsWithoutHost() {
  // Parentless construction is the read-only defaults fallback: every help
  // section still renders (from GeneralSettings{}), nothing crashes.
  ShortcutsDialog dlg;
  const QStringList titles = groupBoxTitles(dlg);
  for (const char *expected : {"Navigation", "Search", "Gamepad", "Mouse", "Window", "View"}) {
    QVERIFY2(titles.contains(QString::fromLatin1(expected)),
             qPrintable(QStringLiteral("missing section: %1").arg(expected)));
  }
  QCOMPARE(titles.size(), 6);
}

void TestShortcutsDialog::rendersDefaultNavigationAndSearchShortcuts_data() {
  QTest::addColumn<QString>("section");
  QTest::addColumn<QString>("description");
  QTest::addColumn<QString>("portableKey");

  const QString navigation = QStringLiteral("Navigation");
  const QString search = QStringLiteral("Search");
  QTest::newRow("move-up") << navigation << QStringLiteral("Move selection up")
                           << QStringLiteral("Up");
  QTest::newRow("move-down") << navigation << QStringLiteral("Move selection down")
                             << QStringLiteral("Down");
  QTest::newRow("move-left") << navigation << QStringLiteral("Move selection left")
                             << QStringLiteral("Left");
  QTest::newRow("move-right") << navigation << QStringLiteral("Move selection right")
                              << QStringLiteral("Right");
  QTest::newRow("open-item") << navigation
                             << QStringLiteral("Open selected item / Enter subcollection")
                             << QStringLiteral("Return");
  QTest::newRow("go-back") << navigation
                           << QStringLiteral("Go back / Clear search / Exit search mode")
                           << QStringLiteral("Esc");
  QTest::newRow("jump-first") << navigation << QStringLiteral("Jump to first item")
                              << QStringLiteral("Home");
  QTest::newRow("jump-last") << navigation << QStringLiteral("Jump to last item")
                             << QStringLiteral("End");
  QTest::newRow("previous-letter")
      << navigation << QStringLiteral("Jump to previous letter (alphabetic)")
      << QStringLiteral("PgUp");
  QTest::newRow("next-letter") << navigation << QStringLiteral("Jump to next letter (alphabetic)")
                               << QStringLiteral("PgDown");
  QTest::newRow("item-details") << navigation << QStringLiteral("Open item detail page")
                                << QStringLiteral("I");
  QTest::newRow("focus-search") << search << QStringLiteral("Focus search bar / Toggle search mode")
                                << QStringLiteral("/");
  QTest::newRow("clear-search") << search << QStringLiteral("Clear search text / Exit search")
                                << QStringLiteral("Esc");
}

void TestShortcutsDialog::rendersDefaultNavigationAndSearchShortcuts() {
  QFETCH(QString, section);
  QFETCH(QString, description);
  QFETCH(QString, portableKey);

  // The dialog displays native labels, which can use glyphs on macOS.
  const QString expected = QKeySequence::fromString(portableKey, QKeySequence::PortableText)
                               .toString(QKeySequence::NativeText);
  ShortcutsDialog dlg;
  QCOMPARE(shortcutLabelsFor(dlg, section, description), QStringList{expected});
}

void TestShortcutsDialog::rendersCollectionTreeShortcuts() {
  const QString fixedDescription = QStringLiteral("Show Collection Tree");
  const QString alternateDescription = QStringLiteral("Toggle collection tree panel");
  const QString navigation = QStringLiteral("Navigation");
  const QString f6 = QKeySequence(Qt::Key_F6).toString(QKeySequence::PortableText);

  ShortcutsDialog defaults;
  QVERIFY(!hasLabelWithText(defaults, alternateDescription));
  QCOMPARE(shortcutLabelsFor(defaults, navigation, fixedDescription), QStringList{f6});

  FakeMainWindow host;
  host.settings.keybindings.keyToggleCollectionTree = Qt::Key_F7;
  ShortcutsDialog configured(&host);
  const QString f7 = QKeySequence(Qt::Key_F7).toString(QKeySequence::PortableText);
  QCOMPARE(shortcutLabelsFor(configured, navigation, fixedDescription), QStringList{f6});
  QCOMPARE(shortcutLabelsFor(configured, navigation, alternateDescription), QStringList{f7});
}

void TestShortcutsDialog::rendersGridColumnShortcuts() {
  ShortcutsDialog dlg;
  const QString view = QStringLiteral("View");
  QCOMPARE(shortcutLabelsFor(dlg, view, QStringLiteral("Decrease grid columns (larger items)")),
           QStringList{QStringLiteral("Ctrl+Shift+-")});
  QCOMPARE(shortcutLabelsFor(dlg, view, QStringLiteral("Increase grid columns (smaller items)")),
           QStringList{QStringLiteral("Ctrl+Shift++, Ctrl+Shift+=")});
}

void TestShortcutsDialog::rendersConfiguredBindingsFromHost() {
  FakeMainWindow host;
  host.settings.keybindings.keyNavUp = Qt::Key_W;
  host.settings.keybindings.keySearch = Qt::Key_F8;
  ShortcutsDialog dlg(&host);

  // The nav-up row must render the HOST's binding, not the compiled default.
  const QString expected = QKeySequence(Qt::Key_W).toString(QKeySequence::NativeText);
  QVERIFY2(hasLabelWithText(dlg, expected),
           "configured key binding (W) must appear as a keys label");
  QCOMPARE(shortcutLabelsFor(dlg, QStringLiteral("Search"),
                             QStringLiteral("Focus search bar / Toggle search mode")),
           QStringList{QKeySequence(Qt::Key_F8).toString(QKeySequence::NativeText)});
}

void TestShortcutsDialog::gamepadRowsReflectBindingAndUnbound() {
  FakeMainWindow host;
  host.settings.gamepad.gamepadConfirmButton = QStringLiteral("a");
  host.settings.gamepad.gamepadBackButton = QStringLiteral("   "); // whitespace = unbound
  ShortcutsDialog dlg(&host);

  QVERIFY(hasLabelWithText(dlg, QStringLiteral("a")));
  QVERIFY2(hasLabelWithText(dlg, QStringLiteral("(Unbound)")),
           "a blank gamepad binding must render the (Unbound) placeholder");
}

void TestShortcutsDialog::homeViewRowGatedOnStartupSetting() {
  FakeMainWindow host;
  host.settings.startup.useHomeView = false;
  {
    ShortcutsDialog dlg(&host);
    QVERIFY2(!hasLabelWithText(dlg, QStringLiteral("Jump to Home view")),
             "home-view row must be absent while the home view is disabled");
  }
  host.settings.startup.useHomeView = true;
  host.settings.keybindings.keyHomeView = Qt::Key_H;
  {
    ShortcutsDialog dlg(&host);
    QVERIFY(hasLabelWithText(dlg, QStringLiteral("Jump to Home view")));
    QVERIFY(hasLabelWithText(dlg, QKeySequence(Qt::Key_H).toString(QKeySequence::NativeText)));
  }
}

void TestShortcutsDialog::artworkCycleModifierLabelFollowsSetting() {
  FakeMainWindow host;
  {
    // Default (Shift) renders the Shift-prefixed combo.
    ShortcutsDialog dlg(&host);
    QVERIFY(hasLabelWithText(dlg, QStringLiteral("Shift+Middle-click")));
  }
  host.settings.input.artworkCycleModifier = static_cast<int>(Qt::ControlModifier);
  {
    ShortcutsDialog dlg(&host);
    QVERIFY(hasLabelWithText(dlg, QStringLiteral("Ctrl+Middle-click")));
    QVERIFY(!hasLabelWithText(dlg, QStringLiteral("Shift+Middle-click")));
  }
}

void TestShortcutsDialog::showEventRepopulatesWithoutDuplicating() {
  // populateContent() runs once at construction and again on every show so a
  // binding changed while the app runs is reflected. The clear pass uses
  // deleteLater, so flush deferred deletes before counting.
  FakeMainWindow host;
  ShortcutsDialog dlg(&host);
  dlg.show();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QCOMPARE(groupBoxTitles(dlg).size(), 6);

  // A settings change between shows lands in the rebuilt content.
  dlg.hide();
  host.settings.gamepad.gamepadConfirmButton = QStringLiteral("start");
  dlg.show();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QCOMPARE(groupBoxTitles(dlg).size(), 6);
  QVERIFY(hasLabelWithText(dlg, QStringLiteral("start")));
}

QTEST_MAIN(TestShortcutsDialog)
#include "test_shortcutsdialog.moc"
