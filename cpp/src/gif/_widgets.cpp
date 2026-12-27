#include "gif/_widgets.h"
#include "core/constants.h"
#include "core/resource_manager.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "gif/record_toolbar.h"
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QScreen>
#include <QTimer>

namespace jietuba {
namespace {
class PaintWatch : public QObject {
public:
    PaintWatch(QWidget &widget, QObject *context, std::function<void()> then) : QObject(&widget), context_(context), then_(std::move(then)) { widget.installEventFilter(this); }
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Paint) {
            watched->removeEventFilter(this);
            // The picture goes to the screen once the paint event is over.
            if (context_) QTimer::singleShot(0, context_, std::move(then_));
            deleteLater();
        }
        return false;
    }
private:
    QPointer<QObject> context_;
    std::function<void()> then_;
};
}

QString toolbar_style() {
    // Button fills match the capture toolbar.
    const auto tc = get_theme().theme_color();
    return QString(R"(
        .QWidget, .QLabel { background: transparent; border: none; color: #2a3243; }
        QPushButton { border: none; border-radius: %1px;
                       color: #2a3243; font-size: %2px; padding: 0; }
        QPushButton:hover { background: rgba(0,0,0,0.06); }
        QPushButton:pressed { background: rgba(0,0,0,0.12); }
        QPushButton:checked { background: rgba(%3,%4,%5,0.3); }
        QPushButton:disabled { color: #9aa3b1; }
    )")
        .arg(scaled(9))
        .arg(scaled(12))
        .arg(tc.red())
        .arg(tc.green())
        .arg(tc.blue());
}

void popup_menu(QMenu *menu, QWidget *anchor, bool below) {
    if (auto *toolbar = qobject_cast<RecordToolbar *>(anchor->window())) toolbar->track_capture_exclusion(menu);
    // The menu is always light, and the text colour must sit on ::item: the global
    // style sheet colours QMenu::item by UI theme, which a colour on QMenu alone does
    // not override, giving white text in dark mode.
    menu->setStyleSheet(QString(R"(
        QMenu { background: #fcfdff; color: #2a3243; border: 1px solid #dce2eb;
                 border-radius: %1px; padding: %2px; }
        QMenu::item { padding: %3px %4px %3px %7px; font-size: %5px;
                      border-radius: %6px; color: #2a3243; }
        QMenu::indicator { width: %4px; height: %4px; left: %8px; }
        QMenu::indicator:checked { image: url(:/svg/menu_check.svg); }
        QMenu::item:selected { background: #e6edf6; }
        QMenu::item:disabled { color: #929baa; }
        QMenu::separator { height: 1px; background: #e1e6ee; margin: %6px; }
    )")
                            .arg(scaled(8))
                            .arg(scaled(6))
                            .arg(scaled(7))
                            .arg(scaled(14))
                            .arg(scaled(12))
                            .arg(scaled(4))
                            .arg(scaled(20))
                            .arg(scaled(10)));
    const auto size = menu->sizeHint();
    const auto top = anchor->mapToGlobal(QPoint(0, 0));
    auto *screen = QApplication::screenAt(top);
    if (!screen) screen = QApplication::primaryScreen();
    const auto bounds = screen->availableGeometry();
    // Clear of the whole toolbar, whose edges lie outside its buttons.
    const auto toolbar = anchor->window()->geometry();
    const int gap = scaled(4);
    const int down = toolbar.bottom() + 1 + gap, up = toolbar.top() - size.height() - gap;
    int y = below ? down : up;
    if (y < bounds.top() || y + size.height() > bounds.bottom() + 1) y = below ? up : down;
    const int x = std::max(bounds.left(), std::min(top.x(), bounds.right() + 1 - size.width()));
    y = std::max(bounds.top(), std::min(y, bounds.bottom() + 1 - size.height()));
    QObject::connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    menu->popup(QPoint(x, y));
}

void when_painted(QWidget &widget, QObject *context, std::function<void()> then) { new PaintWatch(widget, context, std::move(then)); }

QIcon svg_icon(const QString &name, int size) {
    const QString path = ResourceManager::get_icon_path(name);
    QIcon icon = ResourceManager::get_icon(path, size);
    if (ON_MAC) {
        // Sizes are points there, two pixels each way on most screens.
        QPixmap dense = ResourceManager::get_icon(path, 2 * size).pixmap(QSize(2 * size, 2 * size), 1.0);
        dense.setDevicePixelRatio(2);
        icon.addPixmap(dense);
    }
    return icon;
}

ClickMenuButton::ClickMenuButton(std::vector<std::pair<QString, QVariant>> options, int default_index, QWidget *parent)
    : QPushButton(parent), options_(std::move(options)), current_index_(default_index) {
    update_text();
    setCursor(QCursor(Qt::PointingHandCursor));
    apply_style();
    connect(this, &QPushButton::clicked, this, &ClickMenuButton::show_menu);
}

void ClickMenuButton::apply_style() {
    setStyleSheet(QString("QPushButton { font-size: %1px; color: #333; padding: %2px %3px; border: none; border-radius: %4px; background: transparent; }"
                          "QPushButton:disabled { color: #bbb; }"
                          "QPushButton:hover { background: rgba(15,23,42,0.07); }")
                      .arg(scaled(12))
                      .arg(scaled(1))
                      .arg(scaled(5))
                      .arg(scaled(7)));
}

void ClickMenuButton::set_enabled(bool enabled) {
    if (!enabled && menu_) menu_->close();
    setEnabled(enabled);
}

void ClickMenuButton::show_menu() {
    if (!isEnabled()) return;
    if (menu_) {
        menu_->close();
        return;
    }
    auto *menu = new QMenu(this);
    menu_ = menu;
    connect(menu, &QMenu::aboutToHide, this, [this] { menu_ = nullptr; });
    for (int i = 0; i < static_cast<int>(options_.size()); ++i) {
        const auto &[label, value] = options_[i];
        const QString extra = detail ? detail(value) : QString();
        auto *action = new QAction(extra.isEmpty() ? label : label + '\t' + extra, menu);
        action->setCheckable(true);
        action->setChecked(i == current_index_);
        connect(action, &QAction::triggered, this, [this, i] { on_select(i); });
        menu->addAction(action);
    }
    popup_menu(menu, this, popup_below);
}

void ClickMenuButton::hideEvent(QHideEvent *event) {
    if (menu_) menu_->close();
    QPushButton::hideEvent(event);
}

void ClickMenuButton::on_select(int index) {
    current_index_ = index;
    update_text();
    emit option_selected(options_[index].second);
}
}
