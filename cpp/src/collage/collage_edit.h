#pragma once
#include <QImage>
#include <QMargins>

// 单张图的改动：旋转、翻转、裁切。
namespace jietuba::collage {

enum class Transform { RotateLeft, RotateRight, FlipHorizontal, FlipVertical };

// 返回改动后的新图；像素格式不变。
QImage transformed(const QImage &image, Transform transform);

// 裁掉四边各 trim 的像素。裁完某一边不足 MIN_EDGE 或 trim 有负值时返回空图。
QImage cropped(const QImage &image, const QMargins &trim);

// 某一边最多还能裁多少：其余三边按 trim 不变，裁完留下 MIN_EDGE。size 是图的尺寸。
int max_trim(const QSize &size, const QMargins &trim, Qt::Edge edge);
}
