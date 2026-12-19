#pragma once
#include <QString>

// How subtitles look, whether burned in, in an .ass file or in a styled .srt.
struct SubtitleStyle {
  QString fontName = "Arial";
  int fontSize = 16; // on a 288-line screen, the size SRT players count in
  QString colorHex = "FFFFFF"; // RRGGBB
  int outline = 1;
  int alignment = 2; // numpad position: 2 = bottom centre, 8 = top centre
};
