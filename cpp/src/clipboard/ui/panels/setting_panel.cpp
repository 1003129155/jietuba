#include "clipboard/ui/panels/setting_panel.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/theme.h"
#include "ui/motion.h"
#include <QButtonGroup>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QSlider>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>
#include <vector>

namespace jietuba::clipboard {
namespace {
// The width of every control in the appearance rows; seven theme chips fill it.
constexpr int CONTROL_WIDTH = 176;
constexpr int CHIP_BOX = 25;
constexpr int CHIP_DIAMETER = 17;
// Win11 rounds popups to 8 logical pixels whatever the scale; a larger drawn radius leaves a dark seam.
constexpr int PANEL_RADIUS = 8;

// The panel's colours, taken from the clipboard theme so all seven themes follow one rule.
struct PanelColors {
    QColor ground, border, label, text, faint, accent, picked_text;
    // The segments and the font stepper sit in a well a shade off the panel; the picked segment is raised out of it.
    QColor well, raised, slider_track, knob;
};

PanelColors colors_of(const Theme &theme) {
    const auto &c = theme.colors;
    const bool dark = QColor(c.bg_primary).lightness() < 128;
    PanelColors p;
    p.ground = QColor(c.bg_primary);
    p.border = QColor(c.border_primary);
    p.label = QColor(c.text_secondary);
    p.text = QColor(c.text_primary);
    p.faint = QColor(c.text_tertiary);
    p.accent = QColor(c.accent_primary);
    p.picked_text = dark ? QColor(Qt::white) : QColor(c.text_accent);
    p.well = dark ? p.ground.darker(125) : QColor(c.bg_tertiary);
    p.raised = dark ? QColor(c.bg_hover) : QColor(Qt::white);
    p.slider_track = dark ? QColor(c.bg_hover) : QColor(c.border_primary);
    p.knob = dark ? QColor("#45454A") : QColor(Qt::white);
    return p;
}

QString css(const QColor &color) { return color.name(QColor::HexArgb); }
}

ThemeChip::ThemeChip(QString name, QColor accent, QColor ground, QWidget *parent)
    : QAbstractButton(parent), theme_name(std::move(name)), accent_(std::move(accent)), ground_(std::move(ground)) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
    setAccessibleName(theme_name);
}

QSize ThemeChip::sizeHint() const { return {scaled(CHIP_BOX), scaled(CHIP_BOX)}; }

void ThemeChip::set_ring_colors(const QColor &ring, const QColor &outline) {
    ring_ = ring;
    outline_ = outline;
    update();
}

void ThemeChip::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const double diameter = scaled_f(CHIP_DIAMETER);
    const QPointF center = QRectF(rect()).center();
    const QRectF circle(center.x() - diameter / 2, center.y() - diameter / 2, diameter, diameter);
    QPainterPath disc;
    disc.addEllipse(circle);
    painter.fillPath(disc, ground_);
    // The theme's accent fills the upper left half.
    QPainterPath half;
    half.moveTo(circle.bottomLeft());
    half.lineTo(circle.topLeft());
    half.lineTo(circle.topRight());
    half.closeSubpath();
    painter.fillPath(disc.intersected(half), accent_);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(outline_, 1));
    painter.drawEllipse(circle.adjusted(0.5, 0.5, -0.5, -0.5));
    const bool hovered = underMouse() && !isChecked();
    if (isChecked() || hovered || hasFocus()) {
        const double ring = scaled_f(1.5);
        const double gap = scaled_f(2) + ring / 2;
        QColor color = ring_;
        if (hovered && !hasFocus()) color.setAlphaF(0.45);
        painter.setPen(QPen(color, ring));
        painter.drawEllipse(circle.adjusted(-gap, -gap, gap, gap));
    }
}

PanelSwitch::PanelSwitch(QWidget *parent) : QAbstractButton(parent) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
}

QSize PanelSwitch::sizeHint() const { return {scaled(32), scaled(16)}; }

void PanelSwitch::set_colors(const QColor &on, const QColor &off) {
    on_ = on;
    off_ = off;
    update();
}

void PanelSwitch::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const double height = scaled_f(16);
    const QRectF track(QRectF(rect()).center() - QPointF(scaled_f(16), height / 2), QSizeF(scaled_f(32), height));
    const double radius = height / 2;
    if (isChecked()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(on_);
        painter.drawRoundedRect(track, radius, radius);
        const double knob = scaled_f(10);
        painter.setBrush(Qt::white);
        painter.drawEllipse(QPointF(track.right() - radius, track.center().y()), knob / 2, knob / 2);
    } else {
        painter.setPen(QPen(off_, 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(track.adjusted(0.5, 0.5, -0.5, -0.5), radius - 0.5, radius - 0.5);
        const double knob = scaled_f(8);
        painter.setPen(Qt::NoPen);
        painter.setBrush(off_);
        painter.drawEllipse(QPointF(track.left() + radius, track.center().y()), knob / 2, knob / 2);
    }
    if (hasFocus()) {
        painter.setPen(QPen(on_, 1, Qt::DotLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    }
}

PanelActionButton::PanelActionButton(const QString &text, bool chevron, QWidget *parent) : QAbstractButton(parent), chevron_(chevron) {
    setText(text);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize PanelActionButton::sizeHint() const {
    const int chevron = chevron_ ? scaled(10) + scaled(12) : 0;
    return {scaled(8) + scaled(16) + scaled(10) + fontMetrics().horizontalAdvance(text()) + chevron + scaled(8), scaled(32)};
}

void PanelActionButton::set_colors(const QColor &text, const QColor &icon, const QColor &hover, const QColor &chevron) {
    text_ = text;
    icon_color_ = icon;
    hover_ = hover;
    chevron_color_ = chevron;
    update();
}

void PanelActionButton::set_icon_source(std::function<QIcon(const QColor &)> source) {
    icon_source_ = std::move(source);
    update();
}

void PanelActionButton::enterEvent(QEnterEvent *event) {
    hovered_ = true;
    update();
    QAbstractButton::enterEvent(event);
}

void PanelActionButton::leaveEvent(QEvent *event) {
    hovered_ = false;
    update();
    QAbstractButton::leaveEvent(event);
}

void PanelActionButton::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (hovered_ || hasFocus() || isDown()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(hover_);
        painter.drawRoundedRect(QRectF(rect()), scaled_f(4), scaled_f(4));
    }
    const int icon = scaled(16);
    int x = scaled(8);
    if (icon_source_) icon_source_(icon_color_).paint(&painter, QRect(x, (height() - icon) / 2, icon, icon));
    x += icon + scaled(10);
    const int right = width() - scaled(8) - (chevron_ ? scaled(12) + scaled(10) : 0);
    painter.setPen(text_);
    painter.drawText(QRect(x, 0, right - x, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
    if (chevron_) {
        const double arm = scaled_f(3.5);
        const QPointF tip(width() - scaled_f(8) - scaled_f(12) / 2 + arm / 2, height() / 2.0);
        painter.setPen(QPen(chevron_color_, scaled_f(1.4), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QList<QPointF>{tip + QPointF(-arm, -arm), tip, tip + QPointF(-arm, arm)});
    }
}

SettingPanel::SettingPanel(QWidget *parent, SettingPanelOptions options, const Theme &theme)
    : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint), options_(std::move(options)), theme_(theme) {
    setAttribute(Qt::WA_DeleteOnClose);
    setObjectName("clipboardSettingPanel");
    setProperty(motion::POPUP_FADE_PROPERTY, true);
    QFont panel_font = font();
    panel_font.setPixelSize(scaled(12));
    setFont(panel_font);
    const auto tr = [this](const char *text) { return options_.tr ? options_.tr(text) : QString::fromUtf8(text); };
    const int control_width = scaled(CONTROL_WIDTH);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, scaled(8), 0, scaled(6));
    root->setSpacing(0);
    auto add_separator = [this, root](int above, int below) {
        root->addSpacing(scaled(above));
        auto *line = new QFrame(this);
        line->setObjectName("panelSeparator");
        line->setFixedHeight(1);
        separators_ << line;
        root->addWidget(line);
        root->addSpacing(scaled(below));
    };

    auto *grid = new QGridLayout;
    grid->setContentsMargins(scaled(14), scaled(2), scaled(14), scaled(6));
    grid->setHorizontalSpacing(scaled(12));
    grid->setVerticalSpacing(0);
    grid->setColumnMinimumWidth(0, scaled(72));
    int row = 0;
    auto add_row = [&](const char *label_text, QWidget *control) {
        auto *label = new QLabel(tr(label_text), this);
        labels << label;
        grid->addWidget(label, row, 0, Qt::AlignVCenter | Qt::AlignLeft);
        grid->addWidget(control, row, 1, Qt::AlignVCenter | Qt::AlignRight);
        grid->setRowMinimumHeight(row, scaled(36));
        ++row;
    };

    auto *chips = new QWidget(this);
    chips->setFixedWidth(control_width);
    auto *chip_layout = new QHBoxLayout(chips);
    chip_layout->setContentsMargins(0, 0, 0, 0);
    chip_layout->setSpacing(0);
    auto *chip_group = new QButtonGroup(this);
    chip_layout->addStretch();
    for (const auto &[name, swatch] : PRESET_THEME_SWATCHES()) {
        auto *chip = new ThemeChip(name, QColor(swatch.first), QColor(swatch.second), chips);
        chip->setChecked(name == options_.theme_name);
        chip_group->addButton(chip);
        chip_layout->addWidget(chip);
        theme_chips << chip;
        connect(chip, &QAbstractButton::clicked, this, [this, name] {
            if (options_.on_set_theme) options_.on_set_theme(name);
            if (const Theme *picked = preset_theme(name)) apply_theme(*picked);
        });
    }
    add_row("Theme", chips);

    auto *stepper = new QFrame(this);
    stepper->setObjectName("panelWell");
    tracks_ << stepper;
    stepper->setFixedSize(control_width, scaled(28));
    auto *step_layout = new QHBoxLayout(stepper);
    step_layout->setContentsMargins(scaled(2), scaled(2), scaled(2), scaled(2));
    step_layout->setSpacing(0);
    font_smaller = new QPushButton("A", stepper);
    font_larger = new QPushButton("A", stepper);
    font_value = new QLabel(QString::number(options_.font_size), stepper);
    font_value->setObjectName("panelValue");
    font_value->setAlignment(Qt::AlignCenter);
    for (const auto &[button, pixels] : {std::pair{font_smaller, 11}, std::pair{font_larger, 16}}) {
        button->setObjectName("panelStep");
        button->setFixedSize(scaled(48), scaled(24));
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::TabFocus);
        QFont glyph = font();
        glyph.setPixelSize(scaled(pixels));
        button->setFont(glyph);
    }
    font_smaller->setToolTip(tr("Smaller Text"));
    font_larger->setToolTip(tr("Larger Text"));
    font_smaller->setAccessibleName(font_smaller->toolTip());
    font_larger->setAccessibleName(font_larger->toolTip());
    auto divider = [stepper] {
        auto *line = new QFrame(stepper);
        line->setObjectName("panelDivider");
        line->setFixedSize(1, scaled(14));
        return line;
    };
    step_layout->addWidget(font_smaller);
    step_layout->addWidget(divider());
    step_layout->addWidget(font_value, 1);
    step_layout->addWidget(divider());
    step_layout->addWidget(font_larger);
    connect(font_smaller, &QPushButton::clicked, this, [this] { step_font(-1); });
    connect(font_larger, &QPushButton::clicked, this, [this] { step_font(1); });
    refresh_font_buttons();
    add_row("Font Size", stepper);

    auto *opacity_row = new QWidget(this);
    opacity_row->setFixedWidth(control_width);
    auto *opacity_layout = new QHBoxLayout(opacity_row);
    opacity_layout->setContentsMargins(0, 0, 0, 0);
    opacity_layout->setSpacing(scaled(10));
    opacity_slider = new QSlider(Qt::Horizontal, opacity_row);
    opacity_slider->setFixedHeight(scaled(18));
    opacity_slider->setCursor(Qt::PointingHandCursor);
    opacity_slider->setFocusPolicy(Qt::TabFocus);
    opacity_slider->setRange(0, std::max(0, static_cast<int>(options_.opacity_options.size()) - 1));
    opacity_slider->setPageStep(1);
    // A value not in the list shows at the nearest stop.
    int nearest = 0;
    for (int index = 0; index < options_.opacity_options.size(); ++index)
        if (std::abs(options_.opacity_options[index].toInt() - options_.window_opacity) < std::abs(options_.opacity_options[nearest].toInt() - options_.window_opacity))
            nearest = index;
    opacity_slider->setValue(nearest);
    opacity_value = new QLabel(QString("%1%").arg(options_.window_opacity), opacity_row);
    opacity_value->setObjectName("panelValue");
    opacity_value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    opacity_value->setMinimumWidth(scaled(34));
    opacity_layout->addWidget(opacity_slider, 1);
    opacity_layout->addWidget(opacity_value);
    connect(opacity_slider, &QSlider::valueChanged, this, [this](int index) {
        if (index < 0 || index >= options_.opacity_options.size()) return;
        options_.window_opacity = options_.opacity_options[index].toInt();
        opacity_value->setText(QString("%1%").arg(options_.window_opacity));
        if (options_.on_set_opacity) options_.on_set_opacity(options_.window_opacity);
    });
    // The setting is how see-through the window is: 0 is opaque.
    add_row("Transparency", opacity_row);

    add_row("Lines", build_segments({"1", "2", "3", "4", "5"}, std::clamp(options_.display_lines, 1, 5) - 1, &lines_group));
    connect(lines_group, &QButtonGroup::idClicked, this, [this](int id) {
        if (options_.on_set_display_lines) options_.on_set_display_lines(id + 1);
    });

    static const QStringList size_keys{"small", "medium", "large"};
    const auto add_size_row = [&](const char *label, const QString &current, QButtonGroup **group, const std::function<void(const QString &)> &callback) {
        add_row(label, build_segments({tr("Small"), tr("Medium"), tr("Large")}, std::max(0, static_cast<int>(size_keys.indexOf(current))), group));
        connect(*group, &QButtonGroup::idClicked, this, [callback](int id) {
            if (callback) callback(size_keys.value(id));
        });
    };
    add_size_row("Image Size", options_.image_size, &image_group, options_.on_set_image_size);
    add_size_row("Preview Size", options_.preview_size, &preview_group, options_.on_set_preview_size);
    root->addLayout(grid);

    add_separator(2, 4);
    auto *switches = new QVBoxLayout;
    switches->setContentsMargins(scaled(14), 0, scaled(14), scaled(4));
    switches->setSpacing(0);
    auto add_switch = [&](const char *text, bool on, std::function<void(bool)> callback) {
        auto *line = new QWidget(this);
        line->setMinimumHeight(scaled(34));
        auto *layout = new QHBoxLayout(line);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(scaled(12));
        auto *label = new QLabel(tr(text), line);
        label->setObjectName("panelSwitchLabel");
        labels << label;
        auto *toggle = new PanelSwitch(line);
        toggle->setChecked(on);
        toggle->setAccessibleName(label->text());
        layout->addWidget(label, 1);
        layout->addWidget(toggle);
        switches->addWidget(line);
        connect(toggle, &QAbstractButton::toggled, this, [callback = std::move(callback)](bool checked) {
            if (callback) callback(checked);
        });
        return toggle;
    };
    close_after_paste_switch = add_switch("Close After Paste", options_.close_after_paste, options_.on_toggle_close_after_paste);
    close_on_click_outside_switch = add_switch("Close When Clicking Outside", options_.close_on_click_outside, options_.on_toggle_close_on_click_outside);
#ifdef Q_OS_WIN
    // On macOS the window never takes the program in front out of front.
    no_activate_switch = add_switch("Don't Take Focus", options_.no_activate, options_.on_toggle_no_activate);
#endif
    paste_html_switch = add_switch("Paste with Format", options_.paste_with_html, options_.on_toggle_paste_html);
    root->addLayout(switches);

    add_separator(0, 4);
    auto *actions = new QVBoxLayout;
    actions->setContentsMargins(scaled(6), 0, scaled(6), 0);
    actions->setSpacing(0);
    add_button = new PanelActionButton(tr("Add Content"), false, this);
    add_button->set_icon_source([](const QColor &color) { return tinted_icon(ResourceManager::get_icon_path("add.svg"), color.name()); });
    clear_button = new PanelActionButton(tr("Clear History"), false, this);
    clear_button->set_icon_source([](const QColor &color) { return tinted_icon(FluentIcon::Delete, color.name()); });
    settings_button = new PanelActionButton(tr("More Settings"), true, this);
    settings_button->set_icon_source([](const QColor &color) { return tinted_icon(FluentIcon::Setting, color.name()); });
    for (PanelActionButton *button : {add_button, clear_button, settings_button}) actions->addWidget(button);
    connect(add_button, &QAbstractButton::clicked, this, [this] { run_action(options_.on_add_item); });
    connect(clear_button, &QAbstractButton::clicked, this, [this] { run_action(options_.on_clear_history); });
    connect(settings_button, &QAbstractButton::clicked, this, [this] { run_action(options_.on_open_settings); });
    root->addLayout(actions);

    apply_theme(theme_);
}

QWidget *SettingPanel::build_segments(const QStringList &texts, int checked, QButtonGroup **group) {
    auto *well = new QFrame(this);
    well->setObjectName("panelWell");
    tracks_ << well;
    well->setFixedSize(scaled(CONTROL_WIDTH), scaled(28));
    auto *layout = new QHBoxLayout(well);
    layout->setContentsMargins(scaled(2), scaled(2), scaled(2), scaled(2));
    layout->setSpacing(scaled(2));
    *group = new QButtonGroup(this);
    for (int index = 0; index < texts.size(); ++index) {
        auto *segment = new QPushButton(texts[index], well);
        segment->setObjectName("panelSegment");
        segment->setCheckable(true);
        segment->setChecked(index == checked);
        segment->setCursor(Qt::PointingHandCursor);
        segment->setFocusPolicy(Qt::TabFocus);
        segment->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        segment->setFixedHeight(scaled(24));
        (*group)->addButton(segment, index);
        layout->addWidget(segment);
    }
    return well;
}

void SettingPanel::step_font(int direction) {
    QList<int> sizes;
    for (const QVariant &size : options_.font_size_options) sizes << size.toInt();
    std::sort(sizes.begin(), sizes.end());
    if (direction < 0) std::reverse(sizes.begin(), sizes.end());
    // From a size not in the list, the next listed one in that direction.
    const auto next = std::find_if(sizes.begin(), sizes.end(), [this, direction](int size) { return direction > 0 ? size > options_.font_size : size < options_.font_size; });
    if (next == sizes.end()) return;
    options_.font_size = *next;
    font_value->setText(QString::number(options_.font_size));
    refresh_font_buttons();
    if (options_.on_set_font_size) options_.on_set_font_size(options_.font_size);
}

void SettingPanel::refresh_font_buttons() {
    bool smaller = false, larger = false;
    for (const QVariant &size : options_.font_size_options) {
        smaller = smaller || size.toInt() < options_.font_size;
        larger = larger || size.toInt() > options_.font_size;
    }
    font_smaller->setEnabled(smaller);
    font_larger->setEnabled(larger);
}

void SettingPanel::run_action(const std::function<void()> &action) {
    // The panel is deleted later, so the copy outlives it.
    const auto run = action;
    close();
    if (run) run();
}

void SettingPanel::apply_theme(const Theme &theme) {
    theme_ = theme;
    const PanelColors c = colors_of(theme);
    // The window's own background fills the corners outside the drawn outline where Windows does not round them.
    QString sheet = R"(
        QFrame#clipboardSettingPanel { background: {ground}; }
        QLabel { color: {label}; background: transparent; }
        QLabel#panelSwitchLabel, QLabel#panelValue { color: {text}; }
        QFrame#panelWell { background: {well}; border: none; border-radius: {r6}px; }
        QFrame#panelSeparator, QFrame#panelDivider { background: {border}; border: none; }
        QPushButton#panelStep { background: transparent; border: none; border-radius: {r4}px; color: {text}; padding: 0; }
        QPushButton#panelStep:hover { background: {raised}; }
        QPushButton#panelStep:disabled { color: {faint}; }
        QPushButton#panelSegment { background: transparent; border: 1px solid transparent; border-radius: {r4}px; color: {label}; padding: 0; }
        QPushButton#panelSegment:hover:!checked { color: {text}; }
        QPushButton#panelSegment:checked { background: {raised}; border-color: {raised_edge}; color: {picked}; font-weight: 600; }
        QPushButton#panelStep:focus, QPushButton#panelSegment:focus { border: 1px dotted {accent}; }
        QSlider { background: transparent; }
        QSlider::groove:horizontal { height: {groove}px; background: {slider_track}; border-radius: {groove_r}px; }
        QSlider::sub-page:horizontal { background: {accent}; border-radius: {groove_r}px; }
        QSlider::handle:horizontal { width: {knob}px; height: {knob}px; margin: -{knob_margin}px 0; border-radius: {knob_r}px; border: 1px solid {knob_edge};
            background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 {accent}, stop:0.42 {accent}, stop:0.52 {knob_fill}, stop:1 {knob_fill}); }
    )";
    QColor raised_edge = c.text;
    raised_edge.setAlphaF(0.10);
    QColor knob_edge = c.text;
    knob_edge.setAlphaF(0.22);
    const int groove = scaled(4), knob = scaled(16);
    const std::vector<std::pair<QString, QString>> values{
        {"{ground}", css(c.ground)},     {"{label}", css(c.label)},       {"{text}", css(c.text)},          {"{well}", css(c.well)},
        {"{border}", css(c.border)},     {"{raised}", css(c.raised)},      {"{raised_edge}", css(raised_edge)},
        {"{faint}", css(c.faint)},       {"{picked}", css(c.picked_text)}, {"{accent}", css(c.accent)},
        {"{slider_track}", css(c.slider_track)}, {"{knob_fill}", css(c.knob)}, {"{knob_edge}", css(knob_edge)},
        {"{r6}", QString::number(scaled(6))}, {"{r4}", QString::number(scaled(4))},
        {"{groove}", QString::number(groove)}, {"{groove_r}", QString::number(groove / 2)},
        {"{knob}", QString::number(knob)}, {"{knob_margin}", QString::number((knob - groove) / 2)}, {"{knob_r}", QString::number(knob / 2)},
    };
    for (const auto &[key, value] : values) sheet.replace(key, value);
    setStyleSheet(sheet);
    QColor outline = c.text;
    outline.setAlphaF(0.18);
    for (ThemeChip *chip : theme_chips) chip->set_ring_colors(c.accent, outline);
    for (PanelSwitch *toggle : {close_after_paste_switch, close_on_click_outside_switch, no_activate_switch, paste_html_switch})
        if (toggle) toggle->set_colors(c.accent, c.label);
    QColor hover(theme.colors.bg_hover);
    for (PanelActionButton *button : {add_button, clear_button, settings_button})
        if (button) button->set_colors(c.text, c.label, hover, c.faint);
    update();
}

void SettingPanel::popup_at(const QRect &anchor) {
    anchor_ = anchor;
    adjustSize();
    QScreen *screen = QGuiApplication::screenAt(anchor.center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    const QRect available = screen ? screen->availableGeometry() : QRect(anchor.center() - QPoint(4000, 4000), QSize(8000, 8000));
    const int gap = scaled(6);
    int x = anchor.right() + 1 - width();
    int y = anchor.top() - gap - height();
    if (y < available.top()) y = anchor.bottom() + 1 + gap;
    x = std::clamp(x, available.left(), std::max(available.left(), available.right() + 1 - width()));
    y = std::clamp(y, available.top(), std::max(available.top(), available.bottom() + 1 - height()));
    move(x, y);
    show();
}

void SettingPanel::hideEvent(QHideEvent *event) {
    QFrame::hideEvent(event);
    emit closed();
}

void SettingPanel::mousePressEvent(QMouseEvent *event) {
    // Qt replays a press that closes a popup to the widget below; the anchor must not get this one.
    if (anchor_.contains(event->globalPosition().toPoint())) setAttribute(Qt::WA_NoMouseReplay);
    QFrame::mousePressEvent(event);
}

void SettingPanel::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const PanelColors c = colors_of(theme_);
    painter.setPen(QPen(c.border, 1));
    painter.setBrush(c.ground);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), PANEL_RADIUS, PANEL_RADIUS);
}
}
