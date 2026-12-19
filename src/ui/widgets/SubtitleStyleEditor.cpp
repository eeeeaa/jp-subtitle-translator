#include "SubtitleStyleEditor.h"
#include "../Theme.h"
#include "SubtitlePreview.h"
#include <QColorDialog>
#include <QFontComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>
#include <iterator>

namespace {
const struct {
  const char *label;
  int alignment;
} kPositions[] = {{"Bottom Center", 2}, {"Bottom Left", 1},
                  {"Bottom Right", 3},  {"Top Center", 8},
                  {"Top Left", 7},      {"Top Right", 9},
                  {"Center", 5},        {"Center Left", 4},
                  {"Center Right", 6}};
} // namespace

SubtitleStyleEditor::SubtitleStyleEditor(QWidget *parent) : QWidget(parent) {
  auto *split = new QHBoxLayout(this);
  split->setContentsMargins(0, 0, 0, 0);
  split->setSpacing(20);
  auto *form = new QVBoxLayout();
  form->setSpacing(12);

  m_fontCombo = new QFontComboBox(this);
  connect(m_fontCombo, &QFontComboBox::currentFontChanged, this,
          &SubtitleStyleEditor::onEdit);
  form->addLayout(Theme::formRow(this, "Font", m_fontCombo, true));

  m_sizeSpin = new QSpinBox(this);
  m_sizeSpin->setRange(8, 120);
  m_sizeSpin->setFixedWidth(100);
  connect(m_sizeSpin, &QSpinBox::valueChanged, this,
          &SubtitleStyleEditor::onEdit);
  form->addLayout(Theme::formRow(this, "Size", m_sizeSpin, false,
                                 "Font size on a 288-line canvas, as FFmpeg "
                                 "renders it. 16-22 suits most videos."));

  m_colorBtn = new QPushButton(this);
  m_colorBtn->setObjectName("colorSwatch");
  m_colorBtn->setFixedWidth(100);
  m_colorBtn->setCursor(Qt::PointingHandCursor);
  connect(m_colorBtn, &QPushButton::clicked, this,
          &SubtitleStyleEditor::pickColor);
  form->addLayout(Theme::formRow(this, "Color", m_colorBtn, false));

  m_outlineSpin = new QSpinBox(this);
  m_outlineSpin->setRange(0, 10);
  m_outlineSpin->setSuffix(" px");
  m_outlineSpin->setFixedWidth(100);
  connect(m_outlineSpin, &QSpinBox::valueChanged, this,
          &SubtitleStyleEditor::onEdit);
  form->addLayout(Theme::formRow(this, "Outline", m_outlineSpin, false,
                                 "Thickness of the black text outline."));

  m_alignCombo = new QComboBox(this);
  for (const auto &position : kPositions)
    m_alignCombo->addItem(position.label);
  connect(m_alignCombo, &QComboBox::currentIndexChanged, this,
          &SubtitleStyleEditor::onEdit);
  form->addLayout(Theme::formRow(this, "Position", m_alignCombo, true));
  form->addStretch();
  split->addLayout(form, 1);

  auto *previewCol = new QVBoxLayout();
  previewCol->setSpacing(6);
  m_preview = new SubtitlePreview(this);
  m_preview->setMinimumWidth(280);
  previewCol->addWidget(m_preview, 1);
  auto *hint = new QLabel("Preview of burned-in and .ass subtitles. Players "
                          "draw their own outline around an .srt.",
                          this);
  Theme::setRole(hint, "hint");
  hint->setAlignment(Qt::AlignCenter);
  hint->setWordWrap(true);
  previewCol->addWidget(hint);
  split->addLayout(previewCol, 1);

  setStyle({});
}

SubtitleStyle SubtitleStyleEditor::style() const {
  return {m_fontCombo->currentFont().family(), m_sizeSpin->value(), m_colorHex,
          m_outlineSpin->value(), alignmentAt(m_alignCombo->currentIndex())};
}

void SubtitleStyleEditor::setStyle(const SubtitleStyle &style) {
  m_loading = true;
  m_fontCombo->setCurrentFont(QFont(style.fontName));
  m_sizeSpin->setValue(style.fontSize);
  applyColor(QColor("#" + style.colorHex));
  m_outlineSpin->setValue(style.outline);
  m_alignCombo->setCurrentIndex(alignmentIndex(style.alignment));
  m_loading = false;
  onEdit();
}

void SubtitleStyleEditor::setSampleText(const QString &text) {
  m_preview->setText(text);
}

int SubtitleStyleEditor::alignmentIndex(int alignment) {
  const auto it =
      std::find_if(std::begin(kPositions), std::end(kPositions),
                   [&](const auto &p) { return p.alignment == alignment; });
  return it == std::end(kPositions) ? 0 : int(it - std::begin(kPositions));
}

int SubtitleStyleEditor::alignmentAt(int index) {
  return index >= 0 && index < int(std::size(kPositions))
             ? kPositions[index].alignment
             : kPositions[0].alignment;
}

void SubtitleStyleEditor::onEdit() {
  if (m_loading)
    return;
  m_preview->setStyle(style());
  emit changed();
}

void SubtitleStyleEditor::applyColor(const QColor &color) {
  if (!color.isValid())
    return;
  m_colorHex = color.name().remove('#').toUpper();
  const QString textCol = color.lightness() < 128 ? "#FFFFFF" : "#0E0E0E";
  m_colorBtn->setText("#" + m_colorHex);
  m_colorBtn->setStyleSheet(
      QString("QPushButton#colorSwatch { background-color:%1; color:%2; }")
          .arg(color.name(), textCol));
}

void SubtitleStyleEditor::pickColor() {
  const QColor color = QColorDialog::getColor(QColor("#" + m_colorHex), this,
                                              "Select Subtitle Color");
  if (color.isValid()) {
    applyColor(color);
    onEdit();
  }
}
