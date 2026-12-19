#include "PhantomLines.h"
#include <QRegularExpression>
#include <QStringList>

namespace {
// Matched against one sentence without spaces and punctuation, in lower case.
const char *kSignOffs =
    "(?:"
    // ご視聴ありがとうございました, 最後までご覧いただきありがとうございます
    "(?:本日は|本日も|今日は|今日も|最後まで|動画を|字幕)*(?:ご視聴|ご清聴|ご覧)"
    "(?:を)?(?:いただき|頂き|くださり|下さり|くださって|下さって)?(?:まして)?"
    "(?:本当に|誠に|どうも)?(?:ありがとう|有難う|有り難う)"
    "(?:ございました|ございます)?"
    // チャンネル登録と高評価をよろしくお願いします
    "|(?:ぜひ|是非|よろしければ)?(?:チャンネル登録|高評価)"
    "(?:や|と|も|を|は|チャンネル登録|高評価|ボタン|ぜひ|是非|どうぞ)*"
    "(?:よろしく)?(?:お願い)?(?:いたします|致します|します|してください)?"
    // また次の動画でお会いしましょう
    "|(?:それでは|では)?(?:また)?次(?:回)?の動画で(?:また)?お会いしましょう"
    "|次回(?:の動画)?(?:も|を)?お楽しみに"
    "|(?:thankyou|thanks)(?:so|very|much|all|everyone|guys)*forwatching"
    "(?:(?:this|the|my|our)?(?:video|videos|channel))?"
    "|(?:please|dontforgetto|and|like|share|comment)*subscribe"
    "(?:to(?:my|our|the)channel|formore(?:videos)?)?"
    "|(?:illsee|seeyou)(?:you)?(?:guys|all)?inthenext(?:video|one)"
    "|subtitlesbytheamaraorgcommunity"
    ")";
} // namespace

bool PhantomLines::isPhantom(const QString &text) {
  static const QRegularExpression sentenceEnd("[。．！？!?\\n]+|\\.(?=\\s|$)");
  static const QRegularExpression noise("[^\\p{L}\\p{N}]");
  static const QRegularExpression signOffs(
      "^" + QString::fromUtf8(kSignOffs) + "+$");
  bool found = false;
  for (const QString &part : text.split(sentenceEnd)) {
    const QString sentence = QString(part).remove(noise).toLower();
    if (sentence.isEmpty())
      continue;
    if (!signOffs.match(sentence).hasMatch())
      return false;
    found = true;
  }
  return found;
}

int PhantomLines::remove(QList<TranscriptSegment> &lines) {
  return int(lines.removeIf(
      [](const TranscriptSegment &line) { return isPhantom(line.text); }));
}
