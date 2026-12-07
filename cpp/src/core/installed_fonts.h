#pragma once
#include <QList>
#include <QString>

namespace jietuba {
struct FontFamilyName {
    QString display;  // in the user's language when the font has such a name
    QString family;   // the English name when there is one; what settings store
};

// Every installed font family Qt can draw, once each, sorted by display name.
QList<FontFamilyName> get_installed_font_families();
}
