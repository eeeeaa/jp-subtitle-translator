#pragma once
#include "SubtitleStyle.h"
#include <atomic>
#include <QObject>
#include <QString>

class VideoEmbedder : public QObject {
  Q_OBJECT
public:
  explicit VideoEmbedder(const QString &ffmpegPath, QObject *parent = nullptr);

  // Burns the subtitles into a copy of the video.
  bool embed(const QString &videoPath, const QString &srtPath,
             const QString &outputPath, const SubtitleStyle &style);
  void cancel();
  // Optional shared flag (owned by the caller) checked alongside cancel().
  void setCancelFlag(const std::atomic<bool> *flag) { m_cancelFlag = flag; }

signals:
  void progress(int percent);
  void finished(const QString &outputPath);
  void failed(const QString &error);
  void logMessage(const QString &msg);

private:
  QString m_ffmpegPath;
  bool isCancelled() const {
    return m_cancelled || (m_cancelFlag && m_cancelFlag->load());
  }
  std::atomic<bool> m_cancelled{false};
  const std::atomic<bool> *m_cancelFlag = nullptr;
};
