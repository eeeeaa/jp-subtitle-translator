#pragma once
#include "../../pipeline/Job.h"
#include "../widgets/SubtitleStyleEditor.h"
#include "../widgets/ToggleSwitch.h"
#include <QComboBox>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QWidget>
#include <atomic>
#include <memory>

class SettingsPanel : public QWidget {
  Q_OBJECT
public:
  explicit SettingsPanel(QWidget *parent = nullptr);
  ~SettingsPanel() override;

  QString selectedModelPath() const;
  QString outputDirectory() const;
  QString sourceLanguage() const;
  QString targetLanguage() const;
  // Display names for prompts; the source is empty when it is auto-detected.
  QString sourceLanguageName() const;
  QString targetLanguageName() const;
  // None while the Translate switch is off.
  Translator translator() const;
  bool embedSubtitlesEnabled() const;
  bool fastModeEnabled() const;
  bool gpuEnabled() const;
  void setGpuEnabled(bool on);
  int parallelJobCount() const;
  QString translationEndpoint() const; // LibreTranslate
  QString llmEndpoint() const;
  QString llmModel() const;
  bool reuseExistingFiles() const;
  void setModelPath(const QString &path);

  SubtitleStyle subtitleStyle() const;
  // Also put the style into the finished .srt.
  bool styleSrtEnabled() const;

  // Short "model - language - output" line for the status bar / input page.
  QString summary() const;

public slots:
  void openModelManager();
  void saveSettings() const;
  void resetSubtitleStyle();

signals:
  void settingsChanged();

private slots:
  void browseOutputDir();
  void browseModels();
  void refreshModels();
  void refreshLlmModels();
  void showLlmModels();
  void onAnyChange();

private:
  QComboBox *m_modelCombo;
  QLabel *m_modelStatus;
  QLineEdit *m_outputDirEdit;
  QLabel *m_outputStatus;
  QComboBox *m_srcLangCombo;
  QComboBox *m_tgtLangCombo;
  ToggleSwitch *m_translateToggle;
  ToggleSwitch *m_embedToggle;
  ToggleSwitch *m_styleSrtToggle;
  ToggleSwitch *m_fastModeToggle;
  ToggleSwitch *m_gpuToggle;
  QSpinBox *m_parallelSpin;
  QLineEdit *m_endpointEdit;
  QComboBox *m_translatorCombo;
  QLineEdit *m_llmEndpointEdit;
  QComboBox *m_llmModelCombo;
  QPushButton *m_llmRefreshBtn;
  QLabel *m_llmStatus;
  ToggleSwitch *m_reuseToggle;
  QList<QWidget *> m_translationRows; // everything the Translate switch gates
  QList<QWidget *> m_llmRows;
  QList<QWidget *> m_libreRows;

  struct LlmModels {
    QStringList names;
    QString error;
  };
  QFutureWatcher<LlmModels> m_llmLookup;
  // Shared with the lookup thread, which can outlive this panel.
  std::shared_ptr<std::atomic<bool>> m_llmLookupCancel =
      std::make_shared<std::atomic<bool>>(false);

  SubtitleStyleEditor *m_styleEditor;

  bool m_loading = false;

  void loadSettings();
  void updateModelStatus();
  void updateOutputStatus();
  void updateTranslationRows();
  Translator chosenTranslator() const;
};
