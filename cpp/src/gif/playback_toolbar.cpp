#include "gif/playback_toolbar.h"
#include "core/i18n.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "gif/_widgets.h"
#include "ui/base_settings_panel.h"
#include <QCursor>
#include <QHBoxLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QVBoxLayout>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "GifPlaybackToolbar"); }

constexpr int BASE_SEPARATOR_HEIGHT = 24;

// Faded while the button is disabled.
QIcon button_icon(const QString &svg) {
    const int size = scaled(PlaybackToolbar::BASE_ICON);
    QIcon icon = svg_icon(svg, size);
    const QPixmap normal = icon.pixmap(size);
    QPixmap faded(normal.size());
    faded.setDevicePixelRatio(normal.devicePixelRatio());
    faded.fill(Qt::transparent);
    QPainter painter(&faded);
    painter.setOpacity(0.3);
    painter.drawPixmap(0, 0, normal);
    painter.end();
    icon.addPixmap(faded, QIcon::Disabled);
    return icon;
}
}

RangeSlider::RangeSlider(QWidget *parent) : QWidget(parent) {
    setCursor(QCursor(Qt::PointingHandCursor));
    apply_scale();
}

void RangeSlider::apply_scale() {
    setFixedHeight(scaled(BASE_HEIGHT));
    setMinimumWidth(scaled(BASE_MIN_WIDTH));
    update();
}

void RangeSlider::set_range(int total, int min_span) {
    total_ = std::max(total, 1);
    min_span_ = std::max(1, std::min(min_span, total_ - 1));
    trim_start_ = 0;
    trim_end_ = total_ - 1;
    playhead_ = 0;
    update();
}

void RangeSlider::set_playhead(int index) {
    if (dragging_ == "playhead") return;
    playhead_ = std::max(0, std::min(index, total_ - 1));
    update();
}

void RangeSlider::set_trim(int start, int end) {
    trim_start_ = std::max(0, start);
    trim_end_ = std::min(end, total_ - 1);
    update();
}

QRect RangeSlider::track_rect() const {
    const int track_h = scaled(BASE_TRACK_H);
    const int margin = scaled(BASE_HANDLE_W);
    const int y = python_floordiv(height() - track_h, 2);
    return QRect(margin, y, width() - 2 * margin, track_h);
}

int RangeSlider::index_to_x(int index) const {
    const auto tr = track_rect();
    if (total_ <= 1) return tr.left();
    return tr.left() + static_cast<int>(static_cast<double>(index) / (total_ - 1) * tr.width());
}

int RangeSlider::x_to_index(int x) const {
    const auto tr = track_rect();
    const double ratio = std::max(0.0, std::min(1.0, static_cast<double>(x - tr.left()) / std::max(tr.width(), 1)));
    return static_cast<int>(python_round(ratio * (total_ - 1)));
}

QRect RangeSlider::handle_rect(int index) const {
    const int w = scaled(BASE_HANDLE_W), h = scaled(BASE_HANDLE_H);
    const int x = index_to_x(index);
    const int y = python_floordiv(height() - h, 2);
    return QRect(x - python_floordiv(w, 2), y, w, h);
}

void RangeSlider::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) p.setOpacity(0.4);
    const auto tr = track_rect();
    // The background track.
    p.setPen(Qt::NoPen);
    p.setBrush(QBrush(QColor(220, 220, 220)));
    p.drawRoundedRect(tr, 3, 3);
    // The selected range.
    const int x1 = index_to_x(trim_start_), x2 = index_to_x(trim_end_);
    p.setBrush(QBrush(QColor(33, 150, 243, 120)));
    p.drawRoundedRect(QRect(x1, tr.top(), x2 - x1, tr.height()), 3, 3);
    // Trim handles.
    for (const auto &rect : {handle_rect(trim_start_), handle_rect(trim_end_)}) {
        const QColor color(33, 150, 243);
        p.setBrush(QBrush(color));
        p.setPen(QPen(color.darker(120), 1));
        p.drawRoundedRect(rect, 2, 2);
    }
    // The playhead.
    const int playhead_w = scaled(BASE_PLAYHEAD_W);
    const int handle_h = scaled(BASE_HANDLE_H);
    const int px = index_to_x(playhead_);
    const int py = python_floordiv(height() - handle_h, 2);
    p.setPen(Qt::NoPen);
    p.setBrush(QBrush(QColor(244, 67, 54)));
    p.drawRoundedRect(QRect(px - python_floordiv(playhead_w, 2), py, playhead_w, handle_h), 2, 2);
    p.end();
}

void RangeSlider::mousePressEvent(QMouseEvent *event) {
    const auto pos = event->pos();
    const int slack = scaled(BASE_GRAB_SLACK);
    if (handle_rect(trim_start_).adjusted(-slack, -slack, slack, slack).contains(pos)) dragging_ = "start";
    else if (handle_rect(trim_end_).adjusted(-slack, -slack, slack, slack).contains(pos)) dragging_ = "end";
    else {
        dragging_ = "playhead";
        drag_playhead(pos.x());
    }
    QWidget::mousePressEvent(event);
}

void RangeSlider::drag_playhead(int x) {
    const int index = std::clamp(x_to_index(x), trim_start_, trim_end_);
    if (index == playhead_) return;
    playhead_ = index;
    update();
    emit seek_requested(index);
}

void RangeSlider::mouseMoveEvent(QMouseEvent *event) {
    if (!dragging_.isEmpty()) {
        const int idx = x_to_index(event->pos().x());
        if (dragging_ == "playhead") {
            drag_playhead(event->pos().x());
        } else {
            if (dragging_ == "start") trim_start_ = std::max(0, std::min(idx, trim_end_ - min_span_));
            else trim_end_ = std::min(total_ - 1, std::max(idx, trim_start_ + min_span_));
            emit trim_changed(trim_start_, trim_end_);
        }
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void RangeSlider::mouseReleaseEvent(QMouseEvent *event) {
    dragging_.clear();
    QWidget::mouseReleaseEvent(event);
}

PlaybackToolbar::PlaybackToolbar(Kind kind, QWidget *parent) : QWidget(parent), kind_(kind) {
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    setFocusPolicy(Qt::NoFocus);
    set_keeps_front(*this);
    build_ui();
    // Recomputes sizes on scale changes; the connection ends with this widget.
    connect(&get_ui_scale(), &UIScaleManager::scale_changed, this, &PlaybackToolbar::apply_scale);
}

void PlaybackToolbar::paintEvent(QPaintEvent *) { paint_rounded_panel(this); }

void PlaybackToolbar::set_toolbar_side(bool below) {
    below_ = below;
    speed_label_->popup_below = below;
}

void PlaybackToolbar::set_button_icon(QPushButton *button, const QString &svg) {
    auto it = std::find_if(button_svgs_.begin(), button_svgs_.end(), [button](const auto &entry) { return entry.first == button; });
    if (it == button_svgs_.end()) button_svgs_.emplace_back(button, svg);
    else it->second = svg;
    button->setIcon(button_icon(svg));
}

void PlaybackToolbar::apply_scale() {
    container_->setStyleSheet(toolbar_style());
    vbox_->setContentsMargins(scaled(10), scaled(6), scaled(10), scaled(6));
    vbox_->setSpacing(scaled(4));
    row_->setSpacing(scaled(6));
    controls_row_->setSpacing(scaled(6));
    for (auto *separator : separators_) separator->setFixedSize(1, scaled(BASE_SEPARATOR_HEIGHT));
    slider_->apply_scale();
    time_label_->setStyleSheet(QString("color: #666; font-size: %1px;").arg(scaled(12)));
    speed_label_->apply_scale();
    const int btn_w = scaled(BASE_BTN_W), btn_h = scaled(BASE_BTN_H);
    const int icon = scaled(BASE_ICON);
    for (const auto &[button, svg] : button_svgs_) {
        button->setFixedSize(btn_w, btn_h);
        button->setIconSize(QSize(icon, icon));
        button->setIcon(button_icon(svg));
    }
    container_->setFixedHeight(scaled(BASE_HEIGHT));
    layout()->activate();
}

void PlaybackToolbar::build_ui() {
    container_ = new QWidget(this);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    // As wide as its buttons.
    outer->setSizeConstraint(QLayout::SetFixedSize);
    outer->addWidget(container_);

    vbox_ = new QVBoxLayout(container_);

    // First row: the range slider.
    slider_ = new RangeSlider;
    connect(slider_, &RangeSlider::seek_requested, this, &PlaybackToolbar::seek_requested);
    connect(slider_, &RangeSlider::trim_changed, this, &PlaybackToolbar::trim_changed);
    vbox_->addWidget(slider_);

    // Second row: the playback, what the file will contain, and what to do with it.
    row_ = new QHBoxLayout;
    controls_ = new QWidget;
    controls_row_ = new QHBoxLayout(controls_);
    controls_row_->setContentsMargins(0, 0, 0, 0);
    row_->addWidget(controls_);

    play_btn_ = add_button(QString::fromUtf8("重开录制.svg"), tr_text("播放"));
    connect(play_btn_, &QPushButton::clicked, this, &PlaybackToolbar::on_play_clicked);

    time_label_ = new QLabel("00:00 / 00:00");
    controls_row_->addWidget(time_label_);

    // Speed, chosen from a menu.
    speed_label_ = new ClickMenuButton({{"0.5x", 0.5}, {"0.75x", 0.75}, {"1.0x", 1.0}, {"1.25x", 1.25}, {"1.5x", 1.5}, {"2.0x", 2.0}}, 2);
    connect(speed_label_, &ClickMenuButton::option_selected, this, [this](const QVariant &value) { emit speed_changed(value.toDouble()); });
    controls_row_->addWidget(speed_label_);
    add_separator();

    if (kind_ == Kind::Gif) {
        // On by default and shown checked.
        cursor_btn_ = add_button(QString::fromUtf8("鼠标指针.svg"), tr_text("显示鼠标光标"));
        cursor_btn_->setCheckable(true);
        cursor_btn_->setChecked(true);
        connect(cursor_btn_, &QPushButton::clicked, this, [this] { emit cursor_toggled(cursor_btn_->isChecked()); });
    } else {
        audio_btn_ = add_button(QString::fromUtf8("录制声音.svg"), tr_text("关闭声音"));
        connect(audio_btn_, &QPushButton::clicked, this, &PlaybackToolbar::on_audio_clicked);
        clicks_btn_ = add_button(QString::fromUtf8("点击效果.svg"), tr_text("显示点击效果"));
        clicks_btn_->setCheckable(true);
        connect(clicks_btn_, &QPushButton::clicked, this, [this] { emit clicks_toggled(clicks_btn_->isChecked()); });
    }
    keys_btn_ = add_button(QString::fromUtf8("按键关闭.svg"), tr_text("按键显示"));
    keys_btn_->hide();
    connect(keys_btn_, &QPushButton::clicked, this, &PlaybackToolbar::show_keys_menu);
    add_separator();

    rerecord_btn_ = add_button(QString::fromUtf8("重新录制.svg"), tr_text("重新录制"));
    connect(rerecord_btn_, &QPushButton::clicked, this, &PlaybackToolbar::rerecord);
    if (kind_ == Kind::Video) {
        folder_btn_ = add_button("clipboard_folder.svg", tr_text("打开文件夹"));
        connect(folder_btn_, &QPushButton::clicked, this, &PlaybackToolbar::folder_requested);
    }
    copy_btn_ = add_button("copy.svg", tr_text("复制到剪贴板"));
    connect(copy_btn_, &QPushButton::clicked, this, &PlaybackToolbar::copy_requested);
    // A GIF has yet to be written somewhere; a video is written over.
    save_btn_ = kind_ == Kind::Gif ? add_button(QString::fromUtf8("下载.svg"), tr_text("另存为")) : add_button(QString::fromUtf8("保存.svg"), tr_text("保存"));
    save_btn_->setEnabled(kind_ == Kind::Gif);
    connect(save_btn_, &QPushButton::clicked, this, &PlaybackToolbar::save_requested);

    close_btn_ = new QPushButton;
    set_button_icon(close_btn_, QString::fromUtf8("结束截图.svg"));
    close_btn_->setToolTip(tr_text("关闭"));
    connect(close_btn_, &QPushButton::clicked, this, &PlaybackToolbar::close_requested);
    row_->addWidget(close_btn_);

    vbox_->addLayout(row_);
    apply_scale();
}

QPushButton *PlaybackToolbar::add_button(const QString &svg, const QString &tip) {
    auto *button = new QPushButton;
    set_button_icon(button, svg);
    button->setToolTip(tip);
    controls_row_->addWidget(button);
    return button;
}

void PlaybackToolbar::add_separator() {
    auto *separator = new QWidget;
    set_own_style(separator, QString("background: %1; border: none;").arg(DIVIDER_COLOR.name(QColor::HexArgb)));
    controls_row_->addWidget(separator);
    separators_.push_back(separator);
}

QString PlaybackToolbar::fmt(double seconds) {
    const int whole = static_cast<int>(seconds);
    return QString("%1:%2").arg(whole / 60, 2, 10, QChar('0')).arg(whole % 60, 2, 10, QChar('0'));
}

void PlaybackToolbar::set_total_frames(int total, int fps, int total_ms, int min_span) {
    fps_ = std::max(fps, 1);
    total_frames_ = std::max(total, 1);
    // The real total duration in ms; 0 falls back to frame indices.
    total_ms_ = total_ms;
    slider_->set_range(total, min_span);
    const double total_s = total_ms > 0 ? total_ms / 1000.0 : (total > 1 ? static_cast<double>(total - 1) / fps_ : 0.0);
    time_label_->setText("00:00 / " + fmt(total_s));
}

void PlaybackToolbar::set_playhead(int index, std::optional<int> total, std::optional<int> fps, int current_ms) {
    const int f = fps.value_or(fps_);
    const int t = total.value_or(total_frames_);
    slider_->set_playhead(index);
    const double cur_s = current_ms >= 0 ? current_ms / 1000.0 : (f > 0 ? static_cast<double>(index) / f : 0.0);
    const double total_s = total_ms_ > 0 ? total_ms_ / 1000.0 : (t > 1 && f > 0 ? static_cast<double>(t - 1) / f : 0.0);
    time_label_->setText(fmt(cur_s) + " / " + fmt(total_s));
}

double PlaybackToolbar::speed() const { return speed_label_->current_value().toDouble(); }

bool PlaybackToolbar::cursor_shown() const { return cursor_btn_->isChecked(); }

void PlaybackToolbar::set_cursor_shown(bool shown) { cursor_btn_->setChecked(shown); }

void PlaybackToolbar::set_has_audio(bool has_audio) {
    set_button_icon(audio_btn_, QString::fromUtf8(has_audio ? "录制声音.svg" : "录制静音.svg"));
    audio_btn_->setEnabled(has_audio);
    audio_btn_->setToolTip(has_audio ? tr_text("关闭声音") : tr_text("视频没有声音"));
}

void PlaybackToolbar::set_has_clicks(bool has_clicks) {
    clicks_btn_->setEnabled(has_clicks);
    clicks_btn_->setToolTip(has_clicks ? tr_text("显示点击效果") : tr_text("录制时没有点击"));
}

bool PlaybackToolbar::clicks_shown() const { return clicks_btn_->isChecked(); }

void PlaybackToolbar::on_audio_clicked() {
    muted_ = !muted_;
    set_button_icon(audio_btn_, QString::fromUtf8(muted_ ? "录制静音.svg" : "录制声音.svg"));
    audio_btn_->setToolTip(muted_ ? tr_text("打开声音") : tr_text("关闭声音"));
    emit muted_toggled(muted_);
}

void PlaybackToolbar::set_keys(bool any, KeyPlace place) {
    keys_btn_->show();
    keys_btn_->setEnabled(any);
    keys_btn_->setToolTip(any ? tr_text("按键显示") : tr_text("没有录到按键"));
    show_key_place(any ? place : KeyPlace::Hidden);
}

void PlaybackToolbar::show_key_place(KeyPlace place) {
    key_place_ = place;
    set_button_icon(keys_btn_, QString::fromUtf8(place == KeyPlace::Hidden ? "按键关闭.svg" : "按键.svg"));
}

void PlaybackToolbar::show_keys_menu() {
    auto *menu = new QMenu(this);
    const std::pair<const char *, KeyPlace> places[] = {{"不显示按键", KeyPlace::Hidden}, {"显示在下方", KeyPlace::Bottom}, {"显示在上方", KeyPlace::Top}};
    for (const auto &[text, place] : places) {
        auto *action = menu->addAction(tr_text(text));
        action->setCheckable(true);
        action->setChecked(place == key_place_);
        connect(action, &QAction::triggered, this, [this, place = place] {
            show_key_place(place);
            emit key_place_selected(place);
        });
    }
    popup_menu(menu, keys_btn_, below_);
}

void PlaybackToolbar::set_changed(bool changed) { save_btn_->setEnabled(changed); }

void PlaybackToolbar::set_saving(bool saving) {
    if (kind_ == Kind::Gif) {
        setEnabled(!saving);
        return;
    }
    slider_->setEnabled(!saving);
    controls_->setEnabled(!saving);
    close_btn_->setToolTip(saving ? tr_text("取消保存") : tr_text("关闭"));
}

void PlaybackToolbar::set_playing(bool playing) {
    playing_ = playing;
    if (playing) {
        set_button_icon(play_btn_, QString::fromUtf8("暂停录制.svg"));
        play_btn_->setToolTip(tr_text("暂停"));
    } else {
        set_button_icon(play_btn_, QString::fromUtf8("重开录制.svg"));
        play_btn_->setToolTip(tr_text("播放"));
    }
}

void PlaybackToolbar::on_play_clicked() {
    playing_ = !playing_;
    set_playing(playing_);
    emit play_pause();
}
}
