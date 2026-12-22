#include "collage/collage_preview.h"
#include "canvas/items/annotation_kind.h"
#include "canvas/scene.h"
#include "canvas/selection_model.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "collage/collage_action_bar.h"
#include "collage/collage_canvas.h"
#include "collage/collage_compose.h"
#include "collage/collage_popup.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "tools/cursor_manager.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QFocusEvent>
#include <QHelpEvent>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <cmath>
#include <utility>

namespace jietuba {
namespace {
QString tr_preview(const char *text) { return i18n_tr(text, "CollagePreview"); }
QString tr_preview_n(const char *text, int count) { return QCoreApplication::translate("CollagePreview", text, nullptr, count); }

constexpr int MARGIN_SIDE = 32;
constexpr int MARGIN_TOP = 40;
constexpr int MARGIN_BOTTOM = 40;
constexpr int GAP_HIT = 7;
constexpr int GAP_BUBBLE_WIDTH = 60;
constexpr int GAP_BUBBLE_HEIGHT = 22;
constexpr int PROXY_EDGE = 2048;
constexpr int HANDLE_HIT = 6;
constexpr int HANDLE_SIZE = 8;
constexpr int SNAP_DISTANCE = 8;
// 细线标注四周这么近也算点中。
constexpr int DRAWING_HIT = 4;
constexpr int ALIGN_KIND_COUNT = 8;
constexpr int GUIDE_COLUMNS = 4;
constexpr int GUIDE_ROWS = 3;
constexpr int GUIDE_TILE_WIDTH = 150;
constexpr int GUIDE_TILE_HEIGHT = 94;

QRect united_rect(const QList<QRect> &rects) {
    QRect box;
    for (const QRect &rect : rects) box = box.isNull() ? rect : box.united(rect);
    return box;
}

// 悬浮在预览上的小条：不透明底加细边。
class FloatingBar : public QWidget {
public:
    using QWidget::QWidget;

protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(css_color(t.card_border), 1.0));
        painter.setBrush(css_color(t.popup_background));
        const double radius = dialog_scaled_f(8);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    }
};

// 对齐 / 分布按钮的图标，序号同 AlignKind，6、7 是水平 / 垂直等距分布。纵向的几个是横向的转 90°。
QPixmap align_pixmap(int kind, const QColor &color, int size, double ratio) {
    QPixmap pixmap(QSize(size, size) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(size / 18.0, size / 18.0);
    if (kind >= 3 && kind != 6) {
        painter.translate(18, 0);
        painter.rotate(90);
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    const auto bar = [&](double x, double y, double w, double h) { painter.drawRoundedRect(QRectF(x, y, w, h), 1.0, 1.0); };
    if (kind >= 6) {
        bar(1.5, 1.5, 1.3, 15);
        bar(15.2, 1.5, 1.3, 15);
        bar(7, 4.5, 4, 9);
        return pixmap;
    }
    switch (kind % 3) {
    case 0:
        bar(1.8, 1.5, 1.3, 15);
        bar(4.8, 4.2, 10.5, 3);
        bar(4.8, 10.8, 6.5, 3);
        break;
    case 1:
        bar(8.35, 1.5, 1.3, 15);
        bar(3.7, 4.2, 10.6, 3);
        bar(5.7, 10.8, 6.6, 3);
        break;
    default:
        bar(14.9, 1.5, 1.3, 15);
        bar(2.7, 4.2, 10.5, 3);
        bar(6.7, 10.8, 6.5, 3);
        break;
    }
    return pixmap;
}

QToolButton *flat_button(const QString &text, QWidget *parent) {
    auto *button = new QToolButton(parent);
    button->setText(text);
    button->setAutoRaise(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}
}

CollagePreview::CollagePreview(collage::CollageDocument *document, QWidget *parent) : CollagePreview(std::make_unique<CollageCanvas>(document), document, parent) {}

CollagePreview::CollagePreview(std::unique_ptr<CollageCanvas> canvas, collage::CollageDocument *document, QWidget *parent)
    : CanvasView(canvas->scene(), parent, false, get_tool_settings_manager()->get_cross_tool_selection_enabled()), canvas_(std::move(canvas)), document_(document) {
    canvas_->bind_view(this);
    canvas_->paint_image = [this](QPainter *painter, quint64 id) { paint_image(painter, id); };
    cursor_manager->set_default_cursor(Qt::ArrowCursor);
    setTransformationAnchor(QGraphicsView::NoAnchor);
    setResizeAnchor(QGraphicsView::NoAnchor);
    setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    setFocusPolicy(Qt::StrongFocus);
    // 拖进来的图由窗口接。
    setAcceptDrops(false);
    viewport()->setAcceptDrops(false);
    checker_ = collage_checker(dialog_scaled(8));

    empty_guide_ = new QWidget(viewport());
    // 从截图和钉图加图的入口不在这个窗口里，写在悬停提示中。
    empty_guide_->setToolTip(tr_preview("In screenshots or pins, use Add to collage"));
    auto *guide = new QVBoxLayout(empty_guide_);
    guide->setContentsMargins(0, 0, 0, 0);
    guide->setSpacing(0);
    guide->addStretch(1);
    auto *headline = new QLabel(tr_preview("Combine multiple images into one"), empty_guide_);
    QFont headline_font = headline->font();
    headline_font.setPixelSize(dialog_scaled(22));
    headline_font.setBold(true);
    headline->setFont(headline_font);
    guide->addWidget(headline, 0, Qt::AlignHCenter);
    guide->addSpacing(dialog_scaled(22));
    guide_add_ = new CollagePrimaryButton(tr_preview("Add images..."), empty_guide_);
    guide_add_->setMinimumWidth(dialog_scaled(156));
    guide->addWidget(guide_add_, 0, Qt::AlignHCenter);
    guide->addSpacing(dialog_scaled(14));
    auto *ways = new CaptionLabel(tr_preview("Or drop them here, or paste with Ctrl+V"), empty_guide_);
    ways->setWordWrap(false);
    ways->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    guide->addWidget(ways, 0, Qt::AlignHCenter);
    guide_gap_ = new QSpacerItem(0, 0);
    guide->addSpacerItem(guide_gap_);
    guide_history_title_ = new CaptionLabel(tr_preview("Clipboard"), empty_guide_);
    guide_history_title_->setWordWrap(false);
    guide_history_title_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    guide->addWidget(guide_history_title_, 0, Qt::AlignHCenter);
    guide_title_gap_ = new QSpacerItem(0, 0);
    guide->addSpacerItem(guide_title_gap_);
    guide_grid_ = new CollageHistoryGrid(GUIDE_COLUMNS, QSize(dialog_scaled(GUIDE_TILE_WIDTH), dialog_scaled(GUIDE_TILE_HEIGHT)), empty_guide_);
    guide->addWidget(guide_grid_, 0, Qt::AlignHCenter);
    guide->addStretch(1);
    guide_history_title_->hide();
    guide_grid_->hide();
    connect(guide_add_, &QPushButton::clicked, this, &CollagePreview::add_requested);

    gap_editor_ = new LineEdit(viewport());
    gap_editor_->setValidator(new QIntValidator(0, 9999, gap_editor_));
    gap_editor_->setAlignment(Qt::AlignCenter);
    gap_editor_->hide();
    gap_editor_->installEventFilter(this);
    connect(gap_editor_, &QLineEdit::editingFinished, this, [this] { finish_gap_edit(true); });

    align_bar_ = new FloatingBar(viewport());
    auto *bar_layout = new QHBoxLayout(align_bar_);
    bar_layout->setContentsMargins(dialog_scaled(12), dialog_scaled(3), dialog_scaled(6), dialog_scaled(3));
    bar_layout->setSpacing(dialog_scaled(2));
    align_count_ = new QLabel(align_bar_);
    QFont count_font = align_count_->font();
    count_font.setPixelSize(dialog_scaled(13));
    align_count_->setFont(count_font);
    bar_layout->addWidget(align_count_);
    bar_layout->addSpacing(dialog_scaled(8));
    const char *const tips[ALIGN_KIND_COUNT] = {"Align left",  "Align horizontal centers", "Align right",           "Align top",
                                                "Align vertical centers", "Align bottom", "Distribute horizontally", "Distribute vertically"};
    for (int i = 0; i < ALIGN_KIND_COUNT; ++i) {
        auto *button = flat_button(QString(), align_bar_);
        button->setToolTip(tr_preview(tips[i]));
        button->setFixedSize(dialog_scaled(28), dialog_scaled(26));
        button->setIconSize(QSize(dialog_scaled(18), dialog_scaled(18)));
        bar_layout->addWidget(button);
        align_buttons_.append(button);
        if (i < 6) connect(button, &QToolButton::clicked, this, [this, i] { align_selection(collage::AlignKind(i)); });
        else connect(button, &QToolButton::clicked, this, [this, i] { distribute_selection(i == 6); });
    }
    align_bar_->hide();
    rebuild_align_icons();

    configure_dialog_controls(*this);
    update_layout();
    apply_view();
    place_overlays();
    update_overlays();
}

CollagePreview::~CollagePreview() {
    // 场景收尾会清空历史，文档随之发出改动，那时这里的成员已经不在了。
    disconnect(document_, nullptr, this, nullptr);
    // 视图收尾还要用画布的场景。
    canvas_->finish_text();
    cleanup();
}

bool CollagePreview::drawing_mode() const { return canvas_scene && canvas_scene->tool_controller->current_tool_id() != "cursor"; }

void CollagePreview::finish_editing() {
    finish_nudge();
    canvas_scene->tool_controller->finish_placing();
    if (auto *text = get_active_text_item()) end_text_edit(text);
}

void CollagePreview::tool_changed() {
    hovered_gap_ = -1;
    if (!drawing_mode()) setCursor(Qt::ArrowCursor);
    update_overlays();
    repaint_all();
}

bool CollagePreview::cancel_drag() {
    if (!free_dragging()) return false;
    finish_layer_drag(true);
    return true;
}

void CollagePreview::apply_view() {
    if (is_closed_) return;
    QTransform view = layout_.ok() ? layout_.scene_to_canvas : QTransform();
    view *= QTransform::fromScale(zoom_, zoom_);
    view *= QTransform::fromTranslate(origin_.x(), origin_.y());
    setTransform(view);
    // 场景范围正好是看得见的这块，视图自己就没有可滚动的余地，位置只由 origin_ 定。
    setSceneRect(view.inverted().mapRect(QRectF(viewport()->rect())));
    cursor_manager->update_view_scale(view.m11());
    update_edit_handles();
    refresh_hover_at_rest();
    repaint_all();
}

void CollagePreview::update_layout() {
    layout_ = document_->layout();
}

void CollagePreview::sync(bool refit) {
    finish_gap_edit(false);
    // 拖动中画布会随图伸缩：文档原点在控件里的位置不动，图才不会从鼠标下滑走。
    const QPointF doc_origin = doc_to_widget({});
    update_layout();
    // 图没了的缓存丢掉。
    QSet<quint64> present;
    for (const auto &layer : document_->state().layers) present.insert(layer.id);
    for (auto it = thumbs_.begin(); it != thumbs_.end();) it = present.contains(it.key()) ? std::next(it) : thumbs_.erase(it);
    for (auto it = proxies_.begin(); it != proxies_.end();) it = present.contains(it.key()) ? std::next(it) : proxies_.erase(it);
    selected_.intersect(present);
    if (free_dragging()) origin_ = doc_origin - layout_.document_to_canvas.map(QPointF()) * zoom_;
    else if (refit || fit_mode_) fit();
    else clamp_origin();
    hovered_gap_ = -1;
    apply_view();
    update_overlays();
}

QRectF CollagePreview::canvas_rect() const { return QRectF(origin_, QSizeF(layout_.canvas) * zoom_); }

QRectF CollagePreview::to_widget(const QRect &canvas_rect) const {
    return QRectF(origin_ + QPointF(canvas_rect.topLeft()) * zoom_, QSizeF(canvas_rect.size()) * zoom_);
}

QPointF CollagePreview::to_canvas(const QPointF &widget_pos) const { return (widget_pos - origin_) / zoom_; }

void CollagePreview::fit() {
    fit_mode_ = true;
    if (!layout_.ok() || layout_.canvas.isEmpty()) {
        zoom_ = 1.0;
        origin_ = QPointF();
        apply_view();
        update_overlays();
        return;
    }
    const QRectF view = viewport()->rect().adjusted(dialog_scaled(MARGIN_SIDE), dialog_scaled(MARGIN_TOP), -dialog_scaled(MARGIN_SIDE), -dialog_scaled(MARGIN_BOTTOM));
    const double fit_zoom = std::min(view.width() / layout_.canvas.width(), view.height() / layout_.canvas.height());
    zoom_ = std::clamp(std::min(fit_zoom, 1.0), MIN_ZOOM, MAX_ZOOM);
    origin_ = QPointF(view.center().x() - layout_.canvas.width() * zoom_ / 2, view.center().y() - layout_.canvas.height() * zoom_ / 2);
    apply_view();
    update_overlays();
    emit zoom_changed();
}

void CollagePreview::apply_zoom(double zoom, const QPointF &anchor, bool keep_fit) {
    zoom = std::clamp(zoom, MIN_ZOOM, MAX_ZOOM);
    const QPointF canvas_point = to_canvas(anchor);
    zoom_ = zoom;
    origin_ = anchor - canvas_point * zoom_;
    fit_mode_ = keep_fit;
    clamp_origin();
    apply_view();
    update_overlays();
    emit zoom_changed();
}

void CollagePreview::set_zoom(double zoom, const QPointF &anchor) { apply_zoom(zoom, anchor, false); }

void CollagePreview::zoom_in() { apply_zoom(zoom_ * 1.25, viewport()->rect().center(), false); }
void CollagePreview::zoom_out() { apply_zoom(zoom_ / 1.25, viewport()->rect().center(), false); }
void CollagePreview::actual_size() { apply_zoom(1.0, viewport()->rect().center(), false); }

void CollagePreview::clamp_origin() {
    if (!layout_.ok()) return;
    const QRectF view = viewport()->rect().adjusted(dialog_scaled(MARGIN_SIDE), dialog_scaled(MARGIN_TOP), -dialog_scaled(MARGIN_SIDE), -dialog_scaled(MARGIN_BOTTOM));
    const QSizeF size = QSizeF(layout_.canvas) * zoom_;
    auto clamp_axis = [](double origin, double extent, double low, double high) {
        // 比可视区小就居中；否则不让画布完全离开可视区。
        if (extent <= high - low) return low + (high - low - extent) / 2;
        return std::clamp(origin, high - extent, low);
    };
    origin_.setX(clamp_axis(origin_.x(), size.width(), view.left(), view.right()));
    origin_.setY(clamp_axis(origin_.y(), size.height(), view.top(), view.bottom()));
}

void CollagePreview::set_selection(const QSet<quint64> &ids) {
    selected_outside_ = true;
    if (selected_ == ids) return;
    selected_ = ids;
    update_overlays();
    repaint_all();
}

bool CollagePreview::viewportEvent(QEvent *event) {
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        const bool blank = drag_ == Drag::None && !drawing_mode() && layer_at(help->pos()) == 0 && gap_at(help->pos()) < 0;
        const QString hint = blank ? hint_text() : QString();
        if (hint.isEmpty()) QToolTip::hideText();
        else QToolTip::showText(help->globalPos(), hint, this);
        return true;
    }
    return CanvasView::viewportEvent(event);
}

void CollagePreview::resizeEvent(QResizeEvent *event) {
    CanvasView::resizeEvent(event);
    place_overlays();
    if (fit_mode_) return fit();
    clamp_origin();
    apply_view();
}

void CollagePreview::place_overlays() {
    const int margin = dialog_scaled(10);
    const int bar_height = dialog_scaled(28);
    if (!align_bar_->isHidden()) {
        const QSize bar_size = align_bar_->sizeHint();
        const int bar_x = std::max(margin, viewport()->width() - margin - bar_size.width());
        align_bar_->setGeometry(bar_x, margin + (bar_height - bar_size.height()) / 2, bar_size.width(), bar_size.height());
        align_bar_->raise();
    }
    empty_guide_->setGeometry(viewport()->rect());
    if (guide_grid_->item_count() == 0) return;
    // 剪贴板图片按剩下的高度排一到三行。
    const int others = empty_guide_->layout()->minimumSize().height() - guide_grid_->height();
    guide_grid_->set_max_rows(std::clamp((height() - 2 * dialog_scaled(24) - others) / guide_grid_->row_height(), 1, GUIDE_ROWS));
}

QString CollagePreview::status_text() const {
    const auto &state = document_->state();
    if (state.layers.isEmpty()) return {};
    // 图都删了，只剩标注。
    if (state.images.isEmpty()) return QString("%1 × %2 px").arg(layout_.canvas.width()).arg(layout_.canvas.height());
    QString text = tr_preview_n("%n image(s) · %1 × %2 px", int(state.images.size())).arg(layout_.canvas.width()).arg(layout_.canvas.height());
    if (state.layout.fixed_width > 0 || state.layout.fixed_height > 0) text += " " + tr_preview("(fixed)");
    if (layout_.oversize()) text += " " + tr_preview("(Super-long image, save only)");
    return text;
}

void CollagePreview::set_history(const QList<collage::HistoryImage> &items) {
    guide_grid_->set_items(items);
    guide_grid_->setVisible(!items.isEmpty());
    guide_history_title_->setVisible(!items.isEmpty());
    // 没有剪贴板图片时连同间隔一起收掉，标题和按钮保持居中。
    guide_gap_->changeSize(0, items.isEmpty() ? 0 : dialog_scaled(38), QSizePolicy::Minimum, QSizePolicy::Fixed);
    guide_title_gap_->changeSize(0, items.isEmpty() ? 0 : dialog_scaled(12), QSizePolicy::Minimum, QSizePolicy::Fixed);
    empty_guide_->layout()->invalidate();
    place_overlays();
}

QString CollagePreview::hint_text() const {
    const auto &state = document_->state();
    if (!movable_drawings().isEmpty()) return tr_preview("Drag to move · Drag edges to resize · Double-click to edit");
    if (state.images.isEmpty()) return {};
    if (state.layout.mode != collage::Mode::Free) return gap_editing_enabled() ? tr_preview("Click the value on a gap to adjust it separately") : QString();
    if (selected_.size() >= 2) return tr_preview_n("Selected %n image(s) · Delete to remove", int(selected_.size()));
    if (selected_.size() == 1) return tr_preview("Drag edges to resize the selected image");
    return tr_preview("Drag to move · Ctrl disables snapping");
}

void CollagePreview::update_overlays() {
    empty_guide_->setVisible(document_->state().layers.isEmpty());
    const auto images = movable_images().size();
    const bool show_bar = images >= 2 && !drawing_mode();
    align_bar_->setVisible(show_bar);
    if (show_bar) {
        align_count_->setText(tr_preview("Selected %1").arg(images));
        align_buttons_[6]->setEnabled(images >= 3);
        align_buttons_[7]->setEnabled(images >= 3);
    }
    place_overlays();
    emit overlays_changed();
}

bool CollagePreview::uses_proxy(const QSize &source, const QSize &target) {
    if (std::max(source.width(), source.height()) <= PROXY_EDGE) return false;
    // 目标比中间图大时从中间图放大会发糊，改从原图缩。
    const QSize proxy = source.scaled(PROXY_EDGE, PROXY_EDGE, Qt::KeepAspectRatio);
    return target.width() <= proxy.width() && target.height() <= proxy.height();
}

QPixmap CollagePreview::thumb_for(const collage::CollageImage &image, const QSize &size) {
    Thumb &thumb = thumbs_[image.id];
    const qint64 key = image.pixels.cacheKey();
    if (thumb.key == key && thumb.size == size && !thumb.pixmap.isNull()) return thumb.pixmap;
    // 大图缩得很小时先缩成一份中间图，滚轮缩放时不必每次都从原图缩。
    const bool proxied = uses_proxy(image.pixels.size(), size);
    const bool have_proxy = proxied && proxy_keys_.value(image.id) == key && proxies_.contains(image.id);
    const QImage source = have_proxy ? proxies_.value(image.id) : image.pixels;
    if (!budget_.take(source.size(), size)) {
        scale_wanted_.append({image.id, key, source, proxied && !have_proxy, size, {}, {}});
        return {};
    }
    QImage small = source;
    if (proxied && !have_proxy) {
        small = source.scaled(PROXY_EDGE, PROXY_EDGE, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        proxies_[image.id] = small;
        proxy_keys_[image.id] = key;
    }
    thumb = {key, size, QPixmap::fromImage(small.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation))};
    return thumb.pixmap;
}

void CollagePreview::start_scaling() {
    if (scaling_ || scale_wanted_.isEmpty()) return;
    scaling_ = true;
    collage::run_async<QList<ScaleJob>>(
        this, "collage_scale",
        [jobs = scale_wanted_] {
            QList<ScaleJob> done = jobs;
            for (auto &job : done) {
                if (job.make_proxy) job.source = job.proxy = job.source.scaled(PROXY_EDGE, PROXY_EDGE, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                job.result = job.source.scaled(job.size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                job.source = {};
            }
            return done;
        },
        [this](const QList<ScaleJob> &done) {
            scaling_ = false;
            bool useful = false;
            for (const auto &job : done) {
                const auto *image = document_->state().find(job.id);
                if (!image || image->pixels.cacheKey() != job.key || job.result.isNull()) continue;
                useful = true;
                if (!job.proxy.isNull()) {
                    proxies_[job.id] = job.proxy;
                    proxy_keys_[job.id] = job.key;
                }
                thumbs_[job.id] = {job.key, job.size, QPixmap::fromImage(job.result)};
            }
            // 期间又缩放过的，重画时会再要一次新尺寸；内存不够没算出来时不再重试。
            if (useful) repaint_all();
        });
}

void CollagePreview::paintEvent(QPaintEvent *event) {
    budget_ = collage::InlineBudget();
    scale_wanted_.clear();
    CanvasView::paintEvent(event);
    start_scaling();
}

void CollagePreview::drawBackground(QPainter *painter, const QRectF &) {
    painter->save();
    painter->resetTransform();
    painter->fillRect(viewport()->rect(), collage_stage_color(this));
    if (layout_.ok() && !layout_.canvas.isEmpty()) {
        const QRect canvas = pixel_canvas();
        const QColor background = collage::background_color(document_->state());
        if (background.alpha() < 255) {
            painter->setBrushOrigin(canvas.topLeft());
            painter->fillRect(canvas, QBrush(checker_));
        }
        painter->fillRect(canvas, background);
    }
    painter->restore();
}

QRect CollagePreview::pixel_canvas() const {
    // 和缩小了画的图同样取整，铺满画布的图边上不会多露出一条底色。
    const QRectF canvas = canvas_rect();
    return QRect(canvas.topLeft().toPoint(), canvas.size().toSize());
}

void CollagePreview::paint_image(QPainter *painter, quint64 id) {
    const auto &state = document_->state();
    const int index = state.index_of(id);
    if (index < 0 || index >= layout_.rects.size()) return;
    const auto &image = state.images[index];
    const QRectF dest = to_widget(layout_.rects[index]);
    painter->save();
    painter->resetTransform();
    painter->setClipRect(pixel_canvas(), Qt::IntersectClip);
    if (zoom_ >= 1.0) {
        painter->setRenderHint(QPainter::SmoothPixmapTransform, zoom_ < 2.0);
        painter->drawImage(dest, image.pixels);
    } else {
        const QSize size = dest.size().toSize().expandedTo(QSize(1, 1));
        const QRect target(dest.topLeft().toPoint(), size);
        const QPixmap thumb = thumb_for(image, size);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, false);
        if (!thumb.isNull()) painter->drawPixmap(target.topLeft(), thumb);
        else painter->drawImage(target, image.pixels);
    }
    painter->restore();
}

void CollagePreview::drawForeground(QPainter *painter, const QRectF &) {
    if (!layout_.ok() || layout_.canvas.isEmpty()) return;
    const auto &t = ui_tokens(this);
    const QRectF canvas = canvas_rect();
    const QRect shown = pixel_canvas();
    painter->save();
    painter->resetTransform();
    if (!shown.contains(viewport()->rect())) {
        painter->save();
        painter->setClipRegion(QRegion(viewport()->rect()) - shown, Qt::IntersectClip);
        painter->fillRect(viewport()->rect(), collage_stage_color(this));
        paint_soft_shadow(*painter, canvas, 0, dialog_scaled_f(14), t.is_dark());
        painter->restore();
    }
    painter->setRenderHint(QPainter::Antialiasing, false);
    painter->setPen(QPen(css_color(t.card_border), 1.0));
    painter->setBrush(Qt::NoBrush);
    painter->drawRect(canvas.adjusted(-0.5, -0.5, 0.5, 0.5));
    // 选着工具时鼠标只画标注，不显示摆放用的框。
    if (!drawing_mode()) {
        painter->setRenderHint(QPainter::Antialiasing);
        paint_gap(*painter);
        paint_guides(*painter);
        paint_selection(*painter);
    }
    painter->restore();
}

void CollagePreview::paint_gap(QPainter &painter) {
    if (hovered_gap_ < 0 || hovered_gap_ >= layout_.gap_strips.size()) return;
    const QColor accent = collage_accent(this);
    const QRectF strip = to_widget(layout_.gap_strips[hovered_gap_]);
    QColor soft = accent;
    soft.setAlpha(70);
    painter.setPen(Qt::NoPen);
    painter.setBrush(soft);
    painter.drawRect(strip.adjusted(strip.width() < 2 ? -1 : 0, strip.height() < 2 ? -1 : 0, strip.width() < 2 ? 1 : 0, strip.height() < 2 ? 1 : 0));
    const QRectF bubble = gap_bubble(hovered_gap_);
    painter.setBrush(accent);
    painter.drawRoundedRect(bubble, bubble.height() / 2, bubble.height() / 2);
    painter.setPen(QColor(Qt::white));
    QFont font = painter.font();
    font.setPixelSize(dialog_scaled(12));
    painter.setFont(font);
    painter.drawText(bubble, Qt::AlignCenter, QString("%1 px").arg(document_->state().images[hovered_gap_ + 1].gap));
}

QPointF CollagePreview::doc_to_widget(const QPointF &doc) const { return origin_ + layout_.document_to_canvas.map(doc) * zoom_; }

bool CollagePreview::movable(quint64 id) const {
    const auto &state = document_->state();
    const int index = state.layer_index(id);
    if (index < 0 || state.layers[index].locked || !state.layers[index].visible) return false;
    return state.layers[index].kind == collage::LayerKind::Image ? free_mode() : !canvas_->layer_bounds(id).isEmpty();
}

QRectF CollagePreview::layer_rect(quint64 id) const {
    if (const int index = document_->state().index_of(id); index >= 0) return index < layout_.rects.size() ? to_widget(layout_.rects[index]) : QRectF();
    const QRectF bounds = canvas_->layer_bounds(id);
    return bounds.isEmpty() ? QRectF() : viewportTransform().mapRect(bounds);
}

QRectF CollagePreview::selection_frame() const {
    QRectF frame;
    for (const quint64 id : selected_)
        if (movable(id)) frame = frame.united(layer_rect(id));
    return frame;
}

void CollagePreview::paint_guides(QPainter &painter) {
    if (guides_.x_guides.isEmpty() && guides_.y_guides.isEmpty()) return;
    const QRectF canvas = canvas_rect();
    painter.save();
    painter.setClipRect(canvas.adjusted(-2, -2, 2, 2));
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(QPen(collage_accent(this), 1.0, Qt::DashLine));
    for (const int x : guides_.x_guides) {
        const double wx = std::floor(doc_to_widget(QPointF(x, 0)).x()) + 0.5;
        painter.drawLine(QPointF(wx, canvas.top()), QPointF(wx, canvas.bottom()));
    }
    for (const int y : guides_.y_guides) {
        const double wy = std::floor(doc_to_widget(QPointF(0, y)).y()) + 0.5;
        painter.drawLine(QPointF(canvas.left(), wy), QPointF(canvas.right(), wy));
    }
    painter.restore();
}

void CollagePreview::paint_selection(QPainter &painter) {
    const QColor accent = collage_accent(this);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(accent, dialog_scaled_f(2.0)));
    for (const auto &layer : document_->state().layers) {
        if (!selected_.contains(layer.id) || !layer.visible) continue;
        const QRectF rect = layer_rect(layer.id);
        if (rect.isEmpty()) continue;
        // 图片的框画在图里面；标注的框正好包住笔画。
        const double inset = layer.kind == collage::LayerKind::Image ? 1 : 0;
        painter.drawRect(rect.adjusted(inset, inset, -inset, -inset));
    }
    const QRectF frame = selection_frame();
    if (frame.isEmpty()) return;
    if (selected_.size() >= 2) {
        painter.setPen(QPen(accent, dialog_scaled_f(1.0), Qt::DashLine));
        painter.drawRect(frame);
    }
    painter.setPen(QPen(accent, dialog_scaled_f(1.5)));
    painter.setBrush(QColor(Qt::white));
    const double half = dialog_scaled_f(HANDLE_SIZE) / 2;
    const QPointF center = frame.center();
    const QPointF points[8] = {frame.topLeft(), {center.x(), frame.top()}, frame.topRight(), {frame.right(), center.y()},
                               frame.bottomRight(), {center.x(), frame.bottom()}, frame.bottomLeft(), {frame.left(), center.y()}};
    for (const QPointF &point : points) painter.drawRect(QRectF(point.x() - half, point.y() - half, 2 * half, 2 * half));
}

QRectF CollagePreview::gap_bubble(int gap_index) const {
    if (gap_index < 0 || gap_index >= layout_.gap_strips.size()) return {};
    const QRectF strip = to_widget(layout_.gap_strips[gap_index]);
    const QSizeF size(dialog_scaled(GAP_BUBBLE_WIDTH), dialog_scaled(GAP_BUBBLE_HEIGHT));
    return QRectF(strip.center() - QPointF(size.width() / 2, size.height() / 2), size);
}

bool CollagePreview::gap_editing_enabled() const {
    const auto &layout = document_->state().layout;
    return layout.mode != collage::Mode::Free && layout.per_gap && document_->image_count() > 1;
}

quint64 CollagePreview::image_at(const QPointF &widget_pos) const {
    const auto &images = document_->state().images;
    quint64 clear = 0;
    for (int i = 0; i < images.size() && i < layout_.rects.size(); ++i) {
        if (!to_widget(layout_.rects[i]).contains(widget_pos) || !document_->state().image_visible(i) || document_->state().locked(images[i].id)) continue;
        if (opaque_at(i, widget_pos)) return images[i].id;
        if (!clear) clear = images[i].id;
    }
    return clear;
}

bool CollagePreview::opaque_at(int index, const QPointF &widget_pos) const {
    const auto &pixels = document_->state().images[index].pixels;
    if (!pixels.hasAlphaChannel()) return true;
    const QRectF rect = to_widget(layout_.rects[index]);
    const int x = int((widget_pos.x() - rect.x()) * pixels.width() / rect.width());
    const int y = int((widget_pos.y() - rect.y()) * pixels.height() / rect.height());
    return qAlpha(pixels.pixel(std::clamp(x, 0, pixels.width() - 1), std::clamp(y, 0, pixels.height() - 1))) > 0;
}

bool CollagePreview::drags_selection(const QPointF &pos, quint64 hit) const {
    if (selected_.contains(hit)) return false;
    // 笔画之间是空的：选中的标注层在它的框里都能拖。
    for (const quint64 id : movable_drawings())
        if (layer_rect(id).contains(pos)) return true;
    // 选中的图在 hit 上面，说明按在它的透明处。
    const auto &state = document_->state();
    for (const quint64 id : movable_images())
        if ((selected_outside_ || state.layer_index(id) < state.layer_index(hit)) && layer_rect(id).contains(pos)) return true;
    return false;
}

QGraphicsItem *CollagePreview::drawing_at(const QPointF &widget_pos) const {
    const double reach = dialog_scaled_f(DRAWING_HIT);
    const QTransform to_scene = viewportTransform().inverted();
    const QPointF pos = to_scene.map(widget_pos);
    const QRectF around = to_scene.mapRect(QRectF(widget_pos.x() - reach, widget_pos.y() - reach, 2 * reach, 2 * reach));
    for (auto *item : canvas_scene->items(around, Qt::IntersectsItemShape, Qt::DescendingOrder)) {
        if (const auto *image = dynamic_cast<CollageImageItem *>(item)) {
            if (image->sceneBoundingRect().contains(pos) && opaque_at(document_->state().index_of(image->id()), widget_pos)) return nullptr;
            continue;
        }
        if (auto *owner = annotation_owner(item); owner && annotation_info(owner) && canvas_->can_edit(owner)) return owner;
    }
    return nullptr;
}

quint64 CollagePreview::layer_at(const QPointF &widget_pos) const {
    if (const auto *item = drawing_at(widget_pos)) return item_layer(item);
    return image_at(widget_pos);
}

int CollagePreview::gap_at(const QPointF &widget_pos) const {
    if (!gap_editing_enabled()) return -1;
    const bool vertical = document_->state().layout.mode == collage::Mode::Vertical;
    for (int i = 0; i < layout_.gap_strips.size(); ++i) {
        if (gap_bubble(i).contains(widget_pos)) return i;
        QRectF hit = to_widget(layout_.gap_strips[i]);
        const double pad = dialog_scaled(GAP_HIT);
        hit = vertical ? hit.adjusted(0, -pad, 0, pad) : hit.adjusted(-pad, 0, pad, 0);
        if (hit.contains(widget_pos)) return i;
    }
    return -1;
}

void CollagePreview::set_hovered_gap(int index) {
    if (hovered_gap_ == index) return;
    hovered_gap_ = index;
    const bool vertical = document_->state().layout.mode == collage::Mode::Vertical;
    setCursor(index >= 0 ? (vertical ? Qt::SizeVerCursor : Qt::SizeHorCursor) : Qt::ArrowCursor);
    repaint_all();
}

void CollagePreview::begin_pan(const QPointF &pos) {
    drag_ = Drag::Pan;
    press_pos_ = pos;
    press_origin_ = origin_;
}

void CollagePreview::mousePressEvent(QMouseEvent *event) {
    setFocus();
    if (gap_editor_->isVisible()) finish_gap_edit(true);
    finish_nudge();
    const QPointF pos = event->position();
    if (event->button() == Qt::MiddleButton) {
        begin_pan(pos);
        return;
    }
    if (drawing_mode() || is_text_editing()) {
        const QString tool = canvas_scene->tool_controller->current_tool_id();
        if (event->button() == Qt::LeftButton && (tool == "text" || tool == "number") && !canvas_rect().contains(pos)) {
            // 画布外点一下只结束当前的编辑：在那里放文字或序号看不见，也不会输出。
            auto *editor = smart_edit_controller->layer_editor.get();
            if (!(editor && editor->is_editing() && editor->hit_test(mapToScene(event->pos())))) {
                if (auto *text = get_active_text_item()) end_text_edit(text);
                smart_edit_controller->clear_selection(true);
                return;
            }
        }
        drawing_press_ = true;
        CanvasView::mousePressEvent(event);
        return;
    }
    if (event->button() == Qt::LeftButton) press_layers(event);
}

void CollagePreview::mouseDoubleClickEvent(QMouseEvent *event) {
    if (drawing_mode() || is_text_editing()) {
        drawing_press_ = true;
        CanvasView::mouseDoubleClickEvent(event);
        return;
    }
    if (event->button() == Qt::LeftButton && gap_at(event->position()) < 0) {
        if (auto *item = drawing_at(event->position())) {
            emit edit_requested(item);
            return;
        }
    }
    mousePressEvent(event);
}

void CollagePreview::press_layers(const QMouseEvent *event) {
    const QPointF pos = event->position();
    const bool ctrl = event->modifiers() & Qt::ControlModifier;
    press_plain_ = false;
    press_hit_ = 0;
    if (const QRectF frame = selection_frame(); !frame.isEmpty()) handle_ = collage::hit_handle(frame, pos, dialog_scaled_f(HANDLE_HIT));
    if (handle_ != collage::Handle::None) {
        drag_ = Drag::Resize;
        press_pos_ = pos;
        begin_transform();
        return;
    }
    if (const int gap = gap_at(pos); gap >= 0) {
        drag_ = Drag::Gap;
        gap_index_ = gap;
        gap_start_value_ = document_->state().images[gap + 1].gap;
        gap_moved_ = false;
        press_pos_ = pos;
        return;
    }
    const quint64 hit = layer_at(pos);
    const auto begin_move = [&] {
        press_hit_ = hit;
        press_plain_ = !ctrl;
        press_pos_ = pos;
        drag_ = Drag::Move;
        setCursor(Qt::SizeAllCursor);
        begin_transform();
    };
    // 拖的是选中的图层，没拖动只点一下才换成 hit。
    if (!ctrl && drags_selection(pos, hit)) return begin_move();
    if (hit == 0) {
        change_selection({});
        // 空白处按住拖动平移。
        begin_pan(pos);
        return;
    }
    QSet<quint64> next = selected_;
    if (ctrl) {
        // Ctrl 点已选的是取消选中，不接着拖。
        if (next.remove(hit)) return change_selection(next);
        next.insert(hit);
    } else if (!next.contains(hit)) {
        next = {hit};
    }
    change_selection(next);
    // 挪不动的图按住拖动时平移，放大后图铺满画面也能移动视野。
    if (movable(hit)) begin_move();
    else begin_pan(pos);
}

void CollagePreview::change_selection(const QSet<quint64> &next) {
    selected_outside_ = false;
    if (next == selected_) return;
    selected_ = next;
    update_overlays();
    repaint_all();
    emit selection_changed(selected_);
}

QList<quint64> CollagePreview::movable_images() const {
    QList<quint64> ids;
    for (const auto &image : document_->state().images)
        if (selected_.contains(image.id) && movable(image.id)) ids.append(image.id);
    return ids;
}

QSet<quint64> CollagePreview::movable_drawings() const {
    QSet<quint64> ids;
    for (const quint64 id : selected_)
        if (document_->state().index_of(id) < 0 && movable(id)) ids.insert(id);
    return ids;
}

QList<QRect> CollagePreview::doc_rects(const QList<quint64> &ids) const {
    QList<QRect> rects;
    for (const quint64 id : ids)
        if (const auto *image = document_->state().find(id)) rects.append(QRect(image->pos, image->size));
    return rects;
}

bool CollagePreview::apply_doc_rects(const QList<quint64> &ids, const QList<QRect> &rects, bool merge) {
    QHash<quint64, QRect> changes;
    for (int i = 0; i < ids.size() && i < rects.size(); ++i) changes.insert(ids[i], rects[i]);
    return document_->set_free_rects(changes, merge);
}

void CollagePreview::begin_transform() {
    document_->end_gesture();
    drag_ids_ = movable_images();
    drag_start_ = doc_rects(drag_ids_);
    drag_factor_ = std::max(1e-6, zoom_ * layout_.document_to_canvas.m11());
    drag_moved_ = false;
    guides_ = {};
    drag_frame_ = QRectF(united_rect(drag_start_));
    const auto drawings = movable_drawings();
    drag_drawings_ = !drawings.isEmpty() && canvas_->begin_transform(drawings);
    if (!drag_drawings_) return;
    for (const quint64 id : drawings) drag_frame_ = drag_frame_.united(document_->state().scene_to_document.mapRect(canvas_->layer_bounds(id)));
}

bool CollagePreview::apply_transform(const QList<QRect> &rects, const QTransform &transform) {
    // 图片放不进画布时标注也停在上一次的位置，两边不错开。
    if (!drag_ids_.isEmpty() && !apply_doc_rects(drag_ids_, rects, true)) return false;
    if (drag_drawings_) {
        const QTransform base = document_->state().scene_to_document;
        canvas_->update_transform(base * transform * base.inverted());
    }
    repaint_all();
    return true;
}

void CollagePreview::end_transform(bool cancel) {
    if (!std::exchange(drag_drawings_, false)) return document_->end_gesture(cancel);
    const QList<QRect> placed = doc_rects(drag_ids_);
    if (cancel || placed == drag_start_) {
        document_->end_gesture(cancel);
        canvas_->end_transform(cancel);
        return;
    }
    // 拖动中图片的改动已经单独入栈：退掉它，再和标注层的一起记成一步。
    auto *history = document_->history();
    document_->end_gesture(true);
    history->beginMacro(QString());
    apply_doc_rects(drag_ids_, placed, false);
    canvas_->end_transform();
    history->endMacro();
}

void CollagePreview::move_layers(const QMouseEvent *event) {
    const QPointF offset = event->position() - press_pos_;
    if (!drag_moved_ && std::hypot(offset.x(), offset.y()) < dialog_scaled(3)) return;
    drag_moved_ = true;
    const QPointF delta_doc = offset / drag_factor_;
    if (drag_ == Drag::Resize) {
        auto scale = collage::group_scale(drag_frame_, handle_, delta_doc);
        scale.factor = collage::limit_scale(scale.factor, drag_start_, collage::MIN_EDGE);
        // 标注层缩到长边只剩这么大为止。
        const double longest = std::max({drag_frame_.width(), drag_frame_.height(), 1e-6});
        scale.factor = std::max(scale.factor, std::min(1.0, collage::MIN_EDGE / longest));
        QTransform transform = QTransform::fromTranslate(-scale.anchor.x(), -scale.anchor.y());
        transform *= QTransform::fromScale(scale.factor, scale.factor);
        transform *= QTransform::fromTranslate(scale.anchor.x(), scale.anchor.y());
        apply_transform(collage::scale_rects(drag_start_, scale, collage::MIN_EDGE), transform);
        return;
    }
    QPoint delta(int(std::lround(delta_doc.x())), int(std::lround(delta_doc.y())));
    guides_ = {};
    // 只有标注层时不吸附：它没有整齐的边。
    if (!(event->modifiers() & Qt::ControlModifier) && !drag_ids_.isEmpty()) {
        QList<QRect> others;
        for (const auto &image : document_->state().images)
            if (!drag_ids_.contains(image.id)) others.append(QRect(image.pos, image.size));
        const int threshold = std::max(1, int(std::lround(dialog_scaled(SNAP_DISTANCE) / drag_factor_)));
        guides_ = collage::snap_move(united_rect(drag_start_).translated(delta), others, threshold);
        delta += guides_.offset;
    }
    QList<QRect> rects;
    for (const QRect &start : drag_start_) rects.append(start.translated(delta));
    apply_transform(rects, QTransform::fromTranslate(delta.x(), delta.y()));
    repaint_all();
}

void CollagePreview::finish_layer_drag(bool cancel) {
    // 先收尾再改状态：收尾会同步一次文档，那时仍按拖动中的样子定位。
    end_transform(cancel);
    drag_ = Drag::None;
    handle_ = collage::Handle::None;
    guides_ = {};
    drag_moved_ = false;
    setCursor(Qt::ArrowCursor);
    if (fit_mode_) return fit();
    clamp_origin();
    apply_view();
}

void CollagePreview::update_hover_cursor(const QPointF &pos) {
    using collage::Handle;
    Handle handle = Handle::None;
    if (const QRectF frame = selection_frame(); !frame.isEmpty()) handle = collage::hit_handle(frame, pos, dialog_scaled_f(HANDLE_HIT));
    const int gap = handle == Handle::None ? gap_at(pos) : -1;
    set_hovered_gap(gap);
    if (gap >= 0) return;
    switch (handle) {
    case Handle::TopLeft:
    case Handle::BottomRight: setCursor(Qt::SizeFDiagCursor); break;
    case Handle::TopRight:
    case Handle::BottomLeft: setCursor(Qt::SizeBDiagCursor); break;
    case Handle::Top:
    case Handle::Bottom: setCursor(Qt::SizeVerCursor); break;
    case Handle::Left:
    case Handle::Right: setCursor(Qt::SizeHorCursor); break;
    case Handle::None: setCursor(Qt::ArrowCursor); break;
    }
}

bool CollagePreview::align_selection(collage::AlignKind kind) {
    const QList<quint64> ids = movable_images();
    if (!free_mode() || ids.size() < 2) return false;
    return apply_doc_rects(ids, collage::align_rects(doc_rects(ids), kind), false);
}

bool CollagePreview::distribute_selection(bool horizontal) {
    const QList<quint64> ids = movable_images();
    if (!free_mode() || ids.size() < 3) return false;
    return apply_doc_rects(ids, collage::distribute_rects(doc_rects(ids), horizontal), false);
}

bool CollagePreview::nudge_selection(const QPoint &delta, bool merge) {
    if (delta.isNull()) return false;
    if (!nudging_ && movable_drawings().isEmpty()) {
        const QList<quint64> ids = movable_images();
        if (ids.isEmpty()) return false;
        QList<QRect> rects = doc_rects(ids);
        for (QRect &rect : rects) rect.translate(delta);
        return apply_doc_rects(ids, rects, merge);
    }
    // 有标注层：按住期间算一次移动，松开才入栈。
    if (!nudging_) {
        nudging_ = true;
        nudged_ = {};
        begin_transform();
    }
    const QPoint next = nudged_ + delta;
    QList<QRect> rects;
    for (const QRect &start : drag_start_) rects.append(start.translated(next));
    const bool accepted = apply_transform(rects, QTransform::fromTranslate(next.x(), next.y()));
    if (accepted) nudged_ = next;
    if (!merge) finish_nudge();
    return accepted;
}

void CollagePreview::finish_nudge() {
    if (std::exchange(nudging_, false)) end_transform(false);
}

void CollagePreview::mouseMoveEvent(QMouseEvent *event) {
    const QPointF pos = event->position();
    if (free_dragging()) {
        move_layers(event);
        return;
    }
    if (drag_ == Drag::Pan) {
        if (cursor().shape() != Qt::ClosedHandCursor) setCursor(Qt::ClosedHandCursor);
        origin_ = press_origin_ + (pos - press_pos_);
        // 平移只在放大后有意义；整张已适应窗口时 clamp 把它放回居中。
        clamp_origin();
        apply_view();
        return;
    }
    if (drag_ == Drag::Gap) {
        const bool vertical = document_->state().layout.mode == collage::Mode::Vertical;
        const double delta = (vertical ? pos.y() - press_pos_.y() : pos.x() - press_pos_.x()) / zoom_;
        if (!gap_moved_ && std::abs(delta) * zoom_ < dialog_scaled(3)) return;
        gap_moved_ = true;
        document_->set_image_gap(gap_index_ + 1, std::max(0, gap_start_value_ + int(std::lround(delta))), true);
        return;
    }
    if (drawing_press_ || drawing_mode() || is_text_editing()) {
        CanvasView::mouseMoveEvent(event);
        return;
    }
    smart_edit_controller->clear_hover();
    update_hover_cursor(pos);
}

void CollagePreview::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && free_dragging()) {
        // 没拖动的普通点击落在多选里的一层上，或选中的图层框里露着别的图层：只留点中的这一层。
        const bool collapse = drag_ == Drag::Move && !drag_moved_ && press_plain_ && (selected_.size() > 1 || !selected_.contains(press_hit_));
        const quint64 hit = press_hit_;
        finish_layer_drag(false);
        if (collapse) change_selection(hit ? QSet<quint64>{hit} : QSet<quint64>{});
        return;
    }
    if (drag_ == Drag::Pan || drag_ == Drag::Gap) {
        if (event->button() != Qt::MiddleButton && event->button() != Qt::LeftButton) return;
        const Drag finished = std::exchange(drag_, Drag::None);
        if (drawing_mode()) setCursor(cursor_manager->current_cursor.value_or(QCursor(Qt::ArrowCursor)));
        else setCursor(gap_at(event->position()) >= 0 ? cursor() : QCursor(Qt::ArrowCursor));
        if (finished == Drag::Gap) {
            document_->end_gesture();
            // 没拖动：当作点了气泡里的数值，原地改。
            if (!gap_moved_) begin_gap_edit(gap_index_);
        }
        return;
    }
    if (std::exchange(drawing_press_, false)) CanvasView::mouseReleaseEvent(event);
}

void CollagePreview::leaveEvent(QEvent *event) {
    CanvasView::leaveEvent(event);
    if (drag_ == Drag::None && !drawing_mode()) set_hovered_gap(-1);
}

void CollagePreview::wheelEvent(QWheelEvent *event) {
    // 选着工具时滚轮调粗细。
    if (drawing_mode()) {
        CanvasView::wheelEvent(event);
        return;
    }
    const double steps = event->angleDelta().y() / 120.0;
    if (steps == 0) return;
    apply_zoom(zoom_ * std::pow(1.1, steps), event->position(), false);
    event->accept();
}

void CollagePreview::contextMenuEvent(QContextMenuEvent *event) {
    if (drawing_mode() || is_text_editing()) {
        CanvasView::contextMenuEvent(event);
        return;
    }
    const quint64 hit = layer_at(event->pos());
    if (hit != 0 && !selected_.contains(hit)) change_selection({hit});
    emit context_requested(hit, event->globalPos());
    event->accept();
}

void CollagePreview::begin_gap_edit(int gap_index) {
    if (gap_index < 0 || gap_index >= layout_.gap_strips.size()) return;
    editing_gap_ = gap_index;
    const QRectF bubble = gap_bubble(gap_index);
    gap_editor_->setGeometry(bubble.toAlignedRect().adjusted(-2, -2, 2, 2));
    gap_editor_->setText(QString::number(document_->state().images[gap_index + 1].gap));
    gap_editor_->show();
    gap_editor_->raise();
    gap_editor_->setFocus();
    gap_editor_->selectAll();
}

void CollagePreview::finish_gap_edit(bool apply) {
    if (editing_gap_ < 0) return;
    const int index = editing_gap_;
    editing_gap_ = -1;
    const QString text = gap_editor_->text();
    gap_editor_->hide();
    setFocus();
    bool ok = false;
    const int value = text.toInt(&ok);
    if (apply && ok) document_->set_image_gap(index + 1, value);
}

void CollagePreview::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Escape && cancel_drag()) {
        event->accept();
        return;
    }
    if (!drawing_mode() && !is_text_editing() && drag_ == Drag::None && !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        const int step = (event->modifiers() & Qt::ShiftModifier) ? 10 : 1;
        QPoint delta;
        switch (event->key()) {
        case Qt::Key_Left: delta = QPoint(-step, 0); break;
        case Qt::Key_Right: delta = QPoint(step, 0); break;
        case Qt::Key_Up: delta = QPoint(0, -step); break;
        case Qt::Key_Down: delta = QPoint(0, step); break;
        default: break;
        }
        if (!delta.isNull() && !selection_frame().isEmpty()) {
            nudge_selection(delta, true);
            event->accept();
            return;
        }
    }
    CanvasView::keyPressEvent(event);
}

void CollagePreview::keyReleaseEvent(QKeyEvent *event) {
    if (!event->isAutoRepeat() && !free_dragging()) {
        finish_nudge();
        document_->end_gesture();
    }
    CanvasView::keyReleaseEvent(event);
}

void CollagePreview::focusOutEvent(QFocusEvent *event) {
    if (!free_dragging()) {
        finish_nudge();
        document_->end_gesture();
    }
    CanvasView::focusOutEvent(event);
}

void CollagePreview::changeEvent(QEvent *event) {
    CanvasView::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        rebuild_align_icons();
    }
}

void CollagePreview::rebuild_align_icons() {
    if (align_buttons_.isEmpty()) return;
    const auto &t = ui_tokens(this);
    const double ratio = devicePixelRatioF();
    const int size = dialog_scaled(18);
    for (int i = 0; i < align_buttons_.size(); ++i) {
        QIcon icon;
        icon.addPixmap(align_pixmap(i, css_color(t.fg), size, ratio), QIcon::Normal);
        icon.addPixmap(align_pixmap(i, css_color(t.fg_disabled), size, ratio), QIcon::Disabled);
        style_collage_tool(align_buttons_[i]);
        align_buttons_[i]->setIcon(icon);
    }
}

bool CollagePreview::eventFilter(QObject *watched, QEvent *event) {
    if (watched == gap_editor_ && event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        finish_gap_edit(false);
        return true;
    }
    return CanvasView::eventFilter(watched, event);
}
}
