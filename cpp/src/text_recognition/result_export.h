#pragma once
#include "text_recognition/table.h"
#include <QByteArray>
#include <QString>
#include <QVector>
#include <utility>

// The recognition result as a file other programs open: a PDF or Word document, an Excel workbook
// or a CSV. A file holds sections, the result as it shows and its translation when there is one.
// Every format builds its bytes in memory; save() puts them on disk.
namespace jietuba::result_export {
enum class Format { Pdf, Docx, Xlsx, Csv };

// A table when it has cells, else the text, one paragraph or row per line.
struct Section {
    // The sheet's name in a workbook, the heading in a document; a lone section gets no heading.
    QString name;
    QString text;
    text_table::Table table;
    bool is_table() const { return !table.cells.isEmpty(); }
};

// With the dot.
QString extension(Format format);

QByteArray pdf(const QVector<Section> &sections);
QByteArray docx(const QVector<Section> &sections);
// One sheet per section; merged cells stay merged. Cells are text as recognized, never numbers.
QByteArray xlsx(const QVector<Section> &sections);
// One section as UTF-8 with a byte order mark, which spreadsheets read as such. A merged cell's text
// is at its top-left and the rest are empty; a text is one column.
QByteArray csv(const Section &section);

// Writes through a temporary file, so a failure leaves no half-written file. CSV takes the first section.
bool save(const QString &path, Format format, const QVector<Section> &sections, QString *error = nullptr);

// ZIP with entries stored uncompressed, the container of docx and xlsx.
QByteArray zip(const QVector<std::pair<QString, QByteArray>> &entries);
quint32 crc32(const QByteArray &data);
}
