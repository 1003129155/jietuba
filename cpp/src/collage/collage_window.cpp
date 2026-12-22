#include "collage/collage_window.h"
#include "canvas/scene.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "clipboard/ui/windows/pin_window.h"
#include "collage/collage_card.h"
#include "collage/collage_action_bar.h"
#include "collage/collage_annotator.h"
#include "collage/collage_async.h"
#include "collage/collage_canvas.h"
#include "collage/collage_crop.h"
#include "collage/collage_export.h"
#include "collage/collage_list.h"
#include "collage/collage_preview.h"
#include "collage/collage_settings_panel.h"
#include "core/clipboard_utils.h"
#include "core/i18n.h"
#include "core/platform_utils.h"
#include "core/save.h"
#include "core/shortcut_manager.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/action.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/save_image_dialog.h"
#include "ui/toast.h"
#include "ui/wait_bar.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QCursor>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <utility>

namespace jietuba {
namespace {
QString tr_window(const char *text) { return i18n_tr(text, "CollageWindow"); }
// 带数量的文案：按数量和当前语言选单复数形式，%n 换成数量。
QString tr_window_n(const char *text, int count) { return QCoreApplication::translate("CollageWindow", text, nullptr, count); }
QString full_text(int left_out) { return tr_window_n("%n image(s) were not added: the collage is full (about 2 GB of images)", left_out); }

QPointer<CollageWindow> &singleton() {
    static QPointer<CollageWindow> window;
    return window;
}

QString background_text(const collage::Background &background) {
    switch (background.kind) {
    case collage::BackgroundKind::Transparent: return "transparent";
    case collage::BackgroundKind::Auto: return "auto";
    case collage::BackgroundKind::White: return "white";
    case collage::BackgroundKind::Black: return "black";
    case collage::BackgroundKind::Custom: return background.color.name(QColor::HexArgb);
    }
    return "auto";
}

collage::Background background_from_text(const QString &text) {
    if (text == "transparent") return {collage::BackgroundKind::Transparent};
    if (text == "white") return {collage::BackgroundKind::White};
    if (text == "black") return {collage::BackgroundKind::Black};
    const QColor color = QColor::fromString(text);
    if (text.startsWith('#') && color.isValid()) return {collage::BackgroundKind::Custom, color};
    return {collage::BackgroundKind::Auto};
}

QString mode_text(collage::Mode mode) { return mode == collage::Mode::Free ? "free" : mode == collage::Mode::Horizontal ? "horizontal" : "vertical"; }
QString align_text(collage::Align align) { return align == collage::Align::Start ? "start" : align == collage::Align::End ? "end" : "center"; }

}

// 没在标注时的撤销、重做、删除，用用户给应用内快捷键设的键；标注时归标注工具。
class CollageWindow::Shortcuts : public ShortcutHandler {
public:
    explicit Shortcuts(CollageWindow *window) : window_(window) { ShortcutManager::instance()->register_handler(this); }
    ~Shortcuts() override { ShortcutManager::instance()->unregister_handler(this); }
    QString handler_name() const override { return "CollageWindow"; }
    bool owns_window(const QWidget *window) const override { return window == window_; }
    bool is_active() override { return !window_->annotating() && !window_->card_open(); }
    bool handle_mouse(QMouseEvent *event) override { return handle_key(event); }
    bool handle_key(QInputEvent *event) override {
        // 窗口开着时用户可能去设置里改了键，每次现读。
        static const QStringList names{"inapp_undo", "inapp_redo", "inapp_delete"};
        const auto keys = load_inapp_bindings(names);
        const auto buttons = load_inapp_mouse_bindings(names);
        const auto match = [&](const char *name) { return match_inapp_binding(event, name, keys, buttons); };
        if (match("inapp_undo")) window_->undo();
        else if (match("inapp_redo")) window_->redo();
        else if (match("inapp_delete")) window_->delete_pressed();
        else return false;
        return true;
    }

private:
    CollageWindow *window_;
};

struct CollageWindow::Job {
    // 开始生成时的样子：交付只算这之前的改动，生成期间改的不算已经带走。
    collage::Snapshot snapshot;
    std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
};

CollageWindow::CollageWindow(QWidget *parent) : FramelessWindow(parent), document_(new collage::CollageDocument(this)) {
    setObjectName("collageWindow");
    setWindowTitle(tr_window("Collage"));
    scale_dialog_font(*this);
    setAttribute(Qt::WA_DeleteOnClose, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(dialog_scaled(MINIMUM_WIDTH), dialog_scaled(MINIMUM_HEIGHT));
    resize(dialog_scaled(DEFAULT_WIDTH), dialog_scaled(DEFAULT_HEIGHT));
    fit_to_screen();
    default_delivery();

    auto *config = get_tool_settings_manager();
    auto *title_bar = new FluentTitleBar(this);
    configure_dialog_control(*title_bar);
    setTitleBar(title_bar);
    title_bar->setTitle(tr_window("Collage"));
    pin_button_ = new TitleBarPinButton(title_bar);
    configure_dialog_control(*pin_button_);
    pin_button_->setChecked(config->get_collage_on_top());
    pin_button_->setToolTip(pin_button_->isChecked() ? tr_window("Always on top: ON") : tr_window("Always on top: OFF"));
    connect(pin_button_, &QAbstractButton::clicked, this, &CollageWindow::on_toggle_pin);
    title_bar->hBoxLayout->insertWidget(title_bar->hBoxLayout->indexOf(title_bar->minBtn), pin_button_);

    apply_remembered_settings();

    list_ = new CollageList(document_, this);
    preview_ = new CollagePreview(document_, this);
    list_->draw_layer = [this](quint64 layer, const QSize &pixels) { return preview_->canvas()->layer_thumb(layer, pixels); };
    preview_->canvas()->layer_name = [this] {
        QSet<QString> used;
        for (const auto &layer : document_->state().layers) used.insert(layer.name);
        int number = 1;
        while (used.contains(tr_window("Annotations %1").arg(number))) ++number;
        return tr_window("Annotations %1").arg(number);
    };
    panel_ = new CollageSettingsPanel(document_, this);
    action_bar_ = new CollageActionBar(this);
    add_popup_ = new CollageAddPopup(this);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(dialog_scaled(1), title_bar->height(), dialog_scaled(1), dialog_scaled(1));
    root->setSpacing(0);
    root->addWidget(panel_);
    middle_ = new QHBoxLayout;
    middle_->setContentsMargins(0, 0, 0, 0);
    middle_->setSpacing(0);
    list_->setFixedWidth(dialog_scaled(LIST_WIDTH));
    middle_->addWidget(list_);
    middle_->addWidget(preview_, 1);
    root->addLayout(middle_, 1);
    root->addWidget(action_bar_);
    wait_bar_ = new WaitBar(this, QSize(dialog_scaled(220), dialog_scaled(6)));
    wait_bar_->hide();

    connect(document_, &collage::CollageDocument::changed, this, &CollageWindow::refresh);
    connect(document_, &collage::CollageDocument::rejected, this, &CollageWindow::on_rejected);
    connect(preview_, &CollagePreview::overlays_changed, this, &CollageWindow::sync_texts);
    connect(list_, &CollageList::selection_changed, this, &CollageWindow::sync_selection_from);
    connect(preview_, &CollagePreview::selection_changed, this, [this](const QSet<quint64> &ids) {
        list_->set_selection(ids);
        choose_drawing_layer();
    });
    auto *canvas = preview_->canvas();
    // 画在哪一层、改的是哪一层的标注，左栏就选中哪一层。
    const auto show_drawing_layer = [this](quint64 layer) {
        if (layer && preview_->drawing_mode()) select_layers({layer});
    };
    connect(canvas, &CollageCanvas::stroke_started, this, show_drawing_layer);
    connect(canvas, &CollageCanvas::active_layer_changed, this, show_drawing_layer);
    connect(canvas, &CollageCanvas::stroke_refused, this, [this] { toast(tr_window("This layer is hidden or locked")); });
    connect(preview_, &CollagePreview::edit_requested, this, [this](QGraphicsItem *item) {
        request_annotate();
        if (annotating_) annotator_->edit(item);
    });
    connect(list_, &CollageList::add_requested, this, &CollageWindow::open_add_popup);
    connect(add_popup_, &CollageAddPopup::files_requested, this, &CollageWindow::open_add_dialog);
    connect(add_popup_, &CollagePopup::closed, this, [this] { list_->set_add_active(false); });
    for (auto *grid : {add_popup_->grid(), preview_->guide_grid()}) connect(grid, &CollageHistoryGrid::chosen, this, &CollageWindow::add_from_history);
    connect(preview_, &CollagePreview::add_requested, this, &CollageWindow::open_add_dialog);
    connect(list_, &CollageList::remove_requested, this, &CollageWindow::remove_layers);
    connect(list_, &CollageList::visible_requested, this, [this](quint64 id, bool visible) { set_layers_visible({id}, visible); });
    connect(list_, &CollageList::unlock_requested, this, [this](quint64 id) { set_layers_locked({id}, false); });
    connect(list_, &CollageList::order_dragged, this, [this](const QList<quint64> &order) {
        preview_->finish_editing();
        if (document_->set_order(order)) return;
        refresh();
        const auto &layers = document_->state().layers;
        // 别的图层也不能越过锁定的。
        for (int i = 0; i < layers.size(); ++i)
            if (layers[i].locked && order.value(i) != layers[i].id) return toast(tr_window("The order cannot change across a locked layer"));
    });
    connect(list_, &CollageList::context_requested, this, &CollageWindow::show_context_menu);
    connect(preview_, &CollagePreview::context_requested, this, &CollageWindow::show_context_menu);
    connect(panel_, &CollageSettingsPanel::mode_requested, this, [this](collage::Mode mode) { request_mode(mode); });
    connect(panel_, &CollageSettingsPanel::undo_requested, this, &CollageWindow::undo);
    connect(panel_, &CollageSettingsPanel::redo_requested, this, &CollageWindow::redo);
    connect(action_bar_, &CollageActionBar::copy_requested, this, [this] { start_output(Output::Copy); });
    connect(action_bar_, &CollageActionBar::save_requested, this, [this] { start_output(Output::Save); });
    connect(action_bar_, &CollageActionBar::annotate_requested, this, &CollageWindow::request_annotate);
    connect(action_bar_, &CollageActionBar::zoom_out_requested, preview_, &CollagePreview::zoom_out);
    connect(action_bar_, &CollageActionBar::zoom_in_requested, preview_, &CollagePreview::zoom_in);
    connect(action_bar_, &CollageActionBar::actual_size_requested, preview_, &CollagePreview::actual_size);
    connect(action_bar_, &CollageActionBar::fit_requested, preview_, &CollagePreview::fit);
    connect(action_bar_, &CollageActionBar::pin_requested, this, [this] { start_output(Output::Pin); });

    busy_timer_.setSingleShot(true);
    busy_timer_.setInterval(BUSY_DELAY_MS);
    connect(&busy_timer_, &QTimer::timeout, this, &CollageWindow::show_busy_card);

    configure_dialog_controls(*this);
    refresh();
    shortcuts_ = std::make_unique<Shortcuts>(this);
    document_->clear_history();
    refresh();
}

CollageWindow::~CollageWindow() {
    *gone_ = true;
    if (job_) *job_->cancel = true;
    annotating_ = false;
    // 画布收尾时还会来问窗口，趁窗口还完整先拆掉。
    disconnect(document_, nullptr, this, nullptr);
    disconnect(preview_, nullptr, this, nullptr);
    disconnect(preview_->canvas(), nullptr, this, nullptr);
    delete std::exchange(annotator_, nullptr);
    delete std::exchange(preview_, nullptr);
    collage::forget_edge_colors();
    request_trim_working_set();
}

Toolbar *CollageWindow::canvas_toolbar() const { return annotating_ ? annotator_->toolbar() : nullptr; }

CanvasView *CollageWindow::canvas_view() const { return preview_; }

void CollageWindow::update_toolbar_position() {
    if (annotating_) annotator_->toolbar()->place();
}

CollageWindow *CollageWindow::existing() { return singleton().data(); }

CollageWindow *CollageWindow::instance() {
    if (!singleton()) singleton() = new CollageWindow;
    return singleton().data();
}

void CollageWindow::fit_to_screen() {
    auto *screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    // 窗口缩放大时默认和最小尺寸会超过屏幕，输出按钮掉到屏幕外。
    const QSize available = screen->availableGeometry().size();
    setMinimumSize(QSize(dialog_scaled(MINIMUM_WIDTH), dialog_scaled(MINIMUM_HEIGHT)).boundedTo(available));
    resize(size().boundedTo(available));
}

void CollageWindow::move_into_screen() {
    QRect frame = frameGeometry();
    auto *screen = QGuiApplication::screenAt(frame.center());
    if (!screen) screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    const QRect area = screen->availableGeometry();
    const QPoint before = frame.topLeft();
    frame.moveLeft(std::clamp(frame.left(), area.left(), std::max(area.left(), area.right() + 1 - frame.width())));
    frame.moveTop(std::clamp(frame.top(), area.top(), std::max(area.top(), area.bottom() + 1 - frame.height())));
    if (frame.topLeft() != before) move(frame.topLeft());
}

CollageWindow *CollageWindow::open_with(const QList<collage::NewImage> &images) {
    auto *window = instance();
    if (!window->isVisible()) {
        if (const auto size = get_tool_settings_manager()->get_collage_window_size().split(','); size.size() == 2) {
            const double factor = get_dialog_scale().factor();
            const QSize wanted(int(size[0].toInt() * factor), int(size[1].toInt() * factor));
            if (wanted.width() > 0 && wanted.height() > 0) window->resize(wanted.expandedTo(window->minimumSize()));
        }
        window->fit_to_screen();
        window->show();
        window->move_into_screen();
    }
    // 最小化的窗口 isVisible() 也为真，raise 和 activateWindow 不会把它还原。
    window->setWindowState(window->windowState() & ~Qt::WindowMinimized);
    window->raise();
    window->activateWindow();
    window->add_images(images);
    return window;
}

void CollageWindow::default_delivery() {
    // 接近上限的大图编码要几秒，放到后台线程写剪贴板。
    delivery.copy = [](const QImage &image) { deliver_image_async(image); };
    delivery.save = [](QWidget *parent, const QImage &image, const QString &base_name, std::function<void(bool)> done) {
        auto *config = get_tool_settings_manager();
        const QPointer<QWidget> window(parent);
        if (use_modern_save_dialog(config)) {
            const auto [outcome, path] = SaveImageDialog::run(parent, image, base_name, config);
            if (outcome != SaveImageDialog::Outcome::CLASSIC) return done(outcome == SaveImageDialog::Outcome::SAVED);
        }
        auto [file_path, selected_filter] = get_save_file_name(window, tr_window("Save collage"), SaveService(*config).suggest_path(base_name + ".png"),
                                                               "PNG (*.png);;JPG (*.jpg);;BMP (*.bmp);;WebP (*.webp);;PDF (*.pdf)");
        if (file_path.isEmpty()) return done(false);
        const QString format = ActionTools::format_from_save_path(file_path, selected_filter);
        if (QFileInfo(file_path).suffix().isEmpty()) {
            file_path += "." + format.toLower();
            if (!confirm_replace_file(window, file_path)) return done(false);
        }
        const SaveOptions options = SaveOptions::from_settings(*config);
        // 窗口中途关了也把文件写完，写不成照样提示。
        collage::run_async<bool>(
            qApp, "collage_save", [image, path = file_path, format, options] { return SaveService::save_qimage_to_path(image, path, format, options); },
            [window, done](const bool &saved) {
                if (!saved) show_warning_dialog(window, tr_window("Save Failed"), tr_window("Failed to save image."));
                done(saved);
            });
    };
    delivery.pin = [](const QImage &image) { return clipboard::pin_image(image) != nullptr; };
}

void CollageWindow::refresh() {
    const int count = document_->image_count();
    const bool empty = document_->state().layers.isEmpty();
    if (empty) leave_annotation();
    // 没有图层时左栏没有内容可放，添加的入口都在空状态里。
    list_->setVisible(!empty);
    if (empty) add_popup_->hide();
    list_->sync();
    preview_->sync(count > last_count_);
    if (preview_->selection() != list_->selection()) preview_->set_selection(list_->selection());
    choose_drawing_layer();
    panel_->sync();
    panel_->set_enabled_for_content(count > 0);
    refresh_outputs();
    sync_texts();
    mark_added_history();
    last_count_ = count;
    warn_if_oversize();
}

void CollageWindow::sync_texts() {
    action_bar_->set_status(preview_->status_text());
    action_bar_->set_zoom(preview_->zoom());
}

void CollageWindow::refresh_outputs() {
    const auto layout = document_->layout();
    const std::pair<QAbstractButton *, Output> buttons[] = {{action_bar_->copy_button, Output::Copy}, {action_bar_->save_button, Output::Save},
                                                            {action_bar_->pin_button, Output::Pin}};
    for (const auto &[button, output] : buttons) {
        const QString reason = output_block(output, layout);
        action_bar_->set_output_enabled(button, reason.isEmpty(), reason);
    }
    // 标注画在图层上，不受要交出去的像素数限制。
    const QString reason = output_block(Output::Save, layout);
    action_bar_->set_output_enabled(action_bar_->annotate_button, reason.isEmpty(), reason);
}

void CollageWindow::warn_if_oversize() {
    const bool oversize = document_->layout().oversize();
    const bool newly = oversize && !was_oversize_;
    was_oversize_ = oversize;
    if (!newly) return;
    const QSize canvas = document_->layout().canvas;
    const auto last_change = [history = document_->history()] { return history->command(history->index() - 1); };
    ask("oversize", tr_window("Very large collage"),
        tr_window("The collage is %1 × %2 px, and a side is over %3 px. It can only be saved as a file, and generating it may still fail. Cancel undoes the last change.")
            .arg(canvas.width())
            .arg(canvas.height())
            .arg(collage::WARN_EDGE),
        tr_window("Keep"), [] {}, true, [this, last_change, change = last_change()] {
            // 拖动没松手时后面的改动并在同一条记录里，一起撤销；另有新改动就不撤。
            if (change && change == last_change()) document_->undo();
        });
}

void CollageWindow::sync_selection_from(const QSet<quint64> &ids) {
    // 在左栏点了图层，接着的删除是对图层，不是对之前选中的那处标注。
    preview_->finish_editing();
    preview_->smart_edit_controller->clear_selection(true);
    preview_->set_selection(ids);
    choose_drawing_layer();
}

void CollageWindow::select_layers(const QSet<quint64> &ids) {
    list_->set_selection(ids);
    preview_->set_selection(ids);
    choose_drawing_layer();
}

void CollageWindow::choose_drawing_layer() {
    const auto &layers = document_->state().layers;
    const auto selected = list_->selection();
    quint64 chosen = 0;
    int drawings = 0;
    for (const auto &layer : layers) {
        if (layer.kind != collage::LayerKind::Vector || !selected.contains(layer.id)) continue;
        chosen = layer.id;
        ++drawings;
    }
    // 没有选中哪个标注层：正在画的那层还能画就接着画它，不然用最上面能画的；一个都没有时留空，落笔时新建。
    if (drawings != 1) {
        const quint64 current = annotating_ ? preview_->canvas()->active_layer() : 0;
        chosen = 0;
        for (const auto &layer : layers) {
            if (layer.kind != collage::LayerKind::Vector || !layer.visible || layer.locked) continue;
            if (!chosen || layer.id == current) chosen = layer.id;
        }
    }
    {
        const QSignalBlocker block(preview_->canvas());
        preview_->canvas()->set_active_layer(chosen);
    }
    if (!annotating_ || !preview_->drawing_mode() || !chosen || drawings > 0) return;
    list_->set_selection({chosen});
    preview_->set_selection({chosen});
}

void CollageWindow::add_drawing_layer() {
    preview_->finish_editing();
    const quint64 id = preview_->canvas()->add_layer();
    if (!id) return;
    select_layers({id});
    scroll_to_row(id);
}

void CollageWindow::scroll_to_row(quint64 id) {
    auto *row = list_->row_of(id);
    if (!row) return;
    // 新行还没排进滚动区，先排好再滚过去。
    layout()->activate();
    list_->layout()->activate();
    list_->row_list()->widget()->layout()->activate();
    list_->row_list()->ensureWidgetVisible(row);
}

QSet<quint64> CollageWindow::selected_images() const {
    QSet<quint64> ids = list_->selection();
    ids.removeIf([this](quint64 id) { return document_->state().index_of(id) < 0; });
    return ids;
}

void CollageWindow::set_layers_visible(const QSet<quint64> &ids, bool visible) {
    preview_->finish_editing();
    document_->set_layers_visible(ids, visible);
}

void CollageWindow::set_layers_locked(const QSet<quint64> &ids, bool locked) {
    preview_->finish_editing();
    document_->set_layers_locked(ids, locked);
}

void CollageWindow::toast(const QString &text) {
    last_toast_ = text;
    show_corner_toast(text, QRect(preview_->mapToGlobal(QPoint(0, 0)), preview_->size()));
}

qint64 CollageWindow::room_left() const {
    qint64 used = 0;
    for (const auto &image : document_->state().images) used += collage::pixel_count(image.pixels.size());
    return std::max<qint64>(0, collage::MAX_TOTAL_PIXELS - used);
}

void CollageWindow::report_import(const collage::ImportResult &result) {
    QStringList notes;
    if (result.unsupported_files > 0) {
        QStringList kinds;
        for (const auto &kind : result.unsupported_kinds) kinds << (kind.isEmpty() ? tr_window("no extension") : kind);
        notes << tr_window_n("%n file(s) are not images (%1) and were skipped", result.unsupported_files).arg(kinds.join(", "));
    }
    if (result.unreadable > 0) notes << tr_window_n("%n image(s) could not be read", result.unreadable);
    if (result.too_large > 0) notes << tr_window_n("%n image(s) are too large to open (over %1 megapixels)", result.too_large).arg(collage::READ_LIMIT_PIXELS / 1000000);
    if (result.no_room > 0) notes << full_text(result.no_room);
    if (result.images.isEmpty() && notes.isEmpty()) notes << tr_window("No images to add");
    if (!notes.isEmpty()) toast(notes.join("; "));
}

bool CollageWindow::can_add_now() {
    if (!busy() && !card_open()) return true;
    toast(tr_window("Finish the current step before adding images"));
    return false;
}

void CollageWindow::enqueue(Task start) {
    tasks_.append(std::move(start));
    run_next_task();
}

void CollageWindow::run_next_task() {
    if (task_running_) return;
    if (tasks_.isEmpty()) {
        if (!saving_) wait_bar_->dismiss();
        return;
    }
    task_running_ = true;
    show_wait();
    const Task start = tasks_.takeFirst();
    start([this] {
        task_running_ = false;
        run_next_task();
    });
}

void CollageWindow::show_wait() {
    // 贴在预览下沿，不挡中间的图。
    wait_bar_->center_on(preview_->mapTo(this, QPoint(preview_->width() / 2, preview_->height() - dialog_scaled(20))));
    wait_bar_->raise();
    wait_bar_->show_after(BUSY_DELAY_MS);
}

void CollageWindow::add_files(const QStringList &paths) {
    collage::MimeContent content;
    content.paths = paths;
    if (can_add_now()) add_content(content, {});
}

void CollageWindow::add_mime(const QMimeData *mime, const QString &fallback_name) {
    if (can_add_now()) add_content(collage::take_mime(mime), fallback_name);
}

void CollageWindow::add_content(const collage::MimeContent &content, const QString &fallback_name) {
    enqueue([this, content, fallback_name](const std::function<void()> &finish) {
        collage::run_async<collage::ImportResult>(
            this, "collage_import", [content, fallback_name, room = room_left(), gone = gone_] { return collage::read_mime(content, fallback_name, room, gone.get()); },
            [this, finish](const collage::ImportResult &result) {
                report_import(result);
                insert_images(result.images);
                finish();
            });
    });
}

void CollageWindow::add_from_clipboard() { add_mime(QApplication::clipboard()->mimeData(), collage::timed_name(tr_window("Clipboard"))); }

void CollageWindow::add_images(const QList<collage::NewImage> &images) {
    if (images.isEmpty()) return;
    if (!working()) {
        insert_images(images);
        return;
    }
    // 前面还有没读完的：排在它们后面，顺序才和用户加的一致。
    enqueue([this, images](const std::function<void()> &finish) {
        insert_images(images);
        finish();
    });
}

QList<quint64> CollageWindow::insert_images(const QList<collage::NewImage> &images) {
    if (images.isEmpty()) return {};
    preview_->finish_editing();
    qint64 room = room_left();
    QList<collage::NewImage> fitting;
    for (const auto &image : images) {
        room -= collage::pixel_count(image.image.size());
        if (room < 0) break;
        fitting.append(image);
    }
    if (fitting.size() < images.size()) toast(full_text(int(images.size() - fitting.size())));
    const auto ids = document_->add_images(fitting);
    if (ids.isEmpty()) return {};
    // 标注时还画在原来那层。
    if (annotating_) return ids;
    select_layers(QSet<quint64>(ids.begin(), ids.end()));
    scroll_to_row(ids.last());
    return ids;
}

void CollageWindow::remove_layers(QSet<quint64> ids) {
    if (ids.isEmpty()) return;
    preview_->finish_editing();
    ids.removeIf([this](quint64 id) { return document_->state().locked(id); });
    if (ids.isEmpty()) return toast(tr_window("This layer is hidden or locked"));
    preview_->canvas()->remove_layers(ids);
}

void CollageWindow::remove_selected() { remove_layers(list_->selection()); }

void CollageWindow::delete_pressed() {
    // 选着绘制工具时只删选中的标注（已由工具处理），不会连整层删掉；焦点在左栏时删的是图层。
    if (!preview_->drawing_mode() || list_->isAncestorOf(QApplication::focusWidget())) remove_selected();
}

void CollageWindow::undo() {
    // 拖到一半撤销：放弃这次拖动。
    if (preview_->cancel_drag()) return;
    preview_->finish_editing();
    document_->undo();
}

void CollageWindow::redo() {
    if (preview_->cancel_drag()) return;
    preview_->finish_editing();
    document_->redo();
}

void CollageWindow::on_rejected(int error) {
    switch (collage::LayoutError(error)) {
    case collage::LayoutError::CanvasTooSmall: toast(tr_window("The fixed canvas is too small for these images")); break;
    case collage::LayoutError::ImageTooSmall: toast(tr_window("That would shrink an image below 4 px")); break;
    case collage::LayoutError::TooLarge: toast(tr_window("That would make the collage over %1 px on a side").arg(collage::MAX_CANVAS_EDGE)); break;
    default: break;
    }
    // 被拒绝的改动还留在设置面板的输入框里。
    panel_->sync();
}

void CollageWindow::open_add_popup() {
    if (annotating_) return add_drawing_layer();
    if (add_popup_->take_closed_by(list_->add_tile()) || !can_add_now()) return;
    if (add_popup_->grid()->item_count() == 0) {
        open_add_dialog();
        return;
    }
    list_->set_add_active(true);
    add_popup_->popup_beside(list_->add_tile());
}

void CollageWindow::open_add_dialog() {
    auto *dialog = new QFileDialog(this, tr_window("Add images"), QStandardPaths::writableLocation(QStandardPaths::PicturesLocation), collage::open_dialog_filter());
    dialog->setFileMode(QFileDialog::ExistingFiles);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    connect(dialog, &QFileDialog::filesSelected, this, [this](const QStringList &files) { add_files(files); });
    dialog->open();
}

void CollageWindow::show_context_menu(quint64 id, const QPoint &global) {
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose, true);
    const auto ids = list_->selection();
    if (id == 0 || ids.isEmpty()) {
        connect(menu->addAction(tr_window("Add images...")), &QAction::triggered, this, &CollageWindow::open_add_dialog);
        connect(menu->addAction(tr_window("Paste")), &QAction::triggered, this, &CollageWindow::add_from_clipboard);
    } else {
        const auto &state = document_->state();
        const bool free = state.layout.mode == collage::Mode::Free;
        const auto images = selected_images();
        const auto any = [&](auto test) { return std::any_of(state.layers.begin(), state.layers.end(), [&](const collage::LayerEntry &layer) { return ids.contains(layer.id) && test(layer); }); };
        const bool locked = any([](const auto &layer) { return layer.locked; });
        const bool shown = any([](const auto &layer) { return layer.visible; });
        // 锁定的图层只能看、复制和解锁。标注时左栏没有图片，看不出移到了哪里，换顺序用拖动。
        if (!locked && !annotating_) {
            connect(menu->addAction(free ? tr_window("Bring forward") : tr_window("Move up")), &QAction::triggered, this, [this, ids] { document_->move_up(ids); });
            connect(menu->addAction(free ? tr_window("Send backward") : tr_window("Move down")), &QAction::triggered, this, [this, ids] { document_->move_down(ids); });
            connect(menu->addAction(free ? tr_window("Bring to front") : tr_window("Move to top")), &QAction::triggered, this, [this, ids] { document_->bring_to_front(ids); });
            connect(menu->addAction(free ? tr_window("Send to back") : tr_window("Move to bottom")), &QAction::triggered, this, [this, ids] { document_->send_to_back(ids); });
        }
        if (free && !locked && !images.isEmpty())
            connect(menu->addAction(tr_window("Restore original size")), &QAction::triggered, this, [this, images] {
                if (document_->restore_original_size(images) != collage::CollageDocument::RestoreResult::NeedsFixedRemoval) return;
                ask("restore_drops_fixed", tr_window("Restore original size?"), tr_window("The fixed canvas is too small for the original size. The fixed size will be removed."),
                    tr_window("Restore"), [this, images] { document_->restore_original_size(images, true); });
            });
        menu->addSeparator();
        if (!locked && !images.isEmpty()) {
            connect(menu->addAction(tr_window("Rotate left")), &QAction::triggered, this, [this] { transform_selected(collage::Transform::RotateLeft); });
            connect(menu->addAction(tr_window("Rotate right")), &QAction::triggered, this, [this] { transform_selected(collage::Transform::RotateRight); });
            connect(menu->addAction(tr_window("Flip horizontally")), &QAction::triggered, this, [this] { transform_selected(collage::Transform::FlipHorizontal); });
            connect(menu->addAction(tr_window("Flip vertically")), &QAction::triggered, this, [this] { transform_selected(collage::Transform::FlipVertical); });
            if (images.size() == 1) connect(menu->addAction(tr_window("Crop...")), &QAction::triggered, this, &CollageWindow::crop_selected);
            const bool edited = std::any_of(state.images.begin(), state.images.end(),
                                            [&images](const collage::CollageImage &image) { return images.contains(image.id) && image.pixels.cacheKey() != image.original.cacheKey(); });
            if (edited) connect(menu->addAction(tr_window("Restore the original image")), &QAction::triggered, this, &CollageWindow::restore_selected_pixels);
            menu->addSeparator();
        }
        if (images.size() == 1) connect(menu->addAction(tr_window("Copy this image")), &QAction::triggered, this, [this, id = *images.begin()] { copy_image(id); });
        menu->addSeparator();
        connect(menu->addAction(shown ? tr_window("Hide") : tr_window("Show")), &QAction::triggered, this, [this, ids, shown] { set_layers_visible(ids, !shown); });
        connect(menu->addAction(locked ? tr_window("Unlock") : tr_window("Lock")), &QAction::triggered, this, [this, ids, locked] { set_layers_locked(ids, !locked); });
        if (!locked) connect(menu->addAction(tr_window("Remove")), &QAction::triggered, this, [this, ids] { remove_layers(ids); });
    }
    // 弹出菜单用样式自带的菜单字体，不跟窗口走。
    scale_dialog_font(*menu);
    configure_dialog_controls(*menu);
    menu->popup(global);
}

void CollageWindow::edit_pixels(const QSet<quint64> &ids, std::function<QImage(const QImage &)> edit) {
    struct Edited {
        qint64 key = 0;
        QImage image;
    };
    using EditedImages = QHash<quint64, Edited>;
    const auto current = [this, ids] {
        EditedImages images;
        for (const auto &image : document_->state().images)
            if (ids.contains(image.id)) images.insert(image.id, {image.pixels.cacheKey(), image.pixels});
        return images;
    };
    const auto run = [edit](EditedImages images) {
        for (auto &item : images) item.image = edit(item.image);
        return images;
    };
    const auto apply = [this](const EditedImages &images) {
        QHash<quint64, QImage> changed;
        for (auto it = images.begin(); it != images.end(); ++it) {
            // 处理期间图被删了或像素又变了：这次的结果作废。
            const auto *image = document_->state().find(it.key());
            if (image && image->pixels.cacheKey() == it->key && !it->image.isNull()) changed.insert(it.key(), it->image);
        }
        if (!changed.isEmpty()) document_->replace_pixels(changed);
    };
    qint64 pixels = 0;
    const EditedImages now = current();
    for (const auto &item : now) pixels += collage::pixel_count(item.image.size());
    if (now.isEmpty()) return;
    if (!working() && pixels <= collage::INLINE_PIXELS) {
        apply(run(now));
        return;
    }
    // 像素等轮到时再取：连点两次旋转，第二次要接着第一次的结果。
    enqueue([this, current, run, apply](const std::function<void()> &finish) {
        collage::run_async<EditedImages>(this, "collage_edit", [run, images = current()] { return run(images); },
                                         [apply, finish](const EditedImages &images) {
                                             apply(images);
                                             finish();
                                         });
    });
}

void CollageWindow::transform_selected(collage::Transform transform) {
    edit_pixels(selected_images(), [transform](const QImage &image) { return collage::transformed(image, transform); });
}

void CollageWindow::crop_selected() {
    const auto ids = selected_images();
    if (ids.size() != 1) return;
    const quint64 id = *ids.begin();
    const auto *image = document_->state().find(id);
    if (!image) return;
    auto *editor = new CollageCropEditor(image->pixels);
    if (card_) card_->dismiss();
    QPointer<CollageCropEditor> editor_guard(editor);
    card_ = CollageCard::show_in(this, tr_window("Crop image"), tr_window("Set how many pixels to trim from each edge."),
                                 {{tr_window("Cancel"), false, {}}, {tr_window("Crop"), true, [this, id, editor_guard](bool) {
                                                                        if (!editor_guard) return;
                                                                        const QMargins trim = editor_guard->trim();
                                                                        if (!trim.isNull()) edit_pixels({id}, [trim](const QImage &pixels) { return collage::cropped(pixels, trim); });
                                                                    }}},
                                 {}, 0, editor);
}

void CollageWindow::restore_selected_pixels() {
    const auto ids = list_->selection();
    QHash<quint64, QImage> changed;
    for (const auto &image : document_->state().images)
        if (ids.contains(image.id) && image.pixels.cacheKey() != image.original.cacheKey()) changed.insert(image.id, QImage());
    if (!changed.isEmpty()) document_->replace_pixels(changed, true);
}

CollageCard *CollageWindow::card() const { return card_ && card_->isVisible() ? card_.data() : nullptr; }

bool CollageWindow::card_open() const { return card() || (busy_card_ && busy_card_->isVisible()); }

bool CollageWindow::confirm_skipped(const QString &key) const { return get_tool_settings_manager()->get_collage_skipped_confirms().contains(key); }

void CollageWindow::remember_skip(const QString &key) {
    auto *config = get_tool_settings_manager();
    auto keys = config->get_collage_skipped_confirms();
    if (!keys.contains(key)) keys << key;
    config->set_collage_skipped_confirms(keys);
}

void CollageWindow::ask(const QString &key, const QString &title, const QString &message, const QString &accept_text, std::function<void()> accept, bool remember,
                        std::function<void()> on_cancel) {
    if (confirm_skipped(key)) {
        accept();
        return;
    }
    if (card_) card_->dismiss();
    add_popup_->hide();
    panel_->close_popups();
    card_ = CollageCard::show_in(this, title, message,
                                 {{tr_window("Cancel"), false, [on_cancel = std::move(on_cancel)](bool) {
                                       if (on_cancel) on_cancel();
                                   }},
                                  {accept_text, true, [this, key, accept = std::move(accept), remember](bool skip) {
                                                                        if (remember && skip) remember_skip(key);
                                                                        accept();
                                                                    }}},
                                 remember ? tr_window("Don't ask again") : QString(), 0);
}

void CollageWindow::request_mode(collage::Mode mode) {
    const auto current = document_->state().layout.mode;
    if (mode == current) return;
    const bool loses_layout = current == collage::Mode::Free && !document_->free_layout_untouched();
    if (!loses_layout) {
        document_->set_mode(mode);
        return;
    }
    ask("free_to_linear", tr_window("Switch layout?"), tr_window("Free positions and sizes will be replaced by an ordered layout. You can undo this."),
        tr_window("Switch"), [this, mode] { document_->set_mode(mode); });
}

void CollageWindow::request_annotate() {
    if (annotating_ || !output_allowed(Output::Save)) return;
    if (!annotator_) {
        annotator_ = new CollageAnnotator(preview_, panel_->height(), this);
        annotator_->accepts_keys = [this] { return !card_open(); };
        connect(annotator_, &CollageAnnotator::back_requested, this, &CollageWindow::leave_annotation);
        connect(annotator_, &CollageAnnotator::undo_requested, this, &CollageWindow::undo);
        connect(annotator_, &CollageAnnotator::redo_requested, this, &CollageWindow::redo);
        connect(annotator_, &CollageAnnotator::delete_requested, this, &CollageWindow::delete_pressed);
        connect(annotator_, &CollageAnnotator::tool_changed, this, &CollageWindow::choose_drawing_layer);
        static_cast<QVBoxLayout *>(layout())->insertWidget(1, annotator_->top_bar());
        middle_->insertWidget(1, annotator_->column());
    }
    show_annotation(true);
}

void CollageWindow::show_annotation(bool on) {
    annotating_ = on;
    add_popup_->hide();
    panel_->close_popups();
    setUpdatesEnabled(false);
    panel_->setVisible(!on);
    annotator_->set_active(on);
    action_bar_->set_annotating(on);
    list_->set_drawings_only(on);
    // 进来就看得出画在哪一层。
    if (const quint64 layer = preview_->canvas()->active_layer(); on && layer) select_layers({layer});
    layout()->activate();
    if (on) annotator_->toolbar()->place();
    setUpdatesEnabled(true);
    preview_->setFocus();
    sync_texts();
}

void CollageWindow::leave_annotation() {
    if (annotating_) show_annotation(false);
}

void CollageWindow::copy_image(quint64 id) {
    const auto *image = document_->state().find(id);
    if (!image || image->pixels.isNull()) return;
    delivery.copy(image->pixels);
    toast(tr_window("Image copied"));
}

QString CollageWindow::output_block(Output output, const collage::Layout &layout) const {
    if (document_->state().layers.isEmpty()) return tr_window("Add images first");
    if (!layout.ok()) return tr_window("The fixed canvas is too small for these images");
    if (output != Output::Save && (layout.oversize() || collage::pixel_count(layout.canvas) > MAX_SHARE_PIXELS))
        return tr_window("This collage is %1 × %2 px. Copying and pinning allow at most %3 px on a side and %4 million pixels; save it as a file instead.")
            .arg(layout.canvas.width())
            .arg(layout.canvas.height())
            .arg(collage::WARN_EDGE)
            .arg(MAX_SHARE_PIXELS / 1000000);
    return {};
}

bool CollageWindow::output_allowed(Output output, QString *reason) const {
    const QString block = output_block(output, document_->layout());
    if (reason) *reason = block;
    return block.isEmpty();
}

bool CollageWindow::start_output(Output output) {
    if (busy()) return false;
    // 正在输入的文字先落定，它也算进这次的输出。
    preview_->finish_editing();
    if (working()) {
        // 刚点的旋转、刚拖进来的图还没处理完：等它们完成再生成，不输出旧的样子。
        enqueue([this, output](const std::function<void()> &finish) {
            finish();
            start_output(output);
        });
        return true;
    }
    QString reason;
    if (!output_allowed(output, &reason)) {
        toast(reason);
        return false;
    }
    job_ = std::make_shared<Job>();
    job_->snapshot = preview_->canvas()->snapshot();
    const quint64 token = ++token_;
    busy_timer_.start();
    const auto job = job_;
    collage::render_collage(this, job->snapshot, job->cancel, [this, token, output](const QImage &image, collage::ComposeError error) { finish_output(token, output, image, error); });
    return true;
}

void CollageWindow::show_busy_card() {
    if (!job_ || busy_card_) return;
    busy_card_ = CollageCard::show_in(this, tr_window("Generating collage..."), tr_window("Large collages take a moment."),
                                      {{tr_window("Cancel"), false, [this](bool) { cancel_output(); }}}, {}, 0);
}

void CollageWindow::cancel_output() {
    if (job_) *job_->cancel = true;
    job_.reset();
    ++token_;
    busy_timer_.stop();
}

void CollageWindow::finish_output(quint64 token, Output output, const QImage &image, collage::ComposeError error) {
    if (token != token_ || !job_) return;
    const auto job = std::exchange(job_, nullptr);
    busy_timer_.stop();
    if (busy_card_) busy_card_->dismiss();
    if (error == collage::ComposeError::Canceled) return;
    if (error != collage::ComposeError::None || image.isNull()) {
        toast(error == collage::ComposeError::OutOfMemory || error == collage::ComposeError::TooLarge ? tr_window("Not enough memory to generate this collage")
                                                                                                       : tr_window("Could not generate the collage"));
        return;
    }
    deliver(output, image, job->snapshot);
}

void CollageWindow::close_after(Output output) {
    auto *config = get_tool_settings_manager();
    if ((output == Output::Copy && config->get_collage_close_after_copy()) || (output == Output::Save && config->get_collage_close_after_save())) close();
}

void CollageWindow::deliver(Output output, const QImage &image, const collage::Snapshot &snapshot) {
    switch (output) {
    case Output::Copy:
        delivery.copy(image);
        delivered_.emplace(snapshot);
        toast(tr_window("Collage copied"));
        close_after(output);
        break;
    case Output::Save: {
        const QString base_name = "collage_" + QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        saving_ = true;
        // 保存对话框自带事件循环，写盘又在后台，期间窗口可能已经关掉。
        QPointer<CollageWindow> self(this);
        const auto save = delivery.save;
        save(this, image, base_name, [self, output, snapshot](bool saved) {
            if (!self) return;
            self->saving_ = false;
            self->run_next_task();
            if (saved) {
                self->delivered_.emplace(snapshot);
                self->toast(tr_window("Collage saved"));
                self->close_after(output);
            }
            if (self) emit self->output_done(int(output));
        });
        // 选完文件还在写盘。
        if (self && saving_) show_wait();
        return;
    }
    case Output::Pin:
        // 没钉成（图为空、或用户在「钉图太小」里选了否）不算交付。
        if (!delivery.pin(image)) break;
        delivered_.emplace(snapshot);
        toast(tr_window("Pinned to the screen"));
        break;
    }
    emit output_done(int(output));
}

void CollageWindow::on_toggle_pin(bool on) {
    get_tool_settings_manager()->set_collage_on_top(on);
    pin_button_->setToolTip(on ? tr_window("Always on top: ON") : tr_window("Always on top: OFF"));
    set_window_topmost(static_cast<quintptr>(winId()), on);
}

void CollageWindow::showEvent(QShowEvent *event) {
    FramelessWindow::showEvent(event);
    if (!event->spontaneous() && pin_button_->isChecked()) set_window_topmost(static_cast<quintptr>(winId()), true);
    if (!event->spontaneous()) refresh_history();
}

void CollageWindow::refresh_history() {
    const quint64 seq = ++history_seq_;
    const auto show = [this](const QList<collage::HistoryImage> &items) {
        add_popup_->grid()->set_items(items);
        if (add_popup_->isVisible()) add_popup_->refit();
        preview_->set_history(items);
        mark_added_history();
    };
    if (!history.ready()) {
        show({});
        return;
    }
    collage::run_async<QList<collage::HistoryImage>>(this, "collage_history", [recent = history.recent] { return recent(HISTORY_LIMIT); },
                                                     [this, seq, show](const QList<collage::HistoryImage> &items) {
                                                         if (seq == history_seq_) show(items);
                                                     });
}

void CollageWindow::mark_added_history() {
    QSet<qint64> added;
    for (const auto &image : document_->state().images)
        if (const auto it = history_ids_.constFind(image.id); it != history_ids_.cend()) added.insert(*it);
    add_popup_->grid()->set_added(added);
}

void CollageWindow::add_from_history(qint64 id) {
    if (can_add_now()) add_history_images({id});
}

void CollageWindow::add_history_images(const QList<qint64> &ids) {
    if (!history.full || ids.isEmpty()) return;
    struct Read {
        QList<qint64> ids;
        QList<QImage> images;
        int no_room = 0;
    };
    enqueue([this, ids](const std::function<void()> &finish) {
        collage::run_async<Read>(
            this, "collage_history",
            [full = history.full, ids, room = room_left(), gone = gone_]() mutable {
                Read read;
                for (const qint64 id : ids) {
                    if (*gone) break;
                    const QImage image = read.no_room > 0 ? QImage() : full(id);
                    room -= collage::pixel_count(image.size());
                    if (read.no_room > 0 || room < 0) {
                        ++read.no_room;
                        continue;
                    }
                    if (image.isNull()) continue;
                    read.ids << id;
                    read.images << image;
                }
                return read;
            },
            [this, count = int(ids.size()), finish](const Read &read) {
                QStringList notes;
                const int unreadable = count - int(read.images.size()) - read.no_room;
                if (unreadable > 0) notes << (count == 1 ? tr_window("Could not read that image") : tr_window_n("%n image(s) could not be read", unreadable));
                if (read.no_room > 0) notes << full_text(read.no_room);
                if (!notes.isEmpty()) toast(notes.join("; "));
                QList<collage::NewImage> images;
                for (const auto &image : read.images) images.append({collage::timed_name(tr_window("Clipboard")), image});
                const auto added = insert_images(images);
                for (int i = 0; i < added.size(); ++i) history_ids_.insert(added[i], read.ids[i]);
                mark_added_history();
                finish();
            });
    });
}

void CollageWindow::apply_remembered_settings() {
    auto *config = get_tool_settings_manager();
    const QString mode = config->get_collage_mode();
    document_->set_mode(mode == "vertical" ? collage::Mode::Vertical : mode == "horizontal" ? collage::Mode::Horizontal : collage::Mode::Free);
    const QString align = config->get_collage_align();
    document_->set_align(align == "start" ? collage::Align::Start : align == "end" ? collage::Align::End : collage::Align::Center);
    document_->set_gap(std::clamp(config->get_collage_gap(), 0, 9999));
    document_->set_background(background_from_text(config->get_collage_background()));
    document_->set_keep_aspect(config->get_collage_keep_aspect());
    document_->clear_history();
}

void CollageWindow::remember_settings() const {
    auto *config = get_tool_settings_manager();
    const auto &state = document_->state();
    config->set_collage_mode(mode_text(state.layout.mode));
    config->set_collage_align(align_text(state.layout.align));
    config->set_collage_gap(state.layout.gap);
    config->set_collage_background(background_text(state.background));
    config->set_collage_keep_aspect(state.keep_aspect);
    if (!isMaximized() && !isFullScreen()) {
        const double factor = get_dialog_scale().factor();
        config->set_collage_window_size(QString("%1,%2").arg(int(std::lround(width() / factor))).arg(int(std::lround(height() / factor))));
    }
}

bool CollageWindow::has_unsaved_work() const {
    return !document_->state().layers.isEmpty() && (!delivered_ || !(collage::SnapshotMark(preview_->canvas()->snapshot()) == *delivered_));
}

bool CollageWindow::close_then(std::function<void()> then) {
    after_close_ = std::move(then);
    const bool closed = close();
    after_close_ = {};
    if (closed) return true;
    // 确认卡片画在窗口里，得让人看得见。
    setWindowState(windowState() & ~Qt::WindowMinimized);
    raise();
    activateWindow();
    return false;
}

void CollageWindow::closeEvent(QCloseEvent *event) {
    // 系统注销或关机时不拦：窗口一直不关会把关机拖住。
    if (!close_confirmed_ && isVisible() && !qGuiApp->isSavingSession() && has_unsaved_work() && !confirm_skipped("close")) {
        event->ignore();
        ask("close", tr_window("Close the collage?"), tr_window("This collage has not been saved or copied. Closing the window discards it."), tr_window("Close"), [this, then = after_close_] {
            close_confirmed_ = true;
            close();
            if (then) then();
        });
        return;
    }
    cancel_output();
    remember_settings();
    FramelessWindow::closeEvent(event);
}

void CollageWindow::paintEvent(QPaintEvent *) {
    paint_solid_background(this, 8);
    // 工具栏、左栏和底栏比预览亮一层，之间一条细线；填充限在窗口的圆角内。
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath frame;
    frame.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
    painter.setClipPath(frame);
    const QColor layer = css_color(t.layer);
    for (QWidget *widget : std::initializer_list<QWidget *>{panel_, list_, action_bar_})
        if (!widget->isHidden()) painter.fillRect(widget->geometry(), layer);
    painter.setPen(QPen(css_color(t.divider), 1.0));
    const auto horizontal = [&](int y) { painter.drawLine(QPointF(action_bar_->geometry().left(), y - 0.5), QPointF(action_bar_->geometry().right() + 1, y - 0.5)); };
    if (annotating_) annotator_->paint(painter);
    else horizontal(panel_->geometry().bottom() + 1);
    painter.setPen(QPen(css_color(t.divider), 1.0));
    horizontal(action_bar_->geometry().top());
    if (list_->isHidden()) return;
    const QRect list = list_->geometry();
    painter.drawLine(QPointF(list.right() + 0.5, list.top()), QPointF(list.right() + 0.5, list.bottom() + 1));
}

void CollageWindow::keyPressEvent(QKeyEvent *event) {
    if (card_open()) {
        FramelessWindow::keyPressEvent(event);
        return;
    }
    const bool ctrl = event->modifiers() & Qt::ControlModifier;
    // 正在输入文字：只有输出的键归窗口。
    if (preview_->is_text_editing() && !(ctrl && (event->key() == Qt::Key_C || event->key() == Qt::Key_S))) {
        FramelessWindow::keyPressEvent(event);
        return;
    }
    // 撤销、重做、删除可以改键，由 Shortcuts 处理。
    if (ctrl && event->key() == Qt::Key_A) {
        list_->select_all();
    } else if (ctrl && event->key() == Qt::Key_C) {
        start_output(Output::Copy);
    } else if (ctrl && event->key() == Qt::Key_S) {
        start_output(Output::Save);
    } else if (ctrl && event->key() == Qt::Key_V) {
        add_from_clipboard();
    } else {
        FramelessWindow::keyPressEvent(event);
        return;
    }
    event->accept();
}

void CollageWindow::dragEnterEvent(QDragEnterEvent *event) {
    if (collage::may_have_images(event->mimeData())) event->acceptProposedAction();
}

void CollageWindow::dropEvent(QDropEvent *event) {
    add_mime(event->mimeData(), collage::timed_name(tr_window("Dropped")));
    event->acceptProposedAction();
}
}
