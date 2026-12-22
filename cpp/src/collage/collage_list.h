#pragma once
#include "collage/collage_document.h"
#include "ui/reorderable_rows.h"
#include <QHash>
#include <QImage>
#include <QSet>
#include <QTimer>
#include <QWidget>
#include <functional>

class QToolButton;

namespace jietuba {
class ReorderableRowList;

// 左栏里的一个图层：左边是图片的序号或标注的画笔，悬停时换成显示 / 隐藏按钮；右边缩略图。选中时一圈蓝环，
// 悬停或选中时右上角有移除按钮，锁定时右下角有一把锁。按住拖动排序。
class CollageListRow : public DraggableRow {
    Q_OBJECT
public:
    CollageListRow(quint64 id, collage::LayerKind kind, QWidget *parent = nullptr);
    quint64 id() const { return id_; }
    // number 从 1 起；size 是拼图里显示的尺寸（固定画布缩放后的）。
    void update_from(const collage::CollageImage &image, int number, const QSize &shown_size);
    bool is_image() const { return image_; }
    void set_state(const collage::LayerEntry &layer);
    bool layer_visible() const { return visible_; }
    bool layer_locked() const { return locked_; }
    // 标注层：缩略图要多大（物理像素），和画好的缩略图。
    QSize drawing_pixels() const;
    void set_drawing(const QImage &thumb);
    bool has_drawing() const { return !thumb_.isNull(); }
    // 缩略图要多大（物理像素）；已经有对应当前像素的缩略图时为空。
    QSize wanted_thumb() const;
    const QImage &source() const { return source_; }
    qint64 thumb_key() const { return key_; }
    void set_thumb(qint64 key, const QImage &thumb);
    void set_selected(bool selected);
    bool selected() const { return selected_; }
    int number() const { return number_; }
    QString name() const { return name_; }
    QString size_text() const;
    // 缩略图在这一行里的位置。
    QRect thumb_rect() const;
    QToolButton *remove_button() const { return remove_; }
    QToolButton *eye_button() const { return eye_; }
    QToolButton *lock_button() const { return lock_; }
signals:
    void clicked(quint64 id, Qt::KeyboardModifiers modifiers);
    void context_requested(quint64 id, const QPoint &global);
    void remove_requested(quint64 id);
    void visible_requested(quint64 id, bool visible);
    void unlock_requested(quint64 id);
protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
private:
    void update_buttons();
    quint64 id_;
    bool image_;
    bool visible_ = true;
    bool locked_ = false;
    int number_ = 0;
    QString name_;
    QSize size_;
    qint64 key_ = 0;
    int thumb_width_ = 0;
    // 平滑的缩略图还没好时先直接画原图；好了就放掉。
    QImage source_;
    QImage thumb_;
    bool selected_ = false;
    bool pressed_ = false;
    bool dragging_ = false;
    QPoint press_pos_;
    QToolButton *remove_;
    QToolButton *eye_;
    QToolButton *lock_;
};

// 左栏：拼图里的图层和末尾的「+」。图少时「+」跟在最后一张后面，放不下时固定在底部。
// 标注时只列标注层，拖动只改它们之间的先后，图片留在原来的位置。
class CollageList : public QWidget {
    Q_OBJECT
public:
    explicit CollageList(collage::CollageDocument *document, QWidget *parent = nullptr);
    // 画一个标注层的缩略图；没有就留空。
    std::function<QImage(quint64 layer, const QSize &pixels)> draw_layer;
    // 按文档重建各行（复用已有的行）。
    void sync();
    void set_drawings_only(bool on);
    bool drawings_only() const { return drawings_only_; }
    QSet<quint64> selection() const { return selected_; }
    // 不发 selection_changed。
    void set_selection(const QSet<quint64> &ids);
    void select_all();
    QList<CollageListRow *> rows() const;
    CollageListRow *row_of(quint64 id) const { return rows_.value(id); }
    ReorderableRowList *row_list() const { return list_; }
    QWidget *add_tile() const { return add_tile_; }
    // 「+」的弹层开着时，它保持按下的样子。
    void set_add_active(bool active);
    // 图多到要滚动，「+」固定在底部。
    bool add_tile_pinned() const;
signals:
    // 用户点选改变了选择。
    void selection_changed(const QSet<quint64> &ids);
    void add_requested();
    void remove_requested(const QSet<quint64> &ids);
    void visible_requested(quint64 id, bool visible);
    void unlock_requested(quint64 id);
    // 在 id 这一行上右键；若它不在选择里，选择已先改成只有它。
    void context_requested(quint64 id, const QPoint &global);
    // 拖动排好新顺序。
    void order_dragged(const QList<quint64> &order);
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    void on_row_clicked(quint64 id, Qt::KeyboardModifiers modifiers);
    void on_row_context(quint64 id, const QPoint &global);
    void apply_selection();
    void clear_selection();
    void update_tooltip();
    void load_thumbs();
    void load_drawings();
    collage::CollageDocument *document_;
    ReorderableRowList *list_;
    QHash<quint64, CollageListRow *> rows_;
    QSet<quint64> selected_;
    quint64 anchor_ = 0;
    bool drawings_only_ = false;
    QWidget *add_tile_;
    bool loading_ = false;
    // 标注停下来再重画缩略图，拖动时不跟着每一步画。
    QTimer drawing_timer_;
};
}
