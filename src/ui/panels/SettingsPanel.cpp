#include "SettingsPanel.h"
#include "../../core/OllamaClient.h"
#include "../../core/TranscriptionEngine.h"
#include "../../core/TranslationEngine.h"
#include "../Theme.h"
#include "../widgets/ModelDownloadDialog.h"
#include "../widgets/WheelGuard.h"
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace {
const char *kDefaultLlmEndpoint = "http://localhost:11434";
const char *kDefaultLlmModel = "gemma4-jp";
// Stored in lang/translator.
const char *kLocalLlmKey = "local";
const char *kLibreTranslateKey = "libretranslate";
} // namespace

SettingsPanel::SettingsPanel(QWidget *parent) : QWidget(parent) {
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto *root = new QWidget(scroll);
  auto *vl = new QVBoxLayout(root);
  vl->setContentsMargins(20, 18, 20, 24);
  vl->setSpacing(16);

  QLabel *saved = nullptr;
  vl->addLayout(Theme::pageHeader(root, "Settings", &saved));
  saved->setText("Changes are saved automatically");

  // ---- Transcription model -------------------------------------------------
  {
    QVBoxLayout *cl = nullptr;
    QHBoxLayout *actions = nullptr;
    auto *card = Theme::card(root, "TRANSCRIPTION MODEL", &cl, &actions);

    auto *mgrBtn = new QPushButton("Model Manager", card);
    mgrBtn->setObjectName("ghostBtn");
    mgrBtn->setToolTip("Download Whisper models sized for this PC (Ctrl+M)");
    connect(mgrBtn, &QPushButton::clicked, this,
            &SettingsPanel::openModelManager);
    actions->addWidget(mgrBtn);

    m_modelCombo = new QComboBox(card);
    m_modelCombo->setToolTip(
        "The Whisper model used to transcribe audio. Larger models are more "
        "accurate but slower.");
    connect(m_modelCombo, &QComboBox::currentIndexChanged, this, [this] {
      updateModelStatus();
      onAnyChange();
    });

    auto *refreshBtn = new QPushButton("Refresh", card);
    refreshBtn->setObjectName("secondaryBtn");
    refreshBtn->setToolTip("Rescan the models folder");
    connect(refreshBtn, &QPushButton::clicked, this,
            &SettingsPanel::refreshModels);

    auto *browseBtn = new QPushButton("Browse", card);
    browseBtn->setObjectName("secondaryBtn");
    browseBtn->setToolTip("Use a model file from anywhere on disk");
    connect(browseBtn, &QPushButton::clicked, this,
            &SettingsPanel::browseModels);

    auto *modelWrap = new QWidget(card);
    auto *modelHl = new QHBoxLayout(modelWrap);
    modelHl->setContentsMargins(0, 0, 0, 0);
    modelHl->setSpacing(8);
    modelHl->addWidget(m_modelCombo, 1);
    modelHl->addWidget(refreshBtn);
    modelHl->addWidget(browseBtn);
    cl->addLayout(Theme::formRow(card, "AI Model", modelWrap, true));

    m_modelStatus = new QLabel(card);
    auto *statusRow = new QHBoxLayout();
    statusRow->addSpacing(152);
    statusRow->addWidget(m_modelStatus);
    statusRow->addStretch();
    cl->addLayout(statusRow);

    m_fastModeToggle = new ToggleSwitch(card);
    cl->addLayout(Theme::formRow(
        card, "Fast Mode", m_fastModeToggle, false,
        "On: greedy decoding, much faster. Off: beam search, most accurate."));

    auto *hint = new QLabel("Fast mode uses greedy decoding. Leave it off for "
                            "the best accuracy (beam search).",
                            card);
    Theme::setRole(hint, "hint");
    hint->setWordWrap(true);
    hint->setContentsMargins(152, 0, 0, 0);
    cl->addWidget(hint);

    m_gpuToggle = new ToggleSwitch(card);
    cl->addLayout(Theme::formRow(
        card, "Use GPU", m_gpuToggle, false,
        "On: transcribe on the graphics card when one is available. Off: "
        "always use the CPU - try this if the app closes while transcribing."));
    // Saved at once: a crash mid-batch would skip the save on exit.
    connect(m_gpuToggle, &ToggleSwitch::toggled, this, [this] {
      if (!m_loading)
        saveSettings();
    });

    vl->addWidget(card);
  }

  // ---- Subtitle appearance -------------------------------------------------
  {
    QVBoxLayout *cl = nullptr;
    QHBoxLayout *actions = nullptr;
    auto *card = Theme::card(root, "SUBTITLE APPEARANCE", &cl, &actions);

    auto *resetBtn = new QPushButton("Reset", card);
    resetBtn->setObjectName("ghostBtn");
    resetBtn->setToolTip("Restore the default subtitle style");
    connect(resetBtn, &QPushButton::clicked, this,
            &SettingsPanel::resetSubtitleStyle);
    actions->addWidget(resetBtn);

    m_styleEditor = new SubtitleStyleEditor(card);
    connect(m_styleEditor, &SubtitleStyleEditor::changed, this,
            &SettingsPanel::onAnyChange);
    cl->addWidget(m_styleEditor);
    vl->addWidget(card);
  }

  // ---- Export --------------------------------------------------------------
  {
    QVBoxLayout *cl = nullptr;
    auto *card = Theme::card(root, "EXPORT", &cl);

    m_outputDirEdit = new QLineEdit(card);
    m_outputDirEdit->setPlaceholderText("Select output directory...");
    m_outputDirEdit->setClearButtonEnabled(true);
    connect(m_outputDirEdit, &QLineEdit::textChanged, this, [this] {
      updateOutputStatus();
      onAnyChange();
    });
    auto *obtn = new QPushButton("Browse", card);
    obtn->setObjectName("secondaryBtn");
    connect(obtn, &QPushButton::clicked, this, &SettingsPanel::browseOutputDir);
    auto *openBtn = new QPushButton("Open", card);
    openBtn->setObjectName("secondaryBtn");
    openBtn->setToolTip("Open the output folder");
    connect(openBtn, &QPushButton::clicked, this, [this] {
      QDir().mkpath(outputDirectory());
      QDesktopServices::openUrl(QUrl::fromLocalFile(outputDirectory()));
    });

    auto *outWrap = new QWidget(card);
    auto *outHl = new QHBoxLayout(outWrap);
    outHl->setContentsMargins(0, 0, 0, 0);
    outHl->setSpacing(8);
    outHl->addWidget(m_outputDirEdit, 1);
    outHl->addWidget(obtn);
    outHl->addWidget(openBtn);
    cl->addLayout(Theme::formRow(card, "Output Folder", outWrap, true));

    m_outputStatus = new QLabel(card);
    m_outputStatus->setTextFormat(Qt::PlainText);
    m_outputStatus->setWordWrap(true);
    m_outputStatus->setContentsMargins(152, 0, 0, 0);
    cl->addWidget(m_outputStatus);

    m_embedToggle = new ToggleSwitch(card);
    m_embedToggle->setChecked(true);
    connect(m_embedToggle, &ToggleSwitch::toggled, this,
            &SettingsPanel::onAnyChange);
    cl->addLayout(Theme::formRow(
        card, "Burn Into Video", m_embedToggle, false,
        "Also export a copy of each video with the subtitles burned in "
        "([name]_subbed.mp4). The .srt file is always written."));

    m_styleSrtToggle = new ToggleSwitch(card);
    m_styleSrtToggle->setChecked(true);
    connect(m_styleSrtToggle, &ToggleSwitch::toggled, this,
            &SettingsPanel::onAnyChange);
    cl->addLayout(
        Theme::formRow(card, "Style SRT Files", m_styleSrtToggle, false));
    auto *styleHint = new QLabel(
        "Puts the font, size, color and position set above into the finished "
        ".srt, so players such as MPC-HC show them. Turn it off for a plain "
        ".srt if your player prints the tags as text.",
        card);
    Theme::setRole(styleHint, "hint");
    styleHint->setWordWrap(true);
    styleHint->setContentsMargins(152, 0, 0, 0);
    cl->addWidget(styleHint);

    m_parallelSpin = new QSpinBox(card);
    m_parallelSpin->setRange(1, qMax(1, QThread::idealThreadCount()));
    m_parallelSpin->setValue(1);
    m_parallelSpin->setFixedWidth(100);
    connect(m_parallelSpin, &QSpinBox::valueChanged, this,
            &SettingsPanel::onAnyChange);
    cl->addLayout(Theme::formRow(
        card, "Parallel Jobs", m_parallelSpin, false,
        "Videos processed at the same time. Each job loads its own model, "
        "so RAM use multiplies."));

    vl->addWidget(card);
  }

  // ---- Translation ---------------------------------------------------------
  {
    QVBoxLayout *cl = nullptr;
    auto *card = Theme::card(root, "LANGUAGE & TRANSLATION", &cl);

    m_srcLangCombo = new QComboBox(card);
    for (const QString &lang : TranslationEngine::supportedLanguages())
      m_srcLangCombo->addItem(lang);
    connect(m_srcLangCombo, &QComboBox::currentIndexChanged, this,
            &SettingsPanel::onAnyChange);
    cl->addLayout(Theme::formRow(card, "Spoken Language", m_srcLangCombo, true,
                                 "Language spoken in the videos. Auto Detect "
                                 "works well with multilingual models."));

    m_translateToggle = new ToggleSwitch(card);
    connect(m_translateToggle, &ToggleSwitch::toggled, this, [this] {
      updateTranslationRows();
      onAnyChange();
    });
    cl->addLayout(Theme::formRow(card, "Translate", m_translateToggle, false));

    // Rows live in their own widget so a translator's fields can be hidden.
    const auto addRow = [&](const QString &label, QWidget *control, bool expand,
                            const QString &tooltip = QString()) {
      auto *row = new QWidget(card);
      auto *layout = Theme::formRow(row, label, control, expand, tooltip);
      layout->setContentsMargins(0, 0, 0, 0);
      row->setLayout(layout);
      cl->addWidget(row);
      m_translationRows << row;
      return row;
    };
    const auto addHint = [&](const QString &text) {
      auto *hint = new QLabel(text, card);
      Theme::setRole(hint, "hint");
      hint->setWordWrap(true);
      hint->setContentsMargins(152, 0, 0, 0);
      cl->addWidget(hint);
      return hint;
    };

    m_tgtLangCombo = new QComboBox(card);
    for (const QString &lang : TranslationEngine::supportedLanguages())
      if (lang != "Auto Detect")
        m_tgtLangCombo->addItem(lang);
    m_tgtLangCombo->setCurrentText("English");
    connect(m_tgtLangCombo, &QComboBox::currentIndexChanged, this,
            &SettingsPanel::onAnyChange);

    m_translatorCombo = new QComboBox(card);
    m_translatorCombo->addItem("Local AI (Ollama)",
                               QVariant::fromValue(Translator::LocalLlm));
    m_translatorCombo->addItem("LibreTranslate",
                               QVariant::fromValue(Translator::LibreTranslate));
    connect(m_translatorCombo, &QComboBox::currentIndexChanged, this, [this] {
      updateTranslationRows();
      onAnyChange();
    });
    addRow("Translator", m_translatorCombo, true,
           "Local AI reads the whole video for context and writes natural "
           "dialogue. LibreTranslate translates each line on its own.");
    addRow("Translate To", m_tgtLangCombo, true);

    m_llmEndpointEdit = new QLineEdit(card);
    m_llmEndpointEdit->setPlaceholderText(kDefaultLlmEndpoint);
    m_llmEndpointEdit->setText(kDefaultLlmEndpoint);
    connect(m_llmEndpointEdit, &QLineEdit::textChanged, this,
            &SettingsPanel::onAnyChange);
    m_llmRows << addRow("AI Server", m_llmEndpointEdit, true,
                        "Address of the Ollama server.");

    m_llmModelCombo = new QComboBox(card);
    m_llmModelCombo->setEditable(true);
    m_llmModelCombo->setInsertPolicy(QComboBox::NoInsert);
    m_llmModelCombo->setCurrentText(kDefaultLlmModel);
    connect(m_llmModelCombo, &QComboBox::currentTextChanged, this,
            &SettingsPanel::onAnyChange);
    m_llmRefreshBtn = new QPushButton("Refresh", card);
    m_llmRefreshBtn->setObjectName("secondaryBtn");
    m_llmRefreshBtn->setToolTip("List the models installed on the AI server");
    connect(m_llmRefreshBtn, &QPushButton::clicked, this,
            &SettingsPanel::refreshLlmModels);
    connect(&m_llmLookup, &QFutureWatcherBase::finished, this,
            &SettingsPanel::showLlmModels);
    auto *llmWrap = new QWidget(card);
    auto *llmHl = new QHBoxLayout(llmWrap);
    llmHl->setContentsMargins(0, 0, 0, 0);
    llmHl->setSpacing(8);
    llmHl->addWidget(m_llmModelCombo, 1);
    llmHl->addWidget(m_llmRefreshBtn);
    m_llmRows << addRow("AI Model", llmWrap, true,
                        "The Ollama model that translates. One that can read "
                        "images also uses pictures from the video.");
    m_llmStatus = addHint("Translation needs Ollama with a model installed. "
                          "Everything stays on your network.");
    m_llmRows << m_llmStatus;

    m_reuseToggle = new ToggleSwitch(card);
    connect(m_reuseToggle, &ToggleSwitch::toggled, this,
            &SettingsPanel::onAnyChange);
    m_llmRows << addRow("Reuse Existing Files", m_reuseToggle, false);
    m_llmRows << addHint(
        "Continue from the transcript and the .context.json already in the "
        "output folder instead of transcribing again. Correct a name in the "
        ".context.json and rerun to fix it everywhere.");

    m_endpointEdit = new QLineEdit(card);
    m_endpointEdit->setPlaceholderText("http://localhost:5000");
    m_endpointEdit->setText("http://localhost:5000");
    connect(m_endpointEdit, &QLineEdit::textChanged, this,
            &SettingsPanel::onAnyChange);
    m_libreRows << addRow("Server URL", m_endpointEdit, true,
                          "LibreTranslate server used for translation.");
    m_libreRows << addHint("Translation needs a running LibreTranslate server "
                           "(self-hosted, works offline).");

    vl->addWidget(card);
  }

  vl->addStretch();
  scroll->setWidget(root);

  auto *outerVl = new QVBoxLayout(this);
  outerVl->setContentsMargins(0, 0, 0, 0);
  outerVl->addWidget(scroll);

  new WheelGuard(scroll);
  loadSettings();
}

SettingsPanel::~SettingsPanel() {
  m_llmLookupCancel->store(true);
  saveSettings();
}

void SettingsPanel::loadSettings() {
  m_loading = true;
  QSettings s;
  refreshModels();
  const QString model = s.value("model/path").toString();
  if (!model.isEmpty() && QFileInfo::exists(model))
    setModelPath(model);
  m_fastModeToggle->setChecked(s.value("model/fast", false).toBool());
  m_gpuToggle->setChecked(s.value("model/gpu", true).toBool());

  SubtitleStyle style;
  style.fontName = s.value("style/font", style.fontName).toString();
  style.fontSize = s.value("style/size", style.fontSize).toInt();
  style.colorHex = s.value("style/color", style.colorHex).toString();
  style.outline = s.value("style/outline", style.outline).toInt();
  style.alignment =
      SubtitleStyleEditor::alignmentAt(s.value("style/align", 0).toInt());
  m_styleEditor->setStyle(style);

  m_outputDirEdit->setText(QDir::toNativeSeparators(
      s.value("export/dir", QStandardPaths::writableLocation(
                                QStandardPaths::DesktopLocation))
          .toString()));
  m_embedToggle->setChecked(s.value("export/embed", true).toBool());
  m_styleSrtToggle->setChecked(s.value("export/style_srt", true).toBool());
  m_parallelSpin->setValue(s.value("export/parallel", 1).toInt());

  m_srcLangCombo->setCurrentText(
      s.value("lang/source", "Auto Detect").toString());
  m_tgtLangCombo->setCurrentText(s.value("lang/target", "English").toString());
  const bool translate = s.value("lang/translate", false).toBool();
  m_translateToggle->setChecked(translate);
  // Before 2.3 LibreTranslate was the only translator, so an upgrade with
  // translation on stays with it.
  const bool libre = s.value("lang/translator",
                             translate ? kLibreTranslateKey : kLocalLlmKey)
                         .toString() == kLibreTranslateKey;
  m_translatorCombo->setCurrentIndex(libre ? 1 : 0);
  m_llmEndpointEdit->setText(
      s.value("lang/llm_endpoint", kDefaultLlmEndpoint).toString());
  m_llmModelCombo->setCurrentText(
      s.value("lang/llm_model", kDefaultLlmModel).toString());
  m_reuseToggle->setChecked(s.value("lang/reuse", false).toBool());
  m_endpointEdit->setText(
      s.value("lang/endpoint", "http://localhost:5000").toString());
  m_loading = false;

  updateTranslationRows();
  updateModelStatus();
  updateOutputStatus();
}

void SettingsPanel::saveSettings() const {
  QSettings s;
  s.setValue("model/path", selectedModelPath());
  s.setValue("model/fast", fastModeEnabled());
  s.setValue("model/gpu", gpuEnabled());
  const SubtitleStyle style = subtitleStyle();
  s.setValue("style/font", style.fontName);
  s.setValue("style/size", style.fontSize);
  s.setValue("style/color", style.colorHex);
  s.setValue("style/outline", style.outline);
  s.setValue("style/align",
             SubtitleStyleEditor::alignmentIndex(style.alignment));
  s.setValue("export/dir", outputDirectory());
  s.setValue("export/embed", embedSubtitlesEnabled());
  s.setValue("export/style_srt", styleSrtEnabled());
  s.setValue("export/parallel", parallelJobCount());
  s.setValue("lang/source", m_srcLangCombo->currentText());
  s.setValue("lang/target", m_tgtLangCombo->currentText());
  s.setValue("lang/translate", m_translateToggle->isChecked());
  s.setValue("lang/translator", chosenTranslator() == Translator::LocalLlm
                                    ? kLocalLlmKey
                                    : kLibreTranslateKey);
  s.setValue("lang/llm_endpoint", llmEndpoint());
  s.setValue("lang/llm_model", llmModel());
  s.setValue("lang/reuse", reuseExistingFiles());
  s.setValue("lang/endpoint", translationEndpoint());
}

void SettingsPanel::onAnyChange() {
  if (m_loading)
    return;
  updateOutputStatus();
  saveSettings();
  emit settingsChanged();
}

void SettingsPanel::resetSubtitleStyle() { m_styleEditor->setStyle({}); }

void SettingsPanel::updateModelStatus() {
  const QString path = selectedModelPath();
  if (path.isEmpty()) {
    m_modelStatus->setText("No model installed - open the Model Manager to "
                           "download one.");
    Theme::setRole(m_modelStatus, "badgeError");
    return;
  }
  QFileInfo fi(path);
  if (!fi.exists()) {
    m_modelStatus->setText("Model file not found: " +
                           QDir::toNativeSeparators(path));
    Theme::setRole(m_modelStatus, "badgeError");
    return;
  }
  m_modelStatus->setText(QString("Ready  |  %1  |  %2  |  %3")
                             .arg(TranscriptionEngine::modelTier(path))
                             .arg(Theme::formatBytes(fi.size()))
                             .arg(fi.fileName().contains(".en")
                                      ? "English only"
                                      : "Multilingual"));
  Theme::setRole(m_modelStatus, "badgeOk");
}

void SettingsPanel::updateOutputStatus() {
  const QString dir = outputDirectory();
  QFileInfo fi(dir);
  bool bad = false;
  if (dir.trimmed().isEmpty()) {
    m_outputStatus->setText("Choose where .srt files will be saved.");
    bad = true;
  } else if (fi.exists() && !fi.isDir()) {
    m_outputStatus->setText("This path is a file, not a folder.");
    bad = true;
  } else if (!fi.exists()) {
    m_outputStatus->setText("Folder will be created when processing starts.");
  } else {
    m_outputStatus->setText(
        translator() == Translator::LocalLlm
            ? QString("Each video gets its own folder here. The subtitles are "
                      "[video name]/[video name].%1.srt, with the transcript "
                      "as [video name].%2.srt and the AI's notes as "
                      "[video name].context.json beside them.")
                  .arg(targetLanguage(),
                       Job::transcriptTag(sourceLanguage(), targetLanguage()))
            : QString("Each video gets its own folder here. The subtitles are "
                      "[video name]/[video name].srt."));
  }
  Theme::setRole(m_outputStatus, bad ? "error" : "hint");
  m_outputDirEdit->setProperty("invalid", bad);
  Theme::repolish(m_outputDirEdit);
}

void SettingsPanel::browseOutputDir() {
  QString dir = QFileDialog::getExistingDirectory(
      this, "Select Output Directory", m_outputDirEdit->text());
  if (!dir.isEmpty())
    m_outputDirEdit->setText(QDir::toNativeSeparators(dir));
}

void SettingsPanel::browseModels() {
  QString path = QFileDialog::getOpenFileName(
      this, "Select Model File", TranscriptionEngine::userModelsDir(),
      "Model Files (*.bin *.gguf);;All Files (*)");
  if (!path.isEmpty())
    setModelPath(path);
}

void SettingsPanel::refreshModels() {
  const QString current = selectedModelPath();
  const bool wasLoading = m_loading;
  m_loading = true;
  m_modelCombo->clear();
  QStringList models = TranscriptionEngine::discoverModels();
  if (models.isEmpty()) {
    m_modelCombo->addItem("No models found - open the Model Manager", "");
  } else {
    for (const QString &m : models)
      m_modelCombo->addItem(QFileInfo(m).fileName(), m);
  }
  if (!current.isEmpty()) {
    const int idx = m_modelCombo->findData(current);
    if (idx >= 0)
      m_modelCombo->setCurrentIndex(idx);
  }
  m_loading = wasLoading;
  updateModelStatus();
  onAnyChange();
}

void SettingsPanel::updateTranslationRows() {
  const bool local = chosenTranslator() == Translator::LocalLlm;
  for (QWidget *row : std::as_const(m_translationRows))
    row->setEnabled(m_translateToggle->isChecked());
  for (QWidget *row : std::as_const(m_llmRows))
    row->setVisible(local);
  for (QWidget *row : std::as_const(m_libreRows))
    row->setVisible(!local);
}

void SettingsPanel::refreshLlmModels() {
  m_llmRefreshBtn->setEnabled(false);
  m_llmStatus->setText("Contacting the AI server...");
  Theme::setRole(m_llmStatus, "hint");
  m_llmLookup.setFuture(QtConcurrent::run(
      [endpoint = llmEndpoint(), cancel = m_llmLookupCancel]() -> LlmModels {
        OllamaClient client(endpoint);
        client.setCancelFlag(cancel.get());
        if (client.ensureReachable())
          if (const auto names = client.installedModels())
            return {*names, {}};
        return {{}, client.error().message};
      }));
}

void SettingsPanel::showLlmModels() {
  m_llmRefreshBtn->setEnabled(true);
  const LlmModels result = m_llmLookup.result();
  if (!result.error.isEmpty() || result.names.isEmpty()) {
    m_llmStatus->setText(result.error.isEmpty()
                             ? QString("The AI server has no models installed.")
                             : result.error);
    Theme::setRole(m_llmStatus, "error");
    return;
  }
  const QString current = llmModel();
  {
    const QSignalBlocker block(m_llmModelCombo);
    m_llmModelCombo->clear();
    m_llmModelCombo->addItems(result.names);
    m_llmModelCombo->setCurrentText(current);
  }
  const bool found = OllamaClient::containsModel(result.names, current);
  m_llmStatus->setText(
      QString("%1 model%2 installed%3")
          .arg(result.names.size())
          .arg(result.names.size() == 1 ? "" : "s")
          .arg(found ? QString() : ", but not \"" + current + "\""));
  Theme::setRole(m_llmStatus, found ? "hint" : "error");
}

void SettingsPanel::openModelManager() {
  ModelDownloadDialog dlg(TranscriptionEngine::userModelsDir(), this);
  dlg.exec();
  refreshModels();
  if (!dlg.lastDownloadedPath().isEmpty())
    setModelPath(dlg.lastDownloadedPath());
}

void SettingsPanel::setModelPath(const QString &path) {
  int idx = m_modelCombo->findData(path);
  if (idx < 0) {
    // Drop the "No models found" placeholder once a real model exists.
    if (m_modelCombo->count() == 1 &&
        m_modelCombo->itemData(0).toString().isEmpty())
      m_modelCombo->clear();
    m_modelCombo->insertItem(0, QFileInfo(path).fileName(), path);
    idx = 0;
  }
  m_modelCombo->setCurrentIndex(idx);
  updateModelStatus();
}

QString SettingsPanel::summary() const {
  const QString model = selectedModelPath();
  return QString("%1  |  %2%3")
      .arg(model.isEmpty() ? QString("No model") : QFileInfo(model).fileName())
      .arg(m_srcLangCombo->currentText())
      .arg(translator() == Translator::None
               ? QString()
               : " -> " + m_tgtLangCombo->currentText());
}

QString SettingsPanel::selectedModelPath() const {
  return m_modelCombo->currentData().toString();
}
QString SettingsPanel::outputDirectory() const {
  return QDir::fromNativeSeparators(m_outputDirEdit->text().trimmed());
}
QString SettingsPanel::sourceLanguage() const {
  return TranslationEngine::languageCode(m_srcLangCombo->currentText());
}
QString SettingsPanel::targetLanguage() const {
  // The combo stores display names (no per-item data), so resolve the code the
  // same way sourceLanguage() does.
  return TranslationEngine::languageCode(m_tgtLangCombo->currentText());
}

QString SettingsPanel::sourceLanguageName() const {
  return m_srcLangCombo->currentText() == "Auto Detect"
             ? QString()
             : m_srcLangCombo->currentText();
}

QString SettingsPanel::targetLanguageName() const {
  return m_tgtLangCombo->currentText();
}

Translator SettingsPanel::chosenTranslator() const {
  return m_translatorCombo->currentData().value<Translator>();
}

Translator SettingsPanel::translator() const {
  return m_translateToggle->isChecked() ? chosenTranslator() : Translator::None;
}

QString SettingsPanel::llmEndpoint() const {
  return m_llmEndpointEdit->text().trimmed();
}

QString SettingsPanel::llmModel() const {
  return m_llmModelCombo->currentText().trimmed();
}

bool SettingsPanel::reuseExistingFiles() const {
  return m_reuseToggle->isChecked();
}

bool SettingsPanel::embedSubtitlesEnabled() const {
  return m_embedToggle->isChecked();
}

bool SettingsPanel::fastModeEnabled() const {
  return m_fastModeToggle->isChecked();
}

bool SettingsPanel::gpuEnabled() const { return m_gpuToggle->isChecked(); }

void SettingsPanel::setGpuEnabled(bool on) { m_gpuToggle->setChecked(on); }

int SettingsPanel::parallelJobCount() const { return m_parallelSpin->value(); }

QString SettingsPanel::translationEndpoint() const {
  return m_endpointEdit->text().trimmed();
}

SubtitleStyle SettingsPanel::subtitleStyle() const {
  return m_styleEditor->style();
}

bool SettingsPanel::styleSrtEnabled() const {
  return m_styleSrtToggle->isChecked();
}
