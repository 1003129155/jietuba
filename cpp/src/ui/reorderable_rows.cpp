#include "ui/reorderable_rows.h"
#include "core/qt_utils.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/cards.h"
#include "ui/fluent_lite/theme.h"
#include "ui/motion.h"
#include <QHash>
#include <QMouseEvent>
#include <QPainter>
#include <QPropertyAnimation>

namespace jietuba {
namespace {
const char *const SLIDE_NAME = "RowSlide";
}

DragGrip::DragGrip(QWidget *parent) : QWidget(parent) {
    setFixedSize(dialog_scaled(16), dialog_scaled(28));
    setCursor(Qt::OpenHandCursor);
}

void DragGrip::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        setCursor(Qt::ClosedHandCursor);
        emit pressed();
    }
}

void DragGrip::mouseMoveEvent(QMouseEvent *event) {
    // The press grabs the mouse implicitly, so moves outside the grip or dialog still arrive.
    if (event->buttons() == Qt::LeftButton) emit dragged(event->globalPosition().toPoint().y());
}

void DragGrip::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        setCursor(Qt::OpenHandCursor);
        emit released();
    }
}

void DragGrip::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(css_color(ui_tokens(this).fg_muted));
    const QPointF center(rect().center());
    for (int dx : {-3, 3})
        for (int dy : {-6, 0, 6})
            painter.drawEllipse(center + QPointF(dialog_scaled(dx), dialog_scaled(dy)), dialog_scaled_f(1.5), dialog_scaled_f(1.5));
    painter.end();
}

DraggableRow::DraggableRow(QWidget *parent) : QWidget(parent) { grip = new DragGrip(this); }

void DraggableRow::set_dragging(bool dragging) {
    dragging_ = dragging;
    update();
}

// Each row is a settings card; the dragged one takes the accent backing.
void DraggableRow::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(css_color(dragging_ ? t.accent : t.card_border), 1.0));
    painter.setBrush(css_color(dragging_ ? t.accent_soft : t.card));
    const int radius = dialog_scaled(4);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    painter.end();
}

ReorderableRowList::ReorderableRowList(QWidget *parent) : QScrollArea(parent) {
    rows_widget_ = new QWidget;
    layout_ = new QVBoxLayout(rows_widget_);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(dialog_scaled(4));
    layout_->setAlignment(Qt::AlignTop);
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setStyleSheet("QScrollArea { border: none; background: transparent; } QScrollArea > QWidget > QWidget { background: transparent; }" + scrollbar_qss(this));
    setWidget(rows_widget_);
}

DraggableRow *ReorderableRowList::add_row(DraggableRow *row, int index) {
    row->setParent(rows_widget_);
    connect(row->grip, &DragGrip::pressed, this, [this, row] {
        row->set_dragging(true);
        order_at_press_ = rows();
    });
    connect(row->grip, &DragGrip::dragged, this, [this, row](int global_y) { drag_row(row, global_y); });
    connect(row->grip, &DragGrip::released, this, [this, row] {
        row->set_dragging(false);
        if (!order_at_press_.isEmpty() && rows() != order_at_press_) emit reordered();
        order_at_press_.clear();
    });
    if (index < 0) layout_->addWidget(row);
    else layout_->insertWidget(index, row);
    // A layout shows a row added to a visible list only later, so the list's height would leave it out.
    row->show();
    return row;
}

void ReorderableRowList::remove_row(DraggableRow *row) {
    layout_->removeWidget(row);
    // The layout's queued show of a row just added would otherwise open it as a window of its own.
    row->hide();
    row->setParent(nullptr);
    row->deleteLater();
}

void ReorderableRowList::set_rows(const QList<DraggableRow *> &rows) {
    for (auto *row : this->rows())
        if (!rows.contains(row)) remove_row(row);
    for (int index = 0; index < rows.size(); ++index) {
        auto *row = rows[index];
        if (row->parentWidget() != rows_widget_) {
            add_row(row, index);
            continue;
        }
        layout_->removeWidget(row);
        layout_->insertWidget(index, row);
    }
    layout_->activate();
}

QList<DraggableRow *> ReorderableRowList::rows() const {
    QList<DraggableRow *> result;
    for (auto *widget : layout_widgets(layout_))
        if (auto *row = qobject_cast<DraggableRow *>(widget)) result.append(row);
    return result;
}

void ReorderableRowList::clear() {
    for (auto *row : rows()) remove_row(row);
}

int ReorderableRowList::content_height() {
    layout_->activate();
    return layout_->sizeHint().height() + 2;
}

void ReorderableRowList::place(DraggableRow *row, int index) {
    const QList<DraggableRow *> all = rows();
    // Where each row is drawn now, which for a row still sliding is short of its place.
    QHash<DraggableRow *, QPoint> shown;
    for (auto *each : all) {
        delete each->findChild<QPropertyAnimation *>(SLIDE_NAME, Qt::FindDirectChildrenOnly);
        shown.insert(each, each->pos());
    }
    layout_->removeWidget(row);
    layout_->insertWidget(index, row);
    // Geometry in the new order right away, so the next move compares against it.
    layout_->activate();
    const int length = motion::duration(motion::MID_MS);
    if (length <= 0 || !isVisible()) return;
    for (auto *each : all) {
        if (shown.value(each) == each->pos()) continue;
        auto *slide = new QPropertyAnimation(each, "pos", each);
        slide->setObjectName(SLIDE_NAME);
        slide->setDuration(length);
        slide->setEasingCurve(motion::decelerate());
        slide->setStartValue(shown.value(each));
        slide->setEndValue(each->pos());
        slide->start(QAbstractAnimation::DeleteWhenStopped);
    }
}

void ReorderableRowList::drag_row(DraggableRow *row, int global_y) {
    const int y = rows_widget_->mapFromGlobal(QPoint(0, global_y)).y();
    // By the rows' places in the layout: a row still sliding is drawn elsewhere.
    int index = 0;
    for (int i = 0; i < layout_->count(); ++i) {
        const auto *item = layout_->itemAt(i);
        if (item->widget() && item->widget() != row && item->geometry().center().y() < y) ++index;
    }
    if (layout_->indexOf(row) != index) place(row, index);
    // Keeps scrolling when dragged past the visible area, also of the page a list as tall as its rows sits on.
    ensureWidgetVisible(row, 0, 0);
    for (auto *ancestor = parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
        if (auto *outer = qobject_cast<QScrollArea *>(ancestor)) {
            outer->ensureWidgetVisible(row, 0, 0);
            break;
        }
    }
}
}
