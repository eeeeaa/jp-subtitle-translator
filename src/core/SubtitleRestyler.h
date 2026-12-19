#pragma once
#include "SubtitleStyle.h"
#include "TranscriptionEngine.h"
#include <QList>
#include <QString>
#include <atomic>
#include <functional>

// Gives finished .srt files a new look.
namespace SubtitleRestyler {

enum class Format { Srt, Ass, Video };

struct Options {
  Format format = Format::Srt;
  SubtitleStyle style;
  bool removePhantoms = true;
  bool replaceOriginal = false; // Format::Srt only
};

struct Source {
  QString srtPath;
  QString videoPath; // Format::Video only
};

struct Outcome {
  enum State { Exported, Failed, Cancelled };
  State state = Failed;
  QString detail; // the file written, or why it failed
};

struct Cues {
  QList<TranscriptSegment> lines;
  QString error; // set when the file cannot be used
};

Cues readSrt(const QString &srtPath);

// Every .srt below the folder, without the .styled.srt copies whose original is
// there too.
QStringList scanFolder(const QString &folder);

// The video the subtitles were made from, judged by its name. Looks beside the
// .srt, one folder up and then in alsoIn. Empty when there is none.
QString findVideo(const QString &srtPath, const QString &alsoIn = QString());

QString outputPath(const QString &srtPath, const Options &options);

// One file after another. A file that fails does not stop the others.
void exportAll(const QList<Source> &sources, const Options &options,
               const std::atomic<bool> &cancel,
               const std::function<void(int index, int percent)> &progress,
               const std::function<void(int index, const Outcome &)> &done);

} // namespace SubtitleRestyler
