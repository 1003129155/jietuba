#include "collage/collage_list.h"
#include "collage/collage_popup.h"
#include "collage/collage_thumb.h"
#include "core/i18n.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QApplication>
#include <QContextMenuEvent>
#include <QEnterEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_list(const char *text) { return i18n_tr(text, "CollageList"); }

constexpr int NUMBER_WIDTH = 26;
constexpr int THUMB_WIDTH = 96;
constexpr int THUMB_HEIGHT = 64;
// 又细又长的图裁掉一部分，缩略图不小于这么宽、这么高。
constexpr int THUMB_MIN_WIDTH = 36;
constexpr int THUMB_MIN_HEIGHT = 30;
constexpr int THUMB_RADIUS = 6;
constexpr int ROW_PADDING = 5;
constexpr int REMOVE_SIZE = 20;
constexpr int ADD_TILE_HEIGHT = 44;
constexpr int DRAWING_HEIGHT = 48;
constexpr int DRAWING_DELAY_MS = 150;

// 压在缩略图右上角的移除按钮：深色圆底白叉。
class RemoveButton : public QToolButton {
public:
    explicit RemoveButton(QWidget *parent) : QToolButton(parent) {
        setFixedSize(dialog_scaled(REMOVE_SIZE), dialog_scaled(REMOVE_SIZE));
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
        setToolTip(tr_list("Remove image"));
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor disc(Qt::black);
        disc.setAlpha(underMouse() ? 235 : 190);
        painter.setPen(QPen(QColor(Qt::white), dialog_scaled_f(1.0)));
        painter.setBrush(disc);
        painter.drawEllipse(QRectF(rect()).adjusted(1, 1, -1, -1));
        painter.setPen(QPen(QColor(Qt::white), dialog_scaled_f(1.5), Qt::SolidLine, Qt::RoundCap));
        const QPointF center = QRectF(rect()).center();
        const double arm = dialog_scaled_f(3);
        painter.drawLine(center - QPointF(arm, arm), center + QPointF(arm, arm));
        painter.drawLine(center + QPointF(-arm, arm), center + QPointF(arm, -arm));
    }
};

// 序号那一栏里的显示 / 隐藏按钮，和压在缩略图上的锁。
class RowIconButton : public QToolButton {
public:
    RowIconButton(QWidget *parent, bool disc) : QToolButton(parent), disc_(disc) {
        setFixedSize(dialog_scaled(REMOVE_SIZE), dialog_scaled(REMOVE_SIZE));
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
    }
    void set_file(const QString &file) {
        file_ = file;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (disc_) {
            QColor disc(Qt::black);
            disc.setAlpha(underMouse() ? 235 : 190);
            painter.setPen(Qt::NoPen);
            painter.setBrush(disc);
            painter.drawEllipse(QRectF(rect()).adjusted(1, 1, -1, -1));
        }
        const int inset = disc_ ? dialog_scaled(4) : dialog_scaled(1);
        const QString color = disc_ ? QColor(Qt::white).name() : underMouse() ? t.fg : t.fg_muted;
        tinted_icon(ResourceManager::get_icon_path(file_), color).paint(&painter, rect().adjusted(inset, inset, -inset, -inset));
    }

private:
    bool disc_;
    QString file_;
};

// 「+」：虚线框里一个加号，说明在悬停提示里。
class AddTile : public QWidget {
public:
    explicit AddTile(QWidget *parent) : QWidget(parent) {
        setObjectName("collage_add_tile");
        setCursor(Qt::PointingHandCursor);
        setFixedSize(dialog_scaled(THUMB_WIDTH), dialog_scaled(ADD_TILE_HEIGHT));
    }
    std::function<void()> on_click;
    void set_active(bool active) {
        if (active_ == active) return;
        active_ = active;
        update();
    }

protected:
    void mousePressEvent(QMouseEvent *event) override { event->accept(); }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && rect().contains(event->pos()) && on_click) on_click();
    }
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        const bool lit = active_ || underMouse();
        const QColor accent = collage_accent(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(lit ? accent : css_color(t.fg_muted), 1.0, Qt::DashLine));
        QColor fill = accent;
        fill.setAlpha(active_ ? 36 : 18);
        // 三目两侧类型不同时 Qt::NoBrush 会被当成 QRgb 转成不透明黑色，所以两边都显式写成 QBrush。
        painter.setBrush(lit ? QBrush(fill) : QBrush(Qt::NoBrush));
        const double radius = dialog_scaled_f(THUMB_RADIUS);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
        painter.setPen(QPen(lit ? accent : css_color(t.fg), dialog_scaled_f(1.5), Qt::SolidLine, Qt::RoundCap));
        const QPointF center = QRectF(rect()).center();
        const double arm = dialog_scaled_f(6);
        painter.drawLine(center - QPointF(arm, 0), center + QPointF(arm, 0));
        painter.drawLine(center - QPointF(0, arm), center + QPointF(0, arm));
    }

private:
    bool active_ = false;
};
}

CollageListRow::CollageListRow(quint64 id, collage::LayerKind kind, QWidget *parent)
    : DraggableRow(parent), id_(id), image_(kind == collage::LayerKind::Image) {
    // 整张缩略图都能拖，不另画手柄；列表仍从手柄的信号得知拖动。
    grip->hide();
    remove_ = new RemoveButton(this);
    remove_->hide();
    connect(remove_, &QToolButton::clicked, this, [this] { emit remove_requested(id_); });
    eye_ = new RowIconButton(this, false);
    eye_->hide();
    connect(eye_, &QToolButton::clicked, this, [this] { emit visible_requested(id_, !visible_); });
    auto *lock = new RowIconButton(this, true);
    lock->set_file("collage_lock.svg");
    lock->setToolTip(tr_list("Unlock"));
    lock->hide();
    lock_ = lock;
    connect(lock_, &QToolButton::clicked, this, [this] { emit unlock_requested(id_); });
    if (!image_) {
        remove_->setToolTip(tr_list("Remove annotations"));
        thumb_width_ = dialog_scaled(THUMB_WIDTH);
        setFixedHeight(dialog_scaled(DRAWING_HEIGHT) + 2 * dialog_scaled(ROW_PADDING));
    }
    // 行后建，没赶上窗口构造时的缩放配置。
    scale_dialog_font(*this);
    configure_dialog_controls(*this);
}

void CollageListRow::set_state(const collage::LayerEntry &layer) {
    if (!image_ && name_ != layer.name) {
        name_ = layer.name;
        setToolTip(name_);
    }
    visible_ = layer.visible;
    locked_ = layer.locked;
    static_cast<RowIconButton *>(eye_)->set_file(visible_ ? QString("collage_eye.svg") : QString::fromUtf8("隐藏标注.svg"));
    eye_->setToolTip(visible_ ? tr_list("Hide") : tr_list("Show"));
    update_buttons();
    update();
}

QSize CollageListRow::drawing_pixels() const { return image_ ? QSize() : (QSizeF(thumb_rect().size()) * devicePixelRatioF()).toSize(); }

void CollageListRow::set_drawing(const QImage &thumb) {
    thumb_ = thumb;
    update();
}

void CollageListRow::update_from(const collage::CollageImage &image, int number, const QSize &shown_size) {
    const qint64 key = image.pixels.cacheKey();
    if (key == key_ && number == number_ && shown_size == size_ && image.name == name_) return;
    name_ = image.name;
    size_ = shown_size;
    number_ = number;
    setToolTip(name_ + "\n" + size_text());
    if (key != key_) {
        key_ = key;
        source_ = image.pixels;
        const QSize box(dialog_scaled(THUMB_WIDTH), dialog_scaled(THUMB_HEIGHT));
        const QSize fit = source_.size().scaled(box, Qt::KeepAspectRatio);
        const QSize shown = fit.expandedTo(QSize(dialog_scaled(THUMB_MIN_WIDTH), dialog_scaled(THUMB_MIN_HEIGHT)));
        // 旧缩略图尺寸对不上就不留着撑场面。
        if (shown != thumb_rect().size()) thumb_ = {};
        thumb_width_ = shown.width();
        setFixedHeight(shown.height() + 2 * dialog_scaled(ROW_PADDING));
        update_buttons();
    }
    update();
}

QRect CollageListRow::thumb_rect() const {
    const int padding = dialog_scaled(ROW_PADDING);
    return QRect(dialog_scaled(NUMBER_WIDTH) + (dialog_scaled(THUMB_WIDTH) - thumb_width_) / 2, padding, thumb_width_, height() - 2 * padding);
}

QSize CollageListRow::wanted_thumb() const {
    if (source_.isNull()) return {};
    return (QSizeF(thumb_rect().size()) * devicePixelRatioF()).toSize();
}

void CollageListRow::set_thumb(qint64 key, const QImage &thumb) {
    if (key != key_ || thumb.isNull()) return;
    thumb_ = thumb;
    source_ = {};
    update();
}

QString CollageListRow::size_text() const { return QString("%1 × %2 px").arg(size_.width()).arg(size_.height()); }

void CollageListRow::set_selected(bool selected) {
    if (selected_ == selected) return;
    selected_ = selected;
    update_buttons();
    update();
}

void CollageListRow::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        pressed_ = event->modifiers() == Qt::NoModifier && !locked_;
        press_pos_ = event->position().toPoint();
        emit clicked(id_, event->modifiers());
    }
    // 右键由 contextMenuEvent 处理，其余按键不交给下层。
    event->accept();
}

void CollageListRow::mouseMoveEvent(QMouseEvent *event) {
    if (!pressed_ || !(event->buttons() & Qt::LeftButton)) return;
    if (!dragging_) {
        if ((event->position().toPoint() - press_pos_).manhattanLength() < QApplication::startDragDistance()) return;
        dragging_ = true;
        setCursor(Qt::ClosedHandCursor);
        raise();
        update_buttons();
        emit grip->pressed();
    }
    emit grip->dragged(event->globalPosition().toPoint().y());
}

void CollageListRow::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return;
    pressed_ = false;
    if (!dragging_) return;
    dragging_ = false;
    unsetCursor();
    update_buttons();
    emit grip->released();
}

void CollageListRow::contextMenuEvent(QContextMenuEvent *event) {
    emit context_requested(id_, event->globalPos());
    event->accept();
}

void CollageListRow::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor accent = collage_accent(this);
    const bool lit = selected_ || dragging_;
    QFont font = this->font();
    font.setPixelSize(dialog_scaled(12));
    font.setBold(lit);
    painter.setFont(font);
    painter.setPen(lit ? accent : css_color(t.fg_muted));
    const QRect marker(0, 0, dialog_scaled(NUMBER_WIDTH - 4), height());
    if (eye_->isHidden()) {
        if (image_) {
            painter.drawText(marker, Qt::AlignCenter, QString::number(number_));
        } else {
            QRect icon(QPoint(), QSize(dialog_scaled(16), dialog_scaled(16)));
            icon.moveCenter(marker.center());
            tinted_icon(ResourceManager::get_icon_path(QString::fromUtf8("画笔.svg")), lit ? accent.name() : t.fg_muted).paint(&painter, icon);
        }
    }

    const QRectF box = thumb_rect();
    if (!visible_) painter.setOpacity(0.35);
    else if (dragging_) painter.setOpacity(0.8);
    const QImage &image = source_.isNull() ? thumb_ : source_;
    const QRect source = source_.isNull() ? thumb_.rect() : collage::cover_source(source_.size(), thumb_rect().size());
    collage::paint_rounded_image(painter, box, dialog_scaled_f(THUMB_RADIUS), image, source, css_color(t.control_border_bottom),
                                 image_ ? QColor(Qt::white) : collage_stage_color(this));
    painter.setOpacity(1.0);
    if (!lit) return;
    const double ring = dialog_scaled_f(2);
    painter.setPen(QPen(accent, ring));
    painter.setBrush(Qt::NoBrush);
    const double radius = dialog_scaled_f(THUMB_RADIUS) + ring;
    painter.drawRoundedRect(box.adjusted(-ring, -ring, ring, ring), radius, radius);
}

void CollageListRow::update_buttons() {
    const QRect box = thumb_rect();
    remove_->move(box.right() + 1 - remove_->width() * 2 / 3, std::max(0, box.top() - remove_->height() / 4));
    remove_->setVisible(!dragging_ && !locked_ && (selected_ || underMouse()));
    eye_->move((dialog_scaled(NUMBER_WIDTH - 4) - eye_->width()) / 2, (height() - eye_->height()) / 2);
    // 隐藏着的图层一直显示按钮，看得出它没画出来。
    eye_->setVisible(!dragging_ && (!visible_ || underMouse()));
    lock_->move(box.right() + 1 - lock_->width() * 2 / 3, std::min(height() - lock_->height(), box.bottom() + 1 - lock_->height() * 3 / 4));
    lock_->setVisible(!dragging_ && locked_);
}

void CollageListRow::resizeEvent(QResizeEvent *event) {
    DraggableRow::resizeEvent(event);
    update_buttons();
}

void CollageListRow::enterEvent(QEnterEvent *event) {
    DraggableRow::enterEvent(event);
    update_buttons();
    update();
}

void CollageListRow::leaveEvent(QEvent *event) {
    DraggableRow::leaveEvent(event);
    update_buttons();
    update();
}

CollageList::CollageList(collage::CollageDocument *document, QWidget *parent) : QWidget(parent), document_(document) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, dialog_scaled(6), 0, dialog_scaled(12));
    root->setSpacing(dialog_scaled(8));

    list_ = new ReorderableRowList(this);
    root->addWidget(list_, 1000);
    list_->widget()->layout()->setSpacing(dialog_scaled(2));
    list_->viewport()->installEventFilter(this);
    list_->widget()->installEventFilter(this);

    auto *tile = new AddTile(this);
    tile->on_click = [this] { emit add_requested(); };
    add_tile_ = tile;
    auto *tile_row = new QHBoxLayout;
    tile_row->setContentsMargins(dialog_scaled(NUMBER_WIDTH), 0, 0, 0);
    tile_row->addWidget(tile, 0, Qt::AlignLeft);
    root->addLayout(tile_row);
    root->addStretch(1);

    connect(list_, &ReorderableRowList::reordered, this, [this] {
        QList<quint64> order;
        for (auto *row : list_->rows()) order.append(static_cast<CollageListRow *>(row)->id());
        if (drawings_only_) {
            QList<quint64> all;
            for (const auto &layer : document_->state().layers) all.append(layer.kind == collage::LayerKind::Vector ? order.takeFirst() : layer.id);
            order = all;
        }
        emit order_dragged(order);
    });
    drawing_timer_.setSingleShot(true);
    drawing_timer_.setInterval(DRAWING_DELAY_MS);
    connect(&drawing_timer_, &QTimer::timeout, this, &CollageList::load_drawings);
    configure_dialog_controls(*this);
    update_tooltip();
}

QList<CollageListRow *> CollageList::rows() const {
    QList<CollageListRow *> result;
    for (auto *row : list_->rows()) result.append(static_cast<CollageListRow *>(row));
    return result;
}

void CollageList::set_add_active(bool active) { static_cast<AddTile *>(add_tile_)->set_active(active); }

bool CollageList::add_tile_pinned() const { return list_->height() < list_->content_height(); }

void CollageList::sync() {
    const auto &state = document_->state();
    const collage::Layout layout = document_->layout();
    QList<DraggableRow *> ordered;
    QSet<quint64> present;
    bool drawings = false;
    for (const auto &layer : state.layers) {
        present.insert(layer.id);
        if (drawings_only_ && layer.kind == collage::LayerKind::Image) continue;
        CollageListRow *row = rows_.value(layer.id);
        if (!row) {
            row = new CollageListRow(layer.id, layer.kind);
            rows_.insert(layer.id, row);
            connect(row, &CollageListRow::visible_requested, this, &CollageList::visible_requested);
            connect(row, &CollageListRow::unlock_requested, this, &CollageList::unlock_requested);
            connect(row, &CollageListRow::clicked, this, &CollageList::on_row_clicked);
            connect(row, &CollageListRow::context_requested, this, &CollageList::on_row_context);
            connect(row, &CollageListRow::remove_requested, this, [this](quint64 id) {
                // 移除按钮在选中的某一张上，就移除整个选择。
                emit remove_requested(selected_.contains(id) ? selected_ : QSet<quint64>{id});
            });
        }
        row->set_state(layer);
        if (layer.kind == collage::LayerKind::Image) {
            const int index = state.index_of(layer.id);
            const auto &image = state.images[index];
            row->update_from(image, index + 1, layout.ok() ? layout.rects[index].size() : image.pixels.size());
        } else {
            drawings = true;
        }
        ordered.append(row);
    }
    for (auto it = rows_.begin(); it != rows_.end();) {
        if (ordered.contains(it.value())) ++it;
        else it = rows_.erase(it);
    }
    // 顺序没变时不动布局：拖动预览里的图每一步都会走到这里。
    if (list_->rows() != ordered) list_->set_rows(ordered);
    // 列表最高到内容那么高，「+」才跟在最后一张后面。
    list_->setMaximumHeight(std::max(1, list_->content_height()));
    selected_.intersect(present);
    apply_selection();
    update_tooltip();
    load_thumbs();
    if (drawings) drawing_timer_.start();
    update();
}

void CollageList::set_drawings_only(bool on) {
    if (drawings_only_ == on) return;
    drawings_only_ = on;
    anchor_ = 0;
    sync();
    load_drawings();
}

void CollageList::load_drawings() {
    if (!draw_layer) return;
    for (auto *row : rows())
        if (!row->is_image()) row->set_drawing(draw_layer(row->id(), row->drawing_pixels()));
}

void CollageList::load_thumbs() {
    struct Item {
        quint64 id;
        qint64 key;
        QImage image;
        QSize pixels;
    };
    // 列表里的图可能一次来几十张，留的额度比预览小。
    collage::InlineBudget budget(collage::INLINE_PIXELS);
    QList<Item> later;
    for (auto *row : rows()) {
        const QSize pixels = row->wanted_thumb();
        if (pixels.isEmpty()) continue;
        const QImage &source = row->source();
        if (budget.take(collage::cover_source(source.size(), pixels).size(), pixels)) row->set_thumb(row->thumb_key(), collage::cover_thumb(source, pixels));
        else later.append({row->id(), row->thumb_key(), source, pixels});
    }
    if (later.isEmpty() || loading_) return;
    loading_ = true;
    collage::run_async<QList<Item>>(
        this, "collage_thumbs",
        [later] {
            QList<Item> done = later;
            for (auto &item : done) item.image = collage::cover_thumb(item.image, item.pixels);
            return done;
        },
        [this](const QList<Item> &done) {
            loading_ = false;
            for (const auto &item : done)
                if (auto *row = row_of(item.id)) row->set_thumb(item.key, item.image);
            // 期间又加的图、换过像素的图接着做；这次一张都没做成就停，不来回重试。
            if (std::any_of(done.begin(), done.end(), [](const Item &item) { return !item.image.isNull(); })) load_thumbs();
        });
}

void CollageList::set_selection(const QSet<quint64> &ids) {
    selected_ = ids;
    apply_selection();
}

void CollageList::select_all() {
    QSet<quint64> all;
    for (const auto *row : rows()) all.insert(row->id());
    if (all == selected_) return;
    selected_ = all;
    apply_selection();
    emit selection_changed(selected_);
}

void CollageList::clear_selection() {
    if (selected_.isEmpty()) return;
    selected_.clear();
    apply_selection();
    emit selection_changed(selected_);
}

void CollageList::apply_selection() {
    for (auto it = rows_.begin(); it != rows_.end(); ++it) it.value()->set_selected(selected_.contains(it.key()));
}

void CollageList::update_tooltip() {
    // 操作说明不占位置：鼠标停在空白处时弹出。
    QString tip = tr_list("Ctrl multi-select · Shift range-select · Drag to reorder");
    if (drawings_only_ || document_->state().layout.mode == collage::Mode::Free) tip += "\n" + tr_list("Higher in the list means a higher layer");
    setToolTip(tip);
    add_tile_->setToolTip(drawings_only_ ? tr_list("New annotation layer") : tr_list("Drop, paste or add images"));
}

void CollageList::on_row_clicked(quint64 id, Qt::KeyboardModifiers modifiers) {
    const QList<CollageListRow *> all = rows();
    if ((modifiers & Qt::ShiftModifier) && anchor_ != 0 && rows_.contains(anchor_)) {
        int from = -1, to = -1;
        for (int i = 0; i < all.size(); ++i) {
            if (all[i]->id() == anchor_) from = i;
            if (all[i]->id() == id) to = i;
        }
        QSet<quint64> range = (modifiers & Qt::ControlModifier) ? selected_ : QSet<quint64>{};
        for (int i = std::min(from, to); i <= std::max(from, to); ++i) range.insert(all[i]->id());
        selected_ = range;
    } else if (modifiers & Qt::ControlModifier) {
        if (!selected_.remove(id)) selected_.insert(id);
        anchor_ = id;
    } else {
        selected_ = {id};
        anchor_ = id;
    }
    apply_selection();
    emit selection_changed(selected_);
}

void CollageList::on_row_context(quint64 id, const QPoint &global) {
    if (!selected_.contains(id)) {
        selected_ = {id};
        anchor_ = id;
        apply_selection();
        emit selection_changed(selected_);
    }
    emit context_requested(id, global);
}

bool CollageList::eventFilter(QObject *watched, QEvent *event) {
    // 点在列表的空白处：取消选择。
    if ((watched == list_->viewport() || watched == list_->widget()) && event->type() == QEvent::MouseButtonPress) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        QWidget *target = static_cast<QWidget *>(watched);
        if (mouse->button() == Qt::LeftButton && !target->childAt(mouse->position().toPoint())) clear_selection();
    }
    return QWidget::eventFilter(watched, event);
}

void CollageList::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) clear_selection();
}

void CollageList::paintEvent(QPaintEvent *) {
    if (!add_tile_pinned()) return;
    QPainter painter(this);
    painter.setPen(QPen(css_color(ui_tokens(this).divider), 1.0));
    const double y = (list_->geometry().bottom() + 1 + add_tile_->mapTo(this, QPoint(0, 0)).y()) / 2 + 0.5;
    painter.drawLine(QPointF(0, y), QPointF(width(), y));
}
}
