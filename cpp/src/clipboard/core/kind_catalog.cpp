#include "clipboard/core/kind_catalog.h"
#include "clipboard/core/line_icons.h"
#include "clipboard/core/models.h"
#include "core/native.h"
#include <QJsonArray>
#include <QJsonDocument>

namespace jietuba::clipboard {
const QList<KindInfo> &kind_catalog() {
    static const QList<KindInfo> catalog = {
        {"text", "Text", line_icon("text")},
        {SUB_KIND_URL, "Link", line_icon("link")},
        {SUB_KIND_COLOR, "Color", line_icon("palette")},
        {SUB_KIND_PATH, "Path", line_icon("folder_open")},
        {"image", "Image", line_icon("image")},
        {"file", "File", line_icon("file")},
        {"file:image", nullptr, line_icon("image")},
        {"file:spreadsheet", nullptr, line_icon("table")},
        {"file:document", nullptr, line_icon("file")},
        {"file:presentation", nullptr, line_icon("file")},
        {"file:pdf", nullptr, line_icon("file")},
        {"file:markdown", nullptr, line_icon("text")},
        {"file:text", nullptr, line_icon("file")},
        {"file:archive", nullptr, line_icon("file")},
        {"file:audio", nullptr, line_icon("music")},
        {"file:video", nullptr, line_icon("video")},
        {"file:folder", nullptr, line_icon("folder")},
    };
    return catalog;
}

const KindInfo *find_kind(const QString &key) {
    for (const auto &kind : kind_catalog())
        if (kind.key == key) return &kind;
    return nullptr;
}

QList<const KindInfo *> offered_kinds() {
    QList<const KindInfo *> kinds;
    for (const auto &kind : kind_catalog())
        if (kind.label) kinds.append(&kind);
    return kinds;
}

QString kind_key(const QString &content_type, const QString &sub_kind) {
    if (sub_kind.isEmpty()) return content_type;
    return content_type == "file" ? "file:" + sub_kind : sub_kind;
}

QStringList native_filter_kinds() {
    QStringList kinds;
    char *json = jb_clipboard_filter_kinds();
    if (!json) return kinds;
    for (const auto &value : QJsonDocument::fromJson(json).array()) kinds.append(value.toString());
    jb_clipboard_text_free(json);
    return kinds;
}
}
