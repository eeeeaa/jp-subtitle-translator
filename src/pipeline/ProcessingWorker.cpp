#include "ProcessingWorker.h"
#include "../core/AudioExtractor.h"
#include "../core/ContextualTranslator.h"
#include "../core/FfmpegLocator.h"
#include "../core/OllamaClient.h"
#include "../core/PhantomLines.h"
#include "../core/SubtitleWriter.h"
#include "../core/TranscriptionEngine.h"
#include "../core/TranslationEngine.h"
#include "../core/VideoEmbedder.h"
#include "../logging/Logger.h"
#include <QCoreApplication>
#include <QDir>
#include <QDateTime>
#include <QFileInfo>
#include <QScopeGuard>
#include <QStandardPaths>

QAtomicInt Job::s_idCounter(1);

ProcessingWorker::ProcessingWorker(
    const Job &job, std::shared_ptr<std::atomic<bool>> cancelFlag,
    QObject *parent)
    : QObject(parent), QRunnable(), m_job(job),
      m_cancelFlag(std::move(cancelFlag)) {
  setAutoDelete(false);
}

void ProcessingWorker::run() {
  LOG_INFO(QString("Starting job #%1: %2")
               .arg(m_job.id)
               .arg(QFileInfo(m_job.inputPath).fileName()));

  // Preflight: transcoding and (optional) embedding both need ffmpeg. Fail
  // fast with an actionable message instead of a cryptic mid-pipeline error.
  if (!FfmpegLocator::isAvailable()) {
    emit failed(m_job.id, FfmpegLocator::installHint());
    LOG_ERROR("FFmpeg not found. " + FfmpegLocator::installHint());
    return;
  }

  if (!prepareOutputFolder())
    return;

  // Lives for the whole job: it keeps a server it started in WSL running.
  std::unique_ptr<OllamaClient> llm;
  if (m_job.translator == Translator::LocalLlm) {
    llm = std::make_unique<OllamaClient>(m_job.llmEndpoint);
    llm->setCancelFlag(m_cancelFlag.get());
    connect(llm.get(), &OllamaClient::logMessage,
            [](const QString &msg) { LOG_INFO(msg); });
    if (!checkAiServer(*llm))
      return;
  }

  QList<TranscriptSegment> segments;
  const bool reused = llm && m_job.reuseExisting && loadTranscript(segments);
  if (!reused) {
    if (!transcribe(segments))
      return;
    if (llm && !writeSrt(segments, m_job.transcriptSrtPath))
      return;
  }

  if (llm && !translateWithLlm(*llm, segments, reused))
    return;
  if (m_job.translator == Translator::LibreTranslate &&
      !translateWithLibre(segments))
    return;

  emit progress(m_job.id, 88, "Writing SRT");
  if (!writeSrt(segments, m_job.outputSrtPath,
                m_job.styleSrt ? std::optional(m_job.style) : std::nullopt))
    return;

  if (m_job.embedSubtitles && !m_job.outputVideoPath.isEmpty() &&
      !embedSubtitles())
    return;

  emit progress(m_job.id, 100, "Complete");
  emit finished(m_job.id, m_job.outputSrtPath);
  LOG_INFO(QString("Job #%1 finished").arg(m_job.id));
}

bool ProcessingWorker::fail(const QString &error) {
  emit failed(m_job.id, cancelled() ? QString("Cancelled") : error);
  return false;
}

bool ProcessingWorker::prepareOutputFolder() {
  const QString folder = QFileInfo(m_job.outputSrtPath).absolutePath();
  if (!QDir().mkpath(folder))
    return fail(QString("Cannot create the folder %1")
                    .arg(QDir::toNativeSeparators(folder)));
  if (!m_job.reuseExisting)
    return true;
  // Before 2.4 these files were not in a folder of their own.
  for (const QString &path :
       {m_job.transcriptSrtPath, m_job.contextPath, m_job.outputSrtPath}) {
    const QString old =
        m_job.outputDirectory + "/" + QFileInfo(path).fileName();
    if (!path.isEmpty() && !QFileInfo::exists(path) &&
        QFileInfo::exists(old) && QFile::rename(old, path))
      LOG_INFO(QString("Moved %1 into its video's folder")
                   .arg(QFileInfo(path).fileName()));
  }
  return true;
}

bool ProcessingWorker::checkAiServer(OllamaClient &client) {
  emit progress(m_job.id, 0, "Checking AI server");
  if (!client.ensureReachable())
    return fail(client.error().message);
  const auto installed = client.installedModels();
  if (!installed)
    return fail(client.error().message);
  if (!OllamaClient::containsModel(*installed, m_job.llmModel))
    return fail(
        QString("The AI model \"%1\" is not installed on %2. %3")
            .arg(m_job.llmModel, m_job.llmEndpoint,
                 installed->isEmpty()
                     ? QString("Install one with: ollama pull <model>")
                     : "Choose an installed one in Settings > AI Model: " +
                           installed->join(", ")));
  return true;
}

bool ProcessingWorker::loadTranscript(QList<TranscriptSegment> &segments) {
  segments = SubtitleWriter::parseSrt(m_job.transcriptSrtPath);
  if (segments.isEmpty())
    return false;
  LOG_INFO(QString("Reusing %1 (%2 lines)")
               .arg(QFileInfo(m_job.transcriptSrtPath).fileName())
               .arg(segments.size()));
  if (const int removed = PhantomLines::remove(segments))
    LOG_INFO(QString("Left out %1 \"thanks for watching\" lines that Whisper "
                     "made up")
                 .arg(removed));
  return true;
}

bool ProcessingWorker::transcribe(QList<TranscriptSegment> &segments) {
  const QString tempDir =
      QStandardPaths::writableLocation(QStandardPaths::TempLocation) +
      "/SubtitleGeneratorAI";
  QDir().mkpath(tempDir);
  const QString tempWav = QString("%1/job_%2_%3.wav")
                              .arg(tempDir)
                              .arg(QCoreApplication::applicationPid())
                              .arg(m_job.id);
  const auto removeWav = qScopeGuard([&] { QFile::remove(tempWav); });

  emit progress(m_job.id, 1, "Extracting audio");
  if (!extractAudio(tempWav))
    return false;
  if (cancelled())
    return fail("Cancelled");

  // The AI translator takes about as long as transcription, so they share the
  // bar; otherwise transcription dominates.
  const int span = m_job.translator == Translator::LocalLlm ? 40 : 80;
  emit progress(m_job.id, 5, "Transcribing");
  TranscriptionEngine engine;
  engine.setCancelFlag(m_cancelFlag.get());
  connect(&engine, &TranscriptionEngine::logMessage,
          [](const QString &msg) { LOG_INFO(msg); });
  connect(&engine, &TranscriptionEngine::progress, [this, span](int p) {
    emit progress(m_job.id, 5 + p * span / 100, "Transcribing");
  });
  if (!engine.loadModel(m_job.modelPath, m_job.useGpu))
    return fail("Could not load transcription model");
  if (!engine.transcribe(tempWav, segments, m_job.sourceLanguage,
                         m_job.fastMode))
    return fail("Transcription failed");
  if (const int removed = PhantomLines::remove(segments)) {
    LOG_INFO(QString("Removed %1 \"thanks for watching\" lines that Whisper "
                     "made up")
                 .arg(removed));
    for (qsizetype i = 0; i < segments.size(); ++i)
      segments[i].index = int(i) + 1;
  }
  return !cancelled() || fail("Cancelled");
}

bool ProcessingWorker::translateWithLlm(OllamaClient &client,
                                        QList<TranscriptSegment> &segments,
                                        bool reusedTranscript) {
  const QFileInfo transcript(m_job.transcriptSrtPath);
  const QFileInfo context(m_job.contextPath);
  const bool reuseContext = reusedTranscript && context.exists() &&
                            context.lastModified() >= transcript.lastModified();

  ContextualTranslator translator(
      client, {m_job.llmModel, m_job.videoHint, m_job.sourceLanguageName,
               m_job.targetLanguageName, FfmpegLocator::ffmpegPath(),
               m_job.contextImages});
  translator.setCancelFlag(m_cancelFlag.get());
  connect(&translator, &ContextualTranslator::logMessage,
          [](const QString &msg) { LOG_INFO(msg); });
  connect(&translator, &ContextualTranslator::progress,
          [this](int p, const QString &stage) {
            emit progress(m_job.id, 45 + p * 43 / 100, stage);
          });

  const auto cues = translator.translate(segments, m_job.inputPath,
                                         m_job.contextPath, reuseContext);
  // The next Whisper run needs the GPU memory.
  client.unload(m_job.llmModel);
  if (cancelled())
    return fail("Cancelled");
  if (!cues)
    return fail(QString("Translation failed: %1\nThe transcript is saved as "
                        "%2. Turn on \"Reuse Existing Files\" in Settings to "
                        "skip transcription next time.")
                    .arg(translator.errorString(),
                         QDir::toNativeSeparators(m_job.transcriptSrtPath)));
  segments = *cues;
  return true;
}

bool ProcessingWorker::translateWithLibre(QList<TranscriptSegment> &segments) {
  emit progress(m_job.id, 86, "Translating");
  TranslationEngine translator;
  translator.setCancelFlag(m_cancelFlag.get());
  if (!m_job.translationEndpoint.isEmpty())
    translator.setEndpoint(m_job.translationEndpoint);
  connect(&translator, &TranslationEngine::logMessage,
          [](const QString &msg) { LOG_INFO(msg); });
  translator.translate(segments, m_job.sourceLanguage, m_job.targetLanguage);
  return !cancelled() || fail("Cancelled");
}

bool ProcessingWorker::writeSrt(const QList<TranscriptSegment> &segments,
                                const QString &path,
                                const std::optional<SubtitleStyle> &style) {
  SubtitleWriter writer;
  connect(&writer, &SubtitleWriter::logMessage,
          [](const QString &msg) { LOG_INFO(msg); });
  return writer.writeSrt(segments, path, style) ||
         fail(QString("Failed to write SRT: %1").arg(path));
}

bool ProcessingWorker::embedSubtitles() {
  VideoEmbedder embedder(FfmpegLocator::ffmpegPath());
  embedder.setCancelFlag(m_cancelFlag.get());
  connect(&embedder, &VideoEmbedder::logMessage,
          [](const QString &msg) { LOG_INFO(msg); });
  connect(&embedder, &VideoEmbedder::progress, [this](int p) {
    emit progress(m_job.id, 90 + p * 9 / 100, "Embedding");
  });
  QString embedError;
  connect(&embedder, &VideoEmbedder::failed,
          [&embedError](const QString &err) { embedError = err; });

  emit progress(m_job.id, 90, "Embedding Hard Subtitles");
  if (embedder.embed(m_job.inputPath, m_job.outputSrtPath,
                     m_job.outputVideoPath, m_job.style))
    return true;

  // The SRT is already written; say so, so the user knows what they have.
  if (embedError.isEmpty())
    embedError = "FFmpeg embed failed";
  const QString msg =
      QString("Subtitles saved to %1, but burning them into the video "
              "failed: %2")
          .arg(QFileInfo(m_job.outputSrtPath).fileName(), embedError);
  LOG_ERROR(QString("Job #%1: %2").arg(m_job.id).arg(msg));
  emit failed(m_job.id, msg);
  return false;
}

bool ProcessingWorker::extractAudio(const QString &tempWav) {
  AudioExtractor extractor(FfmpegLocator::ffmpegPath());
  extractor.setCancelFlag(m_cancelFlag.get());
  connect(&extractor, &AudioExtractor::logMessage,
          [](const QString &msg) { LOG_INFO(msg); });
  connect(&extractor, &AudioExtractor::progress, [this](int p) {
    // Extraction is fast (hundreds of times realtime), so it only gets the
    // 1-5% slice; transcription dominates wall time and gets 5-85%.
    emit progress(m_job.id, 1 + p * 4 / 100, "Extracting audio");
  });

  // Capture the detailed reason so the user sees *why* it failed instead of a
  // generic message.
  QString errorReason;
  connect(&extractor, &AudioExtractor::failed,
          [&errorReason](const QString &err) { errorReason = err; });

  if (!extractor.extract(m_job.inputPath, tempWav)) {
    if (errorReason.isEmpty())
      errorReason = "Audio extraction failed";
    LOG_ERROR(QString("Job #%1: %2").arg(m_job.id).arg(errorReason));
    emit failed(m_job.id, errorReason);
    return false;
  }
  return true;
}
