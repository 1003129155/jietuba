#include "collage/collage_settings_panel.h"
#include "collage/collage_mode_switch.h"
#include "collage/collage_setting_button.h"
#include "core/i18n.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "ui/color_picker_dialog.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QAbstractButton>
#include <QContextMenuEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QToolButton>
#include <QVBoxLayout>
#include <optional>

namespace jietuba {
namespace {
QString tr_panel(const char *text) { return i18n_tr(text, "CollageSettingsPanel"); }

constexpr int BAR_HEIGHT = 50;
constexpr int BAR_MARGIN = 14;
constexpr int MAX_LEVEL = 2;
constexpr int MAX_FAVORITES = 24;
constexpr int POPUP_COLUMNS = 8;
// 存了一条这个，表示常用颜色被删空了（空列表表示没动过，用默认的）。
const char *const NO_FAVORITES = "-";

QString color_text(const QColor &color) { return color.name(QColor::HexArgb); }
QColor color_from_text(const QString &text) { return QColor::fromString(text); }

QString align_route(collage::Align align) {
    switch (align) {
    case collage::Align::Start: return "start";
    case collage::Align::Center: return "center";
    case collage::Align::End: return "end";
    }
    return "center";
}

// 数值框后的单位。CaptionLabel 横向忽略 sizeHint，放进一行里拿不到宽度，所以改成按内容取宽。
CaptionLabel *unit_label(QWidget *parent) {
    auto *label = new CaptionLabel("px", parent);
    label->setWordWrap(false);
    label->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    return label;
}

SpinBox *make_spin(int minimum, int maximum, QWidget *parent) {
    auto *spin = new SpinBox(parent);
    spin->setRange(minimum, maximum);
    // 键入过程中不逐位提交，回车或离开输入框时才算。
    spin->setKeyboardTracking(false);
    spin->setMinimumWidth(dialog_scaled(96));
    spin->setAlignment(Qt::AlignRight);
    return spin;
}

// 弹层里的一段：竖着排，段与段之间由调用方放分隔线。
QVBoxLayout *popup_column(CollagePopup *popup) {
    auto *layout = new QVBoxLayout(popup->body());
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(dialog_scaled(10));
    return layout;
}

class Divider : public QWidget {
public:
    explicit Divider(QWidget *parent) : QWidget(parent) { setFixedHeight(dialog_scaled(5)); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(QRect(0, height() / 2, width(), 1), css_color(ui_tokens(this).divider));
    }
};

QToolButton *icon_tool(QWidget *parent, const QString &tip, int size, int icon) {
    auto *button = new QToolButton(parent);
    button->setAutoRaise(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::NoFocus);
    button->setToolTip(tip);
    button->setFixedSize(dialog_scaled(size), dialog_scaled(size));
    button->setIconSize(QSize(dialog_scaled(icon), dialog_scaled(icon)));
    return button;
}

// 分段控件自己不画底，放在白底的栏里选中项和其余项分不开；外面套一层浅灰的底。
class SegmentTrack : public QWidget {
public:
    SegmentTrack(SegmentedWidget *inner, QWidget *parent) : QWidget(parent) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        inner->setParent(this);
        layout->addWidget(inner);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(css_color(t.control_border), 1.0));
        painter.setBrush(css_color(t.item_hover));
        const double radius = dialog_scaled_f(7);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    }
};

}

CollageSwatch::CollageSwatch(const collage::Background &background, const QString &tip, QWidget *parent) : QAbstractButton(parent), background_(background) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setToolTip(tip);
    setFixedSize(dialog_scaled(28), dialog_scaled(28));
}

void CollageSwatch::set_caption(const QString &caption) {
    caption_ = caption;
    // 说明文字在色块下面，宽度随所在的格子，高度固定。
    setMinimumSize(0, 0);
    setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(sizeHint().height());
    update();
}

void CollageSwatch::set_more(bool more) {
    more_ = more;
    update();
}

void CollageSwatch::set_shown_color(const QColor &color) {
    if (shown_color_ == color) return;
    shown_color_ = color;
    update();
}

QSize CollageSwatch::sizeHint() const {
    if (caption_.isEmpty()) return QSize(dialog_scaled(28), dialog_scaled(28));
    QFont font = this->font();
    font.setPixelSize(dialog_scaled(12));
    const int edge = dialog_scaled(36);
    const int width = std::max(edge, QFontMetrics(font).horizontalAdvance(caption_)) + 2 * dialog_scaled(5);
    return QSize(width, dialog_scaled(4) + edge + dialog_scaled(6) + QFontMetrics(font).height() + dialog_scaled(2));
}

QRectF CollageSwatch::box_rect() const {
    if (caption_.isEmpty()) {
        const int inset = dialog_scaled(3);
        return QRectF(rect()).adjusted(inset, inset, -inset, -inset);
    }
    const double edge = dialog_scaled(36);
    return QRectF((width() - edge) / 2, dialog_scaled(4), edge, edge);
}

QColor CollageSwatch::fill_color() const {
    switch (background_.kind) {
    case collage::BackgroundKind::White: return Qt::white;
    case collage::BackgroundKind::Black: return Qt::black;
    case collage::BackgroundKind::Custom: return background_.color;
    default: return {};
    }
}

void CollageSwatch::contextMenuEvent(QContextMenuEvent *event) {
    emit context_requested(event->globalPos());
    event->accept();
}

void CollageSwatch::enterEvent(QEnterEvent *) { update(); }
void CollageSwatch::leaveEvent(QEvent *) { update(); }

void CollageSwatch::paint_fill(QPainter &painter, const QRectF &box, double radius, const collage::Background &background) {
    painter.save();
    QPainterPath path;
    path.addRoundedRect(box, radius, radius);
    painter.setClipPath(path);
    const auto paint_checker = [&] {
        painter.setBrushOrigin(box.topLeft());
        painter.fillRect(box, QBrush(collage_checker(std::max(3, dialog_scaled(5)))));
    };
    switch (background.kind) {
    case collage::BackgroundKind::Transparent: paint_checker(); break;
    case collage::BackgroundKind::Auto: {
        // 「自动」：固定的示意渐变。
        QLinearGradient gradient(box.topLeft(), box.bottomRight());
        gradient.setColorAt(0, QColor::fromRgb(120, 170, 230));
        gradient.setColorAt(0.5, QColor::fromRgb(235, 200, 120));
        gradient.setColorAt(1, QColor::fromRgb(150, 210, 150));
        painter.fillRect(box, gradient);
        break;
    }
    case collage::BackgroundKind::White: painter.fillRect(box, Qt::white); break;
    case collage::BackgroundKind::Black: painter.fillRect(box, Qt::black); break;
    case collage::BackgroundKind::Custom:
        if (background.color.alpha() < 255) paint_checker();
        painter.fillRect(box, background.color);
        break;
    }
    painter.restore();
}

void CollageSwatch::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool block = !caption_.isEmpty();
    const QRectF box = box_rect();
    const int radius = block ? dialog_scaled(8) : dialog_scaled(4);
    if (more_ && !shown_color_.isValid()) {
        // 「更多」没选颜色时画一圈彩虹。
        QConicalGradient wheel(box.center(), 90);
        for (int i = 0; i <= 6; ++i) wheel.setColorAt(i / 6.0, QColor::fromHsvF(float(i % 6) / 6.0f, 0.60f, 0.98f));
        painter.setPen(Qt::NoPen);
        painter.setBrush(wheel);
        painter.drawRoundedRect(box, radius, radius);
    } else {
        paint_fill(painter, box, radius, more_ ? collage::Background{collage::BackgroundKind::Custom, shown_color_} : background_);
    }
    painter.setPen(QPen(css_color(t.control_border_bottom), 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(box, radius, radius);
    // 选中的环套在色块外面；说明文字另在下面。
    if (isChecked() || underMouse()) {
        const double line = dialog_scaled_f(isChecked() ? 2.0 : 1.0);
        const double gap = block ? dialog_scaled_f(3) : dialog_scaled_f(2);
        painter.setPen(QPen(collage_accent(this), line));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box.adjusted(-gap, -gap, gap, gap), radius + gap, radius + gap);
    }
    if (block) {
        QFont font = this->font();
        font.setPixelSize(dialog_scaled(12));
        painter.setFont(font);
        painter.setPen(css_color(isChecked() ? t.fg : t.fg_muted));
        const QRectF text_box(0, box.bottom() + dialog_scaled(6), width(), height() - box.bottom() - dialog_scaled(6));
        painter.drawText(text_box, Qt::AlignHCenter | Qt::AlignTop, caption_);
    }
}

CollageColorPopup::CollageColorPopup(QWidget *parent) : CollagePopup(parent) {
    auto *layout = popup_column(this);
    host_ = new QWidget(body());
    layout->addWidget(host_);
    custom_ = new PushButton(tr_panel("Custom color..."), body());
    layout->addWidget(custom_);
}

CollageSettingsPanel::CollageSettingsPanel(collage::CollageDocument *document, QWidget *parent) : QWidget(parent), document_(document) {
    setFixedHeight(dialog_scaled(BAR_HEIGHT));
    pick_color = [](const QColor &initial, QWidget *anchor) { return choose_color(initial, anchor, {}, ColorPickerDialog::ShowAlphaChannel); };
    auto *bar = new QHBoxLayout(this);
    bar->setContentsMargins(dialog_scaled(BAR_MARGIN), 0, dialog_scaled(BAR_MARGIN), 0);
    bar->setSpacing(dialog_scaled(4));
    mode_switch = new CollageModeSwitch(this);
    connect(mode_switch, &CollageModeSwitch::mode_requested, this, &CollageSettingsPanel::mode_requested);
    bar->addWidget(mode_switch);
    bar->addSpacing(dialog_scaled(14));

    size_button = add_setting(tr_panel("Image width"));
    gap_button = add_setting(tr_panel("Spacing"));
    auto_arrange_button = add_setting(tr_panel("Auto arrange"), true);
    background_button = add_setting(tr_panel("Background"));
    canvas_button = add_setting(tr_panel("Canvas"));
    build_size_popup();
    build_gap_popup();
    build_arrange_popup();
    build_background_popup();
    build_canvas_popup();
    bar->addStretch(1);

    undo_button = icon_tool(this, tr_panel("Undo"), 32, 18);
    redo_button = icon_tool(this, tr_panel("Redo"), 32, 18);
    bar->addWidget(undo_button);
    bar->addWidget(redo_button);
    connect(undo_button, &QToolButton::clicked, this, &CollageSettingsPanel::undo_requested);
    connect(redo_button, &QToolButton::clicked, this, &CollageSettingsPanel::redo_requested);
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { rebuild_icons(); });

    rebuild_icons();
    configure_dialog_controls(*this);
    sync();
}

CollageSettingButton *CollageSettingsPanel::add_setting(const QString &name, bool split) {
    auto *button = new CollageSettingButton(this, split);
    button->set_name(name);
    static_cast<QHBoxLayout *>(layout())->addWidget(button);
    auto *popup = new CollagePopup(this);
    settings_.append(button);
    popups_.insert(button, popup);
    connect(button, &CollageSettingButton::menu_requested, this, [this, button] { toggle_popup(button); });
    connect(popup, &CollagePopup::closed, button, [button] { button->set_open(false); });
    return button;
}

void CollageSettingsPanel::toggle_popup(CollageSettingButton *button) {
    auto *popup = popups_.value(button);
    if (!popup || !button->isEnabled() || popup->take_closed_by(button)) return;
    if (popup->isVisible()) {
        popup->hide();
        return;
    }
    close_popups();
    sync();
    button->set_open(true);
    popup->popup_below(button);
}

void CollageSettingsPanel::close_popups() {
    color_popup_->hide();
    for (auto *popup : popups_) popup->hide();
}

void CollageSettingsPanel::build_size_popup() {
    auto *popup = popups_.value(size_button);
    auto *column = popup_column(popup);
    auto *rows = new QVBoxLayout;
    rows->setSpacing(0);
    const std::pair<collage::UnifyTarget, const char *> options[] = {{collage::UnifyTarget::Off, "Original"},
                                                                     {collage::UnifyTarget::Largest, "Widest image"},
                                                                     {collage::UnifyTarget::Smallest, "Narrowest image"},
                                                                     {collage::UnifyTarget::First, "First image"},
                                                                     {collage::UnifyTarget::Custom, "Custom"}};
    // 小于最小边的目标尺寸只会被布局拒绝，输入框不给选。
    unify_spin = make_spin(collage::MIN_EDGE, collage::MAX_FIXED_EDGE, popup->body());
    unify_spin->setValue(800);
    for (const auto &[target, text] : options) {
        auto *row = new CollageOptionRow(tr_panel(text), popup->body());
        unify_rows_.insert(int(target), row);
        connect(row, &QAbstractButton::clicked, this, [this, target] {
            document_->set_unify(target, unify_spin->value());
            // 点的是已选中的一项时文档不变，勾要放回去。
            sync();
        });
        if (target != collage::UnifyTarget::Custom) {
            rows->addWidget(row);
            continue;
        }
        auto *line = new QHBoxLayout;
        line->setSpacing(dialog_scaled(8));
        line->addWidget(row, 1);
        line->addWidget(unify_spin);
        line->addWidget(unit_label(popup->body()));
        rows->addLayout(line);
    }
    column->addLayout(rows);
    connect(unify_spin, &QSpinBox::valueChanged, this, [this](int value) {
        if (!syncing_ && document_->state().layout.unify == collage::UnifyTarget::Custom) document_->set_unify(collage::UnifyTarget::Custom, value);
    });

    column->addWidget(new Divider(popup->body()));
    auto *line = new QHBoxLayout;
    line->setSpacing(dialog_scaled(12));
    line->addWidget(new BodyLabel(tr_panel("Alignment"), popup->body()));
    align_vertical_switch = new SegmentedWidget(popup->body());
    align_vertical_switch->addItem("start", tr_panel("Left"));
    align_vertical_switch->addItem("center", tr_panel("Center"));
    align_vertical_switch->addItem("end", tr_panel("Right"));
    align_horizontal_switch = new SegmentedWidget(popup->body());
    align_horizontal_switch->addItem("start", tr_panel("Top"));
    align_horizontal_switch->addItem("center", tr_panel("Center"));
    align_horizontal_switch->addItem("end", tr_panel("Bottom"));
    align_vertical_track_ = new SegmentTrack(align_vertical_switch, popup->body());
    align_horizontal_track_ = new SegmentTrack(align_horizontal_switch, popup->body());
    line->addWidget(align_vertical_track_, 1);
    line->addWidget(align_horizontal_track_, 1);
    column->addLayout(line);
    for (auto *switcher : {align_vertical_switch, align_horizontal_switch})
        connect(switcher, &SegmentedWidget::currentItemChanged, this, [this](const QString &route) {
            if (syncing_) return;
            document_->set_align(route == "start" ? collage::Align::Start : route == "end" ? collage::Align::End : collage::Align::Center);
        });
}

void CollageSettingsPanel::build_gap_popup() {
    auto *popup = popups_.value(gap_button);
    auto *column = popup_column(popup);
    gap_mode_switch = new SegmentedWidget(popup->body());
    gap_mode_switch->addItem("uniform", tr_panel("Uniform"));
    gap_mode_switch->addItem("per_gap", tr_panel("Per gap"));
    column->addWidget(new SegmentTrack(gap_mode_switch, popup->body()));
    gap_uniform_row_ = new QWidget(popup->body());
    auto *row = new QHBoxLayout(gap_uniform_row_);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(dialog_scaled(8));
    gap_slider = new ValueSlider(gap_uniform_row_);
    gap_slider->setRange(0, 200);
    gap_slider->valueLabel()->hide();
    gap_slider->setMinimumWidth(dialog_scaled(150));
    gap_spin = make_spin(0, 9999, gap_uniform_row_);
    row->addWidget(gap_slider, 1);
    row->addWidget(gap_spin);
    row->addWidget(unit_label(gap_uniform_row_));
    column->addWidget(gap_uniform_row_);
    connect(gap_mode_switch, &SegmentedWidget::currentItemChanged, this, [this](const QString &route) {
        if (!syncing_) document_->set_per_gap(route == "per_gap");
    });
    connect(gap_slider, &ValueSlider::valueChanged, this, [this](int value) {
        if (!syncing_) document_->set_gap(value, true);
    });
    connect(gap_slider->slider(), &QSlider::sliderReleased, this, [this] { document_->end_gesture(); });
    connect(gap_spin, &QSpinBox::valueChanged, this, [this](int value) {
        if (!syncing_) document_->set_gap(value);
    });
}

void CollageSettingsPanel::build_arrange_popup() {
    auto *popup = popups_.value(auto_arrange_button);
    auto *column = popup_column(popup);
    auto *row = new QHBoxLayout;
    row->setSpacing(dialog_scaled(8));
    row->addWidget(new BodyLabel(tr_panel("Arrange spacing"), popup->body()), 1);
    arrange_gap_spin = make_spin(0, 9999, popup->body());
    arrange_gap_spin->setValue(200);
    row->addWidget(arrange_gap_spin);
    row->addWidget(unit_label(popup->body()));
    column->addLayout(row);
    connect(auto_arrange_button, &QAbstractButton::clicked, this, [this] { document_->auto_arrange(arrange_gap_spin->value()); });
}

void CollageSettingsPanel::build_background_popup() {
    auto *popup = popups_.value(background_button);
    auto *column = popup_column(popup);
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(dialog_scaled(4));
    auto add_fixed = [&](collage::BackgroundKind kind, const QString &text, const QString &caption) {
        auto *swatch = new CollageSwatch(collage::Background{kind}, text, popup->body());
        swatch->set_caption(caption);
        connect(swatch, &QAbstractButton::clicked, this, [this, kind] { choose_background(collage::Background{kind}); });
        swatches_.append(swatch);
        row->addWidget(swatch, 1);
    };
    // 色块下面的字短一点，完整的名字留给悬停提示。
    add_fixed(collage::BackgroundKind::Transparent, tr_panel("Transparent"), tr_panel("Clear"));
    add_fixed(collage::BackgroundKind::Auto, tr_panel("Auto"), tr_panel("Auto"));
    add_fixed(collage::BackgroundKind::White, tr_panel("White"), tr_panel("White"));
    add_fixed(collage::BackgroundKind::Black, tr_panel("Black"), tr_panel("Black"));
    more_block_ = new CollageSwatch(collage::Background{collage::BackgroundKind::Auto}, tr_panel("More"), popup->body());
    more_block_->set_more(true);
    more_block_->set_caption(tr_panel("More"));
    row->addWidget(more_block_, 1);
    // 五块同宽，取最长的说明文字。
    QList<CollageSwatch *> blocks = swatches_;
    blocks << more_block_;
    int widest = 0;
    for (auto *block : blocks) widest = std::max(widest, block->sizeHint().width());
    for (auto *block : blocks) block->setFixedWidth(widest);
    column->addLayout(row);

    favorites_ = favorite_colors();
    color_popup_ = new CollageColorPopup(this);
    connect(more_block_, &QAbstractButton::clicked, this, [this] { show_color_popup(); });
    connect(color_popup_->custom_button(), &QPushButton::clicked, this, &CollageSettingsPanel::add_favorite_color);
    build_favorites();
}

void CollageSettingsPanel::build_canvas_popup() {
    auto *popup = popups_.value(canvas_button);
    auto *column = popup_column(popup);
    auto *fixed = new QGridLayout;
    fixed->setHorizontalSpacing(dialog_scaled(8));
    fixed->setVerticalSpacing(dialog_scaled(8));
    fixed->setColumnStretch(0, 1);
    auto add_fixed = [&](int row, CheckBox *&check, SpinBox *&spin, const QString &text) {
        check = new CheckBox(text, popup->body());
        spin = make_spin(1, collage::MAX_FIXED_EDGE, popup->body());
        fixed->addWidget(check, row, 0);
        fixed->addWidget(spin, row, 1);
        fixed->addWidget(unit_label(popup->body()), row, 2);
    };
    add_fixed(0, fixed_width_check, fixed_width_spin, tr_panel("Fixed width"));
    add_fixed(1, fixed_height_check, fixed_height_spin, tr_panel("Fixed height"));
    // 锁在两行之间，两边都固定时才出现；位置一直留着，弹层不变宽。
    lock_button = icon_tool(popup->body(), tr_panel("Keep aspect ratio"), 28, 18);
    lock_button->setCheckable(true);
    QSizePolicy keep = lock_button->sizePolicy();
    keep.setRetainSizeWhenHidden(true);
    lock_button->setSizePolicy(keep);
    fixed->addWidget(lock_button, 0, 3, 2, 1, Qt::AlignVCenter);
    column->addLayout(fixed);
    connect(fixed_width_check, &QCheckBox::toggled, this, [this](bool on) {
        if (!syncing_) document_->set_fixed_width(on ? fixed_width_spin->value() : 0);
    });
    connect(fixed_height_check, &QCheckBox::toggled, this, [this](bool on) {
        if (!syncing_) document_->set_fixed_height(on ? fixed_height_spin->value() : 0);
    });
    connect(fixed_width_spin, &QSpinBox::valueChanged, this, [this](int value) {
        if (!syncing_ && fixed_width_check->isChecked()) document_->set_fixed_width(value);
    });
    connect(fixed_height_spin, &QSpinBox::valueChanged, this, [this](int value) {
        if (!syncing_ && fixed_height_check->isChecked()) document_->set_fixed_height(value);
    });
    connect(lock_button, &QToolButton::toggled, this, [this](bool on) {
        if (!syncing_) document_->set_keep_aspect(on);
    });

    column->addWidget(new Divider(popup->body()));
    auto *row = new QHBoxLayout;
    row->setSpacing(dialog_scaled(8));
    row->addWidget(new BodyLabel(tr_panel("Margins"), popup->body()), 1);
    margin_spin = make_spin(0, 9999, popup->body());
    row->addWidget(margin_spin);
    row->addWidget(unit_label(popup->body()));
    margin_more_button = icon_tool(popup->body(), tr_panel("Set each side separately"), 28, 14);
    margin_more_button->setCheckable(true);
    row->addWidget(margin_more_button);
    column->addLayout(row);
    margin_sides_ = new QWidget(popup->body());
    auto *grid = new QGridLayout(margin_sides_);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(dialog_scaled(8));
    grid->setVerticalSpacing(dialog_scaled(6));
    auto add_side = [&](int row_index, int column_index, const QString &name, SpinBox *&spin) {
        spin = make_spin(0, 9999, margin_sides_);
        auto *label = new BodyLabel(name, margin_sides_);
        grid->addWidget(label, row_index, column_index * 2);
        grid->addWidget(spin, row_index, column_index * 2 + 1);
    };
    add_side(0, 0, tr_panel("Top"), margin_top_spin);
    add_side(0, 1, tr_panel("Bottom"), margin_bottom_spin);
    add_side(1, 0, tr_panel("Left side"), margin_left_spin);
    add_side(1, 1, tr_panel("Right side"), margin_right_spin);
    margin_sides_->hide();
    column->addWidget(margin_sides_);
    connect(margin_more_button, &QToolButton::toggled, this, [this, popup](bool on) {
        margin_sides_->setVisible(on);
        margin_spin->setEnabled(!on);
        rebuild_icons();
        if (popup->isVisible()) popup->refit();
    });
    connect(margin_spin, &QSpinBox::valueChanged, this, [this](int value) {
        if (!syncing_) document_->set_margins({value, value, value, value});
    });
    for (auto *spin : {margin_top_spin, margin_bottom_spin, margin_left_spin, margin_right_spin})
        connect(spin, &QSpinBox::valueChanged, this, [this](int) {
            if (syncing_) return;
            document_->set_margins({margin_top_spin->value(), margin_bottom_spin->value(), margin_left_spin->value(), margin_right_spin->value()});
        });
}

void CollageSettingsPanel::rebuild_icons() {
    if (!undo_button) return;
    const auto &t = ui_tokens(this);
    const auto pixmap = [&](const QString &file, const QString &color) { return tinted_icon(ResourceManager::get_icon_path(file), color).pixmap(64, 64); };
    const auto icon_for = [&](const QString &file) {
        QIcon icon;
        icon.addPixmap(pixmap(file, t.fg), QIcon::Normal);
        icon.addPixmap(pixmap(file, t.fg_disabled), QIcon::Disabled);
        return icon;
    };
    for (auto *button : {undo_button, redo_button, lock_button, margin_more_button}) style_collage_tool(button);
    undo_button->setIcon(icon_for(QString::fromUtf8("撤回.svg")));
    redo_button->setIcon(icon_for(QString::fromUtf8("复原.svg")));
    QIcon lock;
    lock.addPixmap(pixmap("collage_lock_open.svg", t.fg_muted), QIcon::Normal, QIcon::Off);
    lock.addPixmap(pixmap("collage_lock.svg", collage_accent(this).name()), QIcon::Normal, QIcon::On);
    lock_button->setIcon(lock);
    QPixmap chevron = pixmap("collage_chevron.svg", t.fg_muted);
    if (margin_more_button->isChecked()) chevron = chevron.transformed(QTransform().rotate(180));
    margin_more_button->setIcon(QIcon(chevron));
}

void CollageSettingsPanel::show_color_popup() {
    if (color_popup_->take_closed_by(more_block_)) {
        sync();
        return;
    }
    // 点「更多」只是开弹层，它自己的选中状态跟着背景走。
    sync();
    color_popup_->popup_below(more_block_);
}

QStringList CollageSettingsPanel::default_favorite_colors() {
    QStringList colors;
    for (const QColor &color : {QColor::fromRgb(0xf2, 0xf2, 0xf2), QColor::fromRgb(0xd9, 0xd9, 0xd9), QColor::fromRgb(0xff, 0xe9, 0xa8),
                                QColor::fromRgb(0xcf, 0xe8, 0xff), QColor::fromRgb(0xff, 0xd9, 0xd9), QColor::fromRgb(0xd4, 0xf1, 0xd4)})
        colors << color.name(QColor::HexArgb);
    return colors;
}

QStringList CollageSettingsPanel::favorite_colors() const {
    const QStringList stored = get_tool_settings_manager()->get_collage_favorite_colors();
    if (stored.isEmpty()) return default_favorite_colors();
    if (stored == QStringList{NO_FAVORITES}) return {};
    return stored;
}

void CollageSettingsPanel::set_favorite_colors(const QStringList &colors) {
    favorites_ = colors;
    get_tool_settings_manager()->set_collage_favorite_colors(colors.isEmpty() ? QStringList{NO_FAVORITES} : colors);
    build_favorites();
    sync();
    emit favorites_changed(colors);
}

void CollageSettingsPanel::build_favorites() {
    for (auto *swatch : favorite_swatches_) {
        swatches_.removeOne(swatch);
        swatch->hide();
        swatch->deleteLater();
    }
    favorite_swatches_.clear();
    QWidget *host = color_popup_->swatch_host();
    delete host->layout();
    auto *grid = new QGridLayout(host);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(dialog_scaled(6));
    int index = 0;
    for (int i = 0; i < favorites_.size(); ++i) {
        const QColor color = color_from_text(favorites_[i]);
        if (!color.isValid()) continue;
        auto *swatch = new CollageSwatch(collage::Background{collage::BackgroundKind::Custom, color}, tr_panel("Favorite colors") + " " + color.name(), host);
        connect(swatch, &QAbstractButton::clicked, this, [this, color] {
            color_popup_->hide();
            choose_background(collage::Background{collage::BackgroundKind::Custom, color});
        });
        connect(swatch, &CollageSwatch::context_requested, this, [this, i](const QPoint &global) {
            auto *menu = new QMenu(this);
            menu->setAttribute(Qt::WA_DeleteOnClose, true);
            connect(menu->addAction(tr_panel("Edit color")), &QAction::triggered, this, [this, i] { edit_favorite_color(i); });
            connect(menu->addAction(tr_panel("Delete color")), &QAction::triggered, this, [this, i] {
                QStringList next = favorites_;
                next.removeAt(i);
                set_favorite_colors(next);
            });
            scale_dialog_font(*menu);
            configure_dialog_controls(*menu);
            menu->popup(global);
        });
        swatches_.append(swatch);
        favorite_swatches_.append(swatch);
        grid->addWidget(swatch, index / POPUP_COLUMNS, index % POPUP_COLUMNS);
        ++index;
    }
    host->updateGeometry();
    configure_dialog_controls(*host);
    if (color_popup_->isVisible()) color_popup_->refit();
}

void CollageSettingsPanel::choose_background(const collage::Background &background) {
    document_->set_background(background);
    // 点的是已选中的色块时文档不变、不发 changed，色块自己的选中状态要放回去。
    sync();
}

void CollageSettingsPanel::add_favorite_color() {
    if (favorites_.size() >= MAX_FAVORITES) return;
    // 取色对话框是模态的，弹层先收起来。
    close_popups();
    const QColor initial = document_->state().background.kind == collage::BackgroundKind::Custom ? document_->state().background.color : QColor(Qt::white);
    // 取色框开着时窗口可能被「保存后关闭」关掉。
    const QPointer<CollageSettingsPanel> alive(this);
    const auto chosen = pick_color(initial, background_button);
    if (!alive || !chosen) return;
    QStringList next = favorites_;
    next.append(color_text(*chosen));
    set_favorite_colors(next);
    document_->set_background({collage::BackgroundKind::Custom, *chosen});
}

void CollageSettingsPanel::edit_favorite_color(int index) {
    if (index < 0 || index >= favorites_.size()) return;
    close_popups();
    const QPointer<CollageSettingsPanel> alive(this);
    const auto chosen = pick_color(color_from_text(favorites_[index]), background_button);
    if (!alive || !chosen || index >= favorites_.size()) return;
    QStringList next = favorites_;
    next[index] = color_text(*chosen);
    set_favorite_colors(next);
}

void CollageSettingsPanel::set_enabled_for_content(bool has_images) {
    for (auto *button : settings_) {
        button->setEnabled(has_images);
        popups_.value(button)->body()->setEnabled(has_images);
    }
    if (!has_images) close_popups();
}

void CollageSettingsPanel::update_tooltips() {
    const bool free = document_->state().layout.mode == collage::Mode::Free;
    const bool vertical = document_->state().layout.mode == collage::Mode::Vertical;
    // 说明文字放在悬停提示里，不占弹层的位置。
    const QString fixed = free ? tr_panel("Content is only scaled down, proportionally, when it exceeds the fixed size.")
                               : tr_panel("Unchecked dimensions use the images' original sizes; gray values show the current size.");
    for (auto *widget : std::initializer_list<QWidget *>{fixed_width_check, fixed_height_check, fixed_width_spin, fixed_height_spin}) widget->setToolTip(fixed);
    size_button->set_description(vertical ? tr_panel("Every image is scaled to the same width, keeping its proportions.")
                                          : tr_panel("Every image is scaled to the same height, keeping its proportions."));
    gap_mode_switch->setToolTip(tr_panel("Click a gap value in the preview to edit it separately, or drag the gap to adjust it."));
    auto_arrange_button->set_description(tr_panel("Lay out the images in order, row by row. Undo with Ctrl+Z."));
    margin_spin->setToolTip(tr_panel("Margins are filled with the background color"));
}

void CollageSettingsPanel::update_visibility() {
    const auto &layout = document_->state().layout;
    const bool free = layout.mode == collage::Mode::Free;
    const bool vertical = layout.mode == collage::Mode::Vertical;
    for (auto *button : {size_button, gap_button}) {
        button->setVisible(!free);
        if (free) popups_.value(button)->hide();
    }
    auto_arrange_button->setVisible(free);
    if (!free) popups_.value(auto_arrange_button)->hide();
    align_vertical_track_->setVisible(vertical);
    align_horizontal_track_->setVisible(!vertical);
    // 逐个调整时统一的间距不起作用：置灰而不隐藏，弹层不跳大小。
    gap_uniform_row_->setEnabled(!layout.per_gap);
    update_tooltips();
}

void CollageSettingsPanel::update_fixed_controls() {
    const auto &state = document_->state();
    const QSize canvas = document_->layout().canvas;
    const bool width_fixed = state.layout.fixed_width > 0, height_fixed = state.layout.fixed_height > 0;
    fixed_width_check->setChecked(width_fixed);
    fixed_height_check->setChecked(height_fixed);
    fixed_width_spin->setValue(width_fixed ? state.layout.fixed_width : std::max(1, canvas.width()));
    fixed_height_spin->setValue(height_fixed ? state.layout.fixed_height : std::max(1, canvas.height()));
    fixed_width_spin->setEnabled(width_fixed);
    fixed_height_spin->setEnabled(height_fixed);
    lock_button->setVisible(width_fixed && height_fixed);
    lock_button->setChecked(state.keep_aspect);
}

void CollageSettingsPanel::update_buttons() {
    const auto &state = document_->state();
    const auto &layout = state.layout;
    const bool horizontal = layout.mode == collage::Mode::Horizontal;
    size_button->set_name(horizontal ? tr_panel("Image height") : tr_panel("Image width"));
    size_button->set_value(layout.unify == collage::UnifyTarget::Custom ? QString("%1 px").arg(layout.unify_custom) : unify_rows_.value(int(layout.unify))->text());
    gap_button->set_value(layout.per_gap ? tr_panel("Per gap") : QString::number(layout.gap));
    background_button->set_background(state.background);
    const auto edge = [](int value) { return value > 0 ? QString::number(value) : tr_panel("Auto"); };
    canvas_button->set_value(layout.fixed_width > 0 || layout.fixed_height > 0 ? edge(layout.fixed_width) + " × " + edge(layout.fixed_height) : tr_panel("Auto"));
    fit_level();
}

void CollageSettingsPanel::apply_level(int level) {
    level_ = level;
    mode_switch->set_compact(level >= 1);
    for (auto *button : settings_) button->set_compact(level >= 2);
}

void CollageSettingsPanel::fit_level() {
    // 从全部显示开始，放不下就再收一级；中间过程不会画出来。
    for (int level = 0; level <= MAX_LEVEL; ++level) {
        apply_level(level);
        layout()->invalidate();
        if (layout()->minimumSize().width() <= width()) return;
    }
}

QSize CollageSettingsPanel::minimumSizeHint() const { return QSize(0, height()); }

void CollageSettingsPanel::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (event->oldSize().width() != width()) fit_level();
}

void CollageSettingsPanel::sync() {
    const bool was = syncing_;
    syncing_ = true;
    const auto &state = document_->state();
    const auto &layout = state.layout;
    mode_switch->set_mode(layout.mode);
    undo_button->setEnabled(document_->can_undo());
    redo_button->setEnabled(document_->can_redo());
    update_fixed_controls();
    // 横向统一的是高度，「最宽 / 最窄」相应读成「最高 / 最矮」。
    const bool vertical_mode = layout.mode != collage::Mode::Horizontal;
    unify_rows_.value(int(collage::UnifyTarget::Largest))->setText(vertical_mode ? tr_panel("Widest image") : tr_panel("Tallest image"));
    unify_rows_.value(int(collage::UnifyTarget::Smallest))->setText(vertical_mode ? tr_panel("Narrowest image") : tr_panel("Shortest image"));
    for (auto it = unify_rows_.cbegin(); it != unify_rows_.cend(); ++it) it.value()->setChecked(it.key() == int(layout.unify));
    if (layout.unify_custom > 0) unify_spin->setValue(layout.unify_custom);
    unify_spin->setEnabled(layout.unify == collage::UnifyTarget::Custom);
    align_vertical_switch->setCurrentItem(align_route(layout.align));
    align_horizontal_switch->setCurrentItem(align_route(layout.align));
    gap_mode_switch->setCurrentItem(layout.per_gap ? "per_gap" : "uniform");
    gap_slider->setValue(std::min(layout.gap, 200));
    gap_spin->setValue(layout.gap);
    margin_spin->setValue(layout.margins.top);
    margin_top_spin->setValue(layout.margins.top);
    margin_bottom_spin->setValue(layout.margins.bottom);
    margin_left_spin->setValue(layout.margins.left);
    margin_right_spin->setValue(layout.margins.right);
    // 四边不一样时自动展开，别让单值框撒谎。
    const bool uniform_margins = layout.margins.top == layout.margins.bottom && layout.margins.top == layout.margins.left && layout.margins.top == layout.margins.right;
    if (!uniform_margins && !margin_more_button->isChecked()) margin_more_button->setChecked(true);
    for (auto *swatch : swatches_) {
        const auto background = swatch->background_value();
        swatch->setChecked(background == state.background);
    }
    // 选的是弹层里的颜色时，「更多」块显示这个颜色，并带选中环。
    const bool from_popup = state.background.kind == collage::BackgroundKind::Custom;
    more_block_->setChecked(from_popup);
    more_block_->set_shown_color(from_popup ? state.background.color : QColor());
    update_visibility();
    update_buttons();
    syncing_ = was;
}
}
