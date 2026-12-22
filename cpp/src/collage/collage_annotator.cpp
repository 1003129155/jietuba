#include "collage/collage_annotator.h"
#include "canvas/items/text_item.h"
#include "canvas/scene.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "collage/collage_canvas.h"
#include "collage/collage_popup.h"
#include "collage/collage_preview.h"
#include "core/i18n.h"
#include "core/resource_manager.h"
#include "core/shortcut_manager.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "ui/base_settings_panel.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QEvent>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <QToolButton>
#include <algorithm>

namespace jietuba {
namespace {
constexpr int STRIP_GAP = 4;
constexpr int STRIP_MARGIN = 14;
constexpr int COLUMN_MARGIN = 6;
}

// ---- 工具栏 ----

CollageToolbar::CollageToolbar(QWidget *window, QWidget *strip, QWidget *lead, QWidget *tail, QWidget *column, int strip_height)
    : Toolbar(window, toolbar_layout::COLLAGE), strip_(strip), lead_(lead), tail_(tail), column_(column), strip_height_(strip_height) {
    vertical_ = true;
    // 位置固定，不给拖动手柄。
    drag_handle->hide();
    fit_strip();
    reload_layout();
}

int CollageToolbar::column_width() const { return width() + 2 * dialog_scaled(COLUMN_MARGIN); }

QWidget *CollageToolbar::open_panel() const {
    const auto all = panels();
    const auto found = std::find_if(all.begin(), all.end(), [](const QWidget *panel) { return !panel->isHidden(); });
    return found == all.end() ? nullptr : *found;
}

QRect CollageToolbar::strip_area() const {
    // 布局还没排过时控件自己的位置不可用，按窗口的边距算。
    const QMargins edge = parentWidget()->layout()->contentsMargins();
    return QRect(edge.left(), edge.top(), parentWidget()->width() - edge.left() - edge.right(), strip_->height());
}

void CollageToolbar::fit_strip() {
    const int room = strip_area().width();
    const int gap = dialog_scaled(STRIP_GAP), margin = dialog_scaled(STRIP_MARGIN);
    int widest = 0, tallest = 0;
    for (const QWidget *panel : panels())
        if (const auto *row = dynamic_cast<PanelRowLayout *>(panel->layout())) widest = std::max(widest, row->natural_width());
    panels_below_ = lead_->sizeHint().width() + tail_->sizeHint().width() + 4 * margin + widest > room;
    for (QWidget *panel : panels()) {
        if (auto *row = dynamic_cast<PanelRowLayout *>(panel->layout())) row->set_max_width(panels_below_ ? room : 0);
        if (panel->size() != panel->sizeHint()) panel->adjustSize();
        tallest = std::max(tallest, panel->height());
    }
    const int first = panels_below_ ? strip_height_ : std::max(strip_height_, tallest + 2 * gap);
    const int second = panels_below_ ? tallest + gap : 0;
    strip_->layout()->setContentsMargins(margin, 0, margin, second);
    strip_->setFixedHeight(first + second);
}

void CollageToolbar::place() {
    if (column_->isHidden()) return;
    fit_strip();
    const int margin = dialog_scaled(COLUMN_MARGIN), top = strip_area().bottom() + 1 + margin;
    if (squeezed_ || top + height() + margin > column_->geometry().bottom() + 1) reload_layout();
    move(column_->x() + margin, top);
    sync_all_panels_position();
}

void CollageToolbar::sync_panel_position(QWidget *panel, bool align_right) {
    if (!panel) return;
    if (align_right) {
        // 「…」的弹层从这一栏右边展开，和工具栏下端对齐。
        panel->move(column_->x() + column_width() + scaled(5), std::max(strip_area().bottom() + 1, geometry().bottom() + 1 - panel->height()));
        return;
    }
    // 设置用到才建，新建的可能更宽。
    const int strip = strip_->height();
    fit_strip();
    if (strip_->height() != strip) QTimer::singleShot(0, this, [this] { place(); });
    // 设置在窗口顶部，它的弹层一律往下展开。
    panel->setProperty("owner_toolbar", QVariant());
    const int margin = dialog_scaled(STRIP_MARGIN);
    // 有的设置占两行：只占一行的在同样高的位置里居中，换工具时画布不上下跳。
    const QPoint offset = panels_below_ ? QPoint(0, strip_height_ + (strip_->height() - dialog_scaled(STRIP_GAP) - strip_height_ - panel->height()) / 2)
                                        : QPoint(lead_->sizeHint().width() + 2 * margin, (strip_->height() - panel->height()) / 2);
    panel->move(strip_area().topLeft() + offset);
}

void CollageToolbar::reload_layout() {
    Toolbar::reload_layout();
    const int room = column_->geometry().bottom() - strip_area().bottom() - 2 * dialog_scaled(COLUMN_MARGIN);
    squeezed_ = !column_->isHidden() && height() > room;
    if (!squeezed_) return;
    // 窗口太矮排不下：从下面起把工具收进「…」。
    QStringList shown;
    for (const auto &value : toolbar_layout::load_layout(*get_tool_settings_manager(), layout_profile)) {
        const auto entry = value.toArray();
        if (entry[1].toString() == toolbar_layout::SHOW) shown.append(entry[0].toString());
    }
    for (int total = height(); !shown.isEmpty() && total > room;) {
        const QString key = shown.takeLast();
        total -= button_widths_.value(key);
        folded_keys_.prepend(key);
    }
    shown.append("more");
    arrange(shown);
}

// ---- 快捷键 ----

// 标注时的按键和截图里一样：工具键、撤销重做、删除，Esc 一层层退出。
class CollageAnnotator::Shortcuts : public ShortcutHandler {
public:
    explicit Shortcuts(CollageAnnotator *page) : page_(page) {
        reload();
        ShortcutManager::instance()->register_handler(this);
    }
    void reload() {
        QStringList keys = {"inapp_delete", "inapp_undo", "inapp_redo"};
        for (const auto &entry : ANNOTATION_TOOL_SHORTCUTS()) keys.append(entry.config_key);
        bindings_ = load_inapp_bindings(keys);
        mouse_bindings_ = load_inapp_mouse_bindings(keys);
    }
    ~Shortcuts() override { ShortcutManager::instance()->unregister_handler(this); }
    QString handler_name() const override { return "CollageAnnotator"; }
    bool owns_window(const QWidget *window) const override { return window == page_->window_; }
    bool is_active() override { return page_->active() && (!page_->accepts_keys || page_->accepts_keys()); }
    bool handle_mouse(QMouseEvent *event) override { return handle_key(event); }
    bool handle_key(QInputEvent *event) override {
        auto *view = page_->preview_;
        // 正在放置的折线先收按键：Esc 和回车只结束它，撤销退一个节点。
        if (view->route_key_to_tool(event, match(event, "inapp_undo"))) return true;
        if (event_key(event) == Qt::Key_Escape) return page_->handle_escape();
        if (match(event, "inapp_undo")) {
            emit page_->undo_requested();
            return true;
        }
        if (match(event, "inapp_redo")) {
            emit page_->redo_requested();
            return true;
        }
        if (match(event, "inapp_delete")) {
            // 没有选中标注时是在删图层，交给窗口。
            if (view->selected_drawing_item()) view->smart_edit_controller->delete_selected();
            else emit page_->delete_requested();
            return true;
        }
        for (const auto &entry : ANNOTATION_TOOL_SHORTCUTS()) {
            if (!match(event, entry.config_key)) continue;
            if (!event_is_auto_repeat(event)) page_->toolbar_->select_tool(entry.tool_id);
            return true;
        }
        return false;
    }

private:
    bool match(QInputEvent *event, const QString &key) const { return match_inapp_binding(event, key, bindings_, mouse_bindings_); }
    CollageAnnotator *page_;
    QHash<QString, KeyBinding> bindings_;
    QHash<QString, MouseBinding> mouse_bindings_;
};

// ---- 标注工具 ----

CollageAnnotator::CollageAnnotator(CollagePreview *preview, int bar_height, QWidget *window) : QObject(window), preview_(preview), window_(window) {
    top_bar_ = new QWidget(window);
    back_button_ = new TransparentPushButton(i18n_tr("Back to collage", "CollageAnnotator"), top_bar_);
    back_button_->setBaseIconSize(20);
    back_button_->setIcon(ResourceManager::get_icon_path("collage_back.svg"));
    back_button_->setFocusPolicy(Qt::NoFocus);
    auto *top = new QHBoxLayout(top_bar_);
    top->addWidget(back_button_);
    top->addStretch(1);
    history_buttons_ = new QWidget(top_bar_);
    auto *history = new QHBoxLayout(history_buttons_);
    history->setContentsMargins(0, 0, 0, 0);
    history->setSpacing(dialog_scaled(4));
    const auto history_button = [&](const char *tip) {
        auto *button = new QToolButton(history_buttons_);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        button->setToolTip(i18n_tr(tip, "CollageSettingsPanel"));
        button->setFixedSize(dialog_scaled(32), dialog_scaled(32));
        button->setIconSize(QSize(dialog_scaled(18), dialog_scaled(18)));
        history->addWidget(button);
        return button;
    };
    undo_button_ = history_button("Undo");
    redo_button_ = history_button("Redo");
    top->addWidget(history_buttons_);
    column_ = new QWidget(window);
    top_bar_->hide();
    column_->hide();

    // 工具栏和设置一建好就要按窗口的配色画。
    apply_theme();
    toolbar_ = new CollageToolbar(window, top_bar_, back_button_, history_buttons_, column_, bar_height);
    toolbar_->hide();
    column_->setFixedWidth(toolbar_->column_width());
    toolbar_->bind_canvas(preview);
    // 左栏随窗口大小、列表显隐和顶部条的高度变位置，工具栏跟着它。
    column_->installEventFilter(this);

    connect(back_button_, &QPushButton::clicked, this, &CollageAnnotator::back_requested);
    connect(toolbar_, &Toolbar::tool_changed, this, &CollageAnnotator::on_tool_changed);
    connect(undo_button_, &QToolButton::clicked, this, &CollageAnnotator::undo_requested);
    connect(redo_button_, &QToolButton::clicked, this, &CollageAnnotator::redo_requested);
    auto *stack = preview->canvas_scene->undo_stack;
    // 能不能撤销还看文档：撤到作废的记录时，栈自己不发 canUndoChanged。
    connect(stack, &QUndoStack::indexChanged, this, &CollageAnnotator::sync_history);
    sync_history();
    connect(&get_ui_scale(), &UIScaleManager::scale_changed, this, [this] { column_->setFixedWidth(toolbar_->column_width()); });
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] {
        apply_theme();
        toolbar_->apply_scale();
    });
    configure_dialog_controls(*top_bar_);
    shortcuts_ = std::make_unique<Shortcuts>(this);
}

CollageAnnotator::~CollageAnnotator() = default;

void CollageAnnotator::set_active(bool active) {
    if (active_ == active) return;
    // 上次标注之后可能改过键。
    if (active) shortcuts_->reload();
    if (!active) {
        preview_->finish_editing();
        toolbar_->select_tool("cursor");
    }
    active_ = active;
    top_bar_->setVisible(active);
    column_->setVisible(active);
    toolbar_->setVisible(active);
    if (active) toolbar_->raise();
}

bool CollageAnnotator::eventFilter(QObject *watched, QEvent *event) {
    if (watched == column_ && active_ && (event->type() == QEvent::Move || event->type() == QEvent::Resize)) toolbar_->place();
    return QObject::eventFilter(watched, event);
}

void CollageAnnotator::edit(QGraphicsItem *item) {
    auto *controller = preview_->smart_edit_controller.get();
    if (const auto tool = controller->get_item_tool_id(item)) toolbar_->select_tool(*tool);
    preview_->setFocus();
    if (auto *text = dynamic_cast<TextItem *>(item)) preview_->enter_text_edit_mode(text);
    else controller->select_item(item);
}

void CollageAnnotator::apply_theme() {
    const auto &t = ui_tokens(window_);
    const QColor under = layer_backdrop(window_);
    const auto doubled = [](QColor color) {
        color.setAlpha(std::min(255, color.alpha() * 2));
        return color;
    };
    PanelLook look;
    look.docked = true;
    look.ink = look.preview = painted_over(css_color(t.fg), under);
    look.sub = painted_over(css_color(t.fg_muted), under);
    look.fill = look.hover = css_color(t.item_hover);
    look.fill_hover = look.pressed = doubled(look.hover);
    look.divider = css_color(t.divider);
    look.accent = collage_accent(window_);
    look.checked = collage_checked_fill(window_);
    look.popup = css_color(t.popup_background);
    look.popup_border = css_color(t.control_border_bottom);
    // 工具栏和各设置都直接挂在窗口下。
    set_panel_look(window_, look);

    const auto icon = [&](const char *file) {
        const QString path = ResourceManager::get_icon_path(QString::fromUtf8(file));
        QIcon result = tinted_icon(path, t.fg);
        result.addPixmap(tinted_icon(path, t.fg_disabled).pixmap(64, 64), QIcon::Disabled);
        return result;
    };
    for (auto *button : {undo_button_, redo_button_}) style_collage_tool(button);
    undo_button_->setIcon(icon("撤回.svg"));
    redo_button_->setIcon(icon("复原.svg"));
}

void CollageAnnotator::sync_history() {
    const auto *document = preview_->canvas()->document();
    undo_button_->setEnabled(document->can_undo());
    redo_button_->setEnabled(document->can_redo());
}

void CollageAnnotator::on_tool_changed(const QString &tool_id) {
    auto *scene = preview_->canvas_scene;
    auto *tools = scene->tool_controller.get();
    if (!tools->get_tool(tool_id)) return;
    tools->activate(tool_id);
    preview_->tool_changed();
    emit tool_changed();
    if (tool_id == "cursor") return;
    toolbar_->show_tool_style(tool_id, tools->ctx, scene);
    QTimer::singleShot(0, preview_, [view = preview_] { view->setFocus(); });
}

bool CollageAnnotator::handle_escape() {
    if (preview_->cancel_drag()) return true;
    if (auto *text = preview_->get_active_text_item()) {
        preview_->end_text_edit(text);
        return true;
    }
    if (toolbar_->current_tool) {
        toolbar_->select_tool("cursor");
        return true;
    }
    return false;
}

void CollageAnnotator::paint(QPainter &painter) const {
    if (!active_) return;
    const auto &t = ui_tokens(window_);
    const QColor layer = css_color(t.layer), divider = css_color(t.divider);
    const QRect strip = top_bar_->geometry(), column = column_->geometry();
    painter.fillRect(strip, layer);
    painter.fillRect(column, layer);
    painter.fillRect(QRect(strip.left(), strip.bottom(), strip.width(), 1), divider);
    painter.fillRect(QRect(column.right(), column.top(), 1, column.height()), divider);
    // 「返回拼图」和工具设置之间的竖线，落在设置自己的范围里，设置收起时随它一起重画。
    if (const QWidget *panel = toolbar_->open_panel(); panel && !toolbar_->panels_below()) {
        const int length = dialog_scaled(20);
        painter.fillRect(QRect(panel->x(), panel->geometry().center().y() - length / 2, 1, length), divider);
    }
}
}
