#pragma once
#include "../../core/SubtitleStyle.h"
#include <QWidget>

// Mock 16:9 video frame showing how burned-in subtitles will look. Drawn on
// the 384x288 canvas the subtitles are written for, so it matches FFmpeg's
// output.
class SubtitlePreview : public QWidget {
  Q_OBJECT
public:
  explicit SubtitlePreview(QWidget *parent = nullptr);

  void setStyle(const SubtitleStyle &style);
  // Empty goes back to the built-in sentence.
  void setText(const QString &text);

  QSize sizeHint() const override;
  bool hasHeightForWidth() const override { return true; }
  int heightForWidth(int w) const override { return w * 9 / 16; }

protected:
  void paintEvent(QPaintEvent *) override;

private:
  SubtitleStyle m_style;
  QString m_text;
};
