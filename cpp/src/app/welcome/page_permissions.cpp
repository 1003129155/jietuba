#include "app/permission_guide.h"
#include "core/permissions.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/buttons.h"
#include "app/welcome/demo_paint.h"
#include "app/welcome/pages.h"
#include <QIcon>
#include <QPainter>
#include <QTimer>

namespace jietuba {
namespace {
using namespace welcome_demo;

// The system's privacy list: the pointer turns on the switch beside the program.
// Drawn in 100% units under the window scale.
class PrivacyListDemo : public LoopingDemo {
public:
    static constexpr int DURATION_MS = 4200;
    static constexpr int TO_SWITCH_MS = 500, CLICK_MS = 1500, ON_MS = 1750;
    static constexpr int ROWS = 4, OURS = 2;
    static constexpr double ROW_H = 40;

    explicit PrivacyListDemo(QWidget *parent = nullptr) : LoopingDemo(DURATION_MS, parent), logo_(ResourceManager::get_resource_path(QString::fromUtf8("svg/托盘.svg"))) {
        setMinimumHeight(dialog_scaled(240));
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double scale = demo_scale();
        p.scale(scale, scale);
        const double w = width() / scale, h = height() / scale;
        const auto theme = welcome_theme();
        const int now = time();
        p.setOpacity(loop_opacity());

        const double list_h = ROWS * ROW_H;
        const QRectF window(12, (h - list_h - 44) / 2, w - 24, list_h + 44);
        draw_shadow(p, theme, window, 10);
        p.setPen(QPen(QColor(theme.demo.border), 1));
        p.setBrush(QColor(theme.demo.panel));
        p.drawRoundedRect(window, 10, 10);
        p.setPen(Qt::NoPen);
        const char *dots[] = {"#FF5F57", "#FEBC2E", "#28C840"};
        for (int i = 0; i < 3; ++i) {
            p.setBrush(QColor(dots[i]));
            p.drawEllipse(QPointF(window.x() + 16 + i * 14, window.y() + 16), 4.5, 4.5);
        }
        const double turned = ease(QEasingCurve::OutCubic, phase(now, CLICK_MS, ON_MS));
        QPointF target;
        for (int row = 0; row < ROWS; ++row) {
            const QRectF box(window.x() + 12, window.y() + 34 + row * ROW_H, window.width() - 24, ROW_H);
            if (row) {
                p.setPen(QPen(QColor(theme.demo.separator), 1));
                p.drawLine(box.topLeft(), box.topRight());
                p.setPen(Qt::NoPen);
            }
            const QRectF icon(box.x() + 4, box.center().y() - 11, 22, 22);
            const QRectF track(box.right() - 40, box.center().y() - 10, 36, 20);
            const bool ours = row == OURS;
            if (ours) {
                logo_.paint(&p, icon.toRect());
                p.setFont(pixel_font(13, QFont::DemiBold));
                p.setPen(QColor(theme.demo.text));
                p.drawText(QRectF(icon.right() + 10, box.y(), box.width() - 90, box.height()), Qt::AlignVCenter | Qt::AlignLeft, "jietuba");
                p.setPen(Qt::NoPen);
                target = track.center();
            } else {
                p.setBrush(with_alpha(theme.demo.text_soft, 90));
                p.drawRoundedRect(icon, 6, 6);
                p.drawRoundedRect(QRectF(icon.right() + 10, box.center().y() - 3, box.width() * (0.24 + 0.08 * row), 6), 3, 3);
            }
            const double on = ours ? turned : (row == 0 ? 1.0 : 0.0);
            p.setBrush(on > 0.5 ? theme_color() : with_alpha(theme.demo.text_soft, 110));
            p.drawRoundedRect(track, 10, 10);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(track.x() + 10 + 16 * on, track.center().y()), 8, 8);
        }
        const double travel = ease(QEasingCurve::InOutCubic, phase(now, TO_SWITCH_MS, CLICK_MS - 100));
        draw_cursor(p, lerp(QPointF(window.center().x(), window.bottom() - 10), target + QPointF(2, 2), travel));
    }
private:
    QIcon logo_;
};

class PermissionIllus : public IllustrationArea {
public:
    using IllustrationArea::IllustrationArea;
protected:
    void build_content() override {
        layout_->setContentsMargins(dialog_scaled(22), dialog_scaled(22), dialog_scaled(22), dialog_scaled(22));
        layout_->addWidget(new PrivacyListDemo(this), 1);
    }
};

constexpr permissions::Kind KINDS[] = {permissions::Kind::ScreenRecording, permissions::Kind::Accessibility};
QString page_title() { return welcome_tr("系统权限"); }
QString page_subtitle() { return welcome_tr("截图和录屏需要录屏权限，鼠标手势和自动粘贴需要辅助功能。现在不开也可以，之后能在设置里打开。"); }
QString reopen_note() { return welcome_tr("录屏开关打开后，重新打开截图吧才生效。"); }
QString state_text(permissions::Kind kind) {
    return permissions::allowed(kind) ? welcome_tr("✓ 已经允许") : welcome_tr("还没有允许");
}
}

PermissionPage::PermissionPage(QWidget *parent) : BasePage(page_title(), page_subtitle(), parent) {
    init();
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { show_state(); });
    timer->start(1000);
}

IllustrationArea *PermissionPage::create_illustration() { return new PermissionIllus(this); }

void PermissionPage::show_state() {
    for (const auto &row : rows_) {
        const QString text = state_text(row.kind);
        if (row.state->text() != text) row.state->setText(text);
    }
    // This process goes on seeing the old answer for screen recording, so the button stays until a new one.
    const bool waiting = !permissions::allowed(permissions::Kind::ScreenRecording);
    note_lbl_->setVisible(waiting);
    reopen_btn_->setVisible(waiting);
}

void PermissionPage::show_reopen_failed() { note_lbl_->setText(welcome_tr("无法重新打开。请退出截图吧后再打开。")); }

void PermissionPage::build_controls(QVBoxLayout *layout) {
    for (const auto kind : KINDS) {
        auto *button = new PushButton(welcome_tr("打开系统设置"));
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QPushButton::clicked, this, [kind] { request_permission(kind); });
        auto [row, name, state] = make_setting_row_with_refs(permission_name(kind), button, state_text(kind));
        // The names are the system's long ones.
        name->setWordWrap(true);
        layout->addWidget(row);
        rows_.push_back({kind, name, state, button});
    }
    layout->addSpacing(dialog_scaled(8));
    note_lbl_ = new QLabel(reopen_note());
    note_lbl_->setWordWrap(true);
    set_welcome_label_style(note_lbl_, "muted", 12, 400);
    layout->addWidget(note_lbl_);
    reopen_btn_ = new PushButton(welcome_tr("重新打开截图吧"));
    reopen_btn_->setCursor(Qt::PointingHandCursor);
    connect(reopen_btn_, &QPushButton::clicked, this, &PermissionPage::reopen_requested);
    layout->addWidget(reopen_btn_, 0, Qt::AlignLeft);
    show_state();
}

void PermissionPage::retranslate() {
    title_label->setText(page_title());
    subtitle_label->setText(page_subtitle());
    for (const auto &row : rows_) {
        row.name->setText(permission_name(row.kind));
        row.open->setText(welcome_tr("打开系统设置"));
    }
    note_lbl_->setText(reopen_note());
    reopen_btn_->setText(welcome_tr("重新打开截图吧"));
    show_state();
}
}
