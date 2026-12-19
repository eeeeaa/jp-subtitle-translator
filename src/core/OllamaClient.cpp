#include "OllamaClient.h"
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QTimer>
#include <memory>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
#ifdef Q_OS_WIN
constexpr int kWslStartMs = 40000;
#endif
constexpr int kProbeTimeoutMs = 3000;
constexpr int kListTimeoutMs = 10000;
// Replies are not streamed, so nothing arrives until the whole answer is done.
constexpr int kChatTimeoutMs = 15 * 60 * 1000;
constexpr int kContextTokens = 32768;

QUrl normalizedEndpoint(QString text) {
  text = text.trimmed();
  if (!text.contains("://"))
    text.prepend("http://");
  while (text.endsWith('/'))
    text.chop(1);
  return QUrl(text);
}

bool isLoopback(const QUrl &url) {
  return url.host().compare("localhost", Qt::CaseInsensitive) == 0 ||
         QHostAddress(url.host()).isLoopback();
}
} // namespace

OllamaClient::OllamaClient(const QString &endpoint, QObject *parent)
    : QObject(parent), m_endpoint(normalizedEndpoint(endpoint)) {
  if (isLoopback(m_endpoint))
    m_net.setProxy(QNetworkProxy::NoProxy);
}

OllamaClient::~OllamaClient() {
  if (m_wsl.state() != QProcess::NotRunning) {
    m_wsl.kill();
    m_wsl.waitForFinished(2000);
  }
}

bool OllamaClient::reachable() {
  // An HTTP error still means that a server answered.
  return send("/api/version", {}, kProbeTimeoutMs) ||
         m_error.kind == ErrorKind::Refused;
}

bool OllamaClient::ensureReachable() {
  return reachable() ||
         (m_error.kind == ErrorKind::Unreachable && startInWsl());
}

bool OllamaClient::startInWsl() {
#ifdef Q_OS_WIN
  if (!isLoopback(m_endpoint))
    return false;
  const QString wsl = QStandardPaths::findExecutable("wsl.exe");
  if (wsl.isEmpty())
    return false;

  emit logMessage("The AI server is not answering. Starting it in WSL...");
  const Error unreachable = m_error;
  if (m_wsl.state() != QProcess::NotRunning) {
    m_wsl.kill();
    m_wsl.waitForFinished(2000);
  }
  m_wsl.setCreateProcessArgumentsModifier(
      [](QProcess::CreateProcessArguments *args) {
        args->flags |= CREATE_NO_WINDOW;
      });
  m_wsl.setStandardOutputFile(QProcess::nullDevice());
  m_wsl.setStandardErrorFile(QProcess::nullDevice());
  m_wsl.start(wsl, {"--exec", "sh", "-c",
                    "systemctl --user start ollama; exec sleep infinity"});

  QDeadlineTimer deadline(kWslStartMs);
  while (!deadline.hasExpired()) {
    if (reachable()) {
      emit logMessage("The AI server in WSL is running");
      return true;
    }
    if (m_error.kind == ErrorKind::Cancelled)
      return false;
    // No usable WSL distribution: wsl.exe has already given up.
    if (m_wsl.waitForFinished(500) || m_wsl.state() == QProcess::NotRunning)
      break;
  }
  emit logMessage("The AI server did not start in WSL");
  m_error = unreachable;
#endif
  return false;
}

std::optional<QStringList> OllamaClient::installedModels() {
  const auto body = send("/api/tags", {}, kListTimeoutMs);
  if (!body)
    return std::nullopt;
  const QJsonDocument doc = QJsonDocument::fromJson(*body);
  if (!doc.object().value("models").isArray()) {
    m_error = {ErrorKind::BadReply,
               QString("%1 does not look like an Ollama server.")
                   .arg(m_endpoint.toString())};
    return std::nullopt;
  }
  QStringList names;
  for (const QJsonValue &m : doc.object().value("models").toArray())
    names << m.toObject().value("name").toString();
  return names;
}

std::optional<QJsonObject> OllamaClient::chat(const ChatRequest &request) {
  QJsonObject user{{"role", "user"}, {"content", request.user}};
  if (!request.images.isEmpty()) {
    QJsonArray images;
    for (const QByteArray &jpeg : request.images)
      images.append(QString::fromLatin1(jpeg.toBase64()));
    user["images"] = images;
  }
  const QJsonObject body{
      {"model", request.model},
      {"stream", false},
      {"think", false},
      {"keep_alive", "10m"},
      {"options", QJsonObject{{"temperature", request.temperature},
                              {"num_ctx", kContextTokens},
                              {"num_predict", request.maxTokens}}},
      {"messages",
       QJsonArray{QJsonObject{{"role", "system"}, {"content", request.system}},
                  user}}};
  QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
  payload.insert(1, "\"format\":" + request.schema + ",");

  QElapsedTimer elapsed;
  elapsed.start();
  auto reply = send("/api/chat", payload, kChatTimeoutMs);
  // WSL shutting down would otherwise throw away an hour of work.
  const bool dropped = m_error.kind == ErrorKind::Unreachable &&
                       elapsed.elapsed() < kChatTimeoutMs;
  if (!reply && dropped) {
    emit logMessage("The AI server dropped a request. Trying once more...");
    const Error first = m_error;
    if (ensureReachable())
      reply = send("/api/chat", payload, kChatTimeoutMs);
    else if (m_error.kind != ErrorKind::Cancelled)
      m_error = first;
  }
  if (!reply)
    return std::nullopt;

  const QJsonObject envelope = QJsonDocument::fromJson(*reply).object();
  const auto content = firstJsonObject(
      envelope.value("message").toObject().value("content").toString().toUtf8());
  if (!content)
    m_error = {ErrorKind::BadReply,
               QString("The AI model returned an incomplete reply (%1).")
                   .arg(envelope.value("done_reason").toString("unknown"))};
  return content;
}

void OllamaClient::unload(const QString &model) {
  const QJsonObject body{{"model", model}, {"keep_alive", 0}};
  send("/api/generate", QJsonDocument(body).toJson(QJsonDocument::Compact),
       kProbeTimeoutMs, Cancel::Ignore);
}

std::optional<QByteArray> OllamaClient::send(const QString &path,
                                             const QByteArray &body,
                                             int timeoutMs, Cancel cancel) {
  m_error = {};
  m_httpStatus = 0;
  const bool cancellable = cancel == Cancel::Honour;
  if (cancellable && isCancelled()) {
    m_error = {ErrorKind::Cancelled, "Cancelled"};
    return std::nullopt;
  }

  QUrl url = m_endpoint;
  url.setPath(m_endpoint.path() + path);
  QNetworkRequest request(url);
  request.setTransferTimeout(timeoutMs);
  std::unique_ptr<QNetworkReply> reply;
  if (body.isEmpty()) {
    reply.reset(m_net.get(request));
  } else {
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    reply.reset(m_net.post(request, body));
  }

  bool aborted = false;
  QEventLoop loop;
  connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
  QTimer poll;
  if (cancellable) {
    connect(&poll, &QTimer::timeout, &loop, [&] {
      if (!aborted && isCancelled()) {
        aborted = true;
        reply->abort();
      }
    });
    poll.start(200);
  }
  loop.exec();

  m_httpStatus =
      reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  const QByteArray data = reply->isOpen() ? reply->readAll() : QByteArray();
  if (aborted) {
    m_error = {ErrorKind::Cancelled, "Cancelled"};
    return std::nullopt;
  }
  if (m_httpStatus >= 400) {
    const QString detail =
        QJsonDocument::fromJson(data).object().value("error").toString();
    // Ollama also answers 500 when it stops a model that repeats itself.
    m_error = {m_httpStatus >= 500 ? ErrorKind::BadReply : ErrorKind::Refused,
               QString("The AI server could not answer the request: %1")
                   .arg(detail.isEmpty() ? QString("HTTP %1").arg(m_httpStatus)
                                         : detail.left(300))};
    return std::nullopt;
  }
  if (reply->error() != QNetworkReply::NoError) {
    m_error = {ErrorKind::Unreachable,
               QString("The AI server at %1 is not answering (%2). Start "
                       "Ollama and try again. If it runs in WSL, use: "
                       "systemctl --user start ollama")
                   .arg(m_endpoint.toString(), reply->errorString())};
    return std::nullopt;
  }
  return data;
}

bool OllamaClient::containsModel(const QStringList &installed,
                                 const QString &model) {
  return installed.contains(model) || installed.contains(model + ":latest");
}

std::optional<QJsonObject>
OllamaClient::firstJsonObject(const QByteArray &text) {
  const qsizetype start = text.indexOf('{');
  if (start < 0)
    return std::nullopt;
  int depth = 0;
  bool inString = false;
  for (qsizetype i = start; i < text.size(); ++i) {
    const char c = text[i];
    if (inString) {
      if (c == '\\')
        ++i;
      else if (c == '"')
        inString = false;
    } else if (c == '"') {
      inString = true;
    } else if (c == '{') {
      ++depth;
    } else if (c == '}' && --depth == 0) {
      const QJsonDocument doc =
          QJsonDocument::fromJson(text.mid(start, i - start + 1));
      if (!doc.isObject())
        return std::nullopt;
      return doc.object();
    }
  }
  return std::nullopt;
}
