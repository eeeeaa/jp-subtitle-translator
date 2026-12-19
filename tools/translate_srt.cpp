// The app's AI translator on an existing SRT file, without the app:
//   translate_srt --in x.ja.srt --video v.mp4 --out x.en.srt
#include "core/ContextualTranslator.h"
#include "core/FfmpegLocator.h"
#include "core/OllamaClient.h"
#include "core/PhantomLines.h"
#include "core/SubtitleWriter.h"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTextStream>

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);

  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addOptions({
      {"in", "Transcript to translate.", "srt"},
      {"out", "Translated subtitles to write.", "srt"},
      {"video", "The video, for pictures. Optional.", "file"},
      {"model", "Ollama model.", "name", "gemma4-jp"},
      {"endpoint", "Ollama server.", "url", "http://localhost:11434"},
      {"hint", "What the video is: title, names, genre.", "text"},
      {"image", "Image with background information. Repeatable.", "file"},
      {"context", "Context file; reused when it exists.", "json"},
      {"source", "Source language.", "name", "Japanese"},
      {"target", "Target language.", "name", "English"},
      {"ffmpeg", "ffmpeg executable.", "file"},
  });
  parser.process(app);

  QElapsedTimer timer;
  timer.start();
  QTextStream out(stdout);
  const auto print = [&](const QString &line) {
    out << QString("[%1s] ").arg(timer.elapsed() / 1000.0, 6, 'f', 1) << line
        << Qt::endl;
  };

  const QString outPath = parser.value("out");
  QList<TranscriptSegment> lines =
      SubtitleWriter::parseSrt(parser.value("in"));
  PhantomLines::remove(lines);
  if (lines.isEmpty() || outPath.isEmpty()) {
    print("Needs --in with a readable SRT file, and --out.");
    return 2;
  }
  const QString contextPath = parser.isSet("context")
                                  ? parser.value("context")
                                  : outPath + ".context.json";

  OllamaClient client(parser.value("endpoint"));
  QObject::connect(&client, &OllamaClient::logMessage, print);
  if (!client.ensureReachable()) {
    print("ERROR: " + client.error().message);
    return 1;
  }

  const QString model = parser.value("model");
  ContextualTranslator translator(
      client, {model, parser.value("hint"), parser.value("source"),
               parser.value("target"),
               parser.isSet("ffmpeg") ? parser.value("ffmpeg")
                                      : FfmpegLocator::ffmpegPath(),
               parser.values("image")});
  QObject::connect(&translator, &ContextualTranslator::logMessage, print);
  QObject::connect(&translator, &ContextualTranslator::progress,
                   [&](int percent, const QString &stage) {
                     print(QString("%1%  %2").arg(percent, 3).arg(stage));
                   });
  const auto cues =
      translator.translate(lines, parser.value("video"), contextPath,
                           QFileInfo::exists(contextPath));
  client.unload(model);
  if (!cues) {
    print("ERROR: " + translator.errorString());
    return 1;
  }

  SubtitleWriter writer;
  QObject::connect(&writer, &SubtitleWriter::logMessage, print);
  if (!writer.writeSrt(*cues, outPath))
    return 1;
  print(QString("%1 lines in, %2 cues out").arg(lines.size()).arg(cues->size()));
  return 0;
}
