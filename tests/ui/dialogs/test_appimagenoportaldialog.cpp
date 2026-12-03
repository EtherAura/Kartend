#include <QApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <link.h>

namespace {

bool portalPluginLoaded() {
  return dl_iterate_phdr(
             [](dl_phdr_info *module, size_t, void *) {
               return QFileInfo(QFile::decodeName(module->dlpi_name)).fileName() ==
                              QStringLiteral("libqxdgdesktopportal.so")
                          ? 1
                          : 0;
             },
             nullptr) != 0;
}

} // namespace

class TestAppImageNoPortalDialog : public QObject {
  Q_OBJECT

public:
  explicit TestAppImageNoPortalDialog(const QDir &root) : m_root(root) {}

private slots:
  void opensWidgetFolderDialog();

private:
  bool eventFilter(QObject *object, QEvent *event) override;
  QDir m_root;
  const QString m_folder = QStringLiteral("Selected folder");
  bool m_clickedOpen = false;
};

bool TestAppImageNoPortalDialog::eventFilter(QObject *object, QEvent *event) {
  auto *dialog = qobject_cast<QFileDialog *>(object);
  if (dialog && event->type() == QEvent::Show) {
    qApp->removeEventFilter(this);
    // Wait until the show event finishes and getExistingDirectory enters its modal loop.
    QTimer::singleShot(0, this, [this, picker = QPointer<QFileDialog>(dialog)] {
      QVERIFY(picker && picker->isVisible());
      QCOMPARE(picker->fileMode(), QFileDialog::Directory);
      QCOMPARE(picker->options(), QFileDialog::Options(QFileDialog::ShowDirsOnly));
      auto *filename = picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
      auto *buttons = picker->findChild<QDialogButtonBox *>();
      QVERIFY(filename && filename->isVisible());
      QVERIFY(buttons && buttons->isVisible());
      auto *open = buttons->button(QDialogButtonBox::Open);
      QVERIFY(open && open->isVisible());
      filename->setText(m_folder);
      QVERIFY(open->isEnabled());
      m_clickedOpen = true;
      QTest::mouseClick(open, Qt::LeftButton);
    });
  }
  return QObject::eventFilter(object, event);
}

void TestAppImageNoPortalDialog::opensWidgetFolderDialog() {
  QCOMPARE(QGuiApplication::platformName(), QStringLiteral("offscreen"));
  // QFileDialog can fall back to widgets even when the requested theme is missing.
  // Check that Qt mapped the real theme module while constructing QApplication.
  QVERIFY2(portalPluginLoaded(), "Qt did not load the xdgdesktopportal theme module");

  QVERIFY(m_root.mkdir(m_folder));

  QWidget parent;
  QTimer deadline;
  deadline.setSingleShot(true);
  connect(&deadline, &QTimer::timeout, this, [&parent] {
    QTest::qFail("Timed out waiting for the widget folder dialog to accept the selection", __FILE__,
                 __LINE__);
    if (auto *picker = parent.findChild<QFileDialog *>()) {
      picker->reject();
    }
  });
  deadline.start(5000);
  qApp->installEventFilter(this);
  // Match SettingsDialog::browseMediaDir: an empty start path and the default
  // ShowDirsOnly option, leaving the native dialog eligible.
  const auto selected =
      QFileDialog::getExistingDirectory(&parent, QStringLiteral("Select Media Directory"), {});
  qApp->removeEventFilter(this);
  QVERIFY(m_clickedOpen);
  QCOMPARE(selected, m_root.absoluteFilePath(m_folder));
}

int main(int argc, char **argv) {
  if (portalPluginLoaded()) {
    qFatal("The portal theme must be loaded by QApplication, not preloaded");
  }
  const QDir original = QDir::current();
  QTemporaryDir sandbox(original.absoluteFilePath(QStringLiteral("portal-dialog-XXXXXX")));
  if (!sandbox.isValid()) {
    qFatal("Could not create the private dialog fixture");
  }
  const QDir root(sandbox.path());
  for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_CONFIG_DIRS", "XDG_CACHE_HOME",
                           "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"}) {
    qputenv(name, QFile::encodeName(root.path()));
  }
  const auto bus =
      "unix:path=" + QUrl::toPercentEncoding(root.filePath(QStringLiteral("no-bus")), "/");
  qputenv("DBUS_SESSION_BUS_ADDRESS", bus);
  qputenv("DBUS_SYSTEM_BUS_ADDRESS", bus);
  qputenv("QT_QPA_PLATFORM", "offscreen");
  qputenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal");
  qunsetenv("QT_STYLE_OVERRIDE");
  qunsetenv("XDG_CURRENT_DESKTOP");
  if (!QDir::setCurrent(root.path())) {
    qFatal("Could not enter the private dialog fixture");
  }

  int result;
  {
    QApplication app(argc, argv);
    TestAppImageNoPortalDialog test(root);
    result = QTest::qExec(&test, argc, argv);
  }
  if (!QDir::setCurrent(original.path())) {
    qFatal("Could not leave the private dialog fixture");
  }
  return result;
}

#include "test_appimagenoportaldialog.moc"
