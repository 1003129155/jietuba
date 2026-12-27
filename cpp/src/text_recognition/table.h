#pragma once
#include "ocr/snipping_tool_ocr.h"
#include <QImage>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>
#include <array>
#include <functional>
#include <optional>

// Rebuilds a table from recognized words and the screenshot's ruling lines, without an
// image model: what a table recognition service returns, at the cost of a pass over the
// OCR result.
//
// Lines that close a grid around the words are the table as it stands (ruled_table.h).
// Otherwise rules propose and small decision trees decide, step by step: which lines of text
// belong to the table, which beside it are its title and note, where its columns part, and
// which lines share a row. The rules find columns where segments of different rows overlap and
// in whitespace no row covers, and rows in lines that share height or wrap within a cell; thin
// lines and the edges of filled rows separate both, and where one is missing between two ruled
// cells those cells are merged.
//
// The trees are trained on rendered and real web tables (scripts/table_model) and read the
// rules' own answer among their measurements. Positions are in image pixels.
namespace jietuba::text_table {
// One word, or one CJK character, as it appears in its line's text.
struct Word {
    QString text;
    double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
};

struct Line {
    QString text;
    double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    QVector<Word> words;
};

struct Cell {
    int row = 0, column = 0, row_span = 1, column_span = 1;
    QString text;
    // Where the recognized text sits in the image; dropped once the text is replaced.
    QVector<QRectF> boxes;
};

// Cells cover the grid once each; a merged cell is listed at its top-left position.
struct Table {
    int rows = 0, columns = 0;
    QVector<Cell> cells;
    // As built: the first row holds the table's title and the last its note, each one cell across.
    int title_rows = 0, note_rows = 0;
    // As built: the cells are the closed boxes of drawn lines.
    bool ruled = false;
    bool operator==(const Table &other) const;
};

// Recognized lines as words: the engine's own word boxes where it gives them, else Latin text
// split at spaces and CJK text into characters along the character positions, as the Snipping
// Tool engine reports its words; a vertical line without word boxes is one word.
QVector<Line> table_lines(const QVector<OcrLine> &lines);

// The table the lines form in image; empty without one.
Table build_table(const QImage &image, const QVector<Line> &lines);

// For training and checking the models (scripts/table_model). A visual row is one line of text
// across the table; a cell that wraps spreads one table row over several visual rows. Each kind of
// decision records the measurements the trees read, their score, and what was decided.
constexpr int EXTENT_FEATURE_COUNT = 64;
extern const std::array<const char *, EXTENT_FEATURE_COUNT> EXTENT_FEATURE_NAMES;
struct ExtentRow {
    std::array<float, EXTENT_FEATURE_COUNT> features{};
    double score = 0;
    bool rules_in = false;  // inside the run of rows the rules keep
    bool in = false;        // by its own score; the table is the run whose scores add up highest
};
// Rows just outside the table's extent: above it a title, below it a note, when the trees keep them.
constexpr int CAPTION_FEATURE_COUNT = 51;
extern const std::array<const char *, CAPTION_FEATURE_COUNT> CAPTION_FEATURE_NAMES;
struct CaptionRow {
    int row = 0;  // index into all_rows
    bool above = true;
    std::array<float, CAPTION_FEATURE_COUNT> features{};
    double score = 0;
    bool kept = false;
};
// A place where two columns may part.
constexpr int COLUMN_FEATURE_COUNT = 76;
extern const std::array<const char *, COLUMN_FEATURE_COUNT> COLUMN_FEATURE_NAMES;
struct TracedColumn {
    double x = 0;
    std::array<float, COLUMN_FEATURE_COUNT> features{};
    double score = 0;
    bool rules_in = false;
    bool kept = false;
};
// Two visual rows of the table, at most PAIR_REACH apart: their scores are votes for one table row,
// and the grouping of rows with the most votes is taken.
constexpr int PAIR_REACH = 4;
constexpr int ROW_FEATURE_COUNT = 74;
extern const std::array<const char *, ROW_FEATURE_COUNT> ROW_FEATURE_NAMES;
struct RowPair {
    int upper = 0, lower = 0;
    std::array<float, ROW_FEATURE_COUNT> features{};
    double score = 0;
    bool rules_join = false;  // what the hand-written rules decide
    bool joined = false;      // in one table row
};
// A table read from its lines has no columns, rows or pairs here, and its extent is that of the lines.
struct RowTrace {
    QVector<QVector<QRectF>> all_rows;  // every visual row's segment boxes, before the extent is chosen
    QVector<QStringList> all_texts;
    QVector<ExtentRow> extent;          // extent[i]: all_rows[i]
    QVector<CaptionRow> captions;
    QVector<TracedColumn> columns;
    QVector<QRectF> words;              // of the table's visual rows
    QVector<QVector<QRectF>> rows;      // the table's visual rows
    QVector<QStringList> texts;
    QVector<RowPair> pairs;
};
// Where lines settle the table (use_lines), only the title and the note are left to decide.
struct RowControl {
    bool use_lines = true;         // false: lines that close a grid do not settle the table
    bool use_model = true;         // false: the rules alone join rows
    bool use_column_model = true;  // false: the rules alone choose the columns
    bool use_extent_model = true;  // false: the rules alone choose the table's rows
    bool use_caption_model = true; // false: no title or note rows
    QVector<int> given;            // per visual row and the next, 1 joins and 0 parts them, overriding model and rules
    QVector<int> given_extent;     // per visual row, 1 keeps and 0 drops it at either end
    QVector<int> given_caption;    // per visual row, 1 keeps it as title or note when it lies just outside
    RowTrace *trace = nullptr;
};
Table build_table(const QImage &image, const QVector<Line> &lines, const RowControl &control);

// Two or more rows and columns, and in most rows two or more filled cells: prose and
// single lists are not offered as tables. A table read from its lines needs no filled cells.
bool is_table(const Table &table);

// The table for the clipboard: HTML keeps merged cells for spreadsheets and documents;
// tab-separated text puts a merged cell's text at its top-left and leaves the rest empty.
QString table_html(const Table &table);
QString table_tsv(const Table &table);

// ---- Edits, each returning the edited table ----
// The cell covering (row, column), or nullptr.
const Cell *cell_at(const Table &table, int row, int column);
// The cell covering (row, column) given text; it no longer points into the image.
Table with_text(Table table, int row, int column, const QString &text);
// Without one row or column: merged cells across it shrink, cells only in it go.
Table without_row(const Table &table, int row);
Table without_column(const Table &table, int column);
// An empty row or column inserted before index row/column (rows/columns appends); merged
// cells it passes through grow over it.
Table with_row_inserted(const Table &table, int row);
Table with_column_inserted(const Table &table, int column);
// Rows row0..row1 and columns column0..column1, merged cells cut to them with their text.
Table part(const Table &table, int row0, int column0, int row1, int column1);
// Whether the rectangle holds two or more cells and cuts no merged cell.
bool can_merge(const Table &table, int row0, int column0, int row1, int column1);
// The rectangle as one cell. Every cell's text is kept, in reading order: merging mostly
// repairs text the recognition split, so keeping only the top-left would lose it.
Table merged(const Table &table, int row0, int column0, int row1, int column1);
// Merged cells meeting the rectangle split into single cells, each text in its top-left.
Table split(const Table &table, int row0, int column0, int row1, int column1);
// Tab-separated rows, quoted as spreadsheets copy them, parsed into a grid.
QVector<QStringList> parse_tsv(const QString &text);
// grid written from (row, column), the table growing to hold it. A position inside a merged
// cell but not at its top-left is skipped, so the merged cell takes one value.
Table pasted(Table table, int row, int column, const QVector<QStringList> &grid);
// Every cell's text passed through convert.
Table map_text(Table table, const std::function<QString(const QString &)> &convert);

// ---- Reading cells as a spreadsheet does ----
// A, B, ..., Z, AA, AB, ...
QString column_name(int column);
struct Number {
    double value = 0;
    // Digits after the point, as written.
    int decimals = 0;
    bool percent = false;
};
// Digits with optional thousands commas and decimals; a sign or accounting parentheses, a
// leading currency sign and a trailing % are allowed, full-width forms included. 12% reads
// as 12, so a column of percentages adds up in percent.
std::optional<Number> parse_number(const QString &text);
struct Summary {
    // Non-empty cells, and how many of them are numbers.
    int count = 0;
    int numbers = 0;
    double sum = 0;
    int decimals = 0;
    // Every number was a percentage.
    bool percent = false;
};
Summary summarize(const QStringList &texts);
// Thousands separated by commas.
QString format_number(double value, int decimals);
}
