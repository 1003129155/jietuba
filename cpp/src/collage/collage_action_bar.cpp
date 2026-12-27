#include "collage/collage_action_bar.h"
#include "collage/collage_popup.h"
#include "core/i18n.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QAction>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QToolButton>
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
QString tr_bar(const char *text) { return i18n_tr(text, "CollageSettingsPanel"); }
QString tr_zoom(const char *text) { return i18n_tr(text, "CollagePreview"); }

constexpr int BUTTON_MIN_WIDTH = 104;
constexpr int TOOL_SIZE = 32;
constexpr int TOOL_ICON = 18;
constexpr int ACTION_ICON = 20;
constexpr int ZOOM_LABEL_WIDTH = 56;
// 状态文字至少留这么宽，数字变化时右边的按钮不跟着在图标和文字之间跳。
constexpr int STATUS_WIDTH = 250;

QToolButton *tool(QWidget *parent, const QString &tip) {
    auto *button = new QToolButton(parent);
    button->setAutoRaise(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::NoFocus);
    button->setToolTip(tip);
    button->setFixedSize(dialog_scaled(TOOL_SIZE), dialog_scaled(TOOL_SIZE));
    button->setIconSize(QSize(dialog_scaled(TOOL_ICON), dialog_scaled(TOOL_ICON)));
    return button;
}

class VerticalLine : public QWidget {
public:
    explicit VerticalLine(QWidget *parent) : QWidget(parent) { setFixedSize(dialog_scaled(17), dialog_scaled(18)); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(QRect(width() / 2, 0, 1, height()), css_color(ui_tokens(this).divider));
    }
};
}

CollagePrimaryButton::CollagePrimaryButton(const QString &text, QWidget *parent) : PrimaryPushButton(text, parent) {
    setMinimumWidth(dialog_scaled(BUTTON_MIN_WIDTH));
    // 基类构造时调不到这里的 style_sheet()，自己再套一次。
    _apply_theme();
}

QString CollagePrimaryButton::style_sheet() const {
    const auto &t = ui_tokens(this);
    auto s = [this](double v) { return widget_scaled(this, v); };
    const auto accent = [this](double value) { return collage_accent(this, value).name(); };
    // 禁用时和旁边的普通按钮一样是灰的，看得出还不能点。
    return QString(R"(
    QPushButton { min-height: %1px; padding: %2px %3px; color: white;
     background: %4; border: 1px solid %4; border-bottom-color: %5; border-radius: %6px;
     font: 600 %7px %8; outline: none; }
    QPushButton:hover { background: %9; border-color: %9; border-bottom-color: %5; }
    QPushButton:pressed { background: %5; border-color: %5; }
    )").arg(s(INPUT_CONTENT_HEIGHT)).arg(s(INPUT_PADDING_V)).arg(s(18)).arg(accent(0.80), accent(0.64)).arg(s(INPUT_RADIUS)).arg(s(14)).arg(FONT_FAMILY, accent(0.72)) +
           QString("QPushButton:disabled { color: %1; background: %2; border-color: %3; }").arg(t.fg_disabled, t.control_pressed, t.control_border);
}

CollageActionBar::CollageActionBar(QWidget *parent) : QWidget(parent) {
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(dialog_scaled(18), dialog_scaled(12), dialog_scaled(16), dialog_scaled(12));
    layout->setSpacing(dialog_scaled(6));
    status_ = new CaptionLabel(this);
    status_->setWordWrap(false);
    status_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    zoom_group_ = new QWidget(this);
    auto *zoom = new QHBoxLayout(zoom_group_);
    zoom->setContentsMargins(0, 0, 0, 0);
    zoom->setSpacing(dialog_scaled(2));
    zoom_out_button = tool(zoom_group_, tr_zoom("Zoom out"));
    zoom_label = tool(zoom_group_, tr_zoom("Actual size"));
    zoom_label->setFixedWidth(dialog_scaled(ZOOM_LABEL_WIDTH));
    zoom_label->setText("100%");
    QFont font = zoom_label->font();
    font.setPixelSize(dialog_scaled(13));
    zoom_label->setFont(font);
    zoom_in_button = tool(zoom_group_, tr_zoom("Zoom in"));
    fit_button = tool(zoom_group_, tr_zoom("Fit to window"));
    for (auto *button : {zoom_out_button, zoom_label, zoom_in_button, fit_button}) zoom->addWidget(button);
    zoom->addWidget(new VerticalLine(zoom_group_));

    annotate_button = new TransparentPushButton(tr_bar("Annotate"), this);
    pin_button = new TransparentPushButton(tr_bar("Pin to screen"), this);
    annotate_button->setBaseIconSize(ACTION_ICON);
    pin_button->setBaseIconSize(ACTION_ICON);
    more_button = tool(this, tr_bar("More options"));
    save_button = new PushButton(tr_bar("Save..."), this);
    copy_button = new CollagePrimaryButton(tr_bar("Copy collage"), this);
    rebuild_icons();
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, &CollageActionBar::rebuild_icons);

    layout->addWidget(status_, 1);
    layout->addWidget(zoom_group_);
    layout->addWidget(annotate_button);
    layout->addWidget(pin_button);
    layout->addWidget(more_button);
    layout->addSpacing(dialog_scaled(6));
    layout->addWidget(save_button);
    layout->addSpacing(dialog_scaled(2));
    layout->addWidget(copy_button);

    more_menu = new QMenu(more_button);
    close_after_copy_action = more_menu->addAction(tr_bar("Close after copying"));
    close_after_save_action = more_menu->addAction(tr_bar("Close after saving"));
    auto *config = get_tool_settings_manager();
    close_after_copy_action->setCheckable(true);
    close_after_save_action->setCheckable(true);
    close_after_copy_action->setChecked(config->get_collage_close_after_copy());
    close_after_save_action->setChecked(config->get_collage_close_after_save());
    connect(close_after_copy_action, &QAction::toggled, this, [](bool on) { get_tool_settings_manager()->set_collage_close_after_copy(on); });
    connect(close_after_save_action, &QAction::toggled, this, [](bool on) { get_tool_settings_manager()->set_collage_close_after_save(on); });
    connect(more_button, &QToolButton::clicked, this, [this] {
        // 弹出的菜单是单独的窗口，字体和控件缩放每次都要重配。
        scale_dialog_font(*more_menu);
        configure_dialog_controls(*more_menu);
        const QSize size = more_menu->sizeHint();
        const QPoint anchor = more_button->mapToGlobal(QPoint(more_button->width(), 0));
        more_menu->popup(QPoint(anchor.x() - size.width(), anchor.y() - size.height() - dialog_scaled(4)));
    });

    connect(zoom_out_button, &QToolButton::clicked, this, &CollageActionBar::zoom_out_requested);
    connect(zoom_label, &QToolButton::clicked, this, &CollageActionBar::actual_size_requested);
    connect(zoom_in_button, &QToolButton::clicked, this, &CollageActionBar::zoom_in_requested);
    connect(fit_button, &QToolButton::clicked, this, &CollageActionBar::fit_requested);
    connect(copy_button, &QPushButton::clicked, this, &CollageActionBar::copy_requested);
    connect(save_button, &QPushButton::clicked, this, &CollageActionBar::save_requested);
    connect(annotate_button, &QPushButton::clicked, this, &CollageActionBar::annotate_requested);
    connect(pin_button, &QPushButton::clicked, this, &CollageActionBar::pin_requested);
    zoom_group_->hide();
    configure_dialog_controls(*this);
}

void CollageActionBar::rebuild_icons() {
    const auto &t = ui_tokens(this);
    const auto icon_for = [&](const QString &file) { return tinted_icon(ResourceManager::get_icon_path(file), t.fg_muted); };
    zoom_out_button->setIcon(icon_for("zoom_out.svg"));
    zoom_in_button->setIcon(icon_for("zoom_in.svg"));
    fit_button->setIcon(icon_for("fit_window.svg"));
    more_button->setIcon(icon_for("collage_more.svg"));
    for (auto *button : {zoom_out_button, zoom_label, zoom_in_button, fit_button, more_button}) style_collage_tool(button);
    annotate_button->setIcon(ResourceManager::get_icon_path(QString::fromUtf8("画笔.svg")));
    pin_button->setIcon(ResourceManager::get_icon_path(QString::fromUtf8("钉图.svg")));
}

void CollageActionBar::update_tooltips() {
    const auto tip = [this](const QString &name, const QString &reason) {
        if (!compact_) return reason;
        return reason.isEmpty() ? name : name + "\n" + reason;
    };
    annotate_button->setToolTip(tip(tr_bar("Annotate"), annotate_reason_));
    pin_button->setToolTip(tip(tr_bar("Pin to screen"), pin_reason_));
}

void CollageActionBar::set_output_enabled(QAbstractButton *button, bool enabled, const QString &reason) {
    button->setEnabled(enabled);
    const QString shown = enabled ? QString() : reason;
    if (button == annotate_button) annotate_reason_ = shown;
    else if (button == pin_button) pin_reason_ = shown;
    else button->setToolTip(shown);
    update_tooltips();
}

void CollageActionBar::set_annotating(bool on) {
    if (annotate_button->isHidden() == on) return;
    annotate_button->setVisible(!on);
    arrange();
}

void CollageActionBar::set_save_asks(bool asks) {
    const QString text = asks ? tr_bar("Save...") : tr_bar("Save");
    if (save_button->text() == text) return;
    save_button->setText(text);
    arrange();
}

void CollageActionBar::set_zoom(double zoom) { zoom_label->setText(QString("%1%").arg(int(std::lround(zoom * 100)))); }

void CollageActionBar::set_status(const QString &text) {
    if (status_full_ == text) return;
    status_full_ = text;
    zoom_group_->setVisible(!text.isEmpty());
    arrange();
}

void CollageActionBar::apply_compact(bool compact) {
    compact_ = compact;
    annotate_button->setText(compact ? QString() : tr_bar("Annotate"));
    pin_button->setText(compact ? QString() : tr_bar("Pin to screen"));
    update_tooltips();
}

void CollageActionBar::arrange() {
    const int status_width = std::max(dialog_scaled(STATUS_WIDTH), status_->fontMetrics().horizontalAdvance(status_full_) + 2);
    for (const bool compact : {false, true}) {
        if (compact_ != compact) apply_compact(compact);
        layout()->invalidate();
        if (layout()->sizeHint().width() - layout()->itemAt(0)->sizeHint().width() + status_width <= width()) break;
    }
    layout()->activate();
    const QString shown = status_->fontMetrics().elidedText(status_full_, Qt::ElideRight, status_->width());
    status_->setText(shown);
    status_->setToolTip(shown == status_full_ ? QString() : status_full_);
}

QSize CollageActionBar::minimumSizeHint() const { return QSize(0, layout()->minimumSize().height()); }

void CollageActionBar::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    arrange();
}
}
