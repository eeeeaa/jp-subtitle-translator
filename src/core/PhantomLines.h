#pragma once
#include "TranscriptionEngine.h"
#include <QList>
#include <QString>

// Whisper was trained on web videos and fills silence and noise with their
// sign-offs, such as "Thanks for watching".
namespace PhantomLines {
// True when the whole line is sign-offs. A line that also says something else
// is kept.
bool isPhantom(const QString &text);

// Returns how many lines it removed. The others keep their index, because
// saved scene notes refer to it.
int remove(QList<TranscriptSegment> &lines);
} // namespace PhantomLines
