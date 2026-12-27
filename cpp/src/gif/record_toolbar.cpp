#include "gif/record_toolbar.h"
#include "core/constants.h"
#include "core/elevation.h"
#include "core/permissions.h"
#include "core/i18n.h"
#include "core/input_hub.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "gif/_widgets.h"
#include "gif/key_tracker.h"
#include "gif/microphones.h"
#include "gif/recording_session.h"
#include "gif/recording_settings.h"
#include "gif/video_recorder.h"
#include "settings/tool_settings.h"
#include "tools/arrow_settings_panel.h"
#include "ui/base_settings_panel.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/toast.h"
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
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <set>
#include <utility>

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

// The unchanged volume is in the middle of the slider: 5% a step below it, 15% above.
constexpr int VOLUME_MIDDLE = 20;
// How long the notice about administrator programs stays, in milliseconds.
constexpr int ADMIN_NOTICE_MS = 3000;
int volume_at(int step) { return step <= VOLUME_MIDDLE ? step * 5 : 100 + (step - VOLUME_MIDDLE) * 15; }
int step_of(int volume) { return volume <= 100 ? qRound(volume / 5.0) : VOLUME_MIDDLE + qRound((volume - 100) / 15.0); }

// The microphone filled up to level (0 to 1).
QIcon microphone_icon(double level, int size) {
    QPixmap pixmap = svg_icon(QString::fromUtf8("麦克风.svg"), size).pixmap(QSize(size, size));
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setCompositionMode(QPainter::CompositionMode_DestinationOver);
    painter.scale(size / 24.0, size / 24.0);
    // The capsule of the SVG, inside its outline.
    const QRectF capsule(9.2, 3.2, 5.6, 10.6);
    QPainterPath path;
    path.addRoundedRect(capsule, 2.8, 2.8);
    painter.setClipRect(QRectF(capsule.left(), capsule.bottom() - capsule.height() * level, capsule.width(), capsule.height() * level));
    painter.fillPath(path, css_color(LIGHT_TOKENS().success));
    painter.end();
    // The button is disabled while recording, which must not grey it out.
    QIcon icon(pixmap);
    icon.addPixmap(pixmap, QIcon::Disabled);
    return icon;
}

QIcon undimmed(const QIcon &source, int size) {
    QIcon icon(source);
    icon.addPixmap(source.pixmap(QSize(size, size)), QIcon::Disabled);
    return icon;
}

template <class Panel>
void prepare_panel(Panel *panel) {
    panel->setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    panel->setAttribute(Qt::WA_ShowWithoutActivating);
    panel->setFocusPolicy(Qt::NoFocus);
    set_keeps_front(*panel);
    set_above_topmost(*panel);
}
}

RecordToolbar::RecordToolbar(RecordingSettings *settings, QWidget *parent)
    : QWidget(parent), config_(get_tool_settings_manager()), settings_(settings ? settings : new RecordingSettings(this)) {
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    setFocusPolicy(Qt::NoFocus);
    set_keeps_front(*this);
    set_above_topmost(*this);

    build_ui();
    init_settings_panels();
    track_capture_exclusion(this);
    for (QWidget *panel : unique_panels()) track_capture_exclusion(panel);
    connect(settings_, &RecordingSettings::changed, this, &RecordToolbar::refresh_recording_options);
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
    // A button just hidden or renamed reaches the window's size hint only once the row's layout has run.
    row_layout_->activate();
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
    // In the order of RecordingFormat.
    mode_btn_ = new ClickMenuButton({{"GIF", static_cast<int>(RecordingFormat::Gif)}, {"WebP", static_cast<int>(RecordingFormat::WebP)}, {"MP4", static_cast<int>(RecordingFormat::Mp4)}},
                                    static_cast<int>(settings_->format()));
    mode_btn_->setToolTip(tr_text("录制格式"));
    connect(mode_btn_, &ClickMenuButton::option_selected, this, [this](const QVariant &value) { settings_->set_format(static_cast<RecordingFormat>(value.toInt())); });
    layout->addWidget(mode_btn_);

    // Frame rate; refresh_recording_options fills it.
    fps_btn_ = new ClickMenuButton({{QString(), QVariant()}});
    connect(fps_btn_, &ClickMenuButton::option_selected, this, &RecordToolbar::on_fps_selected);
    layout->addWidget(fps_btn_);

    // MP4 only; refresh_recording_options fills it.
    quality_btn_ = new ClickMenuButton({{QString(), QVariant()}});
    quality_btn_->setToolTip(tr_text("画质"));
    quality_btn_->detail = [this](const QVariant &value) {
        if (!value.isValid()) return QString();
        RecordingOptions options = settings_->video();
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
    connect(record_btn_, &QPushButton::clicked, this, &RecordToolbar::record_clicked);
    layout->addWidget(record_btn_);

    // Pause / resume.
    pause_btn_ = new QPushButton;
    set_button_icon(pause_btn_, QString::fromUtf8("暂停不可.svg"));
    pause_btn_->setToolTip(tr_text("暂停录制"));
    pause_btn_->setEnabled(false);
    connect(pause_btn_, &QPushButton::clicked, this, &RecordToolbar::pause_clicked);
    layout->addWidget(pause_btn_);

    audio_btn_ = new QPushButton;
    audio_btn_->setToolTip(tr_text("录制系统声音"));
    connect(audio_btn_, &QPushButton::clicked, this, &RecordToolbar::show_audio_menu);
    layout->addWidget(audio_btn_);
    microphone_btn_ = new QPushButton;
    microphone_btn_->setToolTip(tr_text("录制麦克风"));
    connect(microphone_btn_, &QPushButton::clicked, this, &RecordToolbar::show_microphone_menu);
    layout->addWidget(microphone_btn_);
    camera_btn_ = new QPushButton;
    camera_btn_->setToolTip(tr_text("摄像头"));
    set_button_icon(camera_btn_, QString::fromUtf8("摄像头关闭.svg"));
    connect(camera_btn_, &QPushButton::clicked, this, &RecordToolbar::show_camera_menu);
    layout->addWidget(camera_btn_);
    keys_btn_ = new QPushButton;
    keys_btn_->setToolTip(tr_text("按键显示"));
    connect(keys_btn_, &QPushButton::clicked, this, &RecordToolbar::show_keys_menu);
    layout->addWidget(keys_btn_);
    cursor_btn_ = new QPushButton;
    cursor_btn_->setCheckable(true);
    set_button_icon(cursor_btn_, QString::fromUtf8("鼠标指针.svg"));
    cursor_btn_->setToolTip(tr_text("录制鼠标指针"));
    connect(cursor_btn_, &QPushButton::clicked, settings_, &RecordingSettings::set_cursor);
    layout->addWidget(cursor_btn_);

    auto add_separator = [this, layout] {
        auto *sep = new QWidget;
        set_own_style(sep, QString("background: %1; border: none;").arg(DIVIDER_COLOR.name(QColor::HexArgb)));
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

void RecordToolbar::show_session(const RecordingStatus &status) {
    const auto phase = status.phase;
    const bool idle = phase == RecordingPhase::Idle || phase == RecordingPhase::Finished;
    const bool editable = idle && !status.waiting;
    const bool paused = phase == RecordingPhase::Paused;
    const bool running = paused || phase == RecordingPhase::Recording;
    if (std::exchange(idle_, idle) && !idle) hide_all_panels();
    if (!editable) close_option_menu();

    time_label_->setEnabled(editable);
    fps_btn_->set_enabled(editable);
    mode_btn_->set_enabled(editable);
    quality_btn_->set_enabled(editable);
    audio_btn_->setEnabled(editable);
    microphone_btn_->setEnabled(editable);
    if (!running) {
        microphone_level_ = 0;
        show_microphone_choice();
    }
    // It is a window in the picture, so it can come and go while recording.
    camera_btn_->setEnabled(editable || running);
    keys_btn_->setEnabled(editable);
    cursor_btn_->setEnabled(editable);
    record_btn_->setEnabled(editable || running || phase == RecordingPhase::Countdown);
    set_button_icon(record_btn_, QString::fromUtf8(idle ? "开始录制.svg" : "结束录制.svg"));
    record_btn_->setToolTip(idle ? tr_text("开始录制") : tr_text("停止录制"));
    pause_btn_->setEnabled(running && !status.switching);
    set_button_icon(pause_btn_, QString::fromUtf8(idle ? "暂停不可.svg" : paused ? "重开录制.svg" : "暂停录制.svg"));
    pause_btn_->setToolTip(paused ? tr_text("恢复录制") : tr_text("暂停录制"));
    move_handle_->setEnabled(editable);
    move_handle_->setCursor(QCursor(idle ? Qt::SizeAllCursor : Qt::ArrowCursor));
    move_handle_->setToolTip(idle ? QString() : tr_text("录制中无法移动"));

    if (phase == RecordingPhase::Countdown) time_label_->setText(tr_text("倒计时 {seconds}").replace("{seconds}", QString::number(status.countdown)));
    else if (phase == RecordingPhase::Preparing || status.waiting) time_label_->setText(tr_text("正在准备…"));
    else if (status.switching) time_label_->setText(paused ? tr_text("正在恢复…") : tr_text("正在暂停…"));
    else if (phase == RecordingPhase::Stopping && settings_->is_mp4()) time_label_->setText(tr_text("正在保存…"));
    // The first progress follows; until then nothing has been recorded. A pause keeps the time.
    else if (idle || !timing_) set_elapsed(0);
    timing_ = running;

    const bool result = phase == RecordingPhase::Finished && !status.file.isEmpty();
    if (result) {
        result_label_->setToolTip(status.file);
        result_buttons_[2]->setText(tr_text("复制文件"));
    }
    (result ? container_ : result_container_)->hide();
    (result ? result_container_ : container_)->show();
    if (editable) fit_contents();
}

void RecordToolbar::close_option_menu() {
    if (option_menu_) option_menu_->close();
}

void RecordToolbar::popup_options(QMenu *menu, QWidget *anchor) {
    hide_all_panels();
    option_menu_ = menu;
    connect(menu, &QMenu::aboutToHide, this, [this] { option_menu_ = nullptr; });
    connect(menu, &QMenu::aboutToHide, this, &RecordToolbar::menu_closed, Qt::QueuedConnection);
    popup_menu(menu, anchor, toolbar_below_record_rect_);
}

void RecordToolbar::show_delay_menu() {
    if (!time_label_->isEnabled()) return;
    auto *menu = new QMenu(this);
    menu->addSection(tr_text("录制延迟"));
    for (const int seconds : RecordingSettings::START_DELAYS) {
        auto *action = menu->addAction(seconds_text(seconds));
        action->setCheckable(true);
        action->setChecked(settings_->start_delay() == seconds);
        connect(action, &QAction::triggered, this, [this, seconds] {
            settings_->set_start_delay(seconds);
            time_label_->setToolTip(tr_text("录制延迟") + ": " + seconds_text(seconds));
        });
    }
    popup_options(menu, time_label_);
}

void RecordToolbar::add_volume(QMenu *menu, int RecordingOptions::*volume, bool enabled) {
    auto *row = new QWidget;
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(scaled(10), scaled(4), scaled(10), scaled(4));
    layout->setSpacing(scaled(8));
    auto *name = new QLabel(tr_text("音量"));
    auto *slider = new QSlider(Qt::Horizontal);
    auto *value = new QLabel;
    // Past "400%" in every font.
    value->setFixedWidth(scaled(36));
    value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    slider->setMinimumWidth(scaled(120));
    slider->setRange(0, step_of(RecordingOptions::MAX_VOLUME));
    slider->setPageStep(4);
    slider->setValue(step_of(settings_->video().*volume));
    value->setText(QString("%1%").arg(settings_->video().*volume));
    connect(slider, &QSlider::valueChanged, this, [this, value, volume](int step) {
        value->setText(QString("%1%").arg(volume_at(step)));
        auto options = settings_->video();
        options.*volume = volume_at(step);
        settings_->set_video(options);
    });
    for (QWidget *widget : std::initializer_list<QWidget *>{name, slider, value}) layout->addWidget(widget, widget == slider ? 1 : 0);
    // The menu is light in either theme.
    const auto &colors = LIGHT_TOKENS();
    row->setStyleSheet(QString(R"(
        QLabel { color: %9; background: transparent; font-size: %1px; }
        QLabel:disabled { color: %10; }
        QSlider { background: transparent; min-height: %2px; }
        QSlider::groove:horizontal { height: %3px; background: %11; border-radius: %4px; }
        QSlider::sub-page:horizontal { background: %5; border-radius: %4px; }
        QSlider::sub-page:horizontal:disabled { background: %10; }
        QSlider::handle:horizontal { width: %6px; height: %6px; margin: %7px 0; background: white; border: 1px solid %10; border-radius: %8px; }
    )").arg(scaled(12)).arg(scaled(20)).arg(scaled(4)).arg(scaled(2)).arg(get_theme().theme_color_hex()).arg(scaled(12)).arg(-scaled(4)).arg(scaled(6)).arg(colors.fg, colors.fg_disabled, colors.control_border_bottom));
    row->setEnabled(enabled);
    auto *action = new QWidgetAction(menu);
    action->setDefaultWidget(row);
    menu->addAction(action);
}

void RecordToolbar::show_audio_menu() {
    if (!audio_btn_->isEnabled() || !settings_->is_mp4()) return;
    auto *menu = new QMenu(this);
    auto *action = menu->addAction(tr_text("录制系统声音"));
    action->setCheckable(true);
    action->setChecked(settings_->video().system_audio);
    connect(action, &QAction::triggered, this, [this](bool checked) {
        auto options = settings_->video();
        options.system_audio = checked;
        settings_->set_video(options);
    });
    menu->addSeparator();
    add_volume(menu, &RecordingOptions::system_volume, action->isChecked());
    popup_options(menu, audio_btn_);
}

QAction *RecordToolbar::add_device(QMenu *menu, const QString &name, bool checked) {
    auto *action = menu->addAction(QFontMetrics(font()).elidedText(name, Qt::ElideMiddle, scaled(MAX_NAME_WIDTH)).replace('&', "&&"));
    action->setToolTip(name);
    action->setCheckable(true);
    action->setChecked(checked);
    return action;
}

void RecordToolbar::show_microphone_menu() {
    if (!microphone_btn_->isEnabled() || !settings_->is_mp4()) return;
    auto *menu = new QMenu(this);
    menu->setToolTipsVisible(true);
    const auto chosen = settings_->video();
    auto microphones = list_microphones();
    // Its id may have changed since; a microphone that is not connected stays listed while it is chosen.
    const auto is_chosen = [&chosen](const Microphone &one) { return one.id == chosen.microphone; };
    if (!chosen.microphone.isEmpty() && chosen.microphone != "default" && std::none_of(microphones.begin(), microphones.end(), is_chosen)) {
        const auto same = std::find_if(microphones.begin(), microphones.end(), [&chosen](const Microphone &one) { return one.name == chosen.microphone_name; });
        if (same != microphones.end()) same->id = chosen.microphone;
        else microphones.push_back({chosen.microphone, chosen.microphone_name});
    }
    const auto add = [&](const Microphone &one, const QString &text) {
        connect(add_device(menu, text, is_chosen(one)), &QAction::triggered, this, [this, one] { select_microphone(one); });
    };
    add({}, tr_text("不录麦克风"));
    add({"default", {}}, tr_text("跟随系统默认"));
    for (const auto &one : microphones) add(one, one.name);
    menu->addSeparator();
    add_volume(menu, &RecordingOptions::microphone_volume, !chosen.microphone.isEmpty());
    popup_options(menu, microphone_btn_);
}

void RecordToolbar::select_microphone(const Microphone &microphone) {
    auto options = settings_->video();
    options.microphone = microphone.id;
    options.microphone_name = microphone.name;
    settings_->set_video(options);
    if (microphone.id.isEmpty()) return;
    probe(microphone, this, [this, id = microphone.id](const QString &code, const QString &message) {
        // Another choice, or a recording that reports the failure itself, came first.
        auto now = settings_->video();
        if (now.microphone != id || !idle_) return;
        now.microphone.clear();
        now.microphone_name.clear();
        settings_->set_video(now);
        show_modeless_warning_dialog(this, tr_text("麦克风无法使用"), failure_message(code, message));
    });
}

void RecordToolbar::show_camera_menu() {
    if (!camera_btn_->isEnabled()) return;
    auto *menu = new QMenu(this);
    menu->setToolTipsVisible(true);
    const auto add = [&](const Camera &one, const QString &text) {
        connect(add_device(menu, text, one.id == camera_.id), &QAction::triggered, this, [this, one] { emit camera_selected(one); });
    };
    add({}, tr_text("不显示摄像头"));
    const auto cameras = list_cameras();
    for (const auto &one : cameras) add(one, one.name);
    if (cameras.empty()) menu->addAction(tr_text("没有找到摄像头"))->setEnabled(false);
    menu->addSeparator();
    const auto add_look = [&](const char *text, bool checked, std::function<void()> chosen) {
        auto *action = menu->addAction(tr_text(text));
        action->setCheckable(true);
        action->setChecked(checked);
        connect(action, &QAction::triggered, this, [this, chosen = std::move(chosen)] {
            chosen();
            emit camera_look_changed();
        });
    };
    const bool circle = config_->get_camera_circle(), mirror = config_->get_camera_mirror();
    add_look("圆形", circle, [this] { config_->set_camera_circle(true); });
    add_look("矩形", !circle, [this] { config_->set_camera_circle(false); });
    menu->addSeparator();
    add_look("镜像", mirror, [this, mirror] { config_->set_camera_mirror(!mirror); });
    popup_options(menu, camera_btn_);
}

void RecordToolbar::show_keys_menu() {
    auto *menu = new QMenu(this);
    const std::pair<const char *, KeyDisplay> choices[] = {
        {"不显示按键", KeyDisplay::Off}, {"只显示快捷键", KeyDisplay::Shortcuts}, {"显示全部按键，包括输入的文字", KeyDisplay::All}};
    for (const auto &[text, keys] : choices) {
        auto *action = menu->addAction(tr_text(text));
        action->setCheckable(true);
        action->setChecked(keys == settings_->keys());
        connect(action, &QAction::triggered, settings_, [this, keys = keys] {
            settings_->set_keys(keys);
            // Keys are heard as soon as it is given.
            if (keys != KeyDisplay::Off) permissions::ensure(permissions::Kind::Accessibility);
        });
    }
    popup_options(menu, keys_btn_);
}

void RecordToolbar::show_camera(const Camera &camera) {
    camera_ = camera;
    set_button_icon(camera_btn_, QString::fromUtf8(camera.id.isEmpty() ? "摄像头关闭.svg" : "摄像头.svg"));
}

void RecordToolbar::show_microphone_choice() {
    set_button_icon(microphone_btn_, QString::fromUtf8(settings_->video().microphone.isEmpty() ? "麦克风关闭.svg" : "麦克风.svg"));
    microphone_btn_->setToolTip(tr_text("录制麦克风"));
}

void RecordToolbar::show_microphone(double level, bool connected) {
    if (!timing_) return;
    const int size = scaled(BASE_ICON);
    microphone_btn_->setToolTip(connected ? tr_text("录制麦克风") : tr_text("麦克风已断开"));
    if (!connected) {
        microphone_level_ = 0;
        microphone_btn_->setIcon(undimmed(svg_icon(QString::fromUtf8("麦克风断开.svg"), size), size));
        return;
    }
    // From the noise of a quiet room to a loud voice, in decibels.
    const double decibels = 20 * std::log10(std::max(level, 1e-6));
    microphone_level_ = std::max(std::clamp((decibels + 50) / 45, 0.0, 1.0), microphone_level_ * 0.7);
    microphone_btn_->setIcon(microphone_icon(microphone_level_, size));
}

void RecordToolbar::tell_admin_in_front() {
    if (!timing_) return;
    const bool allowed = permissions::allowed(permissions::Kind::Accessibility);
    // Named as in the settings, which offer it to accounts that can elevate.
    const QString help = ON_MAC ? tr_text(allowed ? "输入密码时，系统不让其他程序看到按键" : "录完到系统设置的「隐私与安全性 > 辅助功能」里打开 jietuba")
                         : elevation::elevation_state() == elevation::STANDARD
                             ? tr_text("录完以管理员身份重新打开本程序，就能录到")
                             : tr_text("录完可到设置里开启「{autostart}」下的「{admin}」")
                                   .replace("{autostart}", i18n_tr("Launch on Startup", "SettingsDialog"))
                                   .replace("{admin}", i18n_tr("Run as Administrator", "SettingsDialog"));
    const QString what = tr_text(!ON_MAC ? "管理员程序里的按键录不到" : allowed ? "有程序在使用安全输入，按键录不到" : "没有辅助功能权限，按键录不到");
    auto *notice = new Toast(what);
    notice->set_lines({what, help});
    const auto *on = screen();
    const QRect area = on->geometry(), bar = geometry();
    const int above = bar.top() - scaled(4) - notice->height(), below = bar.bottom() + scaled(4);
    // Away from the recorded area if there is room.
    const bool under = toolbar_below_record_rect_ ? below + notice->height() <= area.bottom() : above < area.top();
    notice->move(std::clamp(bar.center().x() - notice->width() / 2, area.left(), std::max(area.left(), area.right() - notice->width())), under ? below : above);
    track_capture_exclusion(notice);
    // It is not about something the user has just done, so it stays longer than other toasts.
    QTimer::singleShot(ADMIN_NOTICE_MS - Toast::HOLD_MS, notice, qOverload<>(&Toast::finish));
}

void RecordToolbar::show_video_copied() { result_buttons_[2]->setText(tr_text("已复制")); }

void RecordToolbar::refresh_recording_options() {
    const bool mp4 = settings_->is_mp4();
    const auto video = settings_->video();
    const QList<int> offered = mp4 ? QList<int>{15, 24, 30, 48, 60} : settings_->gif_fps_options();
    std::set<int> rates(offered.begin(), offered.end());
    rates.insert(settings_->fps());
    std::vector<std::pair<QString, QVariant>> pairs;
    for (const int fps : rates) pairs.emplace_back(QString("%1 fps").arg(fps), fps);
    const int index = static_cast<int>(std::distance(rates.begin(), rates.find(settings_->fps())));
    if (mp4) pairs.emplace_back(tr_text("自定义帧率…"), QVariant());
    fps_btn_->set_options(std::move(pairs), index);
    const auto megabits = [](int bitrate) { return QString::number(bitrate / 1e6) + " Mbps"; };
    // In the order of VideoQuality.
    std::vector<std::pair<QString, QVariant>> qualities{{tr_text("标准画质"), static_cast<int>(VideoQuality::Standard)},
                                                        {tr_text("高画质"), static_cast<int>(VideoQuality::High)},
                                                        {tr_text("最高画质"), static_cast<int>(VideoQuality::Highest)}};
    if (video.quality == VideoQuality::Custom) qualities.emplace_back(megabits(video.bitrate), static_cast<int>(VideoQuality::Custom));
    qualities.emplace_back(tr_text("自定义码率…"), QVariant());
    quality_btn_->set_options(std::move(qualities), static_cast<int>(video.quality));
    quality_btn_->setVisible(mp4);
    audio_btn_->setVisible(mp4);
    microphone_btn_->setVisible(mp4 && MICROPHONE_SUPPORTED);
    cursor_btn_->setChecked(settings_->cursor());
    set_button_icon(keys_btn_, QString::fromUtf8(settings_->keys() == KeyDisplay::Off ? "按键关闭.svg" : "按键.svg"));
    set_button_icon(audio_btn_, QString::fromUtf8(video.system_audio ? "录制声音.svg" : "录制静音.svg"));
    show_microphone_choice();
    fit_contents();
}

void RecordToolbar::on_quality_selected(const QVariant &value) {
    auto options = settings_->video();
    if (value.isValid()) {
        options.quality = static_cast<VideoQuality>(value.toInt());
        settings_->set_video(options);
        return;
    }
    // The menu's "custom" entry is not a quality; cancelling keeps the current one.
    refresh_recording_options();
    ask_number(tr_text("自定义码率"), options.bitrate_for(recorded_pixels(record_rect_)) / 1e6, 0.5, 50, 1, " Mbps", [this](double megabits) {
        auto custom = settings_->video();
        custom.quality = VideoQuality::Custom;
        custom.bitrate = qRound(megabits * 1e6);
        settings_->set_video(custom);
    });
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
    if (value.isValid()) {
        settings_->set_fps(value.toInt());
        return;
    }
    // The menu's "custom" entry is not a real frame rate; cancelling keeps the current one.
    refresh_recording_options();
    ask_number(tr_text("自定义帧率"), settings_->fps(), 1, 60, 0, " fps", [this](double fps) { settings_->set_fps(qRound(fps)); });
}

void RecordToolbar::hide() {
    if (number_dialog_) number_dialog_->reject();
    hide_all_panels();
    QWidget::hide();
}
}
