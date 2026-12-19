#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <atomic>
#include <optional>

// Blocking client for an Ollama server. Use it on a worker thread, like
// TranslationEngine. Every call returns nothing on failure; error() then says
// which kind of failure it was.
class OllamaClient : public QObject {
  Q_OBJECT
public:
  // BadReply: the server works, but this one answer is unusable. Asking again
  // can help.
  enum class ErrorKind { None, Unreachable, Refused, Cancelled, BadReply };
  struct Error {
    ErrorKind kind = ErrorKind::None;
    QString message;
  };

  struct ChatRequest {
    QString model;
    QString system;
    QString user;
    // Raw JSON text, not a QJsonObject: the model writes properties in schema
    // order, and QJsonObject would sort them.
    QByteArray schema;
    QList<QByteArray> images; // JPEG data
    double temperature = 0.2;
    // Bounds the time lost when the model repeats itself without end.
    int maxTokens = 8000;
  };

  explicit OllamaClient(const QString &endpoint, QObject *parent = nullptr);
  ~OllamaClient() override;

  void setCancelFlag(const std::atomic<bool> *flag) { m_cancelFlag = flag; }

  bool reachable();
  // reachable(), but on Windows a local server that does not answer is first
  // started inside WSL.
  bool ensureReachable();
  std::optional<QStringList> installedModels();
  std::optional<QJsonObject> chat(const ChatRequest &request);
  // Frees the GPU memory the model holds. Works after a cancel too.
  void unload(const QString &model);

  const Error &error() const { return m_error; }

  // "gemma" matches an installed "gemma:latest".
  static bool containsModel(const QStringList &installed, const QString &model);
  // The first complete JSON object in text. Models sometimes append a stray
  // control token, which QJsonDocument would reject.
  static std::optional<QJsonObject> firstJsonObject(const QByteArray &text);

signals:
  void logMessage(const QString &msg);

private:
  enum class Cancel { Honour, Ignore };
  std::optional<QByteArray> send(const QString &path, const QByteArray &body,
                                 int timeoutMs, Cancel cancel = Cancel::Honour);
  bool startInWsl();
  bool isCancelled() const { return m_cancelFlag && m_cancelFlag->load(); }

  QNetworkAccessManager m_net;
  QUrl m_endpoint;
  // Holds WSL, and the server in it, open for as long as this client lives.
  QProcess m_wsl;
  const std::atomic<bool> *m_cancelFlag = nullptr;
  Error m_error;
  int m_httpStatus = 0;
};
