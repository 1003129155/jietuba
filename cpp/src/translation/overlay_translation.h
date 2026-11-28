#pragma once
#include "ocr/ocr_manager.h"
#include <QColor>
#include <QFont>
#include <QImage>
#include <QPoint>
#include <QPolygonF>
#include <QRectF>
#include <QRegion>
#include <QString>
#include <QStringList>
#include <QTransform>
#include <QVector>
#include <optional>

namespace jietuba {
struct OverlayOrientedLine {
    QPolygonF quad;
    QSizeF size;
    QTransform to_image;
    bool vertical = false;
};

// One paragraph of the capture's own text and the room it takes on the image, in source
// pixels. A wrapped line continues its paragraph, a separate label or column does not.
struct OverlayTextBlock {
    // The paragraph as one text: its lines joined the way they read, so a sentence that
    // wraps is translated as a sentence.
    QString source;
    // The text of each line, as recognized.
    QStringList line_texts;
    QString translated;
    QRectF rect;
    // The box of each of its lines, in the order of source's lines.
    QVector<QRectF> line_rects;
    int lines = 1;
    // The tallest of the paragraph's own line boxes: the size its text was set in. The
    // pitch between lines is larger, so the translation is fitted to this instead.
    double line_height = 0;
    std::optional<OverlayOrientedLine> oriented_line;
};

// Reading-order paragraphs from the recognized lines. Lines without a box or with no text
// are dropped, since nothing can be placed for them.
QVector<OverlayTextBlock> group_overlay_blocks(const OcrResult &result);

// How one block is repainted: the cover that hides its original text, and the translation
// set over it line by line.
struct OverlayPaintedBlock {
    QRectF area;
    QRect cover;
    QRegion background_region;
    QColor background;
    QColor foreground;
    QFont font;
    QString text;
    // text as it is drawn: each line and the row it is centred in.
    QStringList lines;
    QVector<QRectF> line_rects;
    QVector<QPointF> line_origins;
    QTransform text_to_image;
    Qt::Alignment alignment = Qt::AlignLeft;
};

// Where and how block index is repainted, sampled from source, set smaller than is easily read
// when it fits no other way; nullopt for a blank translation, unchanged text, or a block outside
// the image or with no room for its translation, which stays as it was. placed is the ink of the
// translations already placed, which this one keeps clear of: those of the blocks before it, so
// that the page comes out the same whatever order the translations arrive in.
std::optional<OverlayPaintedBlock> plan_overlay_block(const QImage &source, const QVector<OverlayTextBlock> &blocks, int index, const QString &target_lang,
                                                    const QVector<QRectF> &placed = {});

// The ink of each line of a planned translation, in image pixels.
QVector<QRectF> overlay_text_ink(const OverlayPaintedBlock &entry);

// Every cover, then every text, so no cover hides a neighbour's translation. With clip, only
// the pixels inside it are touched.
void paint_overlay_blocks(QImage &target, const QVector<OverlayPaintedBlock> &painted, const QRegion &clip = {});

// Whether the pixels of image in rect are mostly dark.
bool mostly_dark(const QImage &image, const QRect &rect);
}
