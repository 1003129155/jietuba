#pragma once
#include "clipboard/ui/theme/themes.h"
#include <QAbstractButton>
#include <QFrame>
#include <QPoint>
#include <QString>
#include <QVariant>
#include <functional>

class QButtonGroup;
class QLabel;
class QPushButton;
class QSlider;

// The panel the gear at the bottom right of the clipboard window opens.
namespace jietuba::clipboard {
// Current values and callbacks; the window owns the state, the panel only builds UI.
struct SettingPanelOptions {
    std::function<QString(const char *)> tr;
    QString theme_name;
    int font_size = 0;
    QVariantList font_size_options;
    int window_opacity = 0;
    QVariantList opacity_options;
    int display_lines = 1;
    QString image_size = "small";
    QString preview_size = "small";
    bool close_after_paste = true;
    bool close_on_click_outside = true;
    bool no_activate = false;
    bool paste_with_html = true;
    std::function<void(const QString &)> on_set_theme;
    std::function<void(int)> on_set_font_size;
    std::function<void(int)> on_set_opacity;
    std::function<void(int)> on_set_display_lines;
    std::function<void(const QString &)> on_set_image_size;
    std::function<void(const QString &)> on_set_preview_size;
    std::function<void(bool)> on_toggle_close_after_paste;
    std::function<void(bool)> on_toggle_close_on_click_outside;
    std::function<void(bool)> on_toggle_no_activate;
    std::function<void(bool)> on_toggle_paste_html;
    // The three actions close the panel first.
    std::function<void()> on_add_item;
    std::function<void()> on_clear_history;
    std::function<void()> on_open_settings;
};

// A theme's two-tone chip; checked is the current theme.
class ThemeChip : public QAbstractButton {
    Q_OBJECT
public:
    ThemeChip(QString theme_name, QColor accent, QColor ground, QWidget *parent);
    const QString theme_name;
    QSize sizeHint() const override;
    void set_ring_colors(const QColor &ring, const QColor &outline);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QColor accent_, ground_, ring_, outline_;
};

// An on/off switch drawn in the clipboard theme's colors.
class PanelSwitch : public QAbstractButton {
    Q_OBJECT
public:
    explicit PanelSwitch(QWidget *parent);
    QSize sizeHint() const override;
    void set_colors(const QColor &on, const QColor &off);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QColor on_, off_;
};

// A full-width action row: icon, text and, for one that opens another window, a chevron.
class PanelActionButton : public QAbstractButton {
    Q_OBJECT
public:
    PanelActionButton(const QString &text, bool chevron, QWidget *parent);
    QSize sizeHint() const override;
    void set_colors(const QColor &text, const QColor &icon, const QColor &hover, const QColor &chevron);
    void set_icon_source(std::function<QIcon(const QColor &)> source);

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    bool chevron_ = false;
    bool hovered_ = false;
    QColor text_, icon_color_, hover_, chevron_color_;
    std::function<QIcon(const QColor &)> icon_source_;
};

// Looks the clipboard window adjusts while watching the list, two switches used mid-task, and the
// actions the menu had; everything else is in the settings window. Popped up above the gear, it
// closes on a click outside, Esc or one of its actions.
class SettingPanel : public QFrame {
    Q_OBJECT
public:
    SettingPanel(QWidget *parent, SettingPanelOptions options, const Theme &theme);
    // Above anchor (global), right edges aligned; below it when the screen has no room above.
    // A press on the anchor closes the panel without reaching the anchor, so its button does not reopen it.
    void popup_at(const QRect &anchor);
    void apply_theme(const Theme &theme);

    QList<ThemeChip *> theme_chips;
    QPushButton *font_smaller = nullptr;
    QPushButton *font_larger = nullptr;
    QLabel *font_value = nullptr;
    QSlider *opacity_slider = nullptr;
    QLabel *opacity_value = nullptr;
    QButtonGroup *lines_group = nullptr;
    QButtonGroup *image_group = nullptr;
    QButtonGroup *preview_group = nullptr;
    PanelSwitch *close_after_paste_switch = nullptr;
    PanelSwitch *close_on_click_outside_switch = nullptr;
    PanelSwitch *no_activate_switch = nullptr;
    PanelSwitch *paste_html_switch = nullptr;
    PanelActionButton *add_button = nullptr;
    PanelActionButton *clear_button = nullptr;
    PanelActionButton *settings_button = nullptr;
    // The row and switch labels, for the width checks.
    QList<QLabel *> labels;

signals:
    void closed();

protected:
    void hideEvent(QHideEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    QWidget *build_segments(const QStringList &texts, int checked, QButtonGroup **group);
    void step_font(int direction);
    void refresh_font_buttons();
    void run_action(const std::function<void()> &action);
    SettingPanelOptions options_;
    Theme theme_;
    QRect anchor_;
    QList<QFrame *> separators_;
    QList<QWidget *> tracks_;
};
}
