#pragma once
#include <QImage>
#include <QMargins>
#include <QWidget>

class QLabel;

namespace jietuba {
class SpinBox;
class CropPreview;

// 裁切一张图：预览里暗掉要裁掉的部分，四个数值框是四边各裁多少像素。放在确认卡片里。
class CollageCropEditor : public QWidget {
    Q_OBJECT
public:
    explicit CollageCropEditor(const QImage &image, QWidget *parent = nullptr);
    QMargins trim() const;
    void set_trim(const QMargins &trim);
    QSize result_size() const;
    SpinBox *spin(Qt::Edge edge) const;
    QString result_text() const;
    QWidget *preview() const;

private:
    void sync_limits();
    QImage image_;
    CropPreview *preview_;
    SpinBox *left_;
    SpinBox *top_;
    SpinBox *right_;
    SpinBox *bottom_;
    QLabel *result_;
};
}
