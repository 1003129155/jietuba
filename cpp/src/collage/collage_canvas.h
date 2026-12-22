#pragma once
#include "canvas/layers.h"
#include "collage/collage_effects.h"
#include "collage/collage_snapshot.h"
#include <QObject>
#include <QPointer>
#include <QTransform>
#include <functional>
#include <memory>
#include <vector>

class QUndoCommand;

namespace jietuba {
class CanvasScene;
class CanvasView;

// 场景里的一张拼图图片，盖住下面图层的标注。
class CollageImageItem : public QGraphicsItem {
public:
    // 视图可以换成自己画（缩小时用缩好的图），别处画原图。
    using ViewPainter = std::function<void(QPainter *painter, quint64 image)>;
    explicit CollageImageItem(quint64 id = 0, const ViewPainter *view_painter = nullptr) : id_(id), view_painter_(view_painter) {}
    void show_image(const QImage &image, const QRectF &rect);
    quint64 id() const { return id_; }
    const QImage &image() const { return image_; }
    QRectF boundingRect() const override { return rect_; }
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;
private:
    quint64 id_;
    const ViewPainter *view_painter_;
    QImage image_;
    QRectF rect_;
};

// 把拼图文档的图层表对应到一个画布场景：图元记着自己属于哪一层，层序、显隐、锁定都以文档为准。
class CollageCanvas : public QObject, public CanvasLayers {
    Q_OBJECT
public:
    explicit CollageCanvas(collage::CollageDocument *document, QObject *parent = nullptr);
    ~CollageCanvas() override;
    CanvasScene *scene() const { return scene_.get(); }
    // 在画布上选中一个标注，当前图层跟着换到它所在的层。
    void bind_view(CanvasView *view);
    CollageImageItem::ViewPainter paint_image;

    // 整张拼图现在的样子，正在画、还没有图层的那一笔不算。
    collage::CollageDocument *document() const { return document_; }
    collage::Snapshot snapshot() const;

    // 新画的内容落在这一层；选中的是图片时，下一笔在它上面新建一层。
    quint64 active_layer() const;
    void set_active_layer(quint64 id);
    // 新建图层的名字。
    std::function<QString()> layer_name;
    // 在当前图层上面新建一层。
    quint64 add_layer();
    // 正在输入的文字先落定。改图层前调用，免得它随后落到已经锁定或删掉的层里。
    void finish_text();
    // 连同层里的图元一起删，一步撤销。
    bool remove_layers(const QSet<quint64> &ids);
    QList<QGraphicsItem *> items_in(quint64 layer) const;
    // 场景坐标；空图层为空。
    QRectF layer_bounds(quint64 layer) const;
    // 只画这一层，缩到 pixels 以内居中；空图层为空。
    QImage layer_thumb(quint64 layer, const QSize &pixels) const;

    // 整层移动、缩放：transform 是相对按下时的场景变换，每次从按下时的样子算起。
    bool begin_transform(const QSet<quint64> &layers);
    void update_transform(const QTransform &transform);
    void end_transform(bool cancel = false);

    void adopt(QGraphicsItem *item) override;
    bool begin_stroke(bool erasing) override;
    bool can_edit(const QGraphicsItem *item) const override;
    bool can_erase(const QGraphicsItem *item) const override;
    bool covers(const QGraphicsItem *item) const override;
    quint64 current_layer() const override { return drawable(active_) ? active_ : 0; }
    MosaicInk mosaic_ink(const MosaicItem &item) override;
    std::optional<SmartEraseInput> smart_erase_input(const MosaicItem &item) override;

signals:
    void active_layer_changed(quint64 id);
    // 开始在已有的图层上画。
    void stroke_started(quint64 layer);
    // 当前图层隐藏或锁定，这一笔没有画。
    void stroke_refused();

private:
    struct Placed;
    class TransformCommand;
    void sync();
    bool push_with_new_layer(QUndoCommand *command);
    // 新图层插在哪一层之前。
    int insert_index() const;
    bool drawable(quint64 layer) const;
    void place(QGraphicsItem *item) const;
    // 图层里最低的图元也不低于这个 Z。
    qreal floor_z(quint64 layer) const;
    // 马赛克类图元取样的内容可能变了：逐层比对，只让受影响的重画、重算。
    void refresh_effects();
    // 场景每次变化后比对一遍；没有马赛克类图元时不监听。
    void watch_effects(bool on);

    QPointer<collage::CollageDocument> document_;
    std::unique_ptr<CanvasScene> scene_;
    QHash<quint64, CollageImageItem *> images_;
    quint64 active_ = 0;
    // 正在画的第一笔所在、还没进文档的图层。
    quint64 pending_layer_ = 0;
    std::vector<Placed> moving_;
    std::map<quint64, collage::LayersBelow> below_;
    QMetaObject::Connection watching_;
    // 有改动还没比对过。
    bool effects_stale_ = false;
};
}
