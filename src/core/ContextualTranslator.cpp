#include "ContextualTranslator.h"
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace {
constexpr int kWindowLines = 24;
constexpr int kSampledFrames = 6;
constexpr int kKeptFrames = 4;
constexpr int kFrameSide = 896;
// Attached images often hold small text.
constexpr int kImageSide = 1536;
constexpr int kFrameTimeoutMs = 20000;
constexpr int kMergeChars = 24000;
constexpr int kBatchLines = 20;
constexpr int kPolishLines = 30;
constexpr int kHistoryLines = 10;
constexpr int kLookaheadLines = 4;
constexpr int kMaxPromptTerms = 80;
constexpr int kMaxSentences = 4;
// This many in a row means the model is broken, not unlucky.
constexpr int kMaxBadReplies = 10;

constexpr int kNotesTokens = 4000;
constexpr int kMergeTokens = 8000;
constexpr int kMatchTokens = 1500;
constexpr int linesTokens(qsizetype lines) { return 300 + 120 * int(lines); }

constexpr int kLineChars = 42;
constexpr int kScreenChars = 2 * kLineChars;
constexpr int kReadCharsPerSecond = 17;
constexpr qint64 kMinCueMs = 1000;
constexpr qint64 kCueGapMs = 80;
constexpr qint64 kMinStepMs = 200;

// ---------- reply schemas ----------

struct Property {
  QByteArray name;
  QByteArray schema;
};

QByteArray objectSchema(const QList<Property> &properties) {
  QByteArrayList fields, names;
  for (const Property &p : properties) {
    const QByteArray name = '"' + p.name + '"';
    fields << name + ':' + p.schema;
    names << name;
  }
  return "{\"type\":\"object\",\"properties\":{" + fields.join(',') +
         "},\"required\":[" + names.join(',') +
         "],\"additionalProperties\":false}";
}

// Every list has a cap, because the model sometimes repeats one item until it
// runs out of tokens.
QByteArray arraySchema(const QByteArray &item, int maxItems) {
  return "{\"type\":\"array\",\"items\":" + item +
         ",\"maxItems\":" + QByteArray::number(maxItems) + '}';
}

QByteArray enumSchema(const QStringList &values) {
  return "{\"type\":\"string\",\"enum\":" +
         QJsonDocument(QJsonArray::fromStringList(values))
             .toJson(QJsonDocument::Compact) +
         '}';
}

const QByteArray kString = "{\"type\":\"string\"}";

QByteArray characterSchema() {
  return objectSchema({{"ja", kString},
                       {"en", kString},
                       {"gender", enumSchema({"male", "female", "unknown"})},
                       {"variants", arraySchema(kString, 4)},
                       {"notes", kString}});
}

QByteArray termSchema() {
  return objectSchema({{"ja", kString},
                       {"en", kString},
                       {"variants", arraySchema(kString, 4)},
                       {"notes", kString}});
}

QByteArray notesSchema() {
  return objectSchema({{"scene", kString},
                       {"on_screen_text", arraySchema(kString, 30)},
                       {"characters", arraySchema(characterSchema(), 20)},
                       {"glossary", arraySchema(termSchema(), 25)}});
}

QByteArray contextSchema() {
  return objectSchema({{"synopsis", kString},
                       {"style", kString},
                       {"characters", arraySchema(characterSchema(), 40)},
                       {"glossary", arraySchema(termSchema(), 80)}});
}

QByteArray imageSchema() {
  // Having to copy the printed reading first is what makes "en" follow it. The
  // summary comes last so that it uses the names found before it.
  const QByteArray person =
      objectSchema({{"ja", kString},
                    {"reading", kString},
                    {"en", kString},
                    {"gender", enumSchema({"male", "female", "unknown"})},
                    {"notes", kString}});
  return objectSchema({{"on_screen_text", arraySchema(kString, 40)},
                       {"characters", arraySchema(person, 20)},
                       {"glossary", arraySchema(termSchema(), 30)},
                       {"summary", kString}});
}

QByteArray matchesSchema(const QStringList &entries) {
  return objectSchema(
      {{"matches", arraySchema(objectSchema({{"line", "{\"type\":\"integer\"}"},
                                             {"garbled", kString},
                                             {"reason", kString},
                                             {"correct", enumSchema(entries)}}),
                               12)}});
}

// ---------- json ----------

QString compact(const QJsonArray &array) {
  return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QStringList stringsFrom(const QJsonValue &value) {
  QStringList out;
  for (const QJsonValue &v : value.toArray())
    out << v.toString();
  return out;
}

QList<GlossaryEntry> entriesFrom(const QJsonValue &value) {
  QList<GlossaryEntry> out;
  for (const QJsonValue &v : value.toArray()) {
    const QJsonObject o = v.toObject();
    out.append({o["ja"].toString().trimmed(), o["en"].toString().trimmed(),
                o["gender"].toString(), stringsFrom(o["variants"]),
                o["notes"].toString().trimmed()});
  }
  return out;
}

QJsonArray entriesToJson(const QList<GlossaryEntry> &entries) {
  QJsonArray out;
  for (const GlossaryEntry &e : entries) {
    QJsonObject o{{"ja", e.ja},
                  {"en", e.en},
                  {"variants", QJsonArray::fromStringList(e.variants)},
                  {"notes", e.notes}};
    if (!e.gender.isEmpty())
      o["gender"] = e.gender;
    out.append(o);
  }
  return out;
}

// ---------- glossary ----------

QString squash(const QString &text) {
  static const QRegularExpression space("\\s");
  return QString(text).remove(space);
}

// Merged entries plus those the merge blanked or lost, without duplicates and
// without names that never occur in the video.
QList<GlossaryEntry> recoverEntries(const QList<GlossaryEntry> &candidates,
                                    const QString &seen,
                                    QSet<QString> &taken) {
  static const QRegularExpression remark("\\s*[(（].*?[)）]");
  QList<GlossaryEntry> kept;
  for (GlossaryEntry e : candidates) {
    QStringList variants;
    for (QString v : std::as_const(e.variants)) {
      v = v.remove(remark).trimmed();
      if (!v.isEmpty() && squash(v) != squash(e.ja) && !variants.contains(v))
        variants << v;
    }
    e.variants = variants;

    QSet<QString> spellings;
    for (const QString &v : QStringList{e.ja} + e.variants)
      if (!v.isEmpty())
        spellings.insert(squash(v));
    const bool occurs =
        std::any_of(spellings.cbegin(), spellings.cend(),
                    [&](const QString &v) { return seen.contains(v); });
    if (e.ja.isEmpty() || e.en.isEmpty() || !occurs ||
        spellings.intersects(taken))
      continue;
    kept.append(e);
    taken.unite(spellings);
  }
  return kept;
}

QString describe(const GlossaryEntry &e) {
  QString text = e.ja;
  if (!e.variants.isEmpty())
    text += " (also misheard as " + e.variants.join(", ") + ")";
  text += " = " + e.en;
  if (!e.notes.isEmpty())
    text += " (" + e.notes + ")";
  if (!e.gender.isEmpty())
    text += " [" + e.gender + "]";
  return text;
}

QString joinTexts(const QList<TranscriptSegment> &lines,
                  const QString &separator) {
  QStringList texts;
  for (const TranscriptSegment &s : lines)
    texts << s.text;
  return texts.join(separator);
}

QString sceneText(const VideoContext &context,
                  const QList<TranscriptSegment> &batch) {
  QStringList notes;
  for (const SceneNote &s : context.scenes)
    if (s.last >= batch.first().index && s.first <= batch.last().index)
      notes << s.text;
  return notes.isEmpty() ? QString()
                         : "What happens here:\n" + notes.join('\n') + "\n\n";
}

// Percent of the whole job for step done of total inside [from, to].
int scaled(int from, int to, qsizetype done, qsizetype total) {
  return from + int((to - from) * done / qMax<qsizetype>(1, total));
}

// Share of the progress bar that each stage starts at.
constexpr int kMergeAt = 35;
constexpr int kMatchAt = 38;
constexpr int kDraftAt = 45;
constexpr int kPolishAt = 75;
} // namespace

// ---------- VideoContext ----------

QJsonObject VideoContext::toJson() const {
  QJsonArray sceneArray;
  for (const SceneNote &s : scenes)
    sceneArray.append(
        QJsonObject{{"first", s.first}, {"last", s.last}, {"text", s.text}});
  return {{"synopsis", synopsis},
          {"style", style},
          {"characters", entriesToJson(characters)},
          {"glossary", entriesToJson(glossary)},
          {"scenes", sceneArray},
          {"on_screen_text", QJsonArray::fromStringList(onScreenText)},
          {"image_notes", imageNotes},
          {"images", QJsonArray::fromStringList(images)}};
}

VideoContext VideoContext::fromJson(const QJsonObject &json) {
  VideoContext c;
  c.synopsis = json["synopsis"].toString();
  c.style = json["style"].toString();
  c.characters = entriesFrom(json["characters"]);
  c.glossary = entriesFrom(json["glossary"]);
  for (const QJsonValue &v : json["scenes"].toArray())
    c.scenes.append(
        {v["first"].toInt(), v["last"].toInt(), v["text"].toString()});
  c.onScreenText = stringsFrom(json["on_screen_text"]);
  c.imageNotes = json["image_notes"].toString();
  c.images = stringsFrom(json["images"]);
  return c;
}

// ---------- SubtitleText ----------

QList<TranscriptSegment>
SubtitleText::clean(const QList<TranscriptSegment> &raw) {
  QList<TranscriptSegment> spoken;
  for (const TranscriptSegment &s : raw) {
    if (s.text.trimmed().isEmpty())
      continue;
    spoken.append(s);
    spoken.last().text = s.text.simplified();
  }
  QList<TranscriptSegment> out;
  for (qsizetype i = 0; i < spoken.size();) {
    qsizetype end = i + 1;
    while (end < spoken.size() && spoken[end].text == spoken[i].text)
      ++end;
    const qsizetype keep = end - i >= 3 ? 1 : end - i;
    out += spoken.mid(i, keep);
    i = end;
  }
  return out;
}

QList<TranscriptSegment>
SubtitleText::sentences(const QList<TranscriptSegment> &lines) {
  // Closing quotes and repeated marks stay with the sentence they end.
  static const QRegularExpression end("[。！？!?]+[」』）)\"”]*\\s*(?=.*[\\p{L}\\p{N}])");
  QList<TranscriptSegment> out;
  for (const TranscriptSegment &line : lines) {
    qsizetype start = 0;
    int parts = 1;
    const auto add = [&](qsizetype length) {
      out.append(line);
      out.last().text = line.text.mid(start, length).trimmed();
    };
    for (auto it = end.globalMatch(line.text);
         it.hasNext() && parts < kMaxSentences; ++parts) {
      const qsizetype cut = it.next().capturedEnd();
      add(cut - start);
      start = cut;
    }
    add(-1);
  }
  return out;
}

QString SubtitleText::lineKey(int position) {
  return QString("%1").arg(position, 3, 10, QChar('0'));
}

QByteArray SubtitleText::lineSchema(int count) {
  QList<Property> properties;
  for (int i = 1; i <= count; ++i)
    properties << Property{lineKey(i).toLatin1(),
                           "{\"type\":\"string\",\"minLength\":1}"};
  return objectSchema(properties);
}

QStringList SubtitleText::linesFromReply(const QJsonObject &reply,
                                         const QStringList &sources,
                                         const QString &targetLanguage) {
  QStringList out;
  for (int i = 0; i < sources.size(); ++i) {
    const QString text = reply.value(lineKey(i + 1)).toString().simplified();
    out << (isUsable(text, sources[i], targetLanguage) ? text : QString());
  }
  return out;
}

bool SubtitleText::isUsable(const QString &text, const QString &source,
                            const QString &targetLanguage) {
  static const QRegularExpression kana("[\\x{3041}-\\x{3096}\\x{30a1}-\\x{30fa}]");
  static const QRegularExpression kanji("[\\x{4e00}-\\x{9fff}]");
  static const QRegularExpression word("[\\p{L}\\p{N}]");
  if (text.trimmed().isEmpty())
    return false;
  if (!text.contains(word) && source.contains(word))
    return false;
  if (targetLanguage == "Japanese")
    return true;
  return !text.contains(kana) &&
         (targetLanguage.startsWith("Chinese") || !text.contains(kanji));
}

QString SubtitleText::wrap(const QString &text) {
  const QString line = text.simplified();
  if (line.size() <= kLineChars)
    return line;
  qsizetype best = -1;
  for (qsizetype at = line.indexOf(' '); at >= 0; at = line.indexOf(' ', at + 1))
    if (best < 0 ||
        std::abs(2 * at - line.size()) < std::abs(2 * best - line.size()))
      best = at;
  return best < 0 ? line : line.left(best) + '\n' + line.mid(best + 1);
}

QStringList SubtitleText::screens(const QString &text) {
  static const QString sentenceEnds = ".!?…。！？", pauses = ",;:、，—";
  QString rest = text.simplified();
  // Text without spaces is Chinese or Japanese, whose characters are twice as
  // wide.
  const qsizetype limit = rest.contains(' ') ? kScreenChars : kLineChars;
  QStringList out;
  while (rest.size() > limit) {
    // Aim for parts of equal length, so that no single word is left over.
    const qsizetype aim = rest.size() / ((rest.size() + limit - 1) / limit);
    qsizetype best = limit;
    qsizetype bestCost = std::numeric_limits<qsizetype>::max();
    for (qsizetype at = limit / 4; at <= limit; ++at) {
      const QChar before = rest[at - 1];
      qsizetype cost = std::abs(at - aim);
      if (!rest[at].isSpace() && limit == kScreenChars)
        continue;
      if (!sentenceEnds.contains(before))
        cost += pauses.contains(before) ? limit / 4 : limit;
      if (cost < bestCost) {
        bestCost = cost;
        best = at;
      }
    }
    out << rest.left(best).trimmed();
    rest = rest.mid(best).trimmed();
  }
  if (!rest.isEmpty())
    out << rest;
  return out;
}

QList<TranscriptSegment>
SubtitleText::layoutCues(const QList<TranscriptSegment> &lines,
                         const QStringList &texts) {
  QList<TranscriptSegment> cues = lines;
  // Whisper can give neighbouring lines the same start. Both must be visible.
  for (qsizetype i = 1; i < cues.size(); ++i)
    cues[i].startMs = qMax(cues[i].startMs, cues[i - 1].startMs + kMinStepMs);
  QList<TranscriptSegment> out;
  for (qsizetype i = 0; i < cues.size(); ++i) {
    TranscriptSegment &cue = cues[i];
    const qint64 readable =
        cue.startMs + qMax(kMinCueMs, qint64(texts[i].size()) * 1000 /
                                          kReadCharsPerSecond);
    if (i + 1 == cues.size()) {
      cue.endMs = qMax(cue.endMs, readable);
    } else {
      const qint64 next = cues[i + 1].startMs;
      cue.endMs = qMin(next, qMax(cue.endMs, qMin(readable, next - kCueGapMs)));
    }
    cue.endMs = qMax(cue.endMs, cue.startMs + 1);

    QStringList parts = screens(texts[i]);
    const qint64 duration = cue.endMs - cue.startMs;
    // Too short to turn pages: show everything at once.
    if (parts.isEmpty() || duration < parts.size() * kMinCueMs)
      parts = {texts[i]};
    const qsizetype total = qMax<qsizetype>(1, parts.join(QString()).size());
    qsizetype shown = 0;
    for (const QString &part : std::as_const(parts)) {
      TranscriptSegment piece{int(out.size()) + 1,
                              cue.startMs + duration * shown / total, 0,
                              wrap(part)};
      shown += part.size();
      piece.endMs = cue.startMs + duration * shown / total;
      out.append(piece);
    }
  }
  return out;
}

QList<int> SubtitleText::distinctImages(const QList<QImage> &images,
                                        int maxCount) {
  if (images.isEmpty() || maxCount < 1)
    return {};
  constexpr int kW = 64, kH = 36;
  // Scoring the most changed tenth lets a new caption on an unchanged
  // background count as a different picture.
  constexpr int kScored = kW * kH / 10;
  constexpr double kSameImage = 12;

  QList<QImage> small;
  for (const QImage &image : images)
    small << image
                 .scaled(kW, kH, Qt::IgnoreAspectRatio,
                         Qt::SmoothTransformation)
                 .convertToFormat(QImage::Format_Grayscale8);
  const auto change = [&](int a, int b) {
    std::vector<int> diff;
    diff.reserve(kW * kH);
    for (int y = 0; y < kH; ++y) {
      const uchar *pa = small[a].constScanLine(y);
      const uchar *pb = small[b].constScanLine(y);
      for (int x = 0; x < kW; ++x)
        diff.push_back(std::abs(int(pa[x]) - int(pb[x])));
    }
    std::nth_element(diff.begin(), diff.begin() + kScored, diff.end(),
                     std::greater<int>());
    double sum = 0;
    for (int i = 0; i < kScored; ++i)
      sum += diff[i];
    return sum / kScored;
  };

  QList<int> picked{0};
  QList<double> distance(images.size(), std::numeric_limits<double>::max());
  while (picked.size() < qMin<qsizetype>(maxCount, images.size())) {
    for (int i = 0; i < images.size(); ++i)
      distance[i] = qMin(distance[i], change(i, picked.last()));
    const auto farthest = std::max_element(distance.begin(), distance.end());
    if (*farthest < kSameImage)
      break;
    picked << int(farthest - distance.begin());
  }
  std::sort(picked.begin(), picked.end());
  return picked;
}

// ---------- ContextualTranslator ----------

ContextualTranslator::ContextualTranslator(OllamaClient &client,
                                           const Options &options,
                                           QObject *parent)
    : QObject(parent), m_client(client), m_options(options) {}

bool ContextualTranslator::fail(const QString &message) {
  if (m_error.isEmpty())
    m_error = message;
  return false;
}

QString ContextualTranslator::sourceName() const {
  return m_options.sourceLanguage.isEmpty() ? QString("the original language")
                                            : m_options.sourceLanguage;
}

std::optional<QList<TranscriptSegment>>
ContextualTranslator::translate(const Lines &transcript,
                                const QString &mediaPath,
                                const QString &contextPath, bool reuseContext) {
  m_error.clear();
  m_framesAvailable = true;
  m_badReplies = 0;
  const Lines lines = SubtitleText::clean(transcript);
  if (lines.size() < transcript.size())
    emit logMessage(QString("Skipped %1 blank or endlessly repeated lines")
                        .arg(transcript.size() - lines.size()));
  if (lines.isEmpty())
    return Lines();

  std::optional<VideoContext> context = VideoContext();
  if (reuseContext)
    context = loadContext(contextPath);
  if (!context)
    return std::nullopt;
  const qsizetype imagesKnown = context->images.size();
  if (!readImages(*context))
    return std::nullopt;
  if (!reuseContext && !buildContext(*context, lines, mediaPath))
    return std::nullopt;
  if (!reuseContext || context->images.size() > imagesKnown) {
    if (!matchGarbledWords(*context, lines))
      return std::nullopt;
    emit logMessage(QString("Context ready: %1 scenes, %2 characters, %3 terms")
                        .arg(context->scenes.size())
                        .arg(context->characters.size())
                        .arg(context->glossary.size()));
    if (!saveContext(*context, contextPath))
      return std::nullopt;
  }

  // The model answers sentence by sentence. Given a whole line, it tends to
  // translate the first sentence and drop the second.
  const Lines parts = SubtitleText::sentences(lines);
  auto partTexts = draftLines(parts, *context);
  if (!partTexts || !polishLines(parts, *context, *partTexts))
    return std::nullopt;

  const bool spaced = m_options.targetLanguage != "Japanese" &&
                      !m_options.targetLanguage.startsWith("Chinese");
  QStringList texts;
  int untranslated = 0;
  for (qsizetype i = 0, part = 0; i < lines.size(); ++i) {
    QStringList joined;
    for (; part < parts.size() && parts[part].index == lines[i].index; ++part) {
      const bool missing = (*partTexts)[part].isEmpty();
      untranslated += missing;
      joined << (missing ? parts[part].text : (*partTexts)[part]);
    }
    texts << joined.join(spaced ? " " : "");
  }
  if (untranslated > 0)
    emit logMessage(QString("WARNING: %1 of %2 sentences could not be "
                            "translated and keep their original text")
                        .arg(untranslated)
                        .arg(parts.size()));
  emit logMessage(QString("Translated %1 lines").arg(lines.size()));
  return SubtitleText::layoutCues(lines, texts);
}

// ---------- context ----------

std::optional<VideoContext>
ContextualTranslator::loadContext(const QString &path) {
  QFile file(path);
  QJsonParseError parse{};
  QJsonDocument doc;
  if (file.open(QIODevice::ReadOnly))
    doc = QJsonDocument::fromJson(file.readAll(), &parse);
  if (!doc.isObject()) {
    // Not rebuilt, because that would overwrite what the user edited.
    fail(QString("%1 could not be read (%2 at character %3). Fix it, or delete "
                 "it to build a new one.")
             .arg(path, parse.errorString())
             .arg(parse.offset));
    return std::nullopt;
  }
  emit logMessage("Using the existing context file");
  return VideoContext::fromJson(doc.object());
}

bool ContextualTranslator::saveContext(const VideoContext &context,
                                       const QString &path) {
  QSaveFile file(path);
  if (file.open(QIODevice::WriteOnly)) {
    file.write(QJsonDocument(context.toJson()).toJson());
    if (file.commit())
      return true;
  }
  return fail(QString("Cannot write %1: %2").arg(path, file.errorString()));
}

QString ContextualTranslator::background(const VideoContext &context) const {
  QString text;
  if (!m_options.hint.isEmpty())
    text += "\nThe user says about this video: " + m_options.hint;
  if (!context.imageNotes.isEmpty())
    text += "\nImages that came with this video say: " + context.imageNotes;
  return text;
}

bool ContextualTranslator::readImages(VideoContext &context) {
  QStringList names;
  QList<QByteArray> pictures;
  for (const QString &path : m_options.images) {
    const QFileInfo file(path);
    const QString name =
        QString("%1 (%2 bytes)").arg(file.fileName()).arg(file.size());
    if (context.images.contains(name))
      continue;
    const QByteArray jpeg = grabFrame(path, 0, kImageSide);
    if (isCancelled())
      return fail("Cancelled");
    if (jpeg.isEmpty()) {
      emit logMessage("WARNING: could not read the image " + file.fileName());
      continue;
    }
    names << name;
    pictures << jpeg;
  }

  QStringList summaries;
  if (!context.imageNotes.isEmpty())
    summaries << context.imageNotes;
  for (qsizetype n = 0; n < pictures.size(); ++n) {
    emit progress(0, QString("Translating - reading images %1/%2")
                         .arg(n + 1)
                         .arg(pictures.size()));
    const auto got = askAgain(
        QString("You prepare notes for a %1 to %2 subtitle translator. You get "
                "an image that the user attached to a video, such as its "
                "cover, a character sheet or a plot summary.")
                .arg(sourceName(), m_options.targetLanguage) +
            background(context),
        QString(
            "Read all text in the image. Report:\n"
            "- on_screen_text: names, titles and special terms, copied exactly "
            "as written\n"
            "- characters: every person named in the image. ja is the name "
            "exactly as written. reading is the pronunciation printed beside "
            "or above the name, copied character by character, or your best "
            "reading when none is printed. en is that reading in %1 letters "
            "and %1 name order, even if another reading is more common. notes holds their role "
            "and relations\n"
            "- glossary: proper nouns, invented terms and technical terms that "
            "need one fixed translation. Skip everyday words and credits\n"
            "- summary: in English, what the image says about the story, the "
            "setting, and the people and how they relate. Use the names above. "
            "Six sentences at most. Take it from the text. Do not describe the "
            "layout or the look of the image, and do not guess\n"
            "Leave a list empty when the image has nothing for it.")
            .arg(m_options.targetLanguage),
        imageSchema(), kNotesTokens, {pictures[n]});
    if (stopped())
      return false;
    if (!got)
      continue;
    const QString summary = got->value("summary").toString().simplified();
    if (!summary.isEmpty())
      summaries << summary;
    for (const QString &t : stringsFrom(got->value("on_screen_text")))
      if (!context.onScreenText.contains(t))
        context.onScreenText << t;

    // What is already there may have been corrected by hand, so it wins.
    const auto add = [](QList<GlossaryEntry> &known, const QJsonValue &found) {
      for (const GlossaryEntry &e : entriesFrom(found)) {
        const bool have =
            std::any_of(known.cbegin(), known.cend(), [&](const auto &k) {
              return k.ja == e.ja || k.variants.contains(e.ja);
            });
        if (!have && !e.ja.isEmpty() && !e.en.isEmpty())
          known << e;
      }
    };
    add(context.characters, got->value("characters"));
    add(context.glossary, got->value("glossary"));
    context.images << names[n];
    context.imageNotes = summaries.join(' ');
  }
  if (!pictures.isEmpty())
    emit logMessage(QString("Read %1 attached images").arg(pictures.size()));
  return true;
}

bool ContextualTranslator::buildContext(VideoContext &context,
                                        const Lines &lines,
                                        const QString &mediaPath) {
  const QString src = sourceName(), tgt = m_options.targetLanguage;
  const qsizetype windows = (lines.size() + kWindowLines - 1) / kWindowLines;
  QList<QJsonObject> notes;
  if (!context.characters.isEmpty() || !context.glossary.isEmpty())
    notes << QJsonObject{
        {"on_screen_text", QJsonArray::fromStringList(context.onScreenText)},
        {"characters", entriesToJson(context.characters)},
        {"glossary", entriesToJson(context.glossary)}};

  for (qsizetype n = 0; n < windows; ++n) {
    emit progress(
        scaled(0, kMergeAt, n, windows),
        QString("Translating - reading scenes %1/%2").arg(n + 1).arg(windows));
    const Lines window = lines.mid(n * kWindowLines, kWindowLines);
    const QList<QByteArray> images = framesFor(window, mediaPath);
    if (isCancelled())
      return fail("Cancelled");
    const auto got = askAgain(
        QString("You prepare notes for a %1 to %2 subtitle translator. You get "
                "frames from one part of a video and its speech recognition "
                "transcript. The transcript can contain wrong characters for "
                "names and terms. Text visible in the frames is more reliable "
                "for spelling.")
                .arg(src, tgt) +
            background(context),
        QString(
            "Frames are in time order. Report:\n"
            "- scene: the situation, in English, three sentences at most. "
            "Say who talks to whom, what they talk about and what they want. "
            "Take it from the dialogue. Use the frames only for who and where, "
            "and never describe the picture itself\n"
            "- on_screen_text: %1 or romanised text you can read in the "
            "frames\n"
            "- characters: every person named in the speech or in on-screen "
            "text, with the %1 spelling in ja and the reading you would use in "
            "%2 in en. Speech recognition often garbles names. When a name in "
            "the transcript sounds like, looks like or has the same job title "
            "as a name on screen, it is the same person: use the on-screen "
            "spelling and put the garbled one in variants\n"
            "- glossary: proper nouns, invented terms and technical terms that "
            "need one fixed translation. Skip everyday words. Places, objects "
            "and terms get garbled too: match them to on-screen text the same "
            "way and put the garbled form in variants\n\n")
                .arg(src, tgt) +
            (context.scenes.isEmpty()
                 ? QString()
                 : "What happened just before:\n" + context.scenes.last().text +
                       "\n\n") +
            "Transcript:\n" + joinTexts(window, "\n"),
        notesSchema(), kNotesTokens, images);
    if (stopped())
      return false;
    if (!got)
      continue;
    notes << *got;
    const QString scene = got->value("scene").toString().simplified();
    if (!scene.isEmpty())
      context.scenes.append({window.first().index, window.last().index, scene});
    for (const QString &t : stringsFrom(got->value("on_screen_text")))
      if (!context.onScreenText.contains(t))
        context.onScreenText << t;
  }

  QJsonObject merged;
  if (!notes.isEmpty()) {
    emit progress(kMergeAt, "Translating - building glossary");
    if (const auto got = mergeNotes(notes, background(context)))
      merged = *got;
    if (stopped())
      return false;
  }
  if (merged.isEmpty())
    emit logMessage("WARNING: no summary of the video; names may be less "
                    "consistent");
  context.synopsis = merged["synopsis"].toString().trimmed();
  context.style = merged["style"].toString().trimmed();

  QString seen = joinTexts(lines, QString()) + context.onScreenText.join(QString());
  for (const GlossaryEntry &e : context.characters + context.glossary)
    seen += e.ja; // read from an attached image
  seen = squash(seen);
  QSet<QString> taken;
  const auto collect = [&](const char *kind,
                           const QList<GlossaryEntry> &fromImages) {
    QList<GlossaryEntry> candidates = entriesFrom(merged[QLatin1String(kind)]);
    for (const QJsonObject &n : std::as_const(notes))
      candidates += entriesFrom(n[QLatin1String(kind)]);
    QList<GlossaryEntry> entries = recoverEntries(candidates, seen, taken);
    for (GlossaryEntry &e : entries)
      for (const GlossaryEntry &image : fromImages)
        if (squash(image.ja) == squash(e.ja))
          e.en = image.en;
    return entries;
  };
  context.characters = collect("characters", context.characters);
  context.glossary = collect("glossary", context.glossary);
  return true;
}

std::optional<QJsonObject>
ContextualTranslator::mergeNotes(const QList<QJsonObject> &notes,
                                 const QString &background) {
  // Long videos are merged in groups first, to stay inside the model's context.
  QList<QList<QJsonObject>> groups{{}};
  qsizetype size = 0;
  for (const QJsonObject &n : notes) {
    const qsizetype length = compact({n}).size();
    if (!groups.last().isEmpty() && size + length > kMergeChars) {
      groups.append(QList<QJsonObject>());
      size = 0;
    }
    groups.last() << n;
    size += length;
  }
  if (groups.size() > 1 && groups.size() < notes.size()) {
    QList<QJsonObject> merged;
    for (const auto &group : std::as_const(groups)) {
      const auto got = mergeNotes(group, background);
      if (stopped())
        return std::nullopt;
      if (got)
        merged << *got;
    }
    return merged.isEmpty() ? std::nullopt : mergeNotes(merged, background);
  }

  QJsonArray all;
  for (const QJsonObject &n : notes)
    all.append(n);
  return askAgain(
      "You merge notes from consecutive parts of one video into a single style "
      "guide for a subtitle translator." +
          background,
      QString(
          "Write a synopsis (five sentences at most), a style note (tone, "
          "formality, genre), one character list and one glossary, all in "
          "English except en, which is %2, and ja and variants, which are %1 "
          "only. Every entry needs its %2 form in en. Merge duplicates and "
          "keep one %2 form for each entry. When spellings conflict, prefer "
          "the one read from on_screen_text and keep the others in variants. "
          "Keep every distinct person and term.\n\n")
              .arg(sourceName(), m_options.targetLanguage) +
          compact(all),
      contextSchema(), kMergeTokens);
}

bool ContextualTranslator::matchGarbledWords(VideoContext &context,
                                             const Lines &lines) {
  // One narrow question that the note-taking pass often misses: which
  // transcript words are garbled glossary entries?
  QList<GlossaryEntry *> entries;
  for (GlossaryEntry &e : context.characters)
    entries << &e;
  for (GlossaryEntry &e : context.glossary)
    entries << &e;
  if (entries.isEmpty())
    return true;

  QStringList choices, described;
  for (const GlossaryEntry *e : std::as_const(entries)) {
    choices << e->ja;
    described << e->ja + " = " + e->en;
  }
  const QByteArray schema = matchesSchema(choices + QStringList{"none"});
  const qsizetype windows = (lines.size() + kWindowLines - 1) / kWindowLines;
  int found = 0;

  for (qsizetype n = 0; n < windows; ++n) {
    emit progress(
        scaled(kMatchAt, kDraftAt, n, windows),
        QString("Translating - checking names %1/%2").arg(n + 1).arg(windows));
    const Lines window = lines.mid(n * kWindowLines, kWindowLines);
    const QString text = joinTexts(window, QString());
    QStringList numbered;
    for (const TranscriptSegment &s : window)
      numbered << QString::number(s.index) + ": " + s.text;

    const auto got = askAgain(
        QString("You proofread %1 speech recognition. It writes unfamiliar "
                "names and terms as similar-sounding nonsense.")
            .arg(sourceName()),
        "Synopsis: " + context.synopsis + "\n\nCorrect names and terms:\n" +
            described.join('\n') +
            "\n\nFind words in the transcript that are not real words or "
            "names, or make no sense where they stand, and that are a misheard "
            "form of one of the correct entries. Compare the sound and the "
            "meaning of the sentence. Copy the garbled word exactly, without "
            "particles. Leave out words that are already right. Use none when "
            "no entry fits. An empty list is a normal answer.\n\nTranscript:\n" +
            numbered.join('\n'),
        schema, kMatchTokens);
    if (stopped())
      return false;
    if (!got)
      continue;

    for (const QJsonValue &m : got->value("matches").toArray()) {
      const QString bad = m["garbled"].toString().trimmed();
      const qsizetype at = choices.indexOf(m["correct"].toString());
      if (at < 0 || bad.size() < 2 || !text.contains(bad) ||
          entries[at]->ja.contains(bad))
        continue;
      const bool known = std::any_of(
          entries.cbegin(), entries.cend(), [&](const GlossaryEntry *e) {
            return e->variants.contains(bad) ||
                   (e != entries[at] && e->ja.contains(bad));
          });
      if (!known) {
        entries[at]->variants << bad;
        ++found;
      }
    }
  }
  emit logMessage(QString("Matched %1 garbled names or terms").arg(found));
  return true;
}

// ---------- frames ----------

QList<QByteArray> ContextualTranslator::framesFor(const Lines &window,
                                                  const QString &mediaPath) {
  if (!m_framesAvailable || m_options.ffmpegPath.isEmpty() ||
      mediaPath.isEmpty())
    return {};
  QList<QByteArray> jpegs;
  QList<QImage> images;
  const qsizetype samples = qMin<qsizetype>(kSampledFrames, window.size());
  for (qsizetype i = 0; i < samples && !isCancelled(); ++i) {
    const TranscriptSegment &s = window[(2 * i + 1) * window.size() / (2 * samples)];
    const QByteArray jpeg = grabFrame(mediaPath, (s.startMs + s.endMs) / 2, kFrameSide);
    const QImage image = QImage::fromData(jpeg, "JPEG");
    if (image.isNull())
      continue;
    jpegs << jpeg;
    images << image;
  }
  if (images.isEmpty() && !isCancelled()) {
    m_framesAvailable = false;
    emit logMessage("No pictures could be read from the video; using the "
                    "transcript only");
  }
  QList<QByteArray> kept;
  for (int i : SubtitleText::distinctImages(images, kKeptFrames))
    kept << jpegs[i];
  return kept;
}

QByteArray ContextualTranslator::grabFrame(const QString &mediaPath,
                                           qint64 ms, int maxSide) {
  QProcess proc;
  proc.setStandardErrorFile(QProcess::nullDevice());
  proc.start(m_options.ffmpegPath,
             {"-nostdin", "-v", "error", "-ss",
              QString::number(ms / 1000.0, 'f', 3), "-i", mediaPath,
              "-frames:v", "1", "-vf",
              QString("scale='min(%1,iw)':'min(%1,ih)':"
                      "force_original_aspect_ratio=decrease")
                  .arg(maxSide),
              "-pix_fmt", "yuvj420p", "-c:v", "mjpeg", "-q:v", "3", "-f",
              "image2pipe", "pipe:1"});
  if (!proc.waitForStarted(5000))
    return {};
  const QDeadlineTimer deadline(kFrameTimeoutMs);
  while (proc.state() != QProcess::NotRunning && !proc.waitForFinished(100)) {
    if (isCancelled() || deadline.hasExpired()) {
      proc.kill();
      proc.waitForFinished(2000);
      return {};
    }
  }
  return proc.readAllStandardOutput();
}

// ---------- translation ----------

QString ContextualTranslator::contextPrompt(const VideoContext &context,
                                            const Lines &batch) const {
  const QString batchText = joinTexts(batch, QString());
  const bool filter = context.glossary.size() > kMaxPromptTerms;
  QStringList people, terms;
  for (const GlossaryEntry &e : context.characters)
    people << describe(e);
  for (const GlossaryEntry &e : context.glossary) {
    const QStringList spellings = QStringList{e.ja} + e.variants;
    if (!filter || std::any_of(spellings.cbegin(), spellings.cend(),
                               [&](const QString &v) {
                                 return !v.isEmpty() && batchText.contains(v);
                               }))
      terms << describe(e);
  }
  const QString prompt = "\nSynopsis: " + context.synopsis +
                   "\nStyle: " + context.style;
  return prompt + background(context) + "\nCharacters (always use these " + m_options.targetLanguage +
         " names, even when the characters could be read another way. Where "
         "only part of a name is spoken, write only that part):\n" +
         people.join('\n') +
         "\nGlossary (always use these " + m_options.targetLanguage +
         " forms):\n" + terms.join('\n') + "\n\nRules:\n";
}

QString ContextualTranslator::languageRules() const {
  return QString(
             "- Keep everything that a line says.\n"
             "- Keep the register of the original. Translate swearing, "
             "insults, slang, sexual and violent lines as bluntly as they are "
             "spoken. Never soften, censor, summarise or comment on them, and "
             "do not make mild lines cruder.\n"
             "- Inside a sentence, write common nouns the way %1 normally "
             "writes them, even when the glossary capitalises them.\n"
             "- Use short, plain wording. Write %1 only. No notes, no line numbers, no "
             "speaker labels, no romanised words except names and honorifics "
             "the style calls for.")
      .arg(m_options.targetLanguage);
}

std::optional<QStringList>
ContextualTranslator::draftLines(const Lines &lines,
                                 const VideoContext &context) {
  QStringList drafts(lines.size());
  const QString src = sourceName(), tgt = m_options.targetLanguage;
  const QString rules =
      QString("- Return the %1 text of every numbered line under the same "
              "number. Never merge lines, skip lines or move words to another "
              "line.\n"
              "- When one sentence runs over several lines, split the %1 over "
              "the same lines.\n")
          .arg(tgt) +
      (src == "Japanese" ? QString("- Japanese drops subjects. ")
                         : QString("- ")) +
      QString("Work out who is meant from the context. If a person's gender is "
              "not known, avoid gendered pronouns.\n"
              "- The transcript comes from speech recognition. If a line makes "
              "no sense, translate the likely intended words.\n") +
      languageRules();

  // Positions of the lines to translate; they are in order but can have gaps.
  const auto run = [&](const QList<int> &batch, double temperature) {
    Lines batchLines;
    QStringList sources, numbered;
    for (int i : batch) {
      batchLines << lines[i];
      sources << lines[i].text;
      numbered << SubtitleText::lineKey(int(sources.size())) + ": " +
                      lines[i].text;
    }
    QString user = sceneText(context, batchLines);
    QStringList before;
    for (int i = qMax(0, batch.first() - kHistoryLines); i < batch.first(); ++i)
      if (!drafts[i].isEmpty())
        before << lines[i].text + " => " + drafts[i];
    if (!before.isEmpty())
      user += "Already translated, for continuity:\n" + before.join('\n') +
              "\n\n";
    user += "Translate these lines:\n" + numbered.join('\n');
    const Lines after = lines.mid(batch.last() + 1, kLookaheadLines);
    if (!after.isEmpty())
      user += "\n\nWhat comes next, for context only, do not translate:\n" +
              joinTexts(after, "\n");

    const auto reply =
        ask(QString("You translate %1 dialogue into natural %2 subtitles.")
                    .arg(src, tgt) +
                contextPrompt(context, batchLines) + rules,
            user, SubtitleText::lineSchema(int(batch.size())),
            linesTokens(batch.size()), temperature);
    if (!reply)
      return;
    const QStringList got = SubtitleText::linesFromReply(*reply, sources, tgt);
    for (qsizetype k = 0; k < batch.size(); ++k)
      drafts[batch[k]] = got[k];
  };

  struct Attempt {
    int size;
    double temperature;
  };
  for (int first = 0; first < lines.size(); first += kBatchLines) {
    const int end = qMin<int>(first + kBatchLines, int(lines.size()));
    emit progress(
        scaled(kDraftAt, kPolishAt, first, lines.size()),
        QString("Translating - lines %1/%2").arg(end).arg(lines.size()));
    for (const Attempt &attempt :
         {Attempt{kBatchLines, 0.2}, Attempt{5, 0.4}, Attempt{1, 0.6}}) {
      QList<int> todo;
      for (int i = first; i < end; ++i)
        if (drafts[i].isEmpty())
          todo << i;
      for (qsizetype j = 0; j < todo.size(); j += attempt.size) {
        run(todo.mid(j, attempt.size), attempt.temperature);
        if (stopped())
          return std::nullopt;
      }
    }
  }
  return drafts;
}

bool ContextualTranslator::polishLines(const Lines &lines,
                                       const VideoContext &context,
                                       QStringList &texts) {
  const QString src = sourceName(), tgt = m_options.targetLanguage;
  const QString rules =
      QString(
          "- Return the final %2 text of every numbered line under the same "
          "number.\n"
          "- Make the conversation read like something people would really say "
          "in %2. Each line must follow from the one before it.\n"
          "- Work out who speaks and who is meant. Correct wrong pronouns and "
          "keep names and terms the same throughout.\n"
          "- The %1 text comes from speech recognition and contains mistakes. "
          "Where a line makes no sense, treat it as a recognition mistake and "
          "write what was probably meant in this situation.\n"
          "- Every line is timed to the speech. Keep the meaning of a line in "
          "that line. Never move it to a neighbouring line, merge lines or "
          "repeat the same words in two lines.\n"
          "- Rewrite every draft that is ungrammatical, stiff or word for "
          "word. A job title used to address someone becomes what a native "
          "speaker would say there, such as a name.\n"
          "- Leave a draft that already reads well exactly as it is.\n")
          .arg(src, tgt) +
      languageRules();

  int kept = 0;
  for (int first = 0; first < lines.size(); first += kPolishLines) {
    const Lines batch = lines.mid(first, kPolishLines);
    emit progress(scaled(kPolishAt, 100, first, lines.size()),
                  QString("Translating - polishing %1/%2")
                      .arg(first + batch.size())
                      .arg(lines.size()));
    QString user = sceneText(context, batch);
    QStringList before;
    for (int i = qMax(0, first - kHistoryLines); i < first; ++i)
      if (!texts[i].isEmpty())
        before << texts[i];
    if (!before.isEmpty())
      user += "The final lines just before these:\n" + before.join('\n') +
              "\n\n";
    QStringList sources, numbered;
    for (int i = 0; i < batch.size(); ++i) {
      const QString &draft = texts[first + i];
      sources << batch[i].text;
      numbered << SubtitleText::lineKey(i + 1) + ": " + batch[i].text + " => " +
                      (draft.isEmpty() ? QString("(not translated yet)")
                                       : draft);
    }
    user += "Edit these lines (" + src + " => draft):\n" + numbered.join('\n');

    const auto reply = askAgain(
        QString("You are the final editor of %2 subtitles that were translated "
                "from %1.")
                .arg(src, tgt) +
            contextPrompt(context, batch) + rules,
        user, SubtitleText::lineSchema(int(batch.size())),
        linesTokens(batch.size()));
    if (stopped())
      return false;
    const QStringList got =
        SubtitleText::linesFromReply(reply.value_or(QJsonObject()), sources, tgt);
    for (int i = 0; i < got.size(); ++i) {
      if (got[i].isEmpty())
        ++kept;
      else
        texts[first + i] = got[i];
    }
  }
  if (kept > 0)
    emit logMessage(
        QString("Kept the first draft for %1 lines").arg(kept));
  return true;
}

// ---------- model calls ----------

std::optional<QJsonObject>
ContextualTranslator::ask(const QString &system, const QString &user,
                          const QByteArray &schema, int maxTokens,
                          double temperature,
                          const QList<QByteArray> &images) {
  const auto reply = m_client.chat(
      {m_options.model, system, user, schema, images, temperature, maxTokens});
  if (reply) {
    m_badReplies = 0;
    return reply;
  }
  const QString &message = m_client.error().message;
  if (m_client.error().kind != OllamaClient::ErrorKind::BadReply) {
    fail(message);
  } else {
    emit logMessage(message);
    if (++m_badReplies >= kMaxBadReplies)
      fail("The AI model keeps failing. " + message);
  }
  return std::nullopt;
}

std::optional<QJsonObject>
ContextualTranslator::askAgain(const QString &system, const QString &user,
                               const QByteArray &schema, int maxTokens,
                               const QList<QByteArray> &images) {
  // Hotter each time: a reply that loops until the token limit rarely loops
  // twice.
  for (double temperature : {0.2, 0.5, 0.8}) {
    const auto reply = ask(system, user, schema, maxTokens, temperature, images);
    if (reply || stopped())
      return reply;
  }
  return std::nullopt;
}
