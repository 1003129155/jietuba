#include "clipboard/core/line_icons.h"
#include "core/resource_manager.h"
#include <QFile>

namespace jietuba::clipboard {
namespace {
constexpr QLatin1StringView PREFIX("line:");

QString path_of(const QString &name) { return ResourceManager::get_icon_path("group_icons/" + name + ".svg"); }
}

QString line_icon(const char *name) { return PREFIX + QLatin1String(name); }

bool is_line_icon(const QString &icon) { return icon.startsWith(PREFIX); }

const QStringList &line_icons() {
    static const QStringList icons = [] {
        QStringList list;
        for (const char *name : {"folder",   "star",     "heart",    "bookmark", "tag",       "flag",   "bolt",  "link",  "image",    "text",
                                 "file",     "folder_open", "table", "palette",  "apps",      "eye_off", "lock", "key",   "code",     "terminal",
                                 "database", "globe",    "mail",     "chat",     "calendar",  "clock",  "checklist", "pencil", "book", "bulb",
                                 "user",     "briefcase", "home",    "cart",     "card",      "gift",   "music", "video", "coffee",   "paw"})
            list.append(line_icon(name));
        return list;
    }();
    return icons;
}

QString line_icon_path(const QString &icon) {
    const QString path = path_of(icon.mid(PREFIX.size()));
    return QFile::exists(path) ? path : path_of("folder");
}
}
