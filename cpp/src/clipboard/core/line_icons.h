#pragma once
#include <QString>
#include <QStringList>

// A group's icon is stored as text: an emoji, or "line:" and the name of a drawing in svg/group_icons.
namespace jietuba::clipboard {
QString line_icon(const char *name);
bool is_line_icon(const QString &icon);
// The ones the icon picker offers, in its order.
const QStringList &line_icons();
// The drawing's resource path; the folder's for a name this version does not know.
QString line_icon_path(const QString &icon);
}
