#include "updateservice.h"

#include "pathutils.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <utility>

#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <qt_windows.h>
#include <shobjidl.h>
#endif

namespace {
constexpr int kTransferTimeoutMs = 30000;
constexpr qint64 kMetadataLimit = 1024 * 1024;
constexpr qint64 kChunkSize = 256 * 1024;

#ifdef Q_OS_WIN
// Let Windows apply its normal Internet download policy to both the setup
// executable and the ZIP before either is handed to the desktop.
bool acceptWindowsDownload(const QString &path, const QUrl &source) {
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return false;
  const auto uninitialize = qScopeGuard([] { CoUninitialize(); });
  IAttachmentExecute *attachment = nullptr;
  if (FAILED(CoCreateInstance(CLSID_AttachmentServices, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&attachment)))) {
    return false;
  }
  const auto release = qScopeGuard([attachment] { attachment->Release(); });
  return SUCCEEDED(
             attachment->SetLocalPath(QDir::toNativeSeparators(path).toStdWString().c_str())) &&
         SUCCEEDED(attachment->SetSource(source.toString().toStdWString().c_str())) &&
         attachment->Save() == S_OK && QFileInfo::exists(path);
}
#endif
} // namespace

using KartendUpdates::Package;

UpdateService::UpdateService(QObject *parent)
    : UpdateService(KartendUpdates::Installation::current(), nullptr, parent) {}

UpdateService::UpdateService(KartendUpdates::Installation installation,
                             QNetworkAccessManager *network, QObject *parent)
    : QObject(parent), m_installation(std::move(installation)), m_network(network) {}

UpdateService::~UpdateService() {
  discard();
}

void UpdateService::setState(State state) {
  m_state = state;
  emit stateChanged();
}

void UpdateService::discard() {
  if (auto *reply = std::exchange(m_reply, nullptr)) {
    reply->disconnect(this);
    if (reply->isRunning()) reply->abort();
    reply->deleteLater();
  }
  m_file.reset();
  m_directory.reset();
}

void UpdateService::cancel() {
  if (!m_reply) return;
  discard();
  setState(m_state == State::Downloading ? State::Available : State::Idle);
}

void UpdateService::fail(const QString &message) {
  discard();
  m_error = message;
  setState(State::Failed);
}

void UpdateService::check() {
  if (m_reply || m_state == State::Complete) return;
  m_release = {};
  m_metadata.clear();
  m_error.clear();
  request(QUrl(QStringLiteral("https://api.github.com/repos/EtherAura/Kartend/releases/latest")));
  setState(State::Checking);
}

void UpdateService::download() {
  if (m_state != State::Available || m_release.fileName.isEmpty()) return;
  if (package() == Package::AppImage) {
    if (!m_installation.canReplaceImage()) {
      fail(tr("The AppImage has changed or is no longer writable. Restart Kartend and try again."));
      return;
    }
    m_outputPath = m_installation.imagePath;
  } else {
    // Keep the installer or ZIP in a fresh directory. Never overwrite
    // another download, even when the user retries the same version.
    const QString downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (downloads.isEmpty() || !QDir().mkpath(downloads)) {
      fail(tr("The Downloads folder is unavailable."));
      return;
    }
    m_directory =
        std::make_unique<QTemporaryDir>(QDir(downloads).filePath(QStringLiteral("Kartend-XXXXXX")));
    if (!m_directory->isValid()) {
      fail(tr("Could not create a folder for the update."));
      return;
    }
    m_outputPath = m_directory->filePath(m_release.fileName);
  }

  m_file = std::make_unique<QSaveFile>(m_outputPath);
  if (!m_file->open(QIODevice::WriteOnly)) {
    fail(tr("Could not save the update to %1.").arg(QDir::toNativeSeparators(m_outputPath)));
    return;
  }
  m_hash.reset();
  m_imageHeader.clear();
  request(m_release.downloadUrl());
  setState(State::Downloading);
}

void UpdateService::request(const QUrl &url) {
  if (!m_network) m_network = new QNetworkAccessManager(this);
  QNetworkRequest request(url);
  request.setTransferTimeout(kTransferTimeoutMs);
  request.setRawHeader("User-Agent", "Kartend-Update");
  request.setRawHeader("Accept",
                       m_file ? "application/octet-stream" : "application/vnd.github+json");
  request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
  request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
  request.setMaximumRedirectsAllowed(3);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       m_file ? QNetworkRequest::UserVerifiedRedirectPolicy
                              : QNetworkRequest::ManualRedirectPolicy);
  m_reply = m_network->get(request);
  m_reply->setReadBufferSize(kChunkSize);
  connect(m_reply, &QNetworkReply::redirected, this, [this](const QUrl &destination) {
    if (!m_file || !KartendUpdates::allowedRedirect(destination)) {
      fail(tr("GitHub returned an unexpected download location."));
      return;
    }
    m_reply->redirectAllowed();
  });
  connect(m_reply, &QNetworkReply::readyRead, this, &UpdateService::readData);
  connect(m_reply, &QNetworkReply::finished, this, &UpdateService::finish);
}

void UpdateService::readData() {
  while (m_reply && m_reply->bytesAvailable() > 0) {
    const QByteArray chunk = m_reply->read(kChunkSize);
    if (chunk.isEmpty()) break;
    if (!m_file) {
      if (m_metadata.size() + chunk.size() > kMetadataLimit) {
        fail(tr("The update response was too large."));
        return;
      }
      m_metadata.append(chunk);
      continue;
    }
    if (m_file->pos() + chunk.size() > m_release.size) {
      fail(tr("The update exceeded its published size."));
      return;
    }
    if (m_file->write(chunk) != chunk.size()) {
      fail(tr("Could not write the update. Check the available disk space."));
      return;
    }
    if (package() == Package::AppImage && m_imageHeader.size() < KartendUpdates::kImageHeaderSize) {
      m_imageHeader += chunk.left(KartendUpdates::kImageHeaderSize - m_imageHeader.size());
    }
    m_hash.addData(chunk);
    emit progress(static_cast<int>(100 * m_file->pos() / m_release.size));
  }
}

void UpdateService::finish() {
  if (m_reply->error() != QNetworkReply::NoError ||
      m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
    fail(tr("Could not retrieve the update from GitHub. Try again later."));
    return;
  }
  readData();
  if (!m_reply) return; // A size or write error already ended the operation.
  m_reply->deleteLater();
  m_reply = nullptr;

  if (!m_file) {
    const auto release = KartendUpdates::parseRelease(m_metadata, package());
    const auto current = QVersionNumber::fromString(QCoreApplication::applicationVersion());
    if (!release || current.segmentCount() != 3) {
      fail(tr("Could not read a stable Kartend version."));
      return;
    }
    m_release = *release;
    setState(m_release.version > current ? State::Available : State::Current);
    return;
  }

  if (m_file->pos() != m_release.size || m_hash.result() != m_release.sha256) {
    fail(tr(
        "The download did not match the published size and SHA-256 checksum. It was discarded."));
    return;
  }
  if (package() == Package::AppImage && !KartendUpdates::hasImageHeader(m_imageHeader)) {
    fail(tr("The download is not a Kartend AppImage. Your current file was left in place."));
    return;
  }
  if (package() == Package::AppImage &&
      (!m_installation.canReplaceImage() ||
       !m_file->setPermissions(QFileInfo(m_outputPath).permissions()))) {
    fail(tr("The AppImage changed or its permissions could not be preserved."));
    return;
  }
  // Streaming equivalent of atomicWriteFile. QSaveFile never falls back
  // to writing the running image directly.
  if (!m_file->commit()) {
    fail(tr("Could not put the verified update in place."));
    return;
  }
#ifdef Q_OS_WIN
  if (!acceptWindowsDownload(m_outputPath, m_release.downloadUrl())) {
    fail(tr("Windows could not approve this download. Use the release page."));
    return;
  }
#endif
  PathUtils::syncDirectory(QFileInfo(m_outputPath).absolutePath());
  if (m_directory) m_directory->setAutoRemove(false);
  discard();
  setState(State::Complete);
}
