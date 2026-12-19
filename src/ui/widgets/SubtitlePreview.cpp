#include "SubtitlePreview.h"
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QTextLayout>

SubtitlePreview::SubtitlePreview(QWidget *parent) : QWidget(parent) {
  setMinimumSize(240, 135);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
}

void SubtitlePreview::setStyle(const SubtitleStyle &style) {
  m_style = style;
  update();
}

void SubtitlePreview::setText(const QString &text) {
  m_text = text;
  update();
}

QSize SubtitlePreview::sizeHint() const { return QSize(480, 270); }

void SubtitlePreview::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);

  // Letterbox a 16:9 frame inside whatever space the layout gives us.
  QRectF frame = rect().adjusted(0, 0, -1, -1);
  const double fh = qMin(frame.height(), frame.width() * 9.0 / 16.0);
  const double fw = fh * 16.0 / 9.0;
  frame = QRectF(frame.center().x() - fw / 2, frame.center().y() - fh / 2,
                 fw, fh);

  QPainterPath clip;
  clip.addRoundedRect(frame, 6, 6);
  p.setClipPath(clip);

  // A dim "scene" so light and dark text colours are both judged fairly.
  QLinearGradient sky(frame.topLeft(), frame.bottomLeft());
  sky.setColorAt(0.0, QColor("#2B3A4A"));
  sky.setColorAt(0.6, QColor("#4A4038"));
  sky.setColorAt(1.0, QColor("#1E1A16"));
  p.fillRect(frame, sky);
  QPainterPath hills;
  hills.moveTo(frame.left(), frame.bottom());
  hills.cubicTo(frame.left() + fw * 0.25, frame.top() + fh * 0.55,
                frame.left() + fw * 0.55, frame.top() + fh * 0.85,
                frame.right(), frame.top() + fh * 0.6);
  hills.lineTo(frame.right(), frame.bottom());
  p.fillPath(hills, QColor(20, 18, 16, 180));

  // From here on one unit is one line of the 288-line canvas.
  const double scale = fh / 288.0;
  p.save();
  p.translate(frame.topLeft());
  p.scale(scale, scale);
  const double width = fw / scale;
  const double marginX = 10 * width / 384;
  const double marginY = 10;

  // libass fits the font's ascent plus descent, not its em, into the size.
  QFont font(m_style.fontName);
  font.setPixelSize(100);
  font.setHintingPreference(QFont::PreferNoHinting);
  const QFontMetricsF fm(font);
  const double lineHeight = m_style.fontSize;
  const double shrink = lineHeight / (fm.ascent() + fm.descent());

  QStringList lines;
  const QString text =
      m_text.isEmpty() ? "The quick brown fox jumps over the lazy dog" : m_text;
  for (const QString &paragraph : text.split('\n')) {
    QTextLayout layout(paragraph, font);
    layout.beginLayout();
    for (QTextLine line = layout.createLine(); line.isValid();
         line = layout.createLine()) {
      line.setLineWidth((width - 2 * marginX) / shrink);
      lines << paragraph.mid(line.textStart(), line.textLength()).trimmed();
    }
    layout.endLayout();
  }

  const int column = (m_style.alignment - 1) % 3; // left, centre, right
  const int row = (m_style.alignment - 1) / 3;    // bottom, middle, top
  const double blockHeight = lines.size() * lineHeight;
  double y = row == 0   ? 288 - marginY - blockHeight
             : row == 1 ? (288 - blockHeight) / 2
                        : marginY;
  QPainterPath path;
  for (const QString &line : std::as_const(lines)) {
    const double lineWidth = fm.horizontalAdvance(line) * shrink;
    const double x = column == 0   ? marginX
                     : column == 1 ? (width - lineWidth) / 2
                                   : width - marginX - lineWidth;
    QPainterPath glyphs;
    glyphs.addText(0, fm.ascent(), font, line);
    path.addPath(QTransform(shrink, 0, 0, shrink, x, y).map(glyphs));
    y += lineHeight;
  }
  path.setFillRule(Qt::WindingFill);

  if (m_style.outline > 0)
    p.strokePath(path, QPen(Qt::black, m_style.outline * 2.0, Qt::SolidLine,
                            Qt::RoundCap, Qt::RoundJoin));
  p.fillPath(path, QColor("#" + m_style.colorHex));
  p.restore();

  p.setClipping(false);
  p.setPen(QPen(QColor("#2A2A2A"), 1));
  p.setBrush(Qt::NoBrush);
  p.drawRoundedRect(frame, 6, 6);
}
