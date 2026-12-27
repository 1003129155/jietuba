#include "core/file_names.h"
#include "core/constants.h"
#include "settings/tool_settings.h"
#include <QRegularExpression>

namespace jietuba::file_names {
namespace {
const QRegularExpression &extension_pattern(int kind) {
    static const QRegularExpression media(R"(\.(png|jpe?g|bmp|webp|pdf|gif|mp4)$)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression document(R"(\.(pdf|docx|xlsx|csv)$)", QRegularExpression::CaseInsensitiveOption);
    return kind == Recognition || kind == ClipboardExport ? document : media;
}
// These two defaults used to be written in the interface language, and saving any rule stored them too.
bool is_translated_default(const QString &pattern, int kind) {
    static const QRegularExpression long_screenshot(QString::fromUtf8(
        R"(^(长截图|長截圖|スクロールキャプチャ|Long Screenshot|긴 스크린샷|스크롤 캡처|Снимок с прокруткой)_\{direction\}_\{time\}$)"));
    static const QRegularExpression recognition(QString::fromUtf8(
        R"(^(识别结果|辨識結果|認識結果|Recognition result|인식 결과|Результат распознавания)_\{time\}$)"));
    return (kind == LongScreenshot && pattern.contains(long_screenshot)) || (kind == Recognition && pattern.contains(recognition));
}
}
QStringList defaults() {
    return {"{time}", "pinned_{time}", "long_{direction}_{time}", "jietuba_gif_{time}", "recording_{time}_{ms}", "original",
            "collage_{time}", "recognition_{time}", "clipboard_export_{time}"};
}
QString problem(const QString &pattern, Kind kind) {
    if (pattern.trimmed().isEmpty()) return "Enter a file name.";
    if (pattern.size() > 120 || render(pattern, "long_horizontal").size() > 120) return "Too long: 120 characters at most.";
    if (pattern.contains(QRegularExpression(R"([<>:"/\\|?*\x00-\x1f])"))) return "These cannot be used: \\ / : * ? \" < > |";
    if (pattern.endsWith('.') || pattern.endsWith(' ')) return "It cannot end with a dot or a space.";
    auto literal = pattern;
    if (kind != OriginalSuffix) {
        literal.replace("{time}", "").replace("{ms}", "");
        if (kind == LongScreenshot) literal.replace("{prefix}", "").replace("{direction}", "");
    }
    if (literal.contains('{') || literal.contains('}')) return "Unknown variable in { }.";
    if (kind != OriginalSuffix && pattern.contains(extension_pattern(kind)))
        return "The extension is added by itself.";
    const auto name = render(pattern, "long");
    if (kind != OriginalSuffix && name.contains(QRegularExpression(R"(^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(\.|$))", QRegularExpression::CaseInsensitiveOption)))
        return ON_MAC ? "This name is reserved." : "Windows reserves this name.";
    return {};
}
QStringList load(ToolSettingsManager &config) {
    auto result = defaults();
    const auto saved = config.get_save_filename_patterns();
    for (int i = 0; i < result.size() && i < saved.size(); ++i) {
        auto pattern = saved[i];
        if (is_translated_default(pattern, i)) continue;
        if (i == LongScreenshot) pattern.replace("{prefix}", "long_{direction}");
        if (i != OriginalSuffix) pattern.remove(extension_pattern(i));
        if (problem(pattern, Kind(i)).isEmpty()) result[i] = pattern;
    }
    return result;
}
QString render(const QString &pattern, const QString &prefix, const QDateTime &time) {
    auto name = pattern;
    name.replace("{time}", time.toString("yyyyMMdd_HHmmss"));
    name.replace("{ms}", time.toString("zzz"));
    name.replace("{prefix}", prefix);
    name.replace("{direction}", prefix.section('_', -1));
    return name;
}
QString stem(ToolSettingsManager &config, Kind kind, const QString &prefix) { return render(load(config).at(kind), prefix); }
}
