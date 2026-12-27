#include "tools/paint_settings_panel.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "ui/color_picker_button.h"
#include <QFile>

namespace jietuba {
namespace {
QIcon cached_icon(const QString &svg_name) { return ResourceManager::get_icon(ResourceManager::get_icon_path(svg_name)); }
}

void add_line_style_items(QComboBox *combo) {
    const std::pair<const char *, std::pair<const char *, const char *>> items[] = {
        {"solid", {"line_solid.svg", "──"}}, {"dashed", {"line_dash.svg", "- - -"}}, {"dashed_dense", {"line_dot.svg", "- -"}},
    };
    for (const auto &[data, icon_text] : items) {
        if (QFile::exists(ResourceManager::get_icon_path(icon_text.first))) combo->addItem(cached_icon(icon_text.first), "", data);
        else combo->addItem(QString::fromUtf8(icon_text.second), data);
    }
}

void refresh_line_style_icons(QComboBox *combo) {
    const auto look = panel_look(combo);
    if (!look.docked) return;
    const std::pair<const char *, const char *> icons[] = {{"solid", "line_solid.svg"}, {"dashed", "line_dash.svg"}, {"dashed_dense", "line_dot.svg"}};
    for (const auto &[data, icon] : icons)
        if (const int index = combo->findData(data); index >= 0) combo->setItemIcon(index, panel_icon(icon, look));
}

QString line_style_from_combo(QComboBox *combo) {
    auto style = combo->currentData().toString();
    if (style.isEmpty()) {
        // Without data, the fallback text identifies the style.
        style = combo->currentText();
        if (style == QString::fromUtf8("──")) style = "solid";
        else if (style == "- - -") style = "dashed";
        else if (style == "- -") style = "dashed_dense";
    }
    return style;
}

PaintSettingsPanel::PaintSettingsPanel(QWidget *parent) : BaseSettingsPanel(parent) { init_ui(); }

QString PaintSettingsPanel::build_stylesheet() const {
    return build_settings_panel_stylesheet(true, "1px", BASE_COMBO_WIDTH, BASE_COMBO_WIDTH, true, panel_look(this));
}

void PaintSettingsPanel::apply_scale_sizes() {
    BaseSettingsPanel::apply_scale_sizes();
    const int mode_btn = scaled(BASE_MODE_BTN), mode_icon = scaled(BASE_MODE_ICON);
    for (auto *btn : {freehand_btn, line_btn, rect_btn}) {
        btn->setFixedSize(mode_btn, mode_btn);
        btn->setIconSize(QSize(mode_icon, mode_icon));
    }
    mode_widget->layout()->setSpacing(scaled(2));
    line_style_combo->setIconSize(QSize(scaled(BASE_COMBO_WIDTH), scaled(BASE_COMBO_ICON_H)));
    refresh_line_style_icons(line_style_combo);
}

void PaintSettingsPanel::init_ui() {
    current_size = size_default();
    auto *layout = new PanelRowLayout(this);
    // Draw mode switch; tooltips and which buttons show follow the tool.
    mode_widget = new QWidget;
    auto *mode_layout = new QHBoxLayout(mode_widget);
    mode_layout->setContentsMargins(0, 0, 0, 0);
    mode_group = new QButtonGroup(this);
    mode_group->setExclusive(true);
    const auto make_mode_button = [&](const char *svg) {
        auto *btn = new QPushButton;
        btn->setCheckable(true);
        set_panel_icon(btn, QString::fromUtf8(svg));
        btn->setStyleSheet("QPushButton { padding: 0px; }");
        mode_group->addButton(btn);
        mode_layout->addWidget(btn);
        return btn;
    };
    freehand_btn = make_mode_button("自由线.svg");
    line_btn = make_mode_button("直线.svg");
    rect_btn = make_mode_button("方框.svg");
    layout->addWidget(mode_widget);
    // Line style.
    line_style_combo = new PillComboBox;
    line_style_combo->set_preview_painter(&paint_line_style_preview);
    add_line_style_items(line_style_combo);
    line_style_combo->setToolTip(tr_panel("Line Style"));
    line_style_combo->setMaxVisibleItems(10);
    layout->addWidget(line_style_combo);
    build_size_and_opacity(layout);
    // Separator and colours are hidden together when the spotlight borrows the panel.
    color_separator_ = make_separator();
    layout->addWidget(color_separator_);
    layout->addWidget(build_color_row());
    layout->addStretch();
    connect(mode_group, &QButtonGroup::buttonClicked, this, [this](QAbstractButton *) { on_draw_mode_clicked(); });
    connect(line_style_combo, &QComboBox::currentIndexChanged, this, [this](int) { on_line_style_changed(); });
    connect(size_spin, &StepperWidget::valueChanged, this, &PaintSettingsPanel::on_size_changed);
    connect(opacity_spin, &StepperWidget::valueChanged, this, &PaintSettingsPanel::on_opacity_changed);
    connect(color_picker_btn, &ColorPickerButton::color_changed, this, &PaintSettingsPanel::on_color_picked);
    build_extra_controls(layout);
    apply_scale();
    set_draw_mode_tool("pen");
}

void PaintSettingsPanel::on_line_style_changed() {
    const auto style = line_style_from_combo(line_style_combo);
    current_line_style = style;
    emit line_style_changed(style);
}

void PaintSettingsPanel::set_line_style(const QString &value) {
    if (value != "solid" && value != "dashed" && value != "dashed_dense") return;
    current_line_style = value;
    const int idx = line_style_combo->findData(value);
    if (idx >= 0) {
        line_style_combo->blockSignals(true);
        line_style_combo->setCurrentIndex(idx);
        line_style_combo->blockSignals(false);
    }
}

void PaintSettingsPanel::set_control_visible(QWidget *widget, bool visible) {
    if (!widget->isHidden() == visible) return;
    widget->setVisible(visible);
    adjustSize();
}

void PaintSettingsPanel::set_line_style_visible(bool visible) { set_control_visible(line_style_combo, visible); }
void PaintSettingsPanel::set_size_visible(bool visible) { set_control_visible(size_spin, visible); }
void PaintSettingsPanel::set_color_visible(bool visible) {
    set_control_visible(color_separator_, visible);
    set_control_visible(color_row_, visible);
}
void PaintSettingsPanel::set_draw_mode_tool(const QString &tool_id) {
    const bool pen = tool_id == "pen", highlighter = tool_id == "highlighter";
    freehand_btn->setToolTip(tr_panel(highlighter ? "Freehand Highlight" : "Freehand Line"));
    line_btn->setToolTip(tr_panel(highlighter ? "Straight Highlight" : "Straight Line"));
    rect_btn->setToolTip(tr_panel("Rect Highlight"));
    rect_allowed_ = highlighter;
    if (rect_btn->isHidden() == highlighter) {
        rect_btn->setVisible(highlighter);
        // The nested row's new width otherwise reaches the panel layout after adjustSize().
        mode_widget->updateGeometry();
        adjustSize();
    }
    set_control_visible(mode_widget, pen || highlighter);
    // The pen has no rect mode.
    set_draw_mode(current_draw_mode);
}

void PaintSettingsPanel::set_draw_mode(const QString &requested) {
    QPushButton *const buttons[] = {freehand_btn, line_btn, rect_btn};
    const char *const modes[] = {"freehand", "line", "rect"};
    const bool known = requested == "line" || (requested == "rect" && rect_allowed_);
    const QString mode = known ? requested : QString("freehand");
    current_draw_mode = mode;
    for (int i = 0; i < 3; ++i) {
        QSignalBlocker blocker(buttons[i]);
        buttons[i]->setChecked(mode == modes[i]);
    }
}

void PaintSettingsPanel::on_draw_mode_clicked() {
    current_draw_mode = line_btn->isChecked() ? "line" : rect_btn->isChecked() ? "rect" : "freehand";
    emit draw_mode_changed(current_draw_mode);
}
}
