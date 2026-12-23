#include "gif/record_toolbar.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "gif/_widgets.h"
#include "gif/video_recorder.h"
#include "settings/tool_settings.h"
#include "tools/arrow_settings_panel.h"
#include "ui/base_settings_panel.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "tools/number_settings_panel.h"
#include "tools/paint_settings_panel.h"
#include "tools/shape_settings_panel.h"
#include "tools/text_settings_panel.h"
#include <QApplication>
#include <QCursor>
#include <QDialog>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>
#include <algorithm>
#include <set>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "GifRecordToolbar"); }

QString seconds_text(int seconds) {
    return seconds ? tr_text("{seconds} 秒").replace("{seconds}", QString::number(seconds)) : tr_text("无延迟");
}

// Drawing tool buttons: (tool_id, svg_file, tooltip).
struct DrawTool {
    const char *id;
    const char *svg;
    const char *tip;
};
const DrawTool DRAW_TOOLS[] = {
    {"pen", "画笔.svg", "画笔"},
    {"rect", "方框.svg", "矩形"},
    {"ellipse", "圆框.svg", "椭圆"},
    {"arrow", "箭头.svg", "箭头"},
    {"number", "序号.svg", "序号"},
    {"text", "文字.svg", "文字"},
    {"eraser", "橡皮.svg", "橡皮擦"},
};

// Without the decimals a whole number does not need.
class NumberBox : public DoubleSpinBox {
public:
    using DoubleSpinBox::DoubleSpinBox;
    QString textFromValue(double value) const override { return locale().toString(value, 'f', QLocale::FloatingPointShortest); }
};

class NumberDialog : public StandardDialog {
public:
    NumberDialog(QWidget *parent, const QString &title, double value, double low, double high, int decimals, const QString &unit)
        : StandardDialog(parent, title, QString()), box_(new NumberBox(this)) {
        label->hide();
        box_->setDecimals(decimals);
        box_->setRange(low, high);
        box_->setValue(value);
        box_->setSuffix(unit);
        content_layout()->addWidget(box_);
        connect(button_box->addButton(i18n_tr("OK", "StandardDialog"), QDialogButtonBox::AcceptRole), &QPushButton::clicked, this, &QDialog::accept);
        connect(button_box->addButton(i18n_tr("Cancel", "StandardDialog"), QDialogButtonBox::RejectRole), &QPushButton::clicked, this, &QDialog::reject);
        configure_dialog_controls(*this);
        box_->setFocus();
        box_->selectAll();
    }
    double value() const { return box_->value(); }
protected:
    // There is no other number to go on to, so Enter in it confirms.
    void keyPressEvent(QKeyEvent *event) override {
        if (focusWidget() == box_ && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)) accept();
        else StandardDialog::keyPressEvent(event);
    }
private:
    NumberBox *box_;
};

template <class Panel>
void prepare_panel(Panel *panel) {
    panel->setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    panel->setAttribute(Qt::WA_ShowWithoutActivating);
    panel->setFocusPolicy(Qt::NoFocus);
    set_keeps_front(*panel);
    set_above_topmost(*panel);
}
}

RecordToolbar::RecordToolbar(QWidget *parent) : QWidget(parent), config_(get_tool_settings_manager()) {
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    setFocusPolicy(Qt::NoFocus);
    set_keeps_front(*this);
    set_above_topmost(*this);

    mode_ = jietuba::get_recording_mode(config_);
    video_options_ = RecordingOptions::from_config(config_);
    const int delay = config_->get_recording_delay();
    const std::set<int> delays{0, 1, 2, 3, 5, 10};
    start_delay_ = delays.count(delay) ? delay : 0;

    build_ui();
    init_settings_panels();
    track_capture_exclusion(this);
    for (QWidget *panel : unique_panels()) track_capture_exclusion(panel);
    // Recomputes sizes on scale changes; the connection ends with this widget.
    connect(&get_ui_scale(), &UIScaleManager::scale_changed, this, &RecordToolbar::apply_scale);
}

// The panels are windows of their own without a parent, so the toolbar deletes them.
RecordToolbar::~RecordToolbar() {
    for (QWidget *panel : unique_panels()) delete panel;
}

// ── UI ──

QString RecordToolbar::time_label_qss() const {
    return QString("QPushButton { color: #596579; font-size: %1px; border: none; min-width: %2px; padding: %3px; }"
                   "QPushButton:hover { background: rgba(15,23,42,0.07); }")
        .arg(scaled(12))
        .arg(scaled(52))
        .arg(scaled(4));
}

void RecordToolbar::paintEvent(QPaintEvent *) { paint_rounded_panel(this); }

std::vector<QWidget *> RecordToolbar::unique_panels() const {
    std::vector<QWidget *> panels;
    for (QWidget *panel : std::initializer_list<QWidget *>{paint_panel, shape_panel, arrow_panel, number_panel, text_panel})
        if (panel) panels.push_back(panel);
    return panels;
}

bool RecordToolbar::owns_window(const QWidget *window) const {
    const auto panels = unique_panels();
    for (auto *widget = window; widget; widget = widget->parentWidget())
        if (widget == this || std::find(panels.begin(), panels.end(), widget) != panels.end()) return true;
    return false;
}

void RecordToolbar::apply_scale() {
    apply_scale_sizes();
    if (paint_panel) paint_panel->apply_scale();
    if (shape_panel) shape_panel->apply_scale();
    if (arrow_panel) arrow_panel->apply_scale();
    if (number_panel) number_panel->apply_scale();
    if (text_panel) text_panel->apply_scale();
    fit_contents();
    reposition_panels();
}

void RecordToolbar::set_button_icon(QPushButton *button, const QString &svg) {
    auto it = std::find_if(button_svgs_.begin(), button_svgs_.end(), [button](const auto &entry) { return entry.first == button; });
    if (it == button_svgs_.end()) button_svgs_.emplace_back(button, svg);
    else it->second = svg;
    button->setIcon(svg_icon(svg, scaled(BASE_ICON)));
}

// adjustSize() keeps a window within two thirds of the screen, where the buttons would overlap.
void RecordToolbar::fit_contents() {
    ensurePolished();
    resize(sizeHint());
}

void RecordToolbar::apply_scale_sizes() {
    setFixedHeight(scaled(BASE_HEIGHT));
    container_->setStyleSheet(toolbar_style());
    result_container_->setStyleSheet(toolbar_style());
    const int inset = python_floordiv(scaled(BASE_HEIGHT) - scaled(BASE_BTN_H), 2);
    row_layout_->setContentsMargins(scaled(8), inset, scaled(8), inset);
    row_layout_->setSpacing(scaled(6));

    const int btn_w = scaled(BASE_BTN_W), btn_h = scaled(BASE_BTN_H);
    const int icon_sz = scaled(BASE_ICON);
    for (const auto &[button, svg] : button_svgs_) {
        button->setFixedSize(btn_w, btn_h);
        button->setIconSize(QSize(icon_sz, icon_sz));
        button->setIcon(svg_icon(svg, icon_sz));
    }
    time_label_->setStyleSheet(time_label_qss());
    fps_btn_->apply_scale();
    quality_btn_->apply_scale();
    mode_btn_->apply_scale();
    for (auto *button : result_buttons_) {
        button->setMinimumHeight(btn_h);
        button->setStyleSheet(QString("padding: 0 %1px;").arg(scaled(9)));
    }
    result_layout_->setContentsMargins(scaled(12), inset, scaled(12), inset);
    result_layout_->setSpacing(scaled(8));
    result_label_->setStyleSheet(QString("color: #3e7960; font-size: %1px;").arg(scaled(12)));
    for (auto *sep : separators_) sep->setFixedSize(1, scaled(BASE_SEP_HEIGHT));
    const int handle_icon = scaled(BASE_HANDLE_ICON);
    move_handle_->setFixedSize(scaled(BASE_HANDLE_WIDTH), btn_h);
    move_handle_->setPixmap(svg_icon(QString::fromUtf8("移动窗口.svg"), handle_icon).pixmap(QSize(handle_icon, handle_icon)));
}

void RecordToolbar::build_ui() {
    container_ = new QWidget(this);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    // The two state rows alternate; the hidden result row must not widen the main row to another language's width.
    outer->setSizeConstraint(QLayout::SetNoConstraint);
    outer->addWidget(container_);

    auto *layout = new QHBoxLayout(container_);
    row_layout_ = layout;
    // Sizes are set together by apply_scale_sizes for the current scale.

    // Time and the main actions first. Settings buttons keep their place while recording to avoid misclicks.
    time_label_ = new QPushButton("00:00");
    time_label_->setToolTip(tr_text("录制延迟"));
    connect(time_label_, &QPushButton::clicked, this, &RecordToolbar::show_delay_menu);
    layout->addWidget(time_label_);

    // ── Left: recording control ──
    mode_btn_ = new ClickMenuButton({{"GIF", "gif"}, {"MP4", "mp4"}}, mode_ == "mp4" ? 1 : 0);
    mode_btn_->setToolTip(tr_text("录制格式"));
    connect(mode_btn_, &ClickMenuButton::option_selected, this, [this](const QVariant &value) { on_mode_selected(value.toString()); });
    layout->addWidget(mode_btn_);

    // Frame rate.
    QList<qint64> fps_options{5, 10, 16, 24, 48, 60};
    qint64 fps_default = 16;
    try {
        const auto options = config_->get_gif_fps_options().toList();
        fps_options.clear();
        for (const auto &value : options) fps_options.append(value.toLongLong());
        fps_default = config_->get_gif_fps();
    } catch (const std::exception &e) {
        log_exception(e, T("加载 GIF 帧率设置"));
        fps_options = {5, 10, 16, 24, 48, 60};
        fps_default = 16;
    }
    for (const auto value : fps_options) gif_fps_pairs_.emplace_back(QString("%1 fps").arg(value), value);
    int default_index = 0;
    for (int i = 0; i < static_cast<int>(gif_fps_pairs_.size()); ++i) {
        if (gif_fps_pairs_[i].second.toLongLong() == fps_default) {
            default_index = i;
            break;
        }
    }
    fps_btn_ = new ClickMenuButton(gif_fps_pairs_, default_index);
    // An old configuration may keep a removed frame rate; it falls back to the first item like the menu.
    gif_fps_ = gif_fps_pairs_[default_index].second.toInt();
    connect(fps_btn_, &ClickMenuButton::option_selected, this, &RecordToolbar::on_fps_selected);
    layout->addWidget(fps_btn_);

    // MP4 only; refresh_recording_options fills it.
    quality_btn_ = new ClickMenuButton({{QString(), QVariant()}});
    quality_btn_->setToolTip(tr_text("画质"));
    quality_btn_->detail = [this](const QVariant &value) {
        if (!value.isValid()) return QString();
        RecordingOptions options = video_options_;
        options.quality = static_cast<VideoQuality>(value.toInt());
        const double megabytes = options.bitrate_for(recorded_pixels(record_rect_)) * 60.0 / 8e6;
        return tr_text("{size} MB/分").replace("{size}", QString::number(qRound(megabytes)));
    };
    connect(quality_btn_, &ClickMenuButton::option_selected, this, &RecordToolbar::on_quality_selected);
    layout->addWidget(quality_btn_);

    // Record / stop.
    record_btn_ = new QPushButton;
    set_button_icon(record_btn_, QString::fromUtf8("开始录制.svg"));
    record_btn_->setToolTip(tr_text("开始录制"));
    connect(record_btn_, &QPushButton::clicked, this, &RecordToolbar::on_record_clicked);
    layout->addWidget(record_btn_);

    // Pause / resume.
    pause_btn_ = new QPushButton;
    set_button_icon(pause_btn_, QString::fromUtf8("暂停不可.svg"));
    pause_btn_->setToolTip(tr_text("暂停录制"));
    pause_btn_->setEnabled(false);
    connect(pause_btn_, &QPushButton::clicked, this, &RecordToolbar::on_pause_clicked);
    layout->addWidget(pause_btn_);

    audio_btn_ = new QPushButton;
    audio_btn_->setToolTip(tr_text("录制系统声音"));
    connect(audio_btn_, &QPushButton::clicked, this, &RecordToolbar::show_audio_menu);
    layout->addWidget(audio_btn_);
    cursor_btn_ = new QPushButton;
    cursor_btn_->setCheckable(true);
    set_button_icon(cursor_btn_, QString::fromUtf8("鼠标指针.svg"));
    cursor_btn_->setToolTip(tr_text("录制鼠标指针"));
    connect(cursor_btn_, &QPushButton::clicked, this, [this](bool checked) { save_quick_option(std::nullopt, checked); });
    layout->addWidget(cursor_btn_);

    auto add_separator = [this, layout] {
        auto *sep = new QWidget;
        set_own_style(sep, "background: rgba(15,23,42,0.12); border: none;");
        separators_.push_back(sep);
        layout->addWidget(sep);
    };
    add_separator();

    // ── Middle: drawing tools ──
    for (const auto &tool : DRAW_TOOLS) {
        auto *btn = new QPushButton;
        set_button_icon(btn, QString::fromUtf8(tool.svg));
        btn->setToolTip(tr_text(tool.tip));
        btn->setCheckable(true);
        const QString tool_id = tool.id;
        connect(btn, &QPushButton::clicked, this, [this, tool_id] { on_tool_clicked(tool_id); });
        layout->addWidget(btn);
        tool_buttons_.emplace_back(tool_id, btn);
    }

    add_separator();

    // ── Undo / redo ──
    undo_btn_ = new QPushButton;
    set_button_icon(undo_btn_, QString::fromUtf8("撤回.svg"));
    undo_btn_->setToolTip(tr_text("撤销"));
    connect(undo_btn_, &QPushButton::clicked, this, &RecordToolbar::undo_requested);
    layout->addWidget(undo_btn_);

    redo_btn_ = new QPushButton;
    set_button_icon(redo_btn_, QString::fromUtf8("复原.svg"));
    redo_btn_->setToolTip(tr_text("重做"));
    connect(redo_btn_, &QPushButton::clicked, this, &RecordToolbar::redo_requested);
    layout->addWidget(redo_btn_);

    // ── Right: drag + close ──
    layout->addStretch();

    move_handle_ = new QLabel;
    move_handle_->setAlignment(Qt::AlignCenter);
    set_own_style(move_handle_, "background: transparent; border: none;");
    move_handle_->setCursor(QCursor(Qt::SizeAllCursor));
    move_handle_->installEventFilter(this);
    layout->addWidget(move_handle_);

    close_btn_ = new QPushButton;
    set_button_icon(close_btn_, QString::fromUtf8("结束截图.svg"));
    close_btn_->setToolTip(tr_text("关闭"));
    connect(close_btn_, &QPushButton::clicked, this, &RecordToolbar::close_requested);
    layout->addWidget(close_btn_);

    result_container_ = new QWidget(this);
    result_layout_ = new QHBoxLayout(result_container_);
    result_layout_->setContentsMargins(scaled(12), scaled(6), scaled(12), scaled(6));
    result_layout_->setSpacing(scaled(8));
    result_label_ = new QLabel(tr_text("视频已保存"));
    result_layout_->addWidget(result_label_);
    const std::pair<const char *, void (RecordToolbar::*)()> result_actions[] = {
        {"播放视频", &RecordToolbar::video_open_requested},
        {"打开文件夹", &RecordToolbar::video_folder_requested},
        {"复制文件", &RecordToolbar::video_copy_requested},
        {"重新录制", &RecordToolbar::video_rerecord_requested},
    };
    for (const auto &[text, signal] : result_actions) {
        auto *button = new QPushButton(tr_text(text));
        button->setStyleSheet(QString("padding: 0 %1px;").arg(scaled(9)));
        connect(button, &QPushButton::clicked, this, signal);
        result_buttons_.push_back(button);
        result_layout_->addWidget(button);
    }
    auto *result_close = new QPushButton;
    set_button_icon(result_close, QString::fromUtf8("结束截图.svg"));
    result_close->setToolTip(tr_text("关闭"));
    connect(result_close, &QPushButton::clicked, this, &RecordToolbar::close_requested);
    result_layout_->addWidget(result_close);
    outer->addWidget(result_container_);
    result_container_->hide();

    refresh_recording_options();

    apply_scale_sizes();
    fit_contents();
}

// ── Settings panels ──

void RecordToolbar::init_settings_panels() {
    paint_panel = new PaintSettingsPanel;
    prepare_panel(paint_panel);
    connect(paint_panel, &BaseSettingsPanel::color_changed, this, &RecordToolbar::color_changed);
    connect(paint_panel, &BaseSettingsPanel::size_changed, this, &RecordToolbar::width_changed);
    connect(paint_panel, &BaseSettingsPanel::opacity_changed, this, &RecordToolbar::opacity_changed);
    connect(paint_panel, &PaintSettingsPanel::line_style_changed, this, &RecordToolbar::on_line_style_changed);
    connect(paint_panel, &PaintSettingsPanel::draw_mode_changed, this, &RecordToolbar::on_draw_mode_changed);
    paint_panel->hide();

    // Rectangle and ellipse.
    shape_panel = new ShapeSettingsPanel;
    prepare_panel(shape_panel);
    connect(shape_panel, &BaseSettingsPanel::color_changed, this, &RecordToolbar::color_changed);
    connect(shape_panel, &BaseSettingsPanel::size_changed, this, &RecordToolbar::width_changed);
    connect(shape_panel, &BaseSettingsPanel::opacity_changed, this, &RecordToolbar::opacity_changed);
    connect(shape_panel, &ShapeSettingsPanel::line_style_changed, this, &RecordToolbar::on_line_style_changed);
    shape_panel->hide();

    arrow_panel = new ArrowSettingsPanel;
    prepare_panel(arrow_panel);
    connect(arrow_panel, &ArrowSettingsPanel::color_changed, this, &RecordToolbar::color_changed);
    connect(arrow_panel, &ArrowSettingsPanel::size_changed, this, &RecordToolbar::width_changed);
    connect(arrow_panel, &ArrowSettingsPanel::opacity_changed, this, &RecordToolbar::opacity_changed);
    connect(arrow_panel, &ArrowSettingsPanel::arrow_style_changed, this, &RecordToolbar::on_arrow_style_changed);
    connect(arrow_panel, &ArrowSettingsPanel::draw_mode_changed, this, &RecordToolbar::on_arrow_draw_mode_changed);
    arrow_panel->hide();

    number_panel = new NumberSettingsPanel;
    prepare_panel(number_panel);
    connect(number_panel, &BaseSettingsPanel::color_changed, this, &RecordToolbar::color_changed);
    connect(number_panel, &BaseSettingsPanel::size_changed, this, &RecordToolbar::width_changed);
    connect(number_panel, &BaseSettingsPanel::opacity_changed, this, &RecordToolbar::opacity_changed);
    connect(number_panel, &NumberSettingsPanel::next_number_changed, this, &RecordToolbar::number_next_changed);
    connect(number_panel, &NumberSettingsPanel::style_changed, this, &RecordToolbar::number_style_changed);
    number_panel->hide();

    text_panel = new TextSettingsPanel;
    prepare_panel(text_panel);
    connect(text_panel, &TextSettingsPanel::color_changed, this, &RecordToolbar::color_changed);
    connect(text_panel, &TextSettingsPanel::font_changed, this, &RecordToolbar::on_text_font_changed);
    connect(text_panel, &TextSettingsPanel::background_changed, this, &RecordToolbar::on_text_background_changed);
    connect(text_panel, &TextSettingsPanel::outline_changed, this, &RecordToolbar::on_text_outline_changed);
    connect(text_panel, &TextSettingsPanel::shadow_changed, this, &RecordToolbar::on_text_shadow_changed);
    text_panel->hide();

    // Hover popups open away from the toolbar.
    for (QWidget *panel : unique_panels()) panel->setProperty("owner_toolbar", QVariant::fromValue<QWidget *>(this));
    panel_map_ = {
        {"pen", paint_panel},
        {"rect", shape_panel},
        {"ellipse", shape_panel},
        {"arrow", arrow_panel},
        {"number", number_panel},
        {"text", text_panel},
    };
}

void RecordToolbar::on_arrow_style_changed(const QString &style) {
    try {
        config_->update_settings("arrow", {{"arrow_style", style}});
    } catch (const std::exception &e) {
        log_exception(e, T("保存箭头样式"));
    }
    emit arrow_style_changed(style);
}

// The recording layer's pen reads the same setting as the capture's.
void RecordToolbar::on_draw_mode_changed(const QString &mode) {
    try {
        config_->update_settings("pen", {{"draw_mode", mode}});
    } catch (const std::exception &e) {
        log_exception(e, T("保存画法"));
    }
}

void RecordToolbar::on_arrow_draw_mode_changed(const QString &mode) {
    try {
        config_->update_settings("arrow", {{"draw_mode", mode}});
    } catch (const std::exception &e) {
        log_exception(e, T("保存画法"));
    }
}

void RecordToolbar::on_line_style_changed(const QString &style) {
    if (!temporary_edit_active) {
        try {
            const QString tool_id = current_tool_.value_or("pen");
            if (tool_id == "rect" || tool_id == "ellipse") config_->update_settings(tool_id, {{"line_style", style}});
            else if (tool_id == "pen") config_->update_settings("pen", {{"line_style", style}});
        } catch (const std::exception &e) {
            log_exception(e, T("保存线条样式"));
        }
    }
    emit line_style_changed(style);
}

void RecordToolbar::on_text_font_changed(const QFont &font) {
    TextSettingsPanel::save_font_to_config(font);
    emit font_changed(font);
}

void RecordToolbar::on_text_background_changed(bool enabled, const QColor &color, int opacity) {
    TextSettingsPanel::save_background_to_config(enabled, color, opacity);
    emit background_changed(enabled, color, opacity);
}

void RecordToolbar::on_text_outline_changed(bool enabled, const QColor &color, double width) {
    TextSettingsPanel::save_outline_to_config(enabled, color, width);
    emit outline_changed(enabled, color, width);
}

void RecordToolbar::on_text_shadow_changed(bool enabled, const QColor &color) {
    TextSettingsPanel::save_shadow_to_config(enabled, color);
    emit shadow_changed(enabled, color);
}

// ── Panel placement ──

void RecordToolbar::set_toolbar_side(bool below) {
    toolbar_below_record_rect_ = below;
    fps_btn_->popup_below = below;
    quality_btn_->popup_below = below;
    mode_btn_->popup_below = below;
}

void RecordToolbar::position_panel(QWidget *panel) {
    const QPoint tb_pos = mapToGlobal(QPoint(0, 0));
    const int tb_w = width();
    const int tb_h = height();
    const int panel_w = panel->sizeHint().width();
    const int panel_h = panel->sizeHint().height();
    const int gap = scaled(4);

    // The screen under the toolbar, not always the primary one.
    QScreen *screen = QApplication::screenAt(tb_pos);
    if (!screen) screen = QApplication::primaryScreen();
    const QRect screen_rect = screen->geometry();

    // Panels reuse the side the toolbar already chose, as in the screenshot toolbar.
    int y;
    if (toolbar_below_record_rect_) {
        const int y_below = tb_pos.y() + tb_h + gap;
        const int y_above = tb_pos.y() - panel_h - gap;
        if (y_below + panel_h <= screen_rect.bottom()) y = y_below;
        else if (y_above >= screen_rect.top()) y = y_above;
        else y = screen_rect.bottom() - panel_h;
    } else {
        const int y_above = tb_pos.y() - panel_h - gap;
        const int y_below = tb_pos.y() + tb_h + gap;
        if (y_above >= screen_rect.top()) y = y_above;
        else if (y_below + panel_h <= screen_rect.bottom()) y = y_below;
        else y = screen_rect.top();
    }
    y = std::max(screen_rect.top(), std::min(y, screen_rect.bottom() - panel_h));

    // Centred on the toolbar and kept on the current screen.
    int x = tb_pos.x() + python_floordiv(tb_w - panel_w, 2);
    x = std::max(screen_rect.left(), std::min(x, screen_rect.right() - panel_w));
    panel->move(x, y);
}

void RecordToolbar::show_panel_for_tool(const QString &tool_id) {
    close_option_menu();
    // The panel that stays is not hidden first: a separate top-level window hidden and shown again flickers.
    QWidget *panel = panel_map_.value(tool_id);
    for (auto *other : unique_panels())
        if (other != panel) other->hide();
    if (!panel) return;
    refill_panel_from_settings(tool_id);
    panel->show();
    raise_in_place(*panel);
    position_panel(panel);
}

void RecordToolbar::raise_with_panels() {
    for (const auto &window : capture_tracked_)
        if (window && window->isVisible()) raise_in_place(*window);
}

void RecordToolbar::hide_all_panels() {
    close_option_menu();
    for (auto *panel : unique_panels()) panel->hide();
}

void RecordToolbar::reposition_panels() {
    for (auto *panel : unique_panels())
        if (panel->isVisible()) position_panel(panel);
}

int RecordToolbar::get_max_panel_height() const {
    const int gap = scaled(4);
    int max_h = 0;
    for (auto *panel : unique_panels()) max_h = std::max(max_h, panel->sizeHint().height());
    return max_h ? max_h + gap : 0;
}

// ── Drawing tools ──

void RecordToolbar::on_tool_clicked(const QString &tool_id) {
    // Clicking the same tool again deselects it and returns to pass-through.
    select_tool(current_tool_ == tool_id ? QString("cursor") : tool_id);
}

bool RecordToolbar::select_tool(const QString &tool_id) {
    if (tool_id == "cursor") {
        current_tool_.reset();
        update_tool_checked();
        hide_all_panels();
        emit deactivate_requested();
        return true;
    }
    if (std::none_of(tool_buttons_.begin(), tool_buttons_.end(), [&tool_id](const auto &entry) { return entry.first == tool_id; })) return false;
    if (current_tool_ == tool_id) return true;
    current_tool_ = tool_id;
    update_tool_checked();
    // The window activates the tool and then shows its panel.
    emit tool_selected(tool_id);
    return true;
}

void RecordToolbar::update_tool_checked() {
    for (const auto &[tid, btn] : tool_buttons_) btn->setChecked(current_tool_ == tid);
}

void RecordToolbar::highlight_tool(const std::optional<QString> &tool_id) {
    current_tool_ = tool_id && !tool_id->isEmpty() ? tool_id : std::nullopt;
    update_tool_checked();
    if (!current_tool_) hide_all_panels();
}

void RecordToolbar::restore_active_tool_state(const QString &tool_id, const ToolContext *ctx, QGraphicsScene *scene) {
    set_temporary_edit_active(false);
    if (current_tool_ != tool_id) {
        hide_all_panels();
        return;
    }
    if (ctx) show_style(tool_id, *ctx, scene);
    show_panel_for_tool(tool_id);
}

// ── External API ──

void RecordToolbar::set_elapsed(double seconds) {
    const int whole = static_cast<int>(seconds);
    time_label_->setText(QString("%1:%2").arg(whole / 60, 2, 10, QChar('0')).arg(whole % 60, 2, 10, QChar('0')));
}

void RecordToolbar::reset_state() {
    recording_ = false;
    paused_ = false;
    current_tool_.reset();
    update_tool_checked();
    hide_all_panels();
    result_container_->hide();
    container_->show();
    time_label_->setEnabled(true);
    set_button_icon(record_btn_, QString::fromUtf8("开始录制.svg"));
    record_btn_->setToolTip(tr_text("开始录制"));
    pause_btn_->setEnabled(false);
    set_button_icon(pause_btn_, QString::fromUtf8("暂停不可.svg"));
    pause_btn_->setToolTip(tr_text("暂停录制"));
    fps_btn_->set_enabled(true);
    mode_btn_->set_enabled(true);
    quality_btn_->set_enabled(true);
    audio_btn_->setEnabled(true);
    cursor_btn_->setEnabled(true);
    record_btn_->setEnabled(true);
    move_handle_->setEnabled(true);
    move_handle_->setCursor(QCursor(Qt::SizeAllCursor));
    move_handle_->setToolTip("");
    time_label_->setText("00:00");
    time_label_->setStyleSheet(time_label_qss());
    fit_contents();
}

void RecordToolbar::close_option_menu() {
    if (option_menu_) option_menu_->close();
}

void RecordToolbar::popup_options(QMenu *menu, QWidget *anchor) {
    hide_all_panels();
    option_menu_ = menu;
    connect(menu, &QMenu::aboutToHide, this, [this] { option_menu_ = nullptr; });
    popup_menu(menu, anchor, toolbar_below_record_rect_);
}

void RecordToolbar::show_delay_menu() {
    if (!time_label_->isEnabled()) return;
    auto *menu = new QMenu(this);
    menu->addSection(tr_text("录制延迟"));
    for (int seconds : {0, 1, 2, 3, 5, 10}) {
        auto *action = menu->addAction(seconds_text(seconds));
        action->setCheckable(true);
        action->setChecked(start_delay_ == seconds);
        connect(action, &QAction::triggered, this, [this, seconds] { set_start_delay(seconds); });
    }
    popup_options(menu, time_label_);
}

void RecordToolbar::set_start_delay(int seconds) {
    start_delay_ = seconds;
    config_->set_recording_delay(seconds);
    time_label_->setToolTip(tr_text("录制延迟") + ": " + seconds_text(seconds));
}

void RecordToolbar::show_audio_menu() {
    if (!audio_btn_->isEnabled() || mode_ != "mp4") return;
    auto *menu = new QMenu(this);
    auto *action = menu->addAction(tr_text("录制系统声音"));
    action->setCheckable(true);
    action->setChecked(video_options_.system_audio);
    connect(action, &QAction::triggered, this, [this](bool checked) { save_quick_option(checked, std::nullopt); });
    menu->addSeparator();
    menu->addAction(tr_text("系统声音不包含麦克风"))->setEnabled(false);
    popup_options(menu, audio_btn_);
}

void RecordToolbar::save_quick_option(std::optional<bool> system_audio, std::optional<bool> cursor) {
    if (system_audio) video_options_.system_audio = *system_audio;
    if (cursor) video_options_.cursor = *cursor;
    video_options_.save_to_config(config_);
    refresh_recording_options();
}

void RecordToolbar::show_video_result(const QString &path) {
    hide_all_panels();
    result_label_->setText(tr_text("视频已保存"));
    result_label_->setToolTip(path);
    result_buttons_[2]->setText(tr_text("复制文件"));
    container_->hide();
    result_container_->show();
    fit_contents();
}

void RecordToolbar::show_video_copied() { result_buttons_[2]->setText(tr_text("已复制")); }

void RecordToolbar::set_busy(const QString &text, bool allow_stop) {
    close_option_menu();
    time_label_->setEnabled(false);
    record_btn_->setEnabled(allow_stop);
    pause_btn_->setEnabled(false);
    fps_btn_->set_enabled(false);
    mode_btn_->set_enabled(false);
    quality_btn_->set_enabled(false);
    audio_btn_->setEnabled(false);
    cursor_btn_->setEnabled(false);
    move_handle_->setEnabled(false);
    time_label_->setText(text);
}

void RecordToolbar::set_video_ready() {
    recording_ = true;
    record_btn_->setEnabled(true);
    pause_btn_->setEnabled(true);
    set_button_icon(pause_btn_, QString::fromUtf8("暂停录制.svg"));
    set_button_icon(record_btn_, QString::fromUtf8("结束录制.svg"));
    record_btn_->setToolTip(tr_text("停止录制"));
    time_label_->setText("00:00");
}

void RecordToolbar::set_video_paused(bool paused) {
    paused_ = paused;
    record_btn_->setEnabled(true);
    pause_btn_->setEnabled(true);
    set_button_icon(pause_btn_, QString::fromUtf8(paused ? "重开录制.svg" : "暂停录制.svg"));
    pause_btn_->setToolTip(paused ? tr_text("恢复录制") : tr_text("暂停录制"));
}

void RecordToolbar::on_mode_selected(const QString &mode) {
    // Choosing the current format again does not release the GIF session, keeping a pending hand-back.
    if (mode == mode_) return;
    mode_ = mode;
    set_recording_mode(config_, mode);
    refresh_recording_options();
    emit mode_changed(mode);
}

void RecordToolbar::refresh_recording_options() {
    std::vector<std::pair<QString, QVariant>> pairs;
    QVariant current;
    if (mode_ == "mp4") {
        std::set<int> values{15, 24, 30, 48, 60, video_options_.fps};
        for (int value : values) pairs.emplace_back(QString("%1 fps").arg(value), value);
        pairs.emplace_back(tr_text("自定义帧率…"), QVariant());
        current = video_options_.fps;
    } else {
        pairs = gif_fps_pairs_;
        current = gif_fps_;
    }
    int index = 0;
    for (int i = 0; i < static_cast<int>(pairs.size()); ++i) {
        if (pairs[i].second.isValid() && pairs[i].second.toLongLong() == current.toLongLong()) {
            index = i;
            break;
        }
    }
    fps_btn_->set_options(std::move(pairs), index);
    const auto megabits = [](int bitrate) { return QString::number(bitrate / 1e6) + " Mbps"; };
    // In the order of VideoQuality.
    std::vector<std::pair<QString, QVariant>> qualities{{tr_text("标准画质"), static_cast<int>(VideoQuality::Standard)},
                                                        {tr_text("高画质"), static_cast<int>(VideoQuality::High)},
                                                        {tr_text("最高画质"), static_cast<int>(VideoQuality::Highest)}};
    if (video_options_.quality == VideoQuality::Custom) qualities.emplace_back(megabits(video_options_.bitrate), static_cast<int>(VideoQuality::Custom));
    qualities.emplace_back(tr_text("自定义码率…"), QVariant());
    quality_btn_->set_options(std::move(qualities), static_cast<int>(video_options_.quality));
    quality_btn_->setVisible(mode_ == "mp4");
    audio_btn_->setVisible(mode_ == "mp4");
    cursor_btn_->setVisible(mode_ == "mp4");
    cursor_btn_->setChecked(video_options_.cursor);
    set_button_icon(audio_btn_, QString::fromUtf8(video_options_.system_audio ? "录制声音.svg" : "录制静音.svg"));
    fit_contents();
}

RecordingOptions RecordToolbar::get_video_options() const {
    RecordingOptions options = video_options_;
    options.hardware = config_->get_video_record_hardware();
    return options;
}

void RecordToolbar::on_quality_selected(const QVariant &value) {
    if (!value.isValid()) {
        // The menu's "custom" entry is not a quality; cancelling keeps the current one.
        refresh_recording_options();
        ask_number(tr_text("自定义码率"), video_options_.bitrate_for(recorded_pixels(record_rect_)) / 1e6, 0.5, 50, 1, " Mbps", [this](double megabits) {
            video_options_.bitrate = qRound(megabits * 1e6);
            on_quality_selected(static_cast<int>(VideoQuality::Custom));
        });
        return;
    }
    video_options_.quality = static_cast<VideoQuality>(value.toInt());
    video_options_.save_to_config(config_);
    refresh_recording_options();
}

void RecordToolbar::ask_number(const QString &title, double value, double low, double high, int decimals, const QString &unit, std::function<void(double)> accepted) {
    if (number_dialog_) {
        number_dialog_->raise();
        return;
    }
    auto *dialog = new NumberDialog(this, title, value, low, high, decimals, unit);
    number_dialog_ = dialog;
    connect(dialog, &QDialog::accepted, this, [dialog, accepted = std::move(accepted)] { accepted(dialog->value()); });
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (number_dialog_ == dialog) number_dialog_ = nullptr;
        dialog->deleteLater();
    });
    track_capture_exclusion(dialog);
    open_dialog(dialog);
}

// ── Recording ──

void RecordToolbar::on_record_clicked() {
    if (!recording_) {
        hide_all_panels();
        recording_ = true;
        set_button_icon(record_btn_, QString::fromUtf8("结束录制.svg"));
        record_btn_->setToolTip(tr_text("停止录制"));
        pause_btn_->setEnabled(true);
        set_button_icon(pause_btn_, QString::fromUtf8("暂停录制.svg"));
        pause_btn_->setToolTip(tr_text("暂停录制"));
        fps_btn_->set_enabled(false);
        mode_btn_->set_enabled(false);
        quality_btn_->set_enabled(false);
        audio_btn_->setEnabled(false);
        cursor_btn_->setEnabled(false);
        time_label_->setEnabled(false);
        move_handle_->setEnabled(false);
        move_handle_->setCursor(QCursor(Qt::ArrowCursor));
        move_handle_->setToolTip(tr_text("录制中无法移动"));
        emit record_start();
    } else {
        recording_ = false;
        paused_ = false;
        set_button_icon(record_btn_, QString::fromUtf8("开始录制.svg"));
        record_btn_->setToolTip(tr_text("开始录制"));
        pause_btn_->setEnabled(false);
        set_button_icon(pause_btn_, QString::fromUtf8("暂停不可.svg"));
        pause_btn_->setToolTip(tr_text("暂停录制"));
        fps_btn_->set_enabled(true);
        mode_btn_->set_enabled(true);
        quality_btn_->set_enabled(true);
        audio_btn_->setEnabled(true);
        cursor_btn_->setEnabled(true);
        time_label_->setEnabled(true);
        move_handle_->setEnabled(true);
        move_handle_->setCursor(QCursor(Qt::SizeAllCursor));
        move_handle_->setToolTip("");
        emit record_stop();
    }
}

void RecordToolbar::on_pause_clicked() {
    // MP4 button states follow the worker's confirmation; nothing shows paused while the request is pending.
    if (mode_ == "mp4") {
        emit pause_toggled(!paused_);
        return;
    }
    paused_ = !paused_;
    if (paused_) {
        set_button_icon(pause_btn_, QString::fromUtf8("重开录制.svg"));
        pause_btn_->setToolTip(tr_text("恢复录制"));
    } else {
        set_button_icon(pause_btn_, QString::fromUtf8("暂停录制.svg"));
        pause_btn_->setToolTip(tr_text("暂停录制"));
    }
    emit pause_toggled(paused_);
}

// ── Dragging ──

void RecordToolbar::set_record_rect(const QRect &rect) {
    record_rect_ = rect;
    for (const auto &window : capture_tracked_)
        if (window) update_capture_exclusion(window);
}

void RecordToolbar::track_capture_exclusion(QWidget *window) {
    // Qt shows tooltips only for the active window otherwise.
    window->setAttribute(Qt::WA_AlwaysShowToolTips);
    window->installEventFilter(this);
    capture_tracked_.erase(std::remove(capture_tracked_.begin(), capture_tracked_.end(), nullptr), capture_tracked_.end());
    capture_tracked_.emplace_back(window);
    update_capture_exclusion(window);
}

void RecordToolbar::update_capture_exclusion(QWidget *window) {
    // Elsewhere the window would not be recorded, and excluding it would also hide it from
    // screen sharing. The Show event comes before the window reaches the screen.
    if (!window->isVisible()) return;
#ifdef Q_OS_MACOS
    // A recording learns of the change a moment later, too late for a window that moves into the area.
    const bool may_be_recorded = true;
#else
    const bool may_be_recorded = window->frameGeometry().intersects(record_rect_);
#endif
    const bool exclude = config_->get_recording_hide_toolbar_in_captures() && may_be_recorded;
    if (window->property("capture_excluded").toBool() == exclude) return;
    if (set_window_exclude_from_capture(static_cast<quintptr>(window->winId()), exclude)) window->setProperty("capture_excluded", exclude);
    else log_debug(T("录制工具栏未能排除出截图: {error_code}", {{"error_code", get_last_error()}}), "GIF");
}

bool RecordToolbar::eventFilter(QObject *watched, QEvent *event) {
    if (const auto type = event->type(); type == QEvent::Show || type == QEvent::Move || type == QEvent::Resize)
        if (auto *window = qobject_cast<QWidget *>(watched); window && window->isWindow()) update_capture_exclusion(window);
    if (watched == move_handle_) {
        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            auto *ev = static_cast<QMouseEvent *>(event);
            if (ev->button() == Qt::LeftButton) drag_pos_ = ev->globalPosition().toPoint();
            return true;
        }
        case QEvent::MouseMove:
            if (drag_pos_) {
                const QPoint new_pos = static_cast<QMouseEvent *>(event)->globalPosition().toPoint();
                const QPoint delta = new_pos - *drag_pos_;
                drag_pos_ = new_pos;
                emit move_requested(delta);
            }
            return true;
        case QEvent::MouseButtonRelease:
            drag_pos_.reset();
            emit drag_ended();
            return true;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void RecordToolbar::on_fps_selected(const QVariant &value) {
    if (mode_ == "mp4") {
        if (!value.isValid()) {
            // The menu's "custom" entry is not a real frame rate; cancelling keeps the current one.
            refresh_recording_options();
            ask_number(tr_text("自定义帧率"), video_options_.fps, 1, 60, 0, " fps", [this](double fps) { on_fps_selected(qRound(fps)); });
            return;
        }
        video_options_.fps = value.toInt();
        video_options_.save_to_config(config_);
        refresh_recording_options();
        emit fps_changed(video_options_.fps);
        return;
    }
    const int fps = value.toInt();
    gif_fps_ = fps;
    emit fps_changed(fps);
    try {
        config_->set_gif_fps(fps);
    } catch (const std::exception &e) {
        log_exception(e, T("保存 GIF 帧率"));
    }
}

void RecordToolbar::hide() {
    if (number_dialog_) number_dialog_->reject();
    hide_all_panels();
    QWidget::hide();
}
}
