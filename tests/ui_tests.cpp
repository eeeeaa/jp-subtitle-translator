#include "core/FfmpegLocator.h"
#include "core/SubtitleRestyler.h"
#include "ui/MainWindow.h"
#include "ui/Theme.h"
#include "ui/panels/InputPanel.h"
#include "ui/panels/RestylePanel.h"
#include "ui/panels/SettingsPanel.h"
#include "ui/widgets/SubtitlePreview.h"
#include <QAbstractButton>
#include <QApplication>
#include <QFontComboBox>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest>

namespace {

const char *kSrt = "1\n00:00:00,000 --> 00:00:01,500\nGood morning.\n\n"
                   "2\n00:00:01,500 --> 00:00:01,800\nThanks for watching!\n\n"
                   "3\n00:00:01,800 --> 00:00:03,000\nLet's go.\nNow.\n\n";
const QString kName = QString::fromUtf8("朝の散歩 Don't stop");

void write(const QString &path, const QByteArray &data) {
  QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write(data);
}

QByteArray read(const QString &path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QAbstractButton *button(QWidget *in, const QString &text) {
  for (auto *b : in->findChildren<QAbstractButton *>())
    if (b->text() == text)
      return b;
  return nullptr;
}

template <typename T> T *rowControl(QWidget *in, const QString &label) {
  for (auto *l : in->findChildren<QLabel *>())
    if (l->text() == label)
      for (auto *c : l->parentWidget()->findChildren<T *>())
        if (qAbs(c->geometry().center().y() - l->geometry().center().y()) < 12)
          return c;
  return nullptr;
}

// A finished page that never appears on the desktop.
void lay(QWidget *w) {
  w->setAttribute(Qt::WA_DontShowOnScreen);
  w->resize(1180, 780);
  w->show();
  QCoreApplication::processEvents();
}

struct Page {
  SubtitleStyle settings;
  RestylePanel panel{[this] { return settings; }};
  QSignalSpy finished{&panel, &RestylePanel::exportFinished};

  Page() { lay(&panel); }
  void setFormat(int index) {
    for (auto *combo : panel.findChildren<QComboBox *>())
      if (combo->findText("ASS (.ass)") >= 0)
        combo->setCurrentIndex(index);
  }
  void toggle(const QString &label, bool on) {
    rowControl<ToggleSwitch>(&panel, label)->setChecked(on);
  }
  void setSize(int size) {
    rowControl<QSpinBox>(&panel, "Size")->setValue(size);
  }
  bool run(int timeout = 60000) {
    button(&panel, "Export")->click();
    return finished.count() > 0 || finished.wait(timeout);
  }
  QString summary() const { return finished.last().first().toString(); }
  bool shows(const QString &text) const {
    for (auto *l : panel.findChildren<QLabel *>())
      if (l->isVisible() && l->text().contains(text))
        return true;
    return false;
  }
  QString cell(int row, int column) const {
    return panel.findChild<QTableWidget *>()->item(row, column)->text();
  }
};
enum { SrtFormat, AssFormat, VideoFormat };
enum { VideoColumn = 4, StatusColumn = 5 };

bool ffmpeg(const QStringList &args) {
  QProcess p;
  p.start(FfmpegLocator::ffmpegPath(), QStringList{"-y", "-v", "error"} + args);
  return p.waitForFinished(60000) && p.exitCode() == 0;
}

bool makeVideo(const QString &path, int seconds, const QString &size) {
  return ffmpeg({"-f", "lavfi", "-i",
                 QString("color=black:s=%1:r=25:d=%2").arg(size).arg(seconds),
                 "-pix_fmt", "yuv420p", path});
}

QImage frameOf(const QString &video, const QString &temp) {
  const QString png = temp + "/frame.png";
  return ffmpeg({"-ss", "0.5", "-i", video, "-frames:v", "1", png})
             ? QImage(png)
             : QImage();
}

// The box around the white text.
QRect textBox(const QImage &image) {
  QRect box;
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      if (qGray(image.pixel(x, y)) > 200)
        box |= QRect(x, y, 1, 1);
  return box;
}

void saveShot(QWidget *w, const QString &name) {
  const QString dir = qEnvironmentVariable("UI_SHOTS");
  if (dir.isEmpty())
    return;
  QTest::qWait(250); // let the toggle animations finish
  QVERIFY(QDir().mkpath(dir));
  QVERIFY(w->grab().save(dir + "/" + name + ".png"));
}

} // namespace

class UiTests : public QObject {
  Q_OBJECT

private slots:
  void init() { QSettings().clear(); }

  void exportsStyledSrt() {
    QTemporaryDir dir;
    const QString srt = dir.filePath(kName + ".en.srt");
    write(srt, kSrt);
    Page page;
    page.panel.addPaths({srt});
    page.setSize(9);
    QVERIFY(page.run());
    QCOMPARE(page.summary(), QString("1 file exported"));
    QCOMPARE(read(dir.filePath(kName + ".en.styled.srt")).replace("\r\n", "\n"),
             QByteArray(
                 "1\n00:00:00,000 --> 00:00:01,500\n"
                 "<font face=\"Arial\" size=\"9\" color=\"#FFFFFF\">"
                 "Good morning.</font>\n\n"
                 "2\n00:00:01,800 --> 00:00:03,000\n"
                 "<font face=\"Arial\" size=\"9\" color=\"#FFFFFF\">"
                 "Let's go.\nNow.</font>\n\n"));
    QCOMPARE(read(srt), QByteArray(kSrt));
  }

  void keepsPhantomLinesWhenAsked() {
    QTemporaryDir dir;
    write(dir.filePath("a.srt"), kSrt);
    Page page;
    page.panel.addPaths({dir.filePath("a.srt")});
    page.toggle("Remove Phantom Lines", false);
    QVERIFY(page.run());
    QVERIFY(read(dir.filePath("a.styled.srt")).contains("Thanks for watching"));
  }

  void exportsAss() {
    QTemporaryDir dir;
    const QString srt = dir.filePath(kName + ".en.srt");
    write(srt, kSrt);
    Page page;
    page.panel.addPaths({srt});
    page.setSize(9);
    page.setFormat(AssFormat);
    QVERIFY(page.run());
    const QByteArray ass = read(dir.filePath(kName + ".en.ass"));
    QVERIFY(ass.contains("Style: Default,Arial,9,"));
    QVERIFY(ass.contains("Good morning."));
    QVERIFY(!ass.contains("Thanks for watching"));
    QCOMPARE(read(srt), QByteArray(kSrt));
  }

  void overwritesOnlyWhenAsked() {
    QTemporaryDir dir;
    write(dir.filePath("a.srt"), kSrt);
    write(dir.filePath("b.styled.srt"), kSrt);
    Page page;
    page.panel.addPaths(
        {dir.filePath("a.srt"), dir.filePath("b.styled.srt")});
    page.setSize(9);
    QVERIFY(page.run());
    QCOMPARE(read(dir.filePath("a.srt")), QByteArray(kSrt));
    QVERIFY(read(dir.filePath("b.styled.srt")).contains("size=\"9\""));

    page.finished.clear();
    page.setSize(11);
    page.toggle("Replace Original", true);
    QVERIFY(page.run());
    QVERIFY(read(dir.filePath("a.srt")).contains("size=\"11\""));
    QVERIFY(read(dir.filePath("a.styled.srt")).contains("size=\"9\""));
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files).size(), 3);
  }

  void startsFromTheSettingsStyle() {
    QTemporaryDir dir;
    write(dir.filePath("a.srt"), kSrt);
    Page page;
    page.settings = {"Arial", 13, "FFCC00", 2, 8};
    button(&page.panel, "Use Settings Style")->click();
    page.panel.addPaths({dir.filePath("a.srt")});
    QVERIFY(page.run());
    QVERIFY(read(dir.filePath("a.styled.srt"))
                .contains("{\\an8}<font face=\"Arial\" size=\"13\" "
                          "color=\"#FFCC00\">"));
  }

  void refusesUnusableFiles() {
    QTemporaryDir dir;
    write(dir.filePath("empty.srt"), "");
    write(dir.filePath("shiftjis.srt"),
          "1\n00:00:00,000 --> 00:00:01,000\n\x82\xa0\x82\xa2\n\n");
    write(dir.filePath("sub/good.srt"), kSrt);
    Page page;
    page.panel.addPaths({dir.path()});
    QCOMPARE(page.panel.findChild<QTableWidget *>()->rowCount(), 1);
    QVERIFY(page.shows("empty.srt"));
    QVERIFY(page.shows("shiftjis.srt"));
  }

  void badFileDoesNotStopTheNext() {
    QTemporaryDir dir;
    const QString bad = dir.filePath("bad.srt"), good = dir.filePath("good.srt");
    write(bad, kSrt);
    write(good, kSrt);
    Page page;
    page.panel.addPaths({bad, good});
    QVERIFY(QFile::remove(bad));
    QVERIFY(page.run());
    QCOMPARE(page.summary(), QString("1 file exported, 1 failed"));
    QVERIFY(page.shows("bad.srt: "));
    QCOMPARE(page.cell(0, StatusColumn), QString("Failed"));
    QCOMPARE(page.cell(1, StatusColumn), QString("Exported"));
    QVERIFY(QFile::exists(dir.filePath("good.styled.srt")));
  }

  void findsVideo_data() {
    QTest::addColumn<QString>("srt");
    QTest::addColumn<QString>("video");
    QTest::addColumn<bool>("found");
    const QString n = kName;
    QTest::newRow("same name") << n + ".srt" << n + ".mkv" << true;
    QTest::newRow("language") << n + ".en.srt" << n + ".mp4" << true;
    QTest::newRow("region") << n + ".zh-CN.srt" << n + ".mp4" << true;
    QTest::newRow("app's own tag") << n + ".src.srt" << n + ".mp4" << true;
    QTest::newRow("styled") << n + ".en.styled.srt" << n + ".mp4" << true;
    QTest::newRow("parent") << "sub/" + n + ".en.srt" << n + ".mp4" << true;
    QTest::newRow("brackets") << "[x] a.en.srt" << "[x] a.mp4" << true;
    QTest::newRow("not a language") << "a.part.srt" << "a.mp4" << false;
    QTest::newRow("other name") << "a.srt" << "b.mp4" << false;
    QTest::newRow("not a video") << "a.srt" << "a.txt" << false;
  }
  void findsVideo() {
    QFETCH(QString, srt);
    QFETCH(QString, video);
    QFETCH(bool, found);
    QTemporaryDir dir;
    write(dir.filePath(srt), kSrt);
    write(dir.filePath(video), "x");
    QCOMPARE(SubtitleRestyler::findVideo(dir.filePath(srt)),
             found ? dir.filePath(video) : QString());
  }

  void burnsIntoVideo() {
    if (!FfmpegLocator::isAvailable())
      QSKIP("needs ffmpeg");
    QTemporaryDir dir;
    const QString video = dir.filePath(kName + ".mp4");
    QVERIFY(makeVideo(video, 2, "640x360"));
    const QByteArray original = read(video);
    write(dir.filePath("subs/" + kName + ".en.srt"), kSrt);
    write(dir.filePath("alone.srt"), kSrt);
    Page page;
    page.panel.addPaths({dir.filePath("alone.srt"),
                         dir.filePath("subs/" + kName + ".en.srt")});
    page.setFormat(VideoFormat);
    QCOMPARE(page.cell(0, VideoColumn), QString("No video"));
    QCOMPARE(page.cell(1, VideoColumn), kName + ".mp4");
    QVERIFY(page.run());
    QCOMPARE(page.summary(), QString("1 file exported, 1 failed"));
    const QString out = dir.filePath("subs/" + kName + "_subbed.mp4");
    const QRect text = textBox(frameOf(out, dir.path()));
    QVERIFY(text.isValid());
    QVERIFY(text.top() > 180);
    QCOMPARE(read(video), original);
    QCOMPARE(QDir(dir.filePath("subs")).entryList(QDir::Files).size(), 2);
  }

  void neverBurnsOverASource() {
    if (!FfmpegLocator::isAvailable())
      QSKIP("needs ffmpeg");
    QTemporaryDir dir;
    const QString video = dir.filePath("a_subbed.mp4");
    QVERIFY(makeVideo(video, 1, "320x180"));
    const QByteArray original = read(video);
    write(dir.filePath("a.srt"), kSrt);
    SubtitleRestyler::Options options;
    options.format = SubtitleRestyler::Format::Video;
    const std::atomic<bool> cancel{false};
    QList<SubtitleRestyler::Outcome> outcomes;
    SubtitleRestyler::exportAll(
        {{dir.filePath("a.srt"), video}}, options, cancel, [](int, int) {},
        [&](int, const SubtitleRestyler::Outcome &o) { outcomes << o; });
    QCOMPARE(outcomes.size(), 1);
    QCOMPARE(outcomes[0].state, SubtitleRestyler::Outcome::Failed);
    QCOMPARE(read(video), original);
  }

  void twoLanguagesDoNotShareOneVideo() {
    if (!FfmpegLocator::isAvailable())
      QSKIP("needs ffmpeg");
    QTemporaryDir dir;
    QVERIFY(makeVideo(dir.filePath("a.mp4"), 1, "320x180"));
    write(dir.filePath("a.en.srt"), kSrt);
    write(dir.filePath("a.ja.srt"), kSrt);
    Page page;
    page.panel.addPaths({dir.path()});
    page.setFormat(VideoFormat);
    QVERIFY(page.run());
    QCOMPARE(page.summary(), QString("1 file exported, 1 failed"));
  }

  void cancelKeepsTheLastVideo() {
    if (!FfmpegLocator::isAvailable())
      QSKIP("needs ffmpeg");
    QTemporaryDir dir;
    QVERIFY(makeVideo(dir.filePath("a.mp4"), 600, "1280x720"));
    write(dir.filePath("a.srt"), kSrt);
    write(dir.filePath("b.srt"), kSrt);
    write(dir.filePath("a_subbed.mp4"), "the last one");
    Page page;
    page.panel.addPaths({dir.filePath("a.srt"), dir.filePath("b.srt")});
    page.setFormat(VideoFormat);
    button(&page.panel, "Export")->click();
    QTRY_VERIFY(QFile::exists(dir.filePath("a_subbed.part.mp4")));
    button(&page.panel, "Cancel")->click();
    QVERIFY(page.finished.count() > 0 || page.finished.wait(10000));
    QCOMPARE(page.summary(), QString("0 files exported, 2 cancelled"));
    QCOMPARE(read(dir.filePath("a_subbed.mp4")), QByteArray("the last one"));
    QVERIFY(!QFile::exists(dir.filePath("a_subbed.part.mp4")));
  }

  void closingWhileExporting() {
    if (!FfmpegLocator::isAvailable())
      QSKIP("needs ffmpeg");
    QTemporaryDir dir;
    QVERIFY(makeVideo(dir.filePath("a.mp4"), 600, "1280x720"));
    write(dir.filePath("a.srt"), kSrt);
    useModel(dir);
    auto window = std::make_unique<MainWindow>();
    lay(window.get());
    auto *panel = window->findChild<RestylePanel *>();
    button(window->findChild<SidebarWidget *>(), "Restyle")->click();
    panel->addPaths({dir.filePath("a.srt")});
    for (auto *combo : panel->findChildren<QComboBox *>())
      if (combo->findText("ASS (.ass)") >= 0)
        combo->setCurrentIndex(VideoFormat);
    button(panel, "Export")->click();
    QTRY_VERIFY(QFile::exists(dir.filePath("a_subbed.part.mp4")));
    saveShot(window.get(), "restyle-exporting");

    int asked = 0;
    const auto answer = [&](QMessageBox::StandardButton choice) {
      QTimer::singleShot(100, window.get(), [&asked, choice] {
        if (auto *box =
                qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
          ++asked;
          box->button(choice)->click();
        }
      });
      return window->close();
    };
    QVERIFY(!answer(QMessageBox::No));
    QCOMPARE(asked, 1);
    QVERIFY(panel->isExporting());
    QVERIFY(answer(QMessageBox::Yes));
    QCOMPARE(asked, 2);
    window.reset();
    QVERIFY(!QFile::exists(dir.filePath("a_subbed.part.mp4")));
    QVERIFY(!QFile::exists(dir.filePath("a_subbed.mp4")));
  }

  void previewMatchesTheVideo_data() {
    QTest::addColumn<QString>("font");
    QTest::addColumn<int>("size");
    QTest::addColumn<int>("alignment");
    QTest::newRow("Arial 9") << "Arial" << 9 << 2;
    QTest::newRow("Arial 40") << "Arial" << 40 << 2;
    QTest::newRow("top left") << "Arial" << 30 << 7;
    QTest::newRow("Segoe UI") << "Segoe UI" << 40 << 2;
    QTest::newRow("Yu Gothic") << "Yu Gothic" << 40 << 2;
  }
  void previewMatchesTheVideo() {
    if (!FfmpegLocator::isAvailable())
      QSKIP("needs ffmpeg");
    QFETCH(QString, font);
    QFETCH(int, size);
    QFETCH(int, alignment);
    const SubtitleStyle style{font, size, "FFFFFF", 1, alignment};
    QTemporaryDir dir;
    QVERIFY(makeVideo(dir.filePath("a.mp4"), 1, "1280x720"));
    write(dir.filePath("a.srt"),
          "1\n00:00:00,000 --> 00:00:01,000\nHxg one\nHxg two\n\n");
    SubtitleRestyler::Options options;
    options.format = SubtitleRestyler::Format::Video;
    options.style = style;
    SubtitleRestyler::exportAll(
        {{dir.filePath("a.srt"), dir.filePath("a.mp4")}}, options,
        std::atomic<bool>{false}, [](int, int) {},
        [](int, const SubtitleRestyler::Outcome &o) {
          QCOMPARE(o.state, SubtitleRestyler::Outcome::Exported);
        });
    const QRect real =
        textBox(frameOf(dir.filePath("a_subbed.mp4"), dir.path()));

    SubtitlePreview preview;
    preview.setStyle(style);
    preview.setText("Hxg one\nHxg two");
    preview.resize(1281, 721);
    QImage image(preview.size(), QImage::Format_RGB32);
    preview.render(&image);
    const QRect shown = textBox(image);
    const QString boxes = QString("video %1x%2 at %3,%4, preview %5x%6 at %7,%8")
                              .arg(real.width())
                              .arg(real.height())
                              .arg(real.x())
                              .arg(real.y())
                              .arg(shown.width())
                              .arg(shown.height())
                              .arg(shown.x())
                              .arg(shown.y());
    qInfo("%s", qPrintable(boxes));
    const int slack = 4;
    QVERIFY2(qAbs(real.left() - shown.left()) <= slack &&
                 qAbs(real.right() - shown.right()) <= slack &&
                 qAbs(real.top() - shown.top()) <= slack &&
                 qAbs(real.bottom() - shown.bottom()) <= slack,
             qPrintable(boxes));
  }

  void everyVideoGetsItsOwnFolder() {
    QTemporaryDir dir;
    const QStringList videos{dir.filePath("S1/" + kName + ".mp4"),
                             dir.filePath("S2/" + kName + ".mkv"),
                             dir.filePath("The end...mp4")};
    for (const QString &video : videos)
      write(video, QByteArray(2000, 0)); // the app skips tiny files
    InputPanel panel;
    panel.addPaths(videos);
    const auto jobs = panel.buildJobs("O:/out", "m.bin", "ja", "en",
                                      Translator::LocalLlm, true, false);
    QCOMPARE(jobs.size(), 3);
    QCOMPARE(jobs[0].outputSrtPath, "O:/out/" + kName + "/" + kName + ".en.srt");
    QCOMPARE(jobs[0].transcriptSrtPath,
             "O:/out/" + kName + "/" + kName + ".ja.srt");
    QCOMPARE(jobs[0].contextPath,
             "O:/out/" + kName + "/" + kName + ".context.json");
    QCOMPARE(jobs[1].outputVideoPath,
             "O:/out/" + kName + " (2)/" + kName + " (2)_subbed.mp4");
    // Windows cannot open a folder whose name ends in a dot.
    QCOMPARE(jobs[2].outputSrtPath, QString("O:/out/The end/The end.en.srt"));
  }

  void contextImagesReachEveryJob() {
    QTemporaryDir dir;
    const QString video = dir.filePath("a.mp4"), cover = dir.filePath("表紙.png"),
                  broken = dir.filePath("broken.png"),
                  webp = dir.filePath("sheet.webp");
    write(video, QByteArray(2000, 0)); // the app skips tiny files
    write(broken, "not a picture");
    write(webp, "RIFF1234WEBPVP8 ");
    QImage image(400, 600, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QVERIFY(image.save(cover));
    InputPanel panel;
    panel.setVideoHintVisible(true);
    lay(&panel);
    auto *strip = panel.findChild<QListWidget *>("imageStrip");
    QVERIFY(strip && !strip->isVisible());
    panel.addPaths({video, cover, broken, webp, cover});
    QCOMPARE(panel.fileCount(), 1);
    QVERIFY(strip->isVisible());
    QCOMPARE(strip->count(), 2);
    const auto images = [&] {
      return panel
          .buildJobs("O:/out", "m.bin", "ja", "en", Translator::LocalLlm, false,
                     false)
          .first()
          .contextImages;
    };
    QCOMPARE(images(), (QStringList{cover, webp}));
    strip->item(0)->setSelected(true);
    QCOMPARE(panel.fileCount(), 1);
    for (auto *b : panel.findChildren<QAbstractButton *>())
      if (b->text() == "Remove" && b->parentWidget() == strip->parentWidget())
        b->click();
    QCOMPARE(images(), QStringList{webp});
  }

  void settingsKeepTheStyle() {
    {
      SettingsPanel panel;
      QVERIFY(panel.styleSrtEnabled());
      lay(&panel);
      rowControl<QSpinBox>(&panel, "Size")->setValue(9);
      rowControl<QSpinBox>(&panel, "Outline")->setValue(3);
      rowControl<QComboBox>(&panel, "Position")->setCurrentText("Top Center");
      rowControl<ToggleSwitch>(&panel, "Style SRT Files")->setChecked(false);
    }
    QSettings s;
    QCOMPARE(s.value("style/size").toInt(), 9);
    QCOMPARE(s.value("style/align").toInt(), 3); // the place in the list
    QCOMPARE(s.value("style/color").toString(), QString("FFFFFF"));
    SettingsPanel panel;
    QCOMPARE(panel.subtitleStyle().fontName, QString("Arial"));
    QCOMPARE(panel.subtitleStyle().fontSize, 9);
    QCOMPARE(panel.subtitleStyle().outline, 3);
    QCOMPARE(panel.subtitleStyle().alignment, 8);
    QVERIFY(!panel.styleSrtEnabled());
  }

  void settingsFromAnOlderVersionStillLoad() {
    QSettings s;
    s.setValue("style/font", "Segoe UI");
    s.setValue("style/size", 9);
    s.setValue("style/color", "12AB34");
    s.setValue("style/outline", 0);
    s.setValue("style/align", 5);
    s.sync();
    SettingsPanel panel;
    const SubtitleStyle style = panel.subtitleStyle();
    QCOMPARE(style.fontName, QString("Segoe UI"));
    QCOMPARE(style.fontSize, 9);
    QCOMPARE(style.colorHex, QString("12AB34"));
    QCOMPARE(style.outline, 0);
    QCOMPARE(style.alignment, 9);
  }

  void scrollingDoesNotChangeValues() {
    SettingsPanel settings;
    lay(&settings);
    Page page;
    for (QWidget *w : {static_cast<QWidget *>(&settings),
                       static_cast<QWidget *>(&page.panel)}) {
      auto *spin = rowControl<QSpinBox>(w, "Size");
      spin->clearFocus();
      const int before = spin->value();
      auto *bar = w->findChild<QScrollArea *>()->verticalScrollBar();
      QWheelEvent down(QPointF(5, 5), spin->mapToGlobal(QPointF(5, 5)), {},
                       QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                       Qt::NoScrollPhase, false);
      QCoreApplication::sendEvent(spin, &down);
      QCOMPARE(spin->value(), before);
      QVERIFY(bar->maximum() == 0 || bar->value() > 0);
    }
  }

  void sidebarOpensTheRightPage() {
    QTemporaryDir dir;
    useModel(dir);
    MainWindow window;
    lay(&window);
    auto *stack = window.findChild<QStackedWidget *>();
    const struct {
      const char *label;
      const char *page;
      int key;
    } tabs[] = {{"Input", "InputPanel", Qt::Key_1},
                {"Settings", "SettingsPanel", Qt::Key_2},
                {"Progress", "ProgressPanel", Qt::Key_3},
                {"Restyle", "RestylePanel", Qt::Key_4},
                {"About", "AboutPanel", 0}};
    auto *sidebar = window.findChild<SidebarWidget *>();
    for (const auto &tab : tabs) {
      button(sidebar, tab.label)->click();
      QCOMPARE(stack->currentWidget()->metaObject()->className(), tab.page);
      QCOMPARE(button(sidebar, tab.label)->property("active").toString(),
               QString("true"));
    }
    for (const auto &tab : tabs)
      for (auto *shortcut : window.findChildren<QShortcut *>())
        if (tab.key && shortcut->key() == QKeySequence(Qt::CTRL | tab.key)) {
          emit shortcut->activated();
          QCOMPARE(stack->currentWidget()->metaObject()->className(), tab.page);
        }
  }

  void screenshots() {
    if (qEnvironmentVariableIsEmpty("UI_SHOTS"))
      QSKIP("set UI_SHOTS to a folder to get screenshots");
    QTemporaryDir dir;
    useModel(dir);
    QSettings().setValue("style/size", 9);
    QSettings().setValue("export/dir", dir.path());
    MainWindow window;
    lay(&window);
    auto *sidebar = window.findChild<SidebarWidget *>();
    const auto scrollTo = [](QWidget *page, bool bottom) {
      auto *bar = page->findChild<QScrollArea *>()->verticalScrollBar();
      bar->setValue(bottom ? bar->maximum() : 0);
    };

    auto *input = window.findChild<InputPanel *>();
    input->setVideoHintVisible(true);
    write(dir.filePath("video.mp4"), QByteArray(2000, 0));
    input->addPaths({dir.filePath("video.mp4")});
    saveShot(&window, "input");
    QStringList images;
    for (const QSize &size : {QSize(400, 600), QSize(1280, 720)}) {
      QImage image(size, QImage::Format_RGB32);
      image.fill(Qt::darkCyan);
      images << dir.filePath(QString::number(size.width()) + ".png");
      QVERIFY(image.save(images.last()));
    }
    input->addPaths(images);
    saveShot(&window, "input-images");

    button(sidebar, "Settings")->click();
    auto *settings = window.findChild<SettingsPanel *>();
    saveShot(&window, "settings");
    settings->findChild<QScrollArea *>()->ensureWidgetVisible(
        rowControl<QSpinBox>(settings, "Parallel Jobs"), 0, 40);
    saveShot(&window, "settings-export");

    button(sidebar, "Restyle")->click();
    auto *panel = window.findChild<RestylePanel *>();
    saveShot(&window, "restyle-empty");
    write(dir.filePath(kName + ".en.srt"), kSrt);
    write(dir.filePath(kName + ".mp4"), "x");
    write(dir.filePath("Interview part 2/Interview part 2.en.srt"), kSrt);
    write(dir.filePath("holiday.srt"), kSrt);
    write(dir.filePath("broken.srt"), "nothing");
    panel->addPaths({dir.path()});
    saveShot(&window, "restyle-files");
    scrollTo(panel, true);
    saveShot(&window, "restyle-files-bottom");
    for (auto *combo : panel->findChildren<QComboBox *>())
      if (combo->findText("ASS (.ass)") >= 0)
        combo->setCurrentIndex(VideoFormat);
    QSignalSpy finished(panel, &RestylePanel::exportFinished);
    button(panel, "Export")->click();
    QVERIFY(finished.count() > 0 || finished.wait(30000));
    saveShot(&window, "restyle-video-bottom");
    scrollTo(panel, false);
    saveShot(&window, "restyle-video-failed");
  }

private:
  // Without a model the main window opens its welcome dialog.
  static void useModel(const QTemporaryDir &dir) {
    write(dir.filePath("model.bin"), "x");
    QSettings().setValue("model/path", dir.filePath("model.bin"));
  }
};

int main(int argc, char **argv) {
  QTemporaryDir settings;
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                     settings.path());
  QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope,
                     settings.path());
  QApplication app(argc, argv);
  QApplication::setOrganizationName("ui_tests");
  QApplication::setApplicationName("ui_tests");
  app.setStyle("Fusion");
  app.setQuitOnLastWindowClosed(false);
  Theme::apply(app);
  UiTests tests;
  return QTest::qExec(&tests, argc, argv);
}

#include "ui_tests.moc"
