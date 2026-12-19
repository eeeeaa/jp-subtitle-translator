#pragma once
#include "OllamaClient.h"
#include "TranscriptionEngine.h"
#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <optional>

struct GlossaryEntry {
  QString ja;
  QString en;
  QString gender; // characters only: male, female or unknown
  QStringList variants;
  QString notes;
};

// What happens between two transcript lines (TranscriptSegment::index).
struct SceneNote {
  int first = 0;
  int last = 0;
  QString text;
};

// Everything the model learned about a video. Saved next to the subtitles as
// JSON, so a wrong name can be fixed by hand before a rerun.
struct VideoContext {
  QString synopsis;
  QString style;
  QList<GlossaryEntry> characters;
  QList<GlossaryEntry> glossary;
  QList<SceneNote> scenes;
  QStringList onScreenText;
  QString imageNotes;  // what the attached images say
  QStringList images;  // the attached images already read

  QJsonObject toJson() const;
  static VideoContext fromJson(const QJsonObject &json);
};

// The decisions of the translator, free of network and process calls.
namespace SubtitleText {
// Drops blank lines and keeps only the first of 3 or more identical lines in a
// row, which is Whisper stuck in a loop.
QList<TranscriptSegment> clean(const QList<TranscriptSegment> &raw);

// Splits lines that hold several sentences. The parts keep the line's index.
QList<TranscriptSegment> sentences(const QList<TranscriptSegment> &lines);

// Reply schema with one required string per line. The model cannot close the
// object before it has written every line, so it cannot skip one.
QString lineKey(int position); // 1 -> "001"
QByteArray lineSchema(int count);
// One entry per line; empty where the reply has nothing usable for it.
QStringList linesFromReply(const QJsonObject &reply, const QStringList &sources,
                           const QString &targetLanguage);
// False for blank text, text without words and text left in the source script.
bool isUsable(const QString &text, const QString &source,
              const QString &targetLanguage);

// Breaks long text into two balanced lines.
QString wrap(const QString &text);
// Splits text that does not fit on screen at once, at sentence ends if it can.
QStringList screens(const QString &text);
// Finished cues: wrapped, renumbered, and short ones held on screen long
// enough to read without running into the next one. A long line becomes
// several cues that share its time.
QList<TranscriptSegment> layoutCues(const QList<TranscriptSegment> &lines,
                                    const QStringList &texts);

// Indexes of up to maxCount images that differ visibly, in their given order.
QList<int> distinctImages(const QList<QImage> &images, int maxCount);
} // namespace SubtitleText

// Turns a transcript into natural subtitles in another language with a local
// LLM: it reads the whole video for context, translates, then edits the result
// as one conversation. Blocking; use it on a worker thread.
class ContextualTranslator : public QObject {
  Q_OBJECT
public:
  struct Options {
    QString model;
    QString hint; // what the user says about the video
    QString sourceLanguage; // display names; empty source when unknown
    QString targetLanguage;
    QString ffmpegPath;
    QStringList images; // attached by the user: cover, character sheet, plot
  };

  ContextualTranslator(OllamaClient &client, const Options &options,
                       QObject *parent = nullptr);

  void setCancelFlag(const std::atomic<bool> *flag) { m_cancelFlag = flag; }

  // Returns finished cues, or nothing on failure (see errorString()). The
  // context is written to contextPath as soon as it is known, or read from
  // there when reuseContext is set. Attached images it has not seen yet are
  // added to it.
  std::optional<QList<TranscriptSegment>>
  translate(const QList<TranscriptSegment> &transcript,
            const QString &mediaPath, const QString &contextPath,
            bool reuseContext);

  QString errorString() const { return m_error; }

signals:
  void progress(int percent, const QString &stage);
  void logMessage(const QString &msg);

private:
  using Lines = QList<TranscriptSegment>;

  std::optional<VideoContext> loadContext(const QString &path);
  bool saveContext(const VideoContext &context, const QString &path);
  // Adds the scenes, summary and terms. Expects the image notes to be there.
  bool buildContext(VideoContext &context, const Lines &lines,
                    const QString &mediaPath);
  // Reads attached images that the context does not know yet.
  bool readImages(VideoContext &context);
  std::optional<QJsonObject> mergeNotes(const QList<QJsonObject> &notes,
                                        const QString &background);
  bool matchGarbledWords(VideoContext &context, const Lines &lines);
  std::optional<QStringList> draftLines(const Lines &lines,
                                        const VideoContext &context);
  bool polishLines(const Lines &lines, const VideoContext &context,
                   QStringList &texts);

  QList<QByteArray> framesFor(const Lines &window, const QString &mediaPath);
  QByteArray grabFrame(const QString &mediaPath, qint64 ms, int maxSide);

  std::optional<QJsonObject> ask(const QString &system, const QString &user,
                                 const QByteArray &schema, int maxTokens,
                                 double temperature,
                                 const QList<QByteArray> &images = {});
  std::optional<QJsonObject> askAgain(const QString &system,
                                      const QString &user,
                                      const QByteArray &schema, int maxTokens,
                                      const QList<QByteArray> &images = {});
  bool fail(const QString &message);
  // True once a failure makes every further request pointless.
  bool stopped() const { return !m_error.isEmpty(); }
  bool isCancelled() const { return m_cancelFlag && m_cancelFlag->load(); }

  QString sourceName() const;
  QString background(const VideoContext &context) const;
  QString contextPrompt(const VideoContext &context, const Lines &batch) const;
  QString languageRules() const;

  OllamaClient &m_client;
  const Options m_options;
  const std::atomic<bool> *m_cancelFlag = nullptr;
  QString m_error;
  bool m_framesAvailable = true;
  int m_badReplies = 0; // in a row
};
