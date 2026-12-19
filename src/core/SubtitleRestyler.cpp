#include "SubtitleRestyler.h"
#include "../pipeline/FileScanner.h"
#include "FfmpegLocator.h"
#include "PhantomLines.h"
#include "SubtitleWriter.h"
#include "VideoEmbedder.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <algorithm>

namespace {
using namespace SubtitleRestyler;

const QString kStyled = ".styled";

bool isStyledCopy(const QString &srtPath) {
  return QFileInfo(srtPath).completeBaseName().endsWith(kStyled,
                                                        Qt::CaseInsensitive);
}

// "talk.en.styled.srt" -> "talk.en"
QString stem(const QString &srtPath) {
  QString name = QFileInfo(srtPath).completeBaseName();
  if (isStyledCopy(srtPath))
    name.chop(kStyled.size());
  return name;
}

// "talk.en" -> "talk", "talk.zh-CN" -> "talk", "talk.part" -> "talk.part"
QString withoutLanguage(const QString &stem) {
  static const QRegularExpression tag(
      "\\.([a-z]{2,3})(?:[-_][A-Za-z0-9]{2,4}){0,2}$");
  const auto m = tag.match(stem);
  // "src" is this app's tag for an auto-detected language.
  if (!m.hasMatch() || m.capturedStart() == 0 ||
      (m.captured(1) != "src" && m.captured(1) != "jp" &&
       QLocale::codeToLanguage(m.captured(1)) == QLocale::AnyLanguage))
    return stem;
  return stem.left(m.capturedStart());
}

Outcome failed(const QString &reason) { return {Outcome::Failed, reason}; }

Outcome burn(const QString &video, const QList<TranscriptSegment> &lines,
             const QString &output, const SubtitleStyle &style,
             const std::atomic<bool> &cancel,
             const std::function<void(int)> &progress) {
  if (QFileInfo::exists(output) && !QFile(output).open(QIODevice::ReadWrite))
    return failed(QFileInfo(output).fileName() +
                  " is in use. Close the player that shows it.");

  QTemporaryDir temp;
  const QString srt = temp.filePath("lines.srt");
  if (!SubtitleWriter().writeSrt(lines, srt))
    return failed("Cannot write to the temporary folder.");

  // Made under another name, so a cancelled or failed run does not cost the
  // user the video from last time.
  const QFileInfo out(output);
  const QString part =
      out.absolutePath() + "/" + out.completeBaseName() + ".part.mp4";
  VideoEmbedder embedder(FfmpegLocator::ffmpegPath());
  embedder.setCancelFlag(&cancel);
  QString reason;
  QObject::connect(&embedder, &VideoEmbedder::failed,
                   [&](const QString &error) { reason = error; });
  QObject::connect(&embedder, &VideoEmbedder::progress, progress);
  if (!embedder.embed(video, srt, part, style))
    return cancel ? Outcome{Outcome::Cancelled, {}} : failed(reason);
  if ((QFileInfo::exists(output) && !QFile::remove(output)) ||
      !QFile::rename(part, output))
    return failed(out.fileName() + " is in use. The new video is " +
                  QFileInfo(part).fileName() + ".");
  return {Outcome::Exported, output};
}
} // namespace

SubtitleRestyler::Cues SubtitleRestyler::readSrt(const QString &srtPath) {
  QFile file(srtPath);
  if (!file.open(QIODevice::ReadOnly))
    return {{}, "cannot be opened"};
  // Anything else would come back as replacement characters, and be saved so.
  const QByteArray data = file.readAll();
  QStringDecoder decode(
      QStringConverter::encodingForData(data).value_or(QStringConverter::Utf8));
  const QString text = decode(data);
  if (decode.hasError())
    return {{}, "is not saved as UTF-8 text"};
  const auto lines = SubtitleWriter::parseSrt(srtPath);
  return {lines, lines.isEmpty() ? QString("has no subtitles in it") : QString()};
}

QStringList SubtitleRestyler::scanFolder(const QString &folder) {
  QStringList found;
  QDirIterator it(folder, {"*.srt"}, QDir::Files, QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QString path = it.next();
    if (!isStyledCopy(path) ||
        !QFileInfo::exists(QFileInfo(path).absolutePath() + "/" + stem(path) +
                           ".srt"))
      found << path;
  }
  found.sort(Qt::CaseInsensitive);
  return found;
}

QString SubtitleRestyler::findVideo(const QString &srtPath,
                                    const QString &alsoIn) {
  const QDir own = QFileInfo(srtPath).absoluteDir();
  QStringList folders = {own.path(), QDir::cleanPath(own.filePath(".."))};
  if (!alsoIn.isEmpty())
    folders << alsoIn;
  for (const QString &folder : std::as_const(folders)) {
    const QFileInfoList files = QDir(folder).entryInfoList(QDir::Files);
    for (const QString &name : {stem(srtPath), withoutLanguage(stem(srtPath))})
      for (const QFileInfo &file : files)
        if (file.completeBaseName().compare(name, Qt::CaseInsensitive) == 0 &&
            FileScanner::isVideoFile(file.filePath()))
          return file.absoluteFilePath();
  }
  return {};
}

QString SubtitleRestyler::outputPath(const QString &srtPath,
                                     const Options &options) {
  const QString base = QFileInfo(srtPath).absolutePath() + "/";
  switch (options.format) {
  case Format::Ass:
    return base + stem(srtPath) + ".ass";
  case Format::Video:
    return base + withoutLanguage(stem(srtPath)) + "_subbed.mp4";
  case Format::Srt:
    break;
  }
  return options.replaceOriginal || isStyledCopy(srtPath)
             ? QFileInfo(srtPath).absoluteFilePath()
             : base + stem(srtPath) + kStyled + ".srt";
}

void SubtitleRestyler::exportAll(
    const QList<Source> &sources, const Options &options,
    const std::atomic<bool> &cancel,
    const std::function<void(int, int)> &progress,
    const std::function<void(int, const Outcome &)> &done) {
  QSet<QString> written;

  const auto exportOne = [&](int index) -> Outcome {
    const Source &source = sources[index];
    if (cancel)
      return {Outcome::Cancelled, {}};
    progress(index, 0);

    Cues cues = readSrt(source.srtPath);
    if (!cues.error.isEmpty())
      return failed("The file " + cues.error + ".");
    if (options.removePhantoms && PhantomLines::remove(cues.lines) > 0)
      for (int i = 0; i < cues.lines.size(); ++i)
        cues.lines[i].index = i + 1;
    if (cues.lines.isEmpty())
      return failed("Every line is a phantom line.");

    const QString output = outputPath(source.srtPath, options);
    // talk.en.srt and talk.ja.srt both burn into talk_subbed.mp4.
    if (written.contains(output.toLower()))
      return failed(QFileInfo(output).fileName() +
                    " was already made from another file in this list.");

    Outcome outcome{Outcome::Exported, output};
    if (options.format == Format::Video) {
      if (source.videoPath.isEmpty())
        return failed("No video chosen.");
      if (!QFileInfo::exists(source.videoPath))
        return failed("The video is gone: " + source.videoPath);
      if (std::any_of(sources.begin(), sources.end(), [&](const Source &s) {
            return !s.videoPath.isEmpty() &&
                   QFileInfo(s.videoPath) == QFileInfo(output);
          }))
        return failed("This would overwrite the source video " +
                      QFileInfo(output).fileName() + ".");
      outcome = burn(source.videoPath, cues.lines, output, options.style,
                     cancel, [&](int percent) { progress(index, percent); });
    } else {
      SubtitleWriter writer;
      const bool ok =
          options.format == Format::Ass
              ? writer.writeAss(cues.lines, output, options.style)
              : writer.writeSrt(cues.lines, output, options.style);
      if (!ok)
        return failed("Cannot write " + QDir::toNativeSeparators(output) + ".");
    }
    if (outcome.state == Outcome::Exported)
      written.insert(output.toLower());
    return outcome;
  };

  for (int i = 0; i < sources.size(); ++i)
    done(i, exportOne(i));
}
