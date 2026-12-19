#include "SubtitleWriter.h"
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

SubtitleWriter::SubtitleWriter(QObject *parent) : QObject(parent) {}

bool SubtitleWriter::writeSrt(const QList<TranscriptSegment> &segments,
                              const QString &outputPath,
                              const std::optional<SubtitleStyle> &style) {
  QString open, close;
  if (style) {
    if (style->alignment != 2)
      open = QString("{\\an%1}").arg(style->alignment);
    open += QString("<font face=\"%1\" size=\"%2\" color=\"#%3\">")
                .arg(style->fontName)
                .arg(style->fontSize)
                .arg(style->colorHex);
    close = "</font>";
  }
  QString content;
  for (const TranscriptSegment &seg : segments)
    content += QString::number(seg.index) + '\n' +
               formatTimestamp(seg.startMs) + " --> " +
               formatTimestamp(seg.endMs) + '\n' + open + seg.text.trimmed() +
               close + "\n\n";
  return save(content, outputPath, segments.size());
}

bool SubtitleWriter::writeAss(const QList<TranscriptSegment> &segments,
                              const QString &outputPath,
                              const SubtitleStyle &style) {
  const auto time = [](qint64 ms) {
    return QString("%1:%2:%3.%4")
        .arg(ms / 3600000)
        .arg(ms / 60000 % 60, 2, 10, QChar('0'))
        .arg(ms / 1000 % 60, 2, 10, QChar('0'))
        .arg(ms / 10 % 100, 2, 10, QChar('0'));
  };
  const auto body = [](QString text) {
    static const QRegularExpression tag("<(/?)([ibu])>",
                                        QRegularExpression::CaseInsensitiveOption);
    // Braces would start a command, and so would a backslash. The invisible
    // joiner after it prevents that.
    text.replace('\\', QString("\\") + QChar(0x2060));
    text.replace('{', '(').replace('}', ')');
    qsizetype at = 0;
    for (auto m = tag.match(text); m.hasMatch(); m = tag.match(text, at)) {
      const QString command = QString("{\\%1%2}")
                                  .arg(m.captured(2).toLower(),
                                       m.captured(1).isEmpty() ? "1" : "0");
      text.replace(m.capturedStart(), m.capturedLength(), command);
      at = m.capturedStart() + command.size();
    }
    return text.trimmed().replace('\n', "\\N");
  };

  // ASS colours are BBGGRR. A comma would end the font name field.
  const QString &rgb = style.colorHex;
  const QString bgr = rgb.mid(4, 2) + rgb.mid(2, 2) + rgb.mid(0, 2);
  QString content =
      QString("[Script Info]\n"
              "ScriptType: v4.00+\n"
              "PlayResX: 384\n"
              "PlayResY: 288\n"
              "ScaledBorderAndShadow: yes\n\n"
              "[V4+ Styles]\n"
              "Format: Name, Fontname, Fontsize, PrimaryColour, "
              "SecondaryColour, OutlineColour, BackColour, Bold, Italic, "
              "Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
              "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, "
              "MarginV, Encoding\n"
              "Style: Default,%1,%2,&H00%3,&H00%3,&H00000000,&H00000000,"
              "0,0,0,0,100,100,0,0,1,%4,0,%5,10,10,10,1\n\n"
              "[Events]\n"
              "Format: Layer, Start, End, Style, Name, MarginL, MarginR, "
              "MarginV, Effect, Text\n")
          .arg(QString(style.fontName).remove(','))
          .arg(style.fontSize)
          .arg(bgr)
          .arg(style.outline)
          .arg(style.alignment);
  for (const TranscriptSegment &seg : segments)
    content += "Dialogue: 0," + time(seg.startMs) + ',' + time(seg.endMs) +
               ",Default,,0,0,0,," + body(seg.text) + '\n';
  return save(content, outputPath, segments.size());
}

bool SubtitleWriter::save(const QString &content, const QString &outputPath,
                          qsizetype segments) {
  QSaveFile file(outputPath);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Text) ||
      file.write(content.toUtf8()) < 0 || !file.commit()) {
    emit logMessage(QString("ERROR: Cannot write subtitles: %1 (%2)")
                        .arg(outputPath, file.errorString()));
    return false;
  }
  emit logMessage(QString("Subtitles written: %1 (%2 segments)")
                      .arg(outputPath)
                      .arg(segments));
  return true;
}

QString SubtitleWriter::formatTimestamp(qint64 ms) {
  qint64 totalSeconds = ms / 1000;
  qint64 millis = ms % 1000;
  qint64 seconds = totalSeconds % 60;
  qint64 minutes = (totalSeconds / 60) % 60;
  qint64 hours = totalSeconds / 3600;
  return QString("%1:%2:%3,%4")
      .arg(hours, 2, 10, QChar('0'))
      .arg(minutes, 2, 10, QChar('0'))
      .arg(seconds, 2, 10, QChar('0'))
      .arg(millis, 3, 10, QChar('0'));
}

QList<TranscriptSegment> SubtitleWriter::parseSrt(const QString &srtPath) {
  QList<TranscriptSegment> result;
  QFile file(srtPath);
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    return result;

  QTextStream in(&file);
  static const QRegularExpression timeRe(
      R"((\d{1,2}):(\d{2}):(\d{2})[,.](\d{3})\s*-->\s*(\d{1,2}):(\d{2}):(\d{2})[,.](\d{3}))");
  static const QRegularExpression styleTag(
      R"(</?font\b[^>]*>|\{\\[^}]*\})",
      QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression indexRe(R"(^\d+$)");

  TranscriptSegment current;
  bool inBlock = false;

  while (!in.atEnd()) {
    QString line = in.readLine().trimmed();
    if (line.isEmpty()) {
      if (inBlock) {
        if (!current.text.isEmpty())
          result.append(current);
        current = TranscriptSegment();
        inBlock = false;
      }
      continue;
    }

    auto m = timeRe.match(line);
    if (m.hasMatch()) {
      auto toMs = [](int h, int min, int s, int ms) -> qint64 {
        return h * 3600000LL + min * 60000LL + s * 1000LL + ms;
      };
      current.startMs = toMs(m.captured(1).toInt(), m.captured(2).toInt(),
                             m.captured(3).toInt(), m.captured(4).toInt());
      current.endMs = toMs(m.captured(5).toInt(), m.captured(6).toInt(),
                           m.captured(7).toInt(), m.captured(8).toInt());
      inBlock = true;
      continue;
    }

    if (indexRe.match(line).hasMatch() && !inBlock) {
      current.index = line.toInt();
      continue;
    }

    line.remove(styleTag);
    if (inBlock && !line.isEmpty())
      current.text += (current.text.isEmpty() ? "" : "\n") + line;
  }

  if (!current.text.isEmpty())
    result.append(current);

  return result;
}
