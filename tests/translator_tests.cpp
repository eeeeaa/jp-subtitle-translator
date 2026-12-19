#include "core/ContextualTranslator.h"
#include "core/FfmpegLocator.h"
#include "core/OllamaClient.h"
#include "core/PhantomLines.h"
#include "core/SubtitleWriter.h"
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <functional>

namespace {

struct Response {
  int status = 200;
  QByteArray body;
  bool hang = false;
  bool drop = false;
};

// A tiny HTTP server in the test's own thread; the client's nested event loop
// keeps it running.
class StubServer : public QTcpServer {
public:
  using Handler =
      std::function<Response(const QString &path, const QByteArray &body)>;

  explicit StubServer(Handler handler) : m_handler(std::move(handler)) {
    listen(QHostAddress::LocalHost, 0);
    connect(this, &QTcpServer::newConnection, this, [this] {
      while (QTcpSocket *socket = nextPendingConnection()) {
        connect(socket, &QTcpSocket::disconnected, socket,
                &QObject::deleteLater);
        connect(socket, &QTcpSocket::readyRead, this,
                [this, socket] { read(socket); });
      }
    });
  }

  QString url() const {
    return QString("http://127.0.0.1:%1").arg(serverPort());
  }

private:
  void read(QTcpSocket *socket) {
    QByteArray &data = m_buffers[socket];
    data += socket->readAll();
    const qsizetype split = data.indexOf("\r\n\r\n");
    if (split < 0)
      return;
    qsizetype length = 0;
    for (const QByteArray &line : data.left(split).split('\n'))
      if (line.toLower().startsWith("content-length:"))
        length = line.mid(15).trimmed().toLongLong();
    if (data.size() < split + 4 + length)
      return;
    const QString path = QString::fromLatin1(data.split(' ').value(1));
    const QByteArray body = data.mid(split + 4);
    m_buffers.remove(socket);

    const Response r = m_handler(path, body);
    if (r.hang)
      return;
    if (r.drop) {
      socket->abort();
      return;
    }
    socket->write("HTTP/1.1 " + QByteArray::number(r.status) +
                  " X\r\nContent-Type: application/json\r\nContent-Length: " +
                  QByteArray::number(r.body.size()) +
                  "\r\nConnection: close\r\n\r\n" + r.body);
    socket->disconnectFromHost();
  }

  Handler m_handler;
  QHash<QTcpSocket *, QByteArray> m_buffers;
};

Response chatReply(const QByteArray &content) {
  return {200, QJsonDocument(
                   QJsonObject{
                       {"message", QJsonObject{{"content",
                                                QString::fromUtf8(content)}}},
                       {"done_reason", "stop"}})
                   .toJson()};
}

Response chatReply(const QJsonObject &content) {
  return chatReply(QJsonDocument(content).toJson());
}

QString userMessage(const QByteArray &body) {
  return QJsonDocument::fromJson(body)["messages"][1]["content"].toString();
}

QStringList askedFor(const QByteArray &body) {
  return QJsonDocument::fromJson(body)["format"]["properties"]
      .toObject()
      .keys();
}

// Plays the model: answers every kind of request, and turns "セリフ12" into
// "draft 12", then "draft 12" into "final 12".
class FakeModel {
public:
  // Called first for translation and polish requests; returning a value
  // replaces the normal answer.
  std::function<std::optional<Response>(const QByteArray &body)> override;
  int chats = 0;
  int imageRequests = 0;
  bool unloaded = false;

  Response operator()(const QString &path, const QByteArray &body) {
    if (path == "/api/version")
      return {200, "{\"version\":\"stub\"}"};
    if (path == "/api/generate") {
      unloaded = QJsonDocument::fromJson(body)["keep_alive"].toInt(-1) == 0;
      return {200, "{}"};
    }
    ++chats;
    const QStringList keys = askedFor(body);
    if (keys.contains("scene"))
      return chatReply(QJsonObject{
          {"scene", "Two people talk."},
          {"on_screen_text", QJsonArray{}},
          {"characters", QJsonArray{}},
          {"glossary", QJsonArray{}}});
    if (keys.contains("summary")) {
      ++imageRequests;
      return chatReply(QJsonObject{
          {"summary", "Aoi runs a shop."},
          {"on_screen_text", QJsonArray{}},
          {"characters",
           QJsonArray{QJsonObject{{"ja", "葵"}, {"en", "Aoi"},
                                  {"gender", "female"},
                                  {"variants", QJsonArray{}},
                                  {"notes", "shop owner"}}}},
          {"glossary", QJsonArray{}}});
    }
    if (keys.contains("matches"))
      return chatReply(QJsonObject{{"matches", QJsonArray{}}});
    if (keys.contains("synopsis"))
      return chatReply(QJsonObject{{"synopsis", "A talk."},
                                   {"style", "casual"},
                                   {"characters", QJsonArray{}},
                                   {"glossary", QJsonArray{}}});
    if (override)
      if (const auto r = override(body))
        return *r;
    return chatReply(answerLines(body));
  }

  static bool isPolish(const QByteArray &body) {
    return userMessage(body).contains("Edit these lines");
  }

  static QJsonObject answerLines(const QByteArray &body) {
    static const QRegularExpression line(
        "^(\\d{3}): \\D*(\\d+)", QRegularExpression::MultilineOption);
    QJsonObject out;
    auto it = line.globalMatch(userMessage(body));
    while (it.hasNext()) {
      const auto m = it.next();
      out[m.captured(1)] = (isPolish(body) ? "final " : "draft ") + m.captured(2);
    }
    return out;
  }
};

QList<TranscriptSegment> transcript(int count) {
  QList<TranscriptSegment> out;
  for (int i = 1; i <= count; ++i)
    out.append({i, i * 2000, i * 2000 + 900, QString("セリフ%1").arg(i)});
  return out;
}

struct Run {
  std::optional<QList<TranscriptSegment>> cues;
  QString error;
  QStringList log;
};

Run translate(FakeModel &model, const QList<TranscriptSegment> &lines,
              const std::atomic<bool> *cancel = nullptr) {
  QTemporaryDir dir;
  StubServer server(std::ref(model));
  OllamaClient client(server.url());
  client.setCancelFlag(cancel);
  ContextualTranslator translator(client,
                                  {"stub", {}, "Japanese", "English", {}});
  translator.setCancelFlag(cancel);
  Run run;
  QObject::connect(&translator, &ContextualTranslator::logMessage,
                   [&](const QString &msg) { run.log << msg; });
  run.cues =
      translator.translate(lines, {}, dir.filePath("context.json"), false);
  run.error = translator.errorString();
  return run;
}

QImage plain(const QColor &color) {
  QImage image(320, 180, QImage::Format_RGB32);
  image.fill(color);
  return image;
}

} // namespace

class TranslatorTests : public QObject {
  Q_OBJECT

private slots:
  // Qt only warns when a prompt's placeholders and arguments do not match.
  void init() { QTest::failOnWarning(QRegularExpression(".*")); }

  // ---------- text ----------

  void cleanCollapsesLoopsAndBlanks() {
    const auto line = [](int i, const char *text) {
      return TranscriptSegment{i, i * 1000, i * 1000 + 500,
                               QString::fromUtf8(text)};
    };
    const auto out = SubtitleText::clean(
        {line(1, "はい"), line(2, "はい"), line(3, "  "), line(4, "ご視聴"),
         line(5, "ご視聴"), line(6, "ご視聴"), line(7, "ご視聴"),
         line(8, "またね")});
    QList<int> kept;
    for (const auto &s : out)
      kept << s.index;
    // Twice in a row is speech; four times is a Whisper loop.
    QCOMPARE(kept, (QList<int>{1, 2, 4, 8}));
  }

  void sentencesAreSplitAndKeepTheirLine() {
    const auto texts = [](const QString &text) {
      QStringList out;
      for (const TranscriptSegment &s :
           SubtitleText::sentences({{7, 1000, 2000, text}})) {
        if (s.index != 7)
          return QStringList{"wrong index"};
        out << s.text;
      }
      return out;
    };
    QCOMPARE(texts("え、先生が？何の屋台？"),
             (QStringList{"え、先生が？", "何の屋台？"}));
    QCOMPARE(texts("「鍵!?」どこの倉庫だよ」"),
             (QStringList{"「鍵!?」", "どこの倉庫だよ」"}));
    QCOMPARE(texts("はい。"), QStringList{"はい。"});
    QCOMPARE(texts("句点なし"), QStringList{"句点なし"});
    QCOMPARE(texts("あ！い！う！え！お！"),
             (QStringList{"あ！", "い！", "う！", "え！お！"}));
  }

  void lineSchemaRequiresEveryLineInOrder() {
    const QByteArray schema = SubtitleText::lineSchema(120);
    const QJsonObject json = QJsonDocument::fromJson(schema).object();
    QCOMPARE(json["required"].toArray().size(), 120);
    QCOMPARE(json["additionalProperties"], QJsonValue(false));
    QCOMPARE(json["properties"]["007"]["minLength"].toInt(), 1);
    qsizetype last = -1;
    for (int i = 1; i <= 120; ++i) {
      const qsizetype at =
          schema.indexOf("\"" + SubtitleText::lineKey(i).toLatin1() + "\":");
      QVERIFY2(at > last, qPrintable(QString::number(i)));
      last = at;
    }
  }

  void usableText_data() {
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("source");
    QTest::addColumn<QString>("target");
    QTest::addColumn<bool>("usable");
    QTest::newRow("english") << "Wait for me." << "待って" << "English" << true;
    QTest::newRow("kana left") << "Wait, まって" << "待って" << "English" << false;
    QTest::newRow("kanji left") << "To 東京" << "東京へ" << "English" << false;
    QTest::newRow("blank") << " " << "待って" << "English" << false;
    QTest::newRow("only dots") << "..." << "待って" << "English" << false;
    QTest::newRow("silence") << "..." << "……" << "English" << true;
    QTest::newRow("accents") << "Où ça ?" << "どこ" << "French" << true;
    QTest::newRow("chinese") << "等等我" << "待って" << "Chinese (Simplified)"
                             << true;
  }
  void usableText() {
    QFETCH(QString, text);
    QFETCH(QString, source);
    QFETCH(QString, target);
    QTEST(SubtitleText::isUsable(text, source, target), "usable");
  }

  void wrapBalancesTwoLines() {
    QCOMPARE(SubtitleText::wrap("  Short  line "), QString("Short line"));
    const QString text =
        "I told you a hundred times not to leave the door open at night.";
    const QStringList parts = SubtitleText::wrap(text).split('\n');
    QCOMPARE(parts.size(), 2);
    QCOMPARE(parts.join(' '), text);
    QVERIFY(qAbs(parts[0].size() - parts[1].size()) <= 10);
  }

  void cuesAreExtendedButNeverOverlap() {
    const QString longText(34, 'x'); // 2 seconds of reading
    const QList<TranscriptSegment> lines{
        {1, 0, 300, "a"},        // room to grow
        {2, 5000, 5100, "b"},    // next line is close
        {3, 5600, 9000, "c"},    // runs into the next line
        {4, 8000, 8100, "d"},    // same start as the next
        {5, 8000, 8050, "e"}};
    const auto cues = SubtitleText::layoutCues(
        lines, {longText, longText, longText, longText, longText});
    QCOMPARE(cues.size(), lines.size());
    QCOMPARE(cues[0].endMs, 2000);
    QVERIFY(cues[1].endMs > 5100);
    for (qsizetype i = 0; i < cues.size(); ++i) {
      QVERIFY(cues[i].endMs > cues[i].startMs);
      if (i > 0)
        QVERIFY(cues[i].startMs >= cues[i - 1].endMs);
    }
    QCOMPARE(cues.last().endMs - cues.last().startMs, 2000);
  }

  void longLinesBecomeSeveralCues() {
    QString text;
    for (int i = 0; i < 12; ++i)
      text += QString("This is sentence number %1 of a long speech. ").arg(i);
    text = text.trimmed();
    const auto cues = SubtitleText::layoutCues(
        {{1, 0, 30000, "a"}, {2, 30000, 31000, "b"}}, {text, "Right."});
    QVERIFY(cues.size() > 4);
    QStringList shown;
    for (qsizetype i = 0; i + 1 < cues.size(); ++i) {
      QCOMPARE(cues[i].index, int(i) + 1);
      QCOMPARE(cues[i + 1].startMs, cues[i].endMs);
      for (const QString &line : cues[i].text.split('\n'))
        QVERIFY2(line.size() <= 50, qPrintable(line));
      shown << cues[i].text.simplified();
    }
    QCOMPARE(shown.join(' '), text);
    QCOMPARE(cues.last().startMs, 30000);

    // No time to turn pages.
    QCOMPARE(SubtitleText::layoutCues({{1, 0, 900, "a"}, {2, 900, 1800, "b"}},
                                      {text, "Right."})
                 .size(),
             2);
    const QString japanese = QString("今日は大事な話があります。").repeated(8);
    QCOMPARE(SubtitleText::screens(japanese).join(QString()), japanese);
    QVERIFY(SubtitleText::screens(japanese).size() > 1);
    const QString unbroken(300, 'x');
    QCOMPARE(SubtitleText::screens(unbroken).join(QString()), unbroken);
  }

  void phantomLines_data() {
    QTest::addColumn<QString>("text");
    QTest::addColumn<bool>("phantom");
    for (const char *text :
         {"ご視聴ありがとうございました", "ご視聴ありがとうございました。",
          "ご視聴いただきありがとうございます。",
          "最後までご視聴いただき、ありがとうございました。",
          "最後までご覧いただきありがとうございます",
          "ご視聴ありがとうございました。チャンネル登録お願いします!",
          "チャンネル登録と高評価をよろしくお願いします。",
          "また次の動画でお会いしましょう。", "Thank you for watching.",
          "Thanks for watching!", "Thank you so much for watching this video.",
          "Thanks for watching! Don't forget to subscribe!",
          "Subtitles by the Amara.org community"})
      QTest::newRow(text) << QString(text) << true;
    for (const char *text :
         {"", "……", "ありがとうございました。", "お疲れ様でした。",
          "おやすみなさい。", "見てくれてありがとう。", "ご覧のとおり外は雨です。",
          "ご視聴ありがとうございました、って言うのが仕事なの。",
          "次の動画で着る服を選んで。", "お願いします。",
          "Thank you for carrying the boxes.", "Thank you.",
          "Thanks for watching my dog yesterday.", "He was watching me."})
      QTest::newRow(text) << QString(text) << false;
  }

  void phantomLines() {
    QFETCH(QString, text);
    QTEST(PhantomLines::isPhantom(text), "phantom");
  }

  void distinctImagesSkipsRepeats() {
    const QImage black = plain(Qt::black);
    QImage caption = black;
    QPainter painter(&caption);
    painter.fillRect(20, 130, 280, 40, Qt::white);
    painter.end();
    QCOMPARE(SubtitleText::distinctImages(
                 {black, black, caption, black, plain(Qt::gray)}, 4),
             (QList<int>{0, 2, 4}));
    QCOMPARE(SubtitleText::distinctImages({}, 4), QList<int>());
  }

  void srtRoundTripKeepsBlankCuesOut() {
    QTemporaryDir dir;
    const QString path = dir.filePath("a.srt");
    SubtitleWriter writer;
    QVERIFY(writer.writeSrt({{1, 0, 900, "一"}, {2, 1000, 1900, ""},
                             {3, 2000, 2900, "三"}},
                            path));
    const auto back = SubtitleWriter::parseSrt(path);
    QCOMPARE(back.size(), 2);
    QCOMPARE(back[1].index, 3);
    QCOMPARE(back[1].startMs, 2000);
    QCOMPARE(back[1].text, QString("三"));
  }

  void styleIsWrittenAndReadBackAsPlainText() {
    QTemporaryDir dir;
    const QString srt = dir.filePath("a.srt"), ass = dir.filePath("a.ass");
    const QList<TranscriptSegment> cues{
        {1, 0, 900, "One\n<i>two</i>"}, {2, 3723450, 3724000, "{Three}"}};
    const SubtitleStyle style{"Segoe UI", 9, "FF8000", 3, 8};
    SubtitleWriter writer;
    QVERIFY(writer.writeSrt(cues, srt, style));
    QVERIFY(writer.writeAss(cues, ass, style));
    const auto read = [](const QString &path) {
      QFile file(path);
      return file.open(QIODevice::ReadOnly | QIODevice::Text)
                 ? QString::fromUtf8(file.readAll())
                 : QString();
    };
    QVERIFY(read(srt).contains("{\\an8}<font face=\"Segoe UI\" size=\"9\" "
                               "color=\"#FF8000\">One\n<i>two</i></font>\n"));
    QCOMPARE(SubtitleWriter::parseSrt(srt)[0].text, cues[0].text);
    QCOMPARE(SubtitleWriter::parseSrt(srt)[1].text, cues[1].text);
    QVERIFY(read(ass).contains("Style: Default,Segoe UI,9,&H000080FF,"));
    QVERIFY(read(ass).contains(",0:00:00.90,Default,,0,0,0,,One\\N{\\i1}two{\\i0}\n"));
    QVERIFY(read(ass).contains("0,1:02:03.45,1:02:04.00,Default,,0,0,0,,(Three)\n"));
  }

  void contextRoundTrip() {
    VideoContext c;
    c.synopsis = "Two friends argue.";
    c.style = "casual";
    c.characters = {{"健太", "Kenta", "male", {"ケンタ"}, "a student"}};
    c.glossary = {{"星ヶ丘", "Hoshigaoka", {}, {}, ""}};
    c.scenes = {{1, 24, "They meet."}, {25, 40, "They leave."}};
    c.onScreenText = {"星ヶ丘駅"};
    const QByteArray saved = QJsonDocument(c.toJson()).toJson();
    const VideoContext back =
        VideoContext::fromJson(QJsonDocument::fromJson(saved).object());
    QCOMPARE(back.synopsis, c.synopsis);
    QCOMPARE(back.characters[0].en, QString("Kenta"));
    QCOMPARE(back.characters[0].gender, QString("male"));
    QCOMPARE(back.characters[0].variants, QStringList{"ケンタ"});
    QCOMPARE(back.glossary[0].ja, QString("星ヶ丘"));
    QCOMPARE(back.scenes[1].first, 25);
    QCOMPARE(back.scenes[1].text, QString("They leave."));
    QCOMPARE(back.onScreenText, c.onScreenText);
  }

  // ---------- OllamaClient ----------

  void jsonObjectIsCutFromNoise() {
    const auto parse = [](const char *text) {
      return OllamaClient::firstJsonObject(text);
    };
    const auto got = parse(" {\"a\":\"}\\\"{\",\"b\":{\"c\":1}}<end_of_turn>}");
    QVERIFY(got);
    QCOMPARE((*got)["a"].toString(), QString("}\"{"));
    QCOMPARE((*got)["b"]["c"].toInt(), 1);
    QVERIFY(!parse("{\"a\":\"cut o"));
    QVERIFY(!parse("no json"));
  }

  void listsModels() {
    StubServer server([](const QString &path, const QByteArray &) {
      return path == "/api/tags"
                 ? Response{200, "{\"models\":[{\"name\":\"one:latest\"},"
                                 "{\"name\":\"two:7b\"}]}"}
                 : Response{404, "{}"};
    });
    OllamaClient client(server.url() + "/");
    const auto models = client.installedModels();
    QVERIFY(models);
    QCOMPARE(*models, (QStringList{"one:latest", "two:7b"}));
    QVERIFY(OllamaClient::containsModel(*models, "one"));
    QVERIFY(!OllamaClient::containsModel(*models, "two"));
  }

  void errorKinds() {
    Response next;
    StubServer server([&](const QString &path, const QByteArray &) {
      return path == "/api/version" ? Response{200, "{}"} : next;
    });
    OllamaClient client(server.url());
    const OllamaClient::ChatRequest request{
        "m", "s", "u", SubtitleText::lineSchema(1), {}, 0.2};

    next = {400, "{\"error\":\"bad schema\"}"};
    QVERIFY(!client.chat(request));
    QCOMPARE(client.error().kind, OllamaClient::ErrorKind::Refused);
    QVERIFY(client.error().message.contains("bad schema"));

    next = {500, "{\"error\":\"repeat limit\"}"};
    QVERIFY(!client.chat(request));
    QCOMPARE(client.error().kind, OllamaClient::ErrorKind::BadReply);

    next = chatReply(QByteArray("{\"001\":\"cut o"));
    QVERIFY(!client.chat(request));
    QCOMPARE(client.error().kind, OllamaClient::ErrorKind::BadReply);

    // Not a loopback address, so this cannot start anything in WSL.
    OllamaClient nowhere("http://0.0.0.0:1");
    QVERIFY(!nowhere.ensureReachable());
    QCOMPARE(nowhere.error().kind, OllamaClient::ErrorKind::Unreachable);
  }

  void droppedConnectionIsRetriedOnce() {
    int chats = 0;
    StubServer server([&](const QString &path, const QByteArray &) {
      if (path == "/api/version")
        return Response{200, "{}"};
      return ++chats == 1 ? Response{0, {}, false, true}
                          : chatReply(QJsonObject{{"001", "Hi"}});
    });
    OllamaClient client(server.url());
    const auto got =
        client.chat({"m", "s", "u", SubtitleText::lineSchema(1), {}, 0.2});
    QVERIFY(got);
    QCOMPARE((*got)["001"].toString(), QString("Hi"));
    QCOMPARE(chats, 2);
  }

  // ---------- ContextualTranslator ----------

  void everyLineIsPolished() {
    FakeModel model;
    const Run run = translate(model, transcript(125));
    QVERIFY2(run.cues, qPrintable(run.error));
    QCOMPARE(run.cues->size(), 125);
    for (int i = 0; i < 125; ++i)
      QCOMPARE((*run.cues)[i].text, QString("final %1").arg(i + 1));
  }

  void promptsAskForTheTargetLanguage() {
    FakeModel model;
    QStringList systems;
    model.override = [&](const QByteArray &body) -> std::optional<Response> {
      systems << QJsonDocument::fromJson(body)["messages"][0]["content"]
                     .toString();
      return std::nullopt;
    };
    QVERIFY(translate(model, transcript(3)).cues);
    QCOMPARE(systems.size(), 2);
    for (const QString &system : std::as_const(systems)) {
      QVERIFY(system.contains("English text of every numbered line"));
      QVERIFY(!system.contains("Japanese text of every numbered line"));
    }
  }

  void omittedAndJapaneseLinesAreAskedAgain() {
    FakeModel model;
    int requests = 0;
    model.override = [&](const QByteArray &body) -> std::optional<Response> {
      if (FakeModel::isPolish(body))
        return std::nullopt;
      QJsonObject answer = FakeModel::answerLines(body);
      if (++requests == 1) {
        answer.remove("003");
        answer["007"] = "セリフ7";
      }
      return chatReply(answer);
    };
    const Run run = translate(model, transcript(10));
    QVERIFY2(run.cues, qPrintable(run.error));
    QCOMPARE(run.cues->size(), 10);
    QCOMPARE((*run.cues)[2].text, QString("final 3"));
    QCOMPARE((*run.cues)[6].text, QString("final 7"));
    QCOMPARE(requests, 2);
  }

  void unusablePolishKeepsTheDraft() {
    FakeModel model;
    model.override = [](const QByteArray &body) -> std::optional<Response> {
      if (!FakeModel::isPolish(body))
        return std::nullopt;
      QJsonObject answer = FakeModel::answerLines(body);
      answer["002"] = "セリフ";
      answer.remove("004");
      return chatReply(answer);
    };
    const Run run = translate(model, transcript(5));
    QVERIFY2(run.cues, qPrintable(run.error));
    QCOMPARE((*run.cues)[0].text, QString("final 1"));
    QCOMPARE((*run.cues)[1].text, QString("draft 2"));
    QCOMPARE((*run.cues)[3].text, QString("draft 4"));
  }

  void hopelessLineKeepsItsSourceText() {
    FakeModel model;
    model.override = [](const QByteArray &body) -> std::optional<Response> {
      QJsonObject answer = FakeModel::answerLines(body);
      for (const QString &key : answer.keys())
        if (answer[key].toString().endsWith(" 4"))
          answer[key] = "セリフ4";
      return chatReply(answer);
    };
    const Run run = translate(model, transcript(6));
    QVERIFY2(run.cues, qPrintable(run.error));
    QCOMPARE(run.cues->size(), 6);
    QCOMPARE((*run.cues)[3].text, QString("セリフ4"));
    QCOMPARE((*run.cues)[4].text, QString("final 5"));
    QVERIFY(run.log.join('\n').contains("1 of 6 sentences"));
    QVERIFY(!run.log.join('\n').contains("セリフ"));
  }

  void malformedReplyIsRetried() {
    FakeModel model;
    int requests = 0;
    model.override = [&](const QByteArray &) -> std::optional<Response> {
      if (++requests == 1)
        return chatReply(QByteArray("{\"001\": \"dra"));
      return std::nullopt;
    };
    const Run run = translate(model, transcript(3));
    QVERIFY2(run.cues, qPrintable(run.error));
    QCOMPARE((*run.cues)[0].text, QString("final 1"));
  }

  void aReplyTheServerStoppedIsRetried() {
    FakeModel model;
    int requests = 0;
    model.override = [&](const QByteArray &) -> std::optional<Response> {
      if (++requests % 2 == 1)
        return Response{500, "{\"error\":\"repeat limit\"}"};
      return std::nullopt;
    };
    const Run run = translate(model, transcript(60));
    QVERIFY2(run.cues, qPrintable(run.error));
    for (int i = 0; i < 60; ++i)
      QCOMPARE((*run.cues)[i].text, QString("final %1").arg(i + 1));
  }

  void aModelThatAlwaysFailsEndsTheJob() {
    FakeModel model;
    model.override = [](const QByteArray &) {
      return Response{500, "{\"error\":\"out of memory\"}"};
    };
    const Run run = translate(model, transcript(60));
    QVERIFY(!run.cues);
    QVERIFY(run.error.contains("out of memory"));
    QVERIFY(model.chats < 20);
  }

  void refusedRequestFails() {
    FakeModel model;
    model.override = [](const QByteArray &) {
      return Response{404, "{\"error\":\"model not found\"}"};
    };
    const Run run = translate(model, transcript(3));
    QVERIFY(!run.cues);
    QVERIFY(run.error.contains("model not found"));
  }

  void cancelEndsAHangingRequest() {
    FakeModel model;
    model.override = [](const QByteArray &) {
      return Response{200, {}, true};
    };
    std::atomic<bool> cancel{false};
    QElapsedTimer sinceCancel;
    QTimer::singleShot(300, [&] {
      cancel = true;
      sinceCancel.start();
    });
    const Run run = translate(model, transcript(3), &cancel);
    QVERIFY(!run.cues);
    QVERIFY(sinceCancel.isValid());
    QVERIFY2(sinceCancel.elapsed() < 1000,
             qPrintable(QString::number(sinceCancel.elapsed())));
  }

  void unloadWorksAfterCancel() {
    FakeModel model;
    StubServer server(std::ref(model));
    std::atomic<bool> cancel{true};
    OllamaClient client(server.url());
    client.setCancelFlag(&cancel);
    QVERIFY(!client.reachable());
    QCOMPARE(client.error().kind, OllamaClient::ErrorKind::Cancelled);
    client.unload("stub");
    QVERIFY(model.unloaded);
  }

  void attachedImagesAreReadOnceAndKeepHandEdits() {
    if (!FfmpegLocator::isAvailable())
      QSKIP("needs ffmpeg");
    QTemporaryDir dir;
    const QString path = dir.filePath("context.json");
    const QString cover = dir.filePath("表紙 1.png"), sheet = dir.filePath("b.png");
    QVERIFY(plain(Qt::red).save(cover) && plain(Qt::blue).save(sheet));
    FakeModel model;
    QString prompt;
    model.override = [&](const QByteArray &body) -> std::optional<Response> {
      prompt = QString::fromUtf8(body);
      return std::nullopt;
    };
    StubServer server(std::ref(model));
    OllamaClient client(server.url());
    const auto run = [&](const QStringList &images, bool reuse) {
      prompt.clear();
      model.imageRequests = 0;
      ContextualTranslator translator(
          client, {"stub", {}, "Japanese", "English",
                   FfmpegLocator::ffmpegPath(), images});
      return translator.translate(transcript(3), {}, path, reuse).has_value();
    };
    QVERIFY(run({cover, dir.filePath("missing.png")}, false));
    QCOMPARE(model.imageRequests, 1);
    QVERIFY(prompt.contains("Aoi runs a shop."));
    QVERIFY(prompt.contains("shop owner")); // although no line names her

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray edited = file.readAll().replace("\"Aoi\"", "\"Aoyi\"");
    file.close();
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(edited);
    file.close();
    QVERIFY(run({cover}, true));
    QCOMPARE(model.imageRequests, 0);
    QVERIFY(run({cover, sheet}, true));
    QCOMPARE(model.imageRequests, 1);
    QVERIFY(prompt.contains("= Aoyi"));
    QVERIFY(!prompt.contains("= Aoi "));
  }

  void savedContextIsReusedAndABrokenOneIsNotOverwritten() {
    QTemporaryDir dir;
    const QString path = dir.filePath("context.json");
    FakeModel model;
    QString prompt;
    model.override = [&](const QByteArray &body) -> std::optional<Response> {
      prompt = QString::fromUtf8(body);
      return std::nullopt;
    };
    StubServer server(std::ref(model));
    OllamaClient client(server.url());
    ContextualTranslator translator(client,
                                    {"stub", {}, "Japanese", "English", {}});

    VideoContext edited;
    edited.characters = {{"健太", "Corrected Name", "male", {}, ""}};
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QJsonDocument(edited.toJson()).toJson());
    file.close();
    QVERIFY(translator.translate(transcript(3), {}, path, true));
    QVERIFY(prompt.contains("Corrected Name"));
    QCOMPARE(model.chats, 2); // one draft, one polish, no scene reading

    const QByteArray broken = "{\"synopsis\": \"half an edit";
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(broken);
    file.close();
    QVERIFY(!translator.translate(transcript(3), {}, path, true));
    QVERIFY(translator.errorString().contains(path));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), broken);
  }
};

QTEST_GUILESS_MAIN(TranslatorTests)
#include "translator_tests.moc"
