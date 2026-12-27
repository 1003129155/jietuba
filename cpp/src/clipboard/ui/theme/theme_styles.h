#pragma once
#include "clipboard/ui/theme/themes.h"
#include <QColor>
#include <QString>

namespace jietuba::clipboard {
// The object name the bar styles below select: the group bar, the filter bar and the bottom bar.
inline const QString BAR_OBJECT_NAME = QStringLiteral("clipboardBar");

// The text and icon size of the panel's menus. They follow the scale, but the text is never smaller than in the
// system's menus, whose size follows the display's own scale.
int menu_text_size();
int menu_icon_size();

// Text and icons on ThemeStyleGenerator::filled_accent().
inline const QString FILLED_INK = QStringLiteral("#FFFFFF");

// Style sheets of the clipboard popup from a theme. Sizes follow the toolbar and panel
// scale (1px lines stay 1px); the manage window uses the window scale and its own styles.
class ThemeStyleGenerator {
public:
    explicit ThemeStyleGenerator(const Theme &theme) : theme_(theme) {}
    // opacity 0-100, 0 opaque.
    QString generate_window_style(int opacity = 0) const;
    QString generate_list_widget_style(int opacity = 0) const;
    // The emoji page's scroll area: the list's scroll bar on a clear ground.
    QString generate_emoji_page_style() const;
    // The list's ground, which the emoji grid paints.
    QColor emoji_page_ground(int opacity = 0) const;
    QString generate_search_bar_style(int opacity = 0) const;
    QString generate_time_filter_bar_style(int opacity = 0) const;
    QString generate_quick_edit_style() const;
    QString generate_menu_style() const;
    // The rounded box around the search icon and field.
    QString generate_search_box_style(bool has_text = false) const;
    QString generate_clear_search_btn_style() const;
    QString generate_emoji_toggle_btn_style() const;
    // The funnel and the type buttons; filled with the accent while they filter.
    QString generate_filter_btn_style(bool filtering) const;
    QString generate_time_filter_date_edit_style() const;
    QString generate_time_filter_calendar_style() const;
    // The ground of the period button, which draws the rest itself.
    QString generate_time_filter_button_style(bool filtering) const;
    QString generate_menu_btn_style() const;
    // The accent as a ground for FILLED_INK: a darker colour of the theme where the accent itself is too light for it.
    QString filled_accent() const;
    // The lines between the list and the bars around it.
    QString divider_color() const;
    // The same, for painting.
    QColor divider() const;
    // "#RRGGBB" or "#RGB" -> "r, g, b".
    static QString hex_to_rgb(const QString &hex_color);

private:
    // The background alpha, 0-255, for an opacity of 0-100 where 0 is opaque.
    static int background_alpha(int opacity);
    // The same as alpha / 255 in text, for style sheets.
    static QString alpha_text(int opacity);
    // The slim vertical scroll bar the list and the emoji page share.
    QString scroll_bar_style() const;
    Theme theme_;
};
}
