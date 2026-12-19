#ifndef KARTEND_UPDATESERVICE_H
#define KARTEND_UPDATESERVICE_H

#include "updaterelease.h"

#include <memory>
#include <QCryptographicHash>
#include <QObject>

class QNetworkAccessManager;
class QNetworkReply;
class QSaveFile;
class QTemporaryDir;

// One check or approved download at a time. The service owns the staged
// file until verification succeeds. It never launches an installer.
class UpdateService : public QObject {
  Q_OBJECT
public:
  enum class State { Idle, Checking, Current, Available, Downloading, Complete, Failed };

  explicit UpdateService(QObject *parent = nullptr);
  UpdateService(KartendUpdates::Installation installation, QNetworkAccessManager *network,
                QObject *parent = nullptr);
  ~UpdateService() override;

  [[nodiscard]] State state() const { return m_state; }
  [[nodiscard]] KartendUpdates::Package package() const { return m_installation.package; }
  [[nodiscard]] const KartendUpdates::Release &release() const { return m_release; }
  [[nodiscard]] QString error() const { return m_error; }
  [[nodiscard]] QString outputPath() const { return m_outputPath; }

  void check();
  void download();
  void cancel();

signals:
  void stateChanged();
  void progress(int percent);

private:
  void request(const QUrl &url);
  void readData();
  void finish();
  void fail(const QString &message);
  void setState(State state);
  void discard();

  const KartendUpdates::Installation m_installation;
  QNetworkAccessManager *m_network = nullptr;
  QNetworkReply *m_reply = nullptr;
  State m_state = State::Idle;
  KartendUpdates::Release m_release;
  QByteArray m_metadata;
  QByteArray m_imageHeader;
  QString m_error;
  QString m_outputPath;
  std::unique_ptr<QTemporaryDir> m_directory;
  std::unique_ptr<QSaveFile> m_file;
  QCryptographicHash m_hash{QCryptographicHash::Sha256};
};

#endif // KARTEND_UPDATESERVICE_H
