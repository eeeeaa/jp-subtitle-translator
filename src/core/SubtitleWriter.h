#pragma once
#include "SubtitleStyle.h"
#include "TranscriptionEngine.h"
#include <QObject>
#include <QString>
#include <optional>

class SubtitleWriter : public QObject {
  Q_OBJECT
public:
  explicit SubtitleWriter(QObject *parent = nullptr);

  // SRT has no styles of its own, so a style is written as the tags around each
  // cue that players understand. They carry everything except the outline.
  bool writeSrt(const QList<TranscriptSegment> &segments,
                const QString &outputPath,
                const std::optional<SubtitleStyle> &style = std::nullopt);
  // ASS carries the whole style.
  bool writeAss(const QList<TranscriptSegment> &segments,
                const QString &outputPath, const SubtitleStyle &style);

  static QString formatTimestamp(qint64 ms);
  // Leaves out font, size, colour and position tags; keeps <i>, <b> and <u>.
  static QList<TranscriptSegment> parseSrt(const QString &srtPath);

signals:
  void logMessage(const QString &msg);

private:
  bool save(const QString &content, const QString &outputPath,
            qsizetype segments);
};
