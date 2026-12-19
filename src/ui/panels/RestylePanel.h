#pragma once
#include "../../core/SubtitleRestyler.h"
#include "../widgets/SubtitleStyleEditor.h"
#include "../widgets/ToggleSwitch.h"
#include <QComboBox>
#include <QFrame>
#include <QFutureWatcher>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableWidget>
#include <QWidget>
#include <atomic>
#include <functional>
#include <optional>

// Gives .srt files that are already finished another style and exports them.
class RestylePanel : public QWidget {
  Q_OBJECT
public:
  explicit RestylePanel(std::function<SubtitleStyle()> settingsStyle,
                        QWidget *parent = nullptr);
  ~RestylePanel() override;

  // Adds .srt files and folders (scanned recursively).
  void addPaths(const QStringList &paths);
  bool isExporting() const { return m_exporting; }

public slots:
  void startExport();
  void cancelExport();

signals:
  void exportStarted();
  void exportFinished(const QString &summary, bool ok);

protected:
  void showEvent(QShowEvent *e) override;
  void dragEnterEvent(QDragEnterEvent *e) override;
  void dragLeaveEvent(QDragLeaveEvent *e) override;
  void dropEvent(QDropEvent *e) override;

private:
  enum Column { Number, Name, CueCount, Location, Video, Status };

  struct File {
    QString path;
    int cues = 0;
    QString sample; // a line for the preview
    QString video;
    int percent = -1; // below 0 until the export reaches this file
    std::optional<SubtitleRestyler::Outcome> outcome;
  };
  struct Step {
    int row = 0;
    int percent = 0;
    std::optional<SubtitleRestyler::Outcome> outcome;
  };

  void addFiles();
  void addFolder();
  void removeSelected();
  void clearAll();
  void chooseVideo(int row);
  void findVideos(const QString &alsoIn = QString());
  SubtitleRestyler::Format format() const;
  void onFormatChanged();
  void onStep(const Step &step);
  void onExportFinished();

  void refreshList();
  void refreshRow(int row);
  void updateActions();
  void updateSample();
  void showNotice(const QString &text, const QString &role = QString());
  void setDragActive(bool active);

  std::function<SubtitleStyle()> m_settingsStyle;
  bool m_styleLoaded = false;
  QList<File> m_files;

  // The export thread reads the flag; the destructor waits for it.
  std::atomic<bool> m_cancel{false};
  QFutureWatcher<Step> m_export;
  bool m_exporting = false;

  QLabel *m_countLabel;
  QPushButton *m_addFilesBtn;
  QPushButton *m_addFolderBtn;
  QPushButton *m_videoBtn;
  QPushButton *m_removeBtn;
  QPushButton *m_clearBtn;
  QStackedWidget *m_stack;
  QFrame *m_dropZone;
  QTableWidget *m_table;
  QFrame *m_styleCard;
  SubtitleStyleEditor *m_styleEditor;
  QFrame *m_exportCard;
  QComboBox *m_formatCombo;
  QLabel *m_formatHint;
  ToggleSwitch *m_phantomToggle;
  QWidget *m_replaceRow;
  ToggleSwitch *m_replaceToggle;
  QLabel *m_notice;
  QLabel *m_summaryLabel;
  QPushButton *m_cancelBtn;
  QPushButton *m_exportBtn;
};
