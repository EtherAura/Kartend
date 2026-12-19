#ifndef KARTEND_TESTS_UPDATENETWORK_H
#define KARTEND_TESTS_UPDATENETWORK_H

#include <cstring>
#include <QNetworkAccessManager>
#include <QNetworkReply>

// Drive the real request, streaming and cancellation slots without contacting
// GitHub or relying on delivery timing.
class UpdateReply final : public QNetworkReply {
public:
  UpdateReply(const QNetworkRequest &request, QObject *parent) : QNetworkReply(parent) {
    setRequest(request);
    setUrl(request.url());
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
  }

  void abort() override {
    setError(OperationCanceledError, QStringLiteral("cancelled"));
    finish(0);
  }

  void send(const QByteArray &data) {
    m_pending.append(data);
    emit readyRead();
  }

  void finish(int status = 200) {
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
    setFinished(true);
    emit finished();
  }

  [[nodiscard]] qint64 bytesAvailable() const override {
    return m_pending.size() + QNetworkReply::bytesAvailable();
  }

protected:
  qint64 readData(char *data, qint64 maxSize) override {
    const qint64 count = qMin<qint64>(maxSize, m_pending.size());
    std::memcpy(data, m_pending.constData(), static_cast<size_t>(count));
    m_pending.remove(0, count);
    return count;
  }

private:
  QByteArray m_pending;
};

class UpdateNetwork final : public QNetworkAccessManager {
public:
  int requests = 0;
  UpdateReply *reply = nullptr;

  void respond(const QByteArray &body) {
    reply->send(body);
    reply->finish();
  }

protected:
  QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override {
    ++requests;
    reply = new UpdateReply(request, this);
    return reply;
  }
};

#endif // KARTEND_TESTS_UPDATENETWORK_H
