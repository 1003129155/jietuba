#include "collage/collage_crop.h"
#include "collage/collage_edit.h"
#include "collage/collage_popup.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QGridLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_crop(const char *text) { return i18n_tr(text, "CollageCrop"); }
constexpr int PREVIEW_HEIGHT = 170;
}

class CropPreview : public QWidget {
public:
    explicit CropPreview(const QImage &image, QWidget *parent) : QWidget(parent), image_(image) {
        setFixedHeight(dialog_scaled(PREVIEW_HEIGHT));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    void set_trim(const QMargins &trim) {
        trim_ = trim;
        update();
    }
    // 图在预览里画的位置。
    QRect image_rect() const {
        const QSize fit = image_.size().scaled(size().shrunkBy(QMargins(1, 1, 1, 1)), Qt::KeepAspectRatio);
        return QRect(QPoint((width() - fit.width()) / 2, (height() - fit.height()) / 2), fit);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        QPainter painter(this);
        painter.fillRect(rect(), css_color(t.card_body));
        if (image_.isNull()) return;
        const QRect target = image_rect();
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, image_);
        const double scale = double(target.width()) / image_.width();
        const QRectF kept(target.left() + trim_.left() * scale, target.top() + trim_.top() * scale,
                          (image_.width() - trim_.left() - trim_.right()) * scale, (image_.height() - trim_.top() - trim_.bottom()) * scale);
        QPainterPath dimmed;
        dimmed.addRect(QRectF(target));
        QPainterPath keep;
        keep.addRect(kept);
        QColor dim(Qt::black);
        dim.setAlpha(150);
        painter.fillPath(dimmed.subtracted(keep), dim);
        painter.setPen(QPen(collage_accent(this), std::max(1, dialog_scaled(1))));
        painter.drawRect(kept);
    }

private:
    QImage image_;
    QMargins trim_;
};

CollageCropEditor::CollageCropEditor(const QImage &image, QWidget *parent) : QWidget(parent), image_(image) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(dialog_scaled(10));
    preview_ = new CropPreview(image, this);
    layout->addWidget(preview_);

    // 名称在数值框上面：每格只需要数值框那么宽，窄卡片、长文案都放得下。
    auto make_cell = [this](const char *label, SpinBox *&spin, Qt::Edge edge) {
        auto *cell = new QVBoxLayout;
        cell->setSpacing(dialog_scaled(4));
        auto *name = new QLabel(tr_crop(label), this);
        scale_dialog_font(*name);
        cell->addWidget(name);
        spin = new SpinBox(this);
        spin->setSuffix(" px");
        spin->setRange(0, collage::max_trim(image_.size(), {}, edge));
        spin->setProperty("edge", int(edge));
        cell->addWidget(spin);
        connect(spin, &QSpinBox::valueChanged, this, [this] { sync_limits(); });
        return cell;
    };
    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(dialog_scaled(16));
    grid->setVerticalSpacing(dialog_scaled(8));
    grid->addLayout(make_cell("Left", left_, Qt::LeftEdge), 0, 0);
    grid->addLayout(make_cell("Top", top_, Qt::TopEdge), 0, 1);
    grid->addLayout(make_cell("Right", right_, Qt::RightEdge), 1, 0);
    grid->addLayout(make_cell("Bottom", bottom_, Qt::BottomEdge), 1, 1);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
    layout->addLayout(grid);

    result_ = new QLabel(this);
    scale_dialog_font(*result_);
    layout->addWidget(result_);
    sync_limits();
}

QMargins CollageCropEditor::trim() const { return QMargins(left_->value(), top_->value(), right_->value(), bottom_->value()); }

void CollageCropEditor::set_trim(const QMargins &trim) {
    // 先放宽各自的上限再赋值，免得被另一边的旧值卡住。
    for (auto *spin : {left_, top_, right_, bottom_}) spin->setMaximum(std::max(image_.width(), image_.height()));
    left_->setValue(trim.left());
    top_->setValue(trim.top());
    right_->setValue(trim.right());
    bottom_->setValue(trim.bottom());
    sync_limits();
}

QSize CollageCropEditor::result_size() const {
    const QMargins t = trim();
    return QSize(image_.width() - t.left() - t.right(), image_.height() - t.top() - t.bottom());
}

SpinBox *CollageCropEditor::spin(Qt::Edge edge) const {
    switch (edge) {
    case Qt::LeftEdge: return left_;
    case Qt::TopEdge: return top_;
    case Qt::RightEdge: return right_;
    default: return bottom_;
    }
}

QString CollageCropEditor::result_text() const { return result_->text(); }

QWidget *CollageCropEditor::preview() const { return preview_; }

void CollageCropEditor::sync_limits() {
    const QMargins t = trim();
    for (auto *spin : {left_, top_, right_, bottom_}) {
        const QSignalBlocker blocker(spin);
        spin->setMaximum(std::max(spin->value(), collage::max_trim(image_.size(), t, Qt::Edge(spin->property("edge").toInt()))));
    }
    const QSize size = result_size();
    result_->setText(tr_crop("Result: %1 × %2 px").arg(size.width()).arg(size.height()));
    preview_->set_trim(t);
}
}
