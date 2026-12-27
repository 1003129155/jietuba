#pragma once
#include <QImage>
#include <QRectF>
#include <optional>
#include <vector>

// Reads a ruled table from its lines alone: long edges (borders, changes of background) form a
// grid, and the closed boxes of the grid are the cells. Lines that close no grid around the
// words give nothing. Positions are in image pixels.
namespace jietuba::text_table {
struct RuledWord {
    double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    // The recognized line the word is part of.
    int line = 0;
    // A line of text may break before any character of it.
    bool cjk = false;
    // Punctuation or a list mark: it fills the line but is no text of its own.
    bool mark = false;
};

struct RuledCell {
    int row = 0, column = 0, row_span = 1, column_span = 1;
    QRectF box;
    // Indices of the words in it.
    std::vector<int> words;
};

// Cells cover the grid once each, empty ones included.
struct RuledTable {
    int rows = 0, columns = 0;
    QRectF box;
    std::vector<double> bounds;  // the lines between its columns
    std::vector<RuledCell> cells;
};

std::optional<RuledTable> read_ruled_table(const QImage &image, const std::vector<RuledWord> &words);
}
