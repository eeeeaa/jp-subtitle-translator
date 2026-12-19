#pragma once
#include "../core/TranscriptionEngine.h"
#include "Job.h"
#include <QObject>
#include <QRunnable>
#include <atomic>
#include <memory>
#include <optional>

class OllamaClient;

class ProcessingWorker : public QObject, public QRunnable {
  Q_OBJECT
public:
  // cancelFlag is shared with BatchProcessor, which sets it on Stop / quit.
  explicit ProcessingWorker(const Job &job,
                            std::shared_ptr<std::atomic<bool>> cancelFlag,
                            QObject *parent = nullptr);
  void run() override;

signals:
  void progress(int jobId, int percent, const QString &stage);
  void finished(int jobId, const QString &outputPath);
  void failed(int jobId, const QString &error);

private:
  // Each step reports its own failure and returns false to end the job.
  bool checkAiServer(OllamaClient &client);
  bool loadTranscript(QList<TranscriptSegment> &segments);
  bool extractAudio(const QString &tempWav);
  bool transcribe(QList<TranscriptSegment> &segments);
  bool translateWithLlm(OllamaClient &client,
                        QList<TranscriptSegment> &segments,
                        bool reusedTranscript);
  bool translateWithLibre(QList<TranscriptSegment> &segments);
  bool writeSrt(const QList<TranscriptSegment> &segments, const QString &path,
                const std::optional<SubtitleStyle> &style = std::nullopt);
  bool prepareOutputFolder();
  bool embedSubtitles();
  bool fail(const QString &error);

  Job m_job;
  bool cancelled() const { return m_cancelFlag && m_cancelFlag->load(); }
  std::shared_ptr<std::atomic<bool>> m_cancelFlag;
};
