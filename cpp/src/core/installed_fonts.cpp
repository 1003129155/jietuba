#include "core/installed_fonts.h"
#include <QFontDatabase>
#include <QSet>
#include <algorithm>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dwrite_3.h>
#include <wrl/client.h>
#endif

namespace jietuba {
#ifdef Q_OS_WIN
namespace {
using Microsoft::WRL::ComPtr;

QString locale_string(IDWriteLocalizedStrings *names, const wchar_t *locale) {
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(names->FindLocaleName(locale, &index, &exists)) || !exists) return {};
    UINT32 length = 0;
    if (FAILED(names->GetStringLength(index, &length)) || length == 0) return {};
    std::wstring buffer(length + 1, L'\0');
    if (FAILED(names->GetString(index, buffer.data(), length + 1))) return {};
    return QString::fromWCharArray(buffer.c_str(), static_cast<qsizetype>(length));
}

// The collection, locales and GDI family names Qt's DirectWrite font database registers, so
// every name listed resolves. Qt registers each family under both its local and its English
// name; listing one per family keeps them from showing twice.
QList<FontFamilyName> direct_write_families() {
    QList<FontFamilyName> families;
    ComPtr<IDWriteFactory6> factory;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory6), reinterpret_cast<IUnknown **>(factory.GetAddressOf()))))
        return families;
    ComPtr<IDWriteFontCollection2> collection;
    if (FAILED(factory->GetSystemFontCollection(FALSE, DWRITE_FONT_FAMILY_MODEL_TYPOGRAPHIC, &collection))) return families;
    wchar_t locale[LOCALE_NAME_MAX_LENGTH];
    const bool has_locale = GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH) != 0;
    QSet<QString> seen;
    for (UINT32 i = 0; i < collection->GetFontFamilyCount(); ++i) {
        ComPtr<IDWriteFontFamily2> family;
        if (FAILED(collection->GetFontFamily(i, &family))) continue;
        for (UINT32 j = 0; j < family->GetFontCount(); ++j) {
            ComPtr<IDWriteFont> font;
            ComPtr<IDWriteLocalizedStrings> names;
            BOOL exists = FALSE;
            if (FAILED(family->GetFont(j, &font))
                || FAILED(font->GetInformationalStrings(DWRITE_INFORMATIONAL_STRING_WIN32_FAMILY_NAMES, &names, &exists)) || !exists)
                continue;
            const QString local = has_locale ? locale_string(names.Get(), locale) : QString();
            const QString english = locale_string(names.Get(), L"en-us");
            const QString name = !english.isEmpty() ? english : local;
            if (name.isEmpty() || seen.contains(name.toLower())) continue;
            seen.insert(name.toLower());
            families.append({!local.isEmpty() ? local : english, name});
        }
    }
    return families;
}
}
#endif

namespace {
QList<FontFamilyName> list_font_families() {
    QList<FontFamilyName> families;
    const auto known = QFontDatabase::families();
#ifdef Q_OS_WIN
    // Qt reads the installed fonts once, at startup, and cannot draw a font installed after
    // that; such a font is listed from the next start on.
    QSet<QString> qt_names;
    for (const auto &name : known) qt_names.insert(name.toLower());
    for (const auto &font : direct_write_families())
        if (qt_names.contains(font.family.toLower()) && qt_names.contains(font.display.toLower())) families.append(font);
#endif
    if (families.isEmpty()) {
        for (const auto &family : known)
            if (!QFontDatabase::isPrivateFamily(family)) families.append({family, family});
    }
    std::stable_sort(families.begin(), families.end(),
                     [](const FontFamilyName &a, const FontFamilyName &b) { return a.display.compare(b.display, Qt::CaseInsensitive) < 0; });
    return families;
}
}

QList<FontFamilyName> get_installed_font_families() {
    // Qt's font list does not change after startup, so this one is listed once; a font
    // removed meanwhile stays listed until the next start.
    static const auto families = list_font_families();
    return families;
}
}
