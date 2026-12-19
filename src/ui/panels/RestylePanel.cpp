#include "RestylePanel.h"
#include "../../core/PhantomLines.h"
#include "../../logging/Logger.h"
#include "../../pipeline/FileScanner.h"
#include "../Theme.h"
#include "../widgets/WheelGuard.h"
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMimeData>
#include <QRegularExpression>
#include <QScrollArea>
#include <QShortcut>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>

using SubtitleRestyler::Format;
using SubtitleRestyler::Outcome;

namespace {
QString plural(int n, const QString &noun) {
  return QString("%1 %2%3").arg(n).arg(noun, n == 1 ? "" : "s");
}

// The first few of a long list, one per line.
QString shortList(const QStringList &lines) {
  const int shown = 3;
  QStringList head = lines.mid(0, shown);
  if (lines.size() > shown)
    head << QString("and %1 more").arg(lines.size() - shown);
  return head.join('\n');
}
} // namespace

RestylePanel::RestylePanel(std::function<SubtitleStyle()> settingsStyle,
                           QWidget *parent)
    : QWidget(parent), m_settingsStyle(std::move(settingsStyle)) {
  setAcceptDrops(true);

  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *root = new QWidget(scroll);
  auto *vl = new QVBoxLayout(root);
  vl->setContentsMargins(20, 18, 20, 18);
  vl->setSpacing(14);

  vl->addLayout(Theme::pageHeader(root, "Restyle Subtitles", &m_countLabel));

  // ---- Files ---------------------------------------------------------------
  {
    auto *row = new QHBoxLayout();
    row->setSpacing(8);
    const auto addButton = [&](const QString &text, const QString &style,
                               const QString &tip, auto slot) {
      auto *b = new QPushButton(text, root);
      b->setObjectName(style);
      b->setToolTip(tip);
      connect(b, &QPushButton::clicked, this, slot);
      row->addWidget(b);
      return b;
    };
    m_addFilesBtn = addButton("Add Files", "secondaryBtn",
                              "Add one or more .srt files",
                              &RestylePanel::addFiles);
    m_addFilesBtn->setIcon(Theme::icon("file", Theme::Color::Text));
    m_addFolderBtn = addButton("Add Folder", "secondaryBtn",
                               "Add every .srt in a folder and its subfolders",
                               &RestylePanel::addFolder);
    m_addFolderBtn->setIcon(Theme::icon("folder", Theme::Color::Text));
    row->addStretch();
    m_videoBtn = addButton("Choose Video", "secondaryBtn",
                           "Pick the video for the selected .srt",
                           [this] {
                             chooseVideo(m_table->selectionModel()
                                             ->selectedRows()
                                             .first()
                                             .row());
                           });
    m_removeBtn = addButton("Remove", "secondaryBtn",
                            "Remove the selected files (Delete)",
                            &RestylePanel::removeSelected);
    m_clearBtn =
        addButton("Clear All", "dangerBtn", {}, &RestylePanel::clearAll);
    m_clearBtn->setIcon(Theme::icon("clear", Theme::Color::Error));
    vl->addLayout(row);
  }

  m_stack = new QStackedWidget(root);
  m_stack->setMinimumHeight(206);

  m_dropZone = new QFrame(m_stack);
  m_dropZone->setObjectName("dropZone");
  {
    auto *dl = new QVBoxLayout(m_dropZone);
    dl->setAlignment(Qt::AlignCenter);
    dl->setSpacing(8);
    auto *icon = new QLabel(m_dropZone);
    icon->setPixmap(Theme::icon("input", Theme::Color::Accent).pixmap(40, 40));
    icon->setAlignment(Qt::AlignCenter);
    dl->addWidget(icon);
    auto *title = new QLabel("Drop .srt files or folders here", m_dropZone);
    title->setObjectName("dropTitle");
    title->setAlignment(Qt::AlignCenter);
    dl->addWidget(title);
    auto *hint = new QLabel("Change the look of finished subtitles without "
                            "transcribing again",
                            m_dropZone);
    hint->setObjectName("dropHint");
    hint->setAlignment(Qt::AlignCenter);
    dl->addWidget(hint);
  }
  m_stack->addWidget(m_dropZone);

  m_table = new QTableWidget(0, 6, m_stack);
  m_table->setHorizontalHeaderLabels(
      {"#", "File", "Lines", "Location", "Video", "Status"});
  auto *hh = m_table->horizontalHeader();
  hh->setSectionResizeMode(QHeaderView::Stretch);
  hh->setSectionResizeMode(Number, QHeaderView::Fixed);
  hh->resizeSection(Number, 44);
  hh->setSectionResizeMode(CueCount, QHeaderView::ResizeToContents);
  hh->setSectionResizeMode(Status, QHeaderView::Fixed);
  hh->resizeSection(Status, 100);
  hh->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  hh->setHighlightSections(false);
  m_table->verticalHeader()->setVisible(false);
  m_table->verticalHeader()->setDefaultSectionSize(34);
  m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
  m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_table->setShowGrid(false);
  m_table->setWordWrap(false);
  m_table->setTextElideMode(Qt::ElideMiddle);
  m_table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] {
    updateActions();
    updateSample();
  });
  connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int row) {
    if (format() == Format::Video)
      chooseVideo(row);
    else
      QDesktopServices::openUrl(QUrl::fromLocalFile(m_files[row].path));
  });
  m_stack->addWidget(m_table);
  vl->addWidget(m_stack, 1);

  // ---- Style ---------------------------------------------------------------
  {
    QVBoxLayout *cl = nullptr;
    QHBoxLayout *actions = nullptr;
    m_styleCard = Theme::card(root, "SUBTITLE STYLE", &cl, &actions);
    auto *reset = new QPushButton("Use Settings Style", m_styleCard);
    reset->setObjectName("ghostBtn");
    reset->setToolTip("Go back to the style on the Settings page");
    connect(reset, &QPushButton::clicked, this,
            [this] { m_styleEditor->setStyle(m_settingsStyle()); });
    actions->addWidget(reset);
    m_styleEditor = new SubtitleStyleEditor(m_styleCard);
    cl->addWidget(m_styleEditor);
    vl->addWidget(m_styleCard);
  }

  // ---- Export --------------------------------------------------------------
  {
    QVBoxLayout *cl = nullptr;
    m_exportCard = Theme::card(root, "EXPORT", &cl);
    const auto addHint = [](QWidget *parent, QLayout *layout,
                            const QString &text) {
      auto *hint = new QLabel(text, parent);
      Theme::setRole(hint, "hint");
      hint->setWordWrap(true);
      hint->setContentsMargins(152, 0, 0, 0);
      layout->addWidget(hint);
      return hint;
    };

    m_formatCombo = new QComboBox(m_exportCard);
    m_formatCombo->addItem("Styled SRT (.srt)", QVariant::fromValue(Format::Srt));
    m_formatCombo->addItem("ASS (.ass)", QVariant::fromValue(Format::Ass));
    m_formatCombo->addItem("Burn into video (.mp4)",
                           QVariant::fromValue(Format::Video));
    connect(m_formatCombo, &QComboBox::currentIndexChanged, this,
            &RestylePanel::onFormatChanged);
    cl->addLayout(Theme::formRow(m_exportCard, "Format", m_formatCombo, true));
    m_formatHint = addHint(m_exportCard, cl, {});

    m_replaceRow = new QWidget(m_exportCard);
    auto *replaceLayout = new QVBoxLayout(m_replaceRow);
    replaceLayout->setContentsMargins(0, 0, 0, 0);
    replaceLayout->setSpacing(cl->spacing());
    m_replaceToggle = new ToggleSwitch(m_replaceRow);
    replaceLayout->addLayout(Theme::formRow(m_replaceRow, "Replace Original",
                                            m_replaceToggle, false));
    addHint(m_replaceRow, replaceLayout,
            "Overwrites the .srt itself instead of writing a copy.");
    cl->addWidget(m_replaceRow);

    m_phantomToggle = new ToggleSwitch(m_exportCard);
    m_phantomToggle->setChecked(true);
    cl->addLayout(Theme::formRow(m_exportCard, "Remove Phantom Lines",
                                 m_phantomToggle, false));
    addHint(m_exportCard, cl,
            "Drops lines nobody said, such as \"Thanks for watching\", which "
            "Whisper makes up in silence.");
    vl->addWidget(m_exportCard);
  }

  scroll->setWidget(root);
  new WheelGuard(scroll);

  // ---- Footer --------------------------------------------------------------
  auto *outer = new QVBoxLayout(this);
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);
  outer->addWidget(scroll, 1);

  auto *footer = new QVBoxLayout();
  footer->setContentsMargins(20, 10, 20, 18);
  footer->setSpacing(10);
  m_notice = new QLabel(this);
  m_notice->setTextFormat(Qt::PlainText);
  m_notice->setWordWrap(true);
  footer->addWidget(m_notice);

  auto *row = new QHBoxLayout();
  row->setSpacing(10);
  m_summaryLabel = new QLabel(this);
  Theme::setRole(m_summaryLabel, "faint");
  row->addWidget(m_summaryLabel, 1);
  m_cancelBtn = new QPushButton("Cancel", this);
  m_cancelBtn->setObjectName("dangerBtn");
  connect(m_cancelBtn, &QPushButton::clicked, this,
          &RestylePanel::cancelExport);
  row->addWidget(m_cancelBtn);
  m_exportBtn = new QPushButton("Export", this);
  m_exportBtn->setObjectName("primaryBtn");
  m_exportBtn->setMinimumSize(180, 36);
  m_exportBtn->setToolTip("Write every file in the list (Ctrl+Enter)");
  connect(m_exportBtn, &QPushButton::clicked, this, &RestylePanel::startExport);
  row->addWidget(m_exportBtn);
  footer->addLayout(row);
  outer->addLayout(footer);

  auto *del = new QShortcut(QKeySequence::Delete, m_table);
  del->setContext(Qt::WidgetShortcut);
  connect(del, &QShortcut::activated, this, &RestylePanel::removeSelected);

  connect(&m_export, &QFutureWatcherBase::resultReadyAt, this,
          [this](int i) { onStep(m_export.resultAt(i)); });
  connect(&m_export, &QFutureWatcherBase::finished, this,
          &RestylePanel::onExportFinished);

  showNotice({});
  onFormatChanged();
  refreshList();
}

RestylePanel::~RestylePanel() {
  m_cancel = true;
  m_export.waitForFinished();
}

void RestylePanel::showEvent(QShowEvent *e) {
  if (!m_styleLoaded) {
    m_styleLoaded = true;
    m_styleEditor->setStyle(m_settingsStyle());
  }
  QWidget::showEvent(e);
}

void RestylePanel::addFiles() {
  const QStringList paths = QFileDialog::getOpenFileNames(
      this, "Add Subtitle Files",
      QStandardPaths::writableLocation(QStandardPaths::MoviesLocation),
      "Subtitles (*.srt)");
  if (!paths.isEmpty())
    addPaths(paths);
}

void RestylePanel::addFolder() {
  const QString folder = QFileDialog::getExistingDirectory(
      this, "Add Folder",
      QStandardPaths::writableLocation(QStandardPaths::MoviesLocation));
  if (!folder.isEmpty())
    addPaths({folder});
}

void RestylePanel::addPaths(const QStringList &paths) {
  if (m_exporting)
    return;
  QStringList found;
  for (const QString &path : paths) {
    if (QFileInfo(path).isDir())
      found += SubtitleRestyler::scanFolder(path);
    else
      found << path;
  }

  QStringList refused;
  int added = 0;
  for (const QString &path : std::as_const(found)) {
    const QFileInfo info(path);
    const QString clean = QDir::cleanPath(info.absoluteFilePath());
    if (std::any_of(m_files.begin(), m_files.end(),
                    [&](const File &f) { return f.path == clean; }))
      continue;
    if (info.suffix().compare("srt", Qt::CaseInsensitive) != 0) {
      refused << info.fileName() + " is not an .srt file";
      continue;
    }
    const SubtitleRestyler::Cues cues = SubtitleRestyler::readSrt(clean);
    if (!cues.error.isEmpty()) {
      refused << info.fileName() + " " + cues.error;
      continue;
    }
    const auto spoken = std::find_if(
        cues.lines.begin(), cues.lines.end(), [](const TranscriptSegment &cue) {
          return !PhantomLines::isPhantom(cue.text);
        });
    static const QRegularExpression tag("</?[ibu]>",
                                        QRegularExpression::CaseInsensitiveOption);
    File file;
    file.path = clean;
    file.cues = cues.lines.size();
    if (spoken != cues.lines.end())
      file.sample = QString(spoken->text).remove(tag);
    m_files << file;
    ++added;
  }

  if (!refused.isEmpty())
    showNotice("Not added:\n" + shortList(refused), "error");
  else if (found.isEmpty())
    showNotice("There are no .srt files in that folder.", "error");
  else
    showNotice({});
  if (added == 0)
    return;
  if (format() == Format::Video)
    findVideos();
  refreshList();
  m_table->scrollToBottom();
}

void RestylePanel::removeSelected() {
  if (m_exporting)
    return;
  QList<int> rows;
  for (const QModelIndex &index : m_table->selectionModel()->selectedRows())
    rows << index.row();
  std::sort(rows.begin(), rows.end(), std::greater<int>());
  for (int row : std::as_const(rows))
    m_files.removeAt(row);
  m_table->clearSelection();
  refreshList();
}

void RestylePanel::clearAll() {
  m_files.clear();
  showNotice({});
  refreshList();
}

void RestylePanel::chooseVideo(int row) {
  if (m_exporting || row < 0 || row >= m_files.size())
    return;
  QStringList patterns;
  for (const QString &extension : FileScanner::supportedExtensions())
    patterns << "*." + extension;
  const File &file = m_files[row];
  const QString video = QFileDialog::getOpenFileName(
      this, "Choose Video for " + QFileInfo(file.path).fileName(),
      QFileInfo(file.video.isEmpty() ? file.path : file.video).absolutePath(),
      "Video Files (" + patterns.join(' ') + ");;All Files (*)");
  if (video.isEmpty())
    return;
  m_files[row].video = video;
  // The other videos are most likely in the same folder.
  findVideos(QFileInfo(video).absolutePath());
  refreshList();
}

void RestylePanel::findVideos(const QString &alsoIn) {
  for (File &file : m_files)
    if (file.video.isEmpty())
      file.video = SubtitleRestyler::findVideo(file.path, alsoIn);
}

Format RestylePanel::format() const {
  return m_formatCombo->currentData().value<Format>();
}

void RestylePanel::onFormatChanged() {
  const Format f = format();
  if (f == Format::Srt)
    m_formatHint->setText(
        "Writes [name].styled.srt beside the original, with the font, size, "
        "color and position in it. Players such as MPC-HC show them.");
  else if (f == Format::Ass)
    m_formatHint->setText("Writes [name].ass beside the original. It keeps the "
                          "outline too and looks the same in every player.");
  else
    m_formatHint->setText(
        "Writes [name]_subbed.mp4 beside the .srt. The video is found by its "
        "name. Double-click a row to choose another one.");
  m_replaceRow->setVisible(f == Format::Srt);
  m_videoBtn->setVisible(f == Format::Video);
  m_table->setColumnHidden(Video, f != Format::Video);
  if (f == Format::Video) {
    findVideos();
    refreshList();
  }
  updateActions();
}

void RestylePanel::startExport() {
  if (m_exporting || m_files.isEmpty())
    return;
  SubtitleRestyler::Options options;
  options.format = format();
  options.style = m_styleEditor->style();
  options.removePhantoms = m_phantomToggle->isChecked();
  options.replaceOriginal = m_replaceToggle->isChecked();
  QList<SubtitleRestyler::Source> sources;
  for (File &file : m_files) {
    sources << SubtitleRestyler::Source{file.path, file.video};
    file.percent = -1;
    file.outcome.reset();
  }

  m_cancel = false;
  m_exporting = true;
  showNotice({});
  m_table->clearSelection(); // its colour would hide the status colours
  refreshList();
  m_export.setFuture(QtConcurrent::run(
      [sources, options, cancel = &m_cancel](QPromise<Step> &promise) {
        SubtitleRestyler::exportAll(
            sources, options, *cancel,
            [&](int row, int percent) {
              promise.addResult(Step{row, percent, {}});
            },
            [&](int row, const Outcome &outcome) {
              promise.addResult(Step{row, 100, outcome});
            });
      }));
  emit exportStarted();
}

void RestylePanel::cancelExport() {
  if (!m_exporting)
    return;
  m_cancel = true;
  updateActions();
}

void RestylePanel::onStep(const Step &step) {
  File &file = m_files[step.row];
  file.percent = step.percent;
  file.outcome = step.outcome;
  if (step.outcome && step.outcome->state == Outcome::Exported)
    LOG_INFO("Restyled: " + step.outcome->detail);
  else if (step.outcome && step.outcome->state == Outcome::Failed)
    LOG_ERROR(QString("Restyle failed: %1: %2")
                  .arg(file.path, step.outcome->detail));
  refreshRow(step.row);
}

void RestylePanel::onExportFinished() {
  m_exporting = false;
  int exported = 0, cancelled = 0;
  QStringList failures;
  for (const File &file : std::as_const(m_files)) {
    switch (file.outcome->state) {
    case Outcome::Exported:
      ++exported;
      break;
    case Outcome::Cancelled:
      ++cancelled;
      break;
    case Outcome::Failed:
      // FFmpeg's reason can be long; the row's tooltip has all of it.
      failures << QFileInfo(file.path).fileName() + ": " +
                      file.outcome->detail.section('\n', 0, 0);
    }
  }
  QString summary = plural(exported, "file") + " exported";
  if (!failures.isEmpty())
    summary += QString(", %1 failed").arg(failures.size());
  if (cancelled > 0)
    summary += QString(", %1 cancelled").arg(cancelled);
  showNotice(failures.isEmpty() ? summary
                                : summary + "\n" + shortList(failures),
             !failures.isEmpty() ? "error"
             : cancelled > 0     ? "warning"
                                 : "success");
  updateActions();
  emit exportFinished(summary, failures.isEmpty() && cancelled == 0);
}

void RestylePanel::refreshList() {
  m_table->setRowCount(m_files.size());
  for (int i = 0; i < m_files.size(); ++i)
    refreshRow(i);
  const int n = m_files.size();
  m_stack->setCurrentIndex(n == 0 ? 0 : 1);
  m_countLabel->setText(n == 0 ? "No files" : plural(n, "file"));
  updateActions();
  updateSample();
}

void RestylePanel::refreshRow(int row) {
  const File &file = m_files[row];
  const QFileInfo info(file.path);
  const auto set = [&](Column column, const QString &text, const QColor &color,
                       const QString &tip) {
    auto *item = m_table->item(row, column);
    if (!item)
      m_table->setItem(row, column, item = new QTableWidgetItem);
    item->setText(text);
    item->setForeground(color);
    item->setToolTip(tip);
  };
  const QString folder = QDir::toNativeSeparators(info.absolutePath());
  set(Number, QString::number(row + 1), Theme::Color::TextFaint, {});
  set(Name, info.fileName(), Theme::Color::TextStrong,
      QDir::toNativeSeparators(file.path));
  set(CueCount, QString::number(file.cues), Theme::Color::Text, {});
  set(Location, folder, Theme::Color::TextMuted, folder);
  if (file.video.isEmpty())
    set(Video, "No video", Theme::Color::Warning, "Double-click to choose one");
  else
    set(Video, QFileInfo(file.video).fileName(), Theme::Color::Text,
        QDir::toNativeSeparators(file.video));

  if (!file.outcome && !m_exporting)
    set(Status, "Ready", Theme::Color::TextMuted, {});
  else if (!file.outcome && file.percent < 0)
    set(Status, "Waiting", Theme::Color::TextMuted, {});
  else if (!file.outcome)
    set(Status, QString("%1%").arg(file.percent), Theme::Color::Accent, {});
  else if (file.outcome->state == Outcome::Exported)
    set(Status, "Exported", Theme::Color::Success, file.outcome->detail);
  else if (file.outcome->state == Outcome::Failed)
    set(Status, "Failed", Theme::Color::Error, file.outcome->detail);
  else
    set(Status, "Cancelled", Theme::Color::TextMuted, {});
}

void RestylePanel::updateActions() {
  const int n = m_files.size();
  const int selected = m_table->selectionModel()->selectedRows().size();
  for (QWidget *w : {static_cast<QWidget *>(m_addFilesBtn),
                     static_cast<QWidget *>(m_addFolderBtn),
                     static_cast<QWidget *>(m_styleCard),
                     static_cast<QWidget *>(m_exportCard)})
    w->setEnabled(!m_exporting);
  m_videoBtn->setEnabled(!m_exporting && selected == 1);
  m_removeBtn->setEnabled(!m_exporting && selected > 0);
  m_clearBtn->setEnabled(!m_exporting && n > 0);
  m_exportBtn->setEnabled(!m_exporting && n > 0);
  m_exportBtn->setText(m_exporting ? "Exporting..." : "Export");
  m_cancelBtn->setVisible(m_exporting);
  m_cancelBtn->setEnabled(!m_cancel);
  setAcceptDrops(!m_exporting);

  if (m_exporting)
    m_summaryLabel->setText(m_cancel ? "Cancelling..." : "Exporting...");
  else if (n == 0)
    m_summaryLabel->setText("Add .srt files to begin.");
  else
    m_summaryLabel->setText(plural(n, "file") + "  |  " +
                            m_formatCombo->currentText());
}

void RestylePanel::updateSample() {
  const auto rows = m_table->selectionModel()->selectedRows();
  const int row = rows.isEmpty() ? 0 : rows.first().row();
  m_styleEditor->setSampleText(m_files.value(row).sample);
}

void RestylePanel::showNotice(const QString &text, const QString &role) {
  m_notice->setText(text);
  m_notice->setVisible(!text.isEmpty());
  Theme::setRole(m_notice, role);
}

void RestylePanel::setDragActive(bool active) {
  m_dropZone->setProperty("dragActive", active ? "true" : "false");
  Theme::repolish(m_dropZone);
}

void RestylePanel::dragEnterEvent(QDragEnterEvent *e) {
  if (!m_exporting && e->mimeData()->hasUrls()) {
    e->acceptProposedAction();
    setDragActive(true);
  }
}

void RestylePanel::dragLeaveEvent(QDragLeaveEvent *e) {
  setDragActive(false);
  QWidget::dragLeaveEvent(e);
}

void RestylePanel::dropEvent(QDropEvent *e) {
  setDragActive(false);
  QStringList paths;
  for (const QUrl &url : e->mimeData()->urls())
    if (url.isLocalFile())
      paths << url.toLocalFile();
  addPaths(paths);
  e->acceptProposedAction();
}
