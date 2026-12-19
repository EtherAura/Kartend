#include "updatedialog.h"

#include "updateservice.h"
#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStyle>
#include <QVBoxLayout>

namespace {
constexpr auto kAutomatic = "Updates/automatic";
constexpr auto kLastCheck = "Updates/lastCheck";
constexpr int kDaySeconds = 24 * 60 * 60;
using KartendUpdates::Package;
using State = UpdateService::State;
} // namespace

UpdateDialog::UpdateDialog(QWidget *parent, UpdateService *service, QSettings *settings)
    : QDialog(parent), m_service(service ? service : new UpdateService(this)),
      m_settings(settings
                     ? settings
                     : new QSettings(QStringLiteral("kartend"), QStringLiteral("ui-state"), this)) {
  setWindowTitle(tr("Software Updates"));
  auto *layout = new QVBoxLayout(this);
  auto *header = new QHBoxLayout;
  layout->addLayout(header);
  const int size = style()->pixelMetric(QStyle::PM_LargeIconSize);
  const auto pixmap = windowIcon().pixmap(size, size);
  if (!pixmap.isNull()) {
    auto *icon = new QLabel(this);
    icon->setPixmap(pixmap);
    header->addWidget(icon);
  }
  auto *installed = new QLabel(tr("Kartend %1").arg(QCoreApplication::applicationVersion()), this);
  auto heading = installed->font();
  heading.setBold(true);
  installed->setFont(heading);
  header->addWidget(installed, 1);
  m_status = new QLabel(this);
  m_status->setWordWrap(true);
  m_status->setTextFormat(Qt::PlainText);
  m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
  layout->addWidget(m_status);
  m_progress = new QProgressBar(this);
  layout->addWidget(m_progress);

  // Network consent stays on this device, outside imported library configs.
  m_settings->setFallbacksEnabled(false);
  m_automatic = new QCheckBox(tr("Check GitHub automatically once a day"), this);
  m_automatic->setChecked(m_settings->value(kAutomatic).toString() == QStringLiteral("true"));
  layout->addWidget(m_automatic);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  m_check = buttons->addButton(tr("Check Now"), QDialogButtonBox::ActionRole);
  m_notes = buttons->addButton(tr("Release Notes"), QDialogButtonBox::ActionRole);
  m_download = buttons->addButton(QString(), QDialogButtonBox::ActionRole);
  m_download->setAutoDefault(false);
  m_close = buttons->button(QDialogButtonBox::Close);
  layout->addWidget(buttons);

  m_timer.setSingleShot(true);
  m_timer.setTimerType(Qt::PreciseTimer);
  connect(&m_timer, &QTimer::timeout, this, &UpdateDialog::check);
  connect(m_automatic, &QCheckBox::toggled, this, [this](bool enabled) {
    m_settings->setValue(kAutomatic, enabled);
    m_settings->sync();
    if (m_settings->status() != QSettings::NoError) {
      QMessageBox::warning(this, tr("Software Updates"),
                           tr("Could not save your automatic update preference."));
    }
    scheduleCheck();
  });
  connect(m_check, &QPushButton::clicked, this, &UpdateDialog::check);
  connect(m_notes, &QPushButton::clicked, this, [this] {
    const auto &release = m_service->release();
    const QUrl url =
        release.version.isNull()
            ? QUrl(QStringLiteral("https://github.com/EtherAura/Kartend/releases/latest"))
            : release.notesUrl();
    if (!QDesktopServices::openUrl(url)) {
      m_status->setText(tr("Could not open %1").arg(url.toString()));
    }
  });
  connect(m_download, &QPushButton::clicked, this, &UpdateDialog::download);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(this, &QDialog::finished, this, [this] {
    m_background = false;
    m_service->cancel();
  });
  connect(m_service, &UpdateService::progress, m_progress, &QProgressBar::setValue);
  connect(m_service, &UpdateService::stateChanged, this, &UpdateDialog::refresh);
  refresh();
  scheduleCheck();
}

void UpdateDialog::scheduleCheck() {
  m_timer.stop();
  if (!m_automatic->isChecked() || m_service->state() == State::Complete) return;
  const qint64 last = m_settings->value(kLastCheck).toLongLong();
  const qint64 now = QDateTime::currentSecsSinceEpoch();
  // Count attempts, including offline launches. A clock correction must
  // not suppress checks indefinitely. Zero defers until the event loop.
  const auto wait = last > 0 && last <= now ? qMax<qint64>(0, kDaySeconds - (now - last)) : 0;
  m_timer.start(static_cast<int>(wait * 1000));
}

void UpdateDialog::check() {
  m_background = !isVisible();
  m_settings->setValue(kLastCheck, QDateTime::currentSecsSinceEpoch());
  m_settings->sync();
  scheduleCheck();
  m_service->check();
}

void UpdateDialog::refresh() {
  const auto state = m_service->state();
  const auto &release = m_service->release();
  const bool busy = state == State::Checking || state == State::Downloading;
  const bool available = state == State::Available;
  m_check->setVisible(!busy && state != State::Complete);
  m_notes->setVisible(!busy);
  m_download->setVisible(available && !release.fileName.isEmpty());
  m_progress->setVisible(busy);
  m_progress->setRange(0, state == State::Checking ? 0 : 100);
  m_progress->setValue(0);
  m_close->setText(busy ? tr("Cancel") : tr("Close"));

  switch (state) {
  case State::Idle:
    m_status->setText(
        tr("Check GitHub for the latest stable release. Downloads require your approval."));
    break;
  case State::Checking:
    m_status->setText(tr("Checking GitHub for updates…"));
    break;
  case State::Current:
    m_status->setText(tr("Kartend is up to date."));
    break;
  case State::Available: {
    const auto version = release.version.toString();
    QString message = release.fileName.isEmpty()
                          ? tr("Kartend %1 is available.").arg(version)
                          : tr("Kartend %1 is available (%2).")
                                .arg(version, locale().formattedDataSize(release.size));
    if (m_service->package() == Package::Managed) {
      message +=
          QLatin1Char(' ') + tr("Use your package manager or open Release Notes for downloads.");
    } else if (release.fileName.isEmpty()) {
      message += QLatin1Char(' ') +
                 tr("The download is not ready for this installation. Check again later.");
    } else if (m_service->package() == Package::AppImage) {
      m_download->setText(tr("Update AppImage"));
      message += QLatin1Char(' ') +
                 tr("This replaces your AppImage. Reopen Kartend to use the new version.");
    } else if (m_service->package() == Package::WindowsInstaller) {
      m_download->setText(tr("Download and Install…"));
    } else {
      m_download->setText(tr("Download ZIP"));
      message += QLatin1Char(' ') + tr("Close Kartend before extracting the ZIP to a new folder.");
    }
    m_status->setText(message);
    if (m_background && !isVisible() && m_automatic->isChecked() && !QApplication::closingDown()) {
      setAttribute(Qt::WA_ShowWithoutActivating);
      show();
      setAttribute(Qt::WA_ShowWithoutActivating, false);
    }
    m_background = false;
    break;
  }
  case State::Downloading:
    m_status->setText(tr("Downloading and verifying %1…").arg(release.fileName));
    break;
  case State::Complete:
    m_timer.stop();
    showCompleted();
    break;
  case State::Failed:
    m_status->setText(m_service->error());
    break;
  }
  adjustSize();
}

void UpdateDialog::download() {
  if (m_service->package() == Package::WindowsInstaller &&
      QMessageBox::question(this, tr("Install Update"),
                            tr("Download and verify the update, then close Kartend and run the "
                               "Windows installer? Save your work first."),
                            QMessageBox::Yes | QMessageBox::Cancel,
                            QMessageBox::Cancel) != QMessageBox::Yes) {
    return;
  }
  m_service->download();
}

void UpdateDialog::showCompleted() {
  if (m_service->package() == Package::AppImage) {
    m_status->setText(tr("Update installed. Start Kartend again to use version %1.")
                          .arg(m_service->release().version.toString()));
    return;
  }
  const QString path = m_service->outputPath();
  if (m_service->package() == Package::WindowsInstaller) {
    if (QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
      QApplication::quit();
      return;
    }
    m_status->setText(tr("Could not start the installer. Close Kartend and run %1.")
                          .arg(QDir::toNativeSeparators(path)));
    return;
  }
  m_status->setText(
      tr("Verified download saved to %1. Close Kartend and extract the ZIP to a new folder.")
          .arg(QDir::toNativeSeparators(path)));
  QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}
