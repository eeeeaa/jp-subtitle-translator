#pragma once
#include "../../core/SubtitleStyle.h"
#include <QWidget>

class QComboBox;
class QFontComboBox;
class QPushButton;
class QSpinBox;
class SubtitlePreview;

// Font, size, colour, outline and position, with a live preview.
class SubtitleStyleEditor : public QWidget {
  Q_OBJECT
public:
  explicit SubtitleStyleEditor(QWidget *parent = nullptr);

  SubtitleStyle style() const;
  void setStyle(const SubtitleStyle &style);
  // Shown in the preview; empty goes back to the built-in sentence.
  void setSampleText(const QString &text);

  // The position as its place in the list, which is how it is saved.
  static int alignmentIndex(int alignment);
  static int alignmentAt(int index);

signals:
  void changed();

private:
  void onEdit();
  void applyColor(const QColor &color);
  void pickColor();

  QFontComboBox *m_fontCombo;
  QSpinBox *m_sizeSpin;
  QPushButton *m_colorBtn;
  QSpinBox *m_outlineSpin;
  QComboBox *m_alignCombo;
  SubtitlePreview *m_preview;
  QString m_colorHex;
  bool m_loading = false;
};
