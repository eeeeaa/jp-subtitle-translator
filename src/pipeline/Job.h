#pragma once
#include "../core/SubtitleStyle.h"
#include <QAtomicInt>
#include <QString>
#include <QStringList>

enum class JobStatus {
  Queued,
  Extracting,
  Transcribing,
  Translating,
  Writing,
  Embedding,
  Completed,
  Failed,
  Cancelled
};

enum class Translator { None, LocalLlm, LibreTranslate };

struct Job {
  int id = 0;
  QString inputPath;
  QString outputDirectory;
  QString outputSrtPath;
  QString outputVideoPath;
  QString modelPath;
  QString sourceLanguage;
  QString targetLanguage;
  QString translationEndpoint;
  Translator translator = Translator::None;

  // Local AI translator only
  QString llmEndpoint;
  QString llmModel;
  QString videoHint; // what the user says about the videos
  QStringList contextImages;
  QString sourceLanguageName;
  QString targetLanguageName;
  QString transcriptSrtPath;
  QString contextPath;
  bool reuseExisting = false;

  bool embedSubtitles = false;
  bool fastMode = false;
  bool useGpu = true;

  SubtitleStyle style;
  bool styleSrt = true; // also put the style into the finished .srt

  JobStatus status = JobStatus::Queued;
  int progressPercent = 0;
  QString errorMessage;
  double durationSeconds = 0.0;
  QStringList subtitleLines;

  static QAtomicInt s_idCounter;
  Job() : id(s_idCounter.fetchAndAddOrdered(1)) {}

  // The part between the video name and ".srt" of the transcript kept beside
  // an AI translation. Never the same as the translation's own tag.
  static QString transcriptTag(const QString &sourceLanguage,
                               const QString &targetLanguage) {
    return sourceLanguage == "auto" || sourceLanguage == targetLanguage
               ? QString("src")
               : sourceLanguage;
  }
};
