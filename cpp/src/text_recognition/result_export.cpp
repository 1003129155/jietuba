#include "text_recognition/result_export.h"
#include <QBuffer>
#include <QFont>
#include <QGuiApplication>
#include <QMarginsF>
#include <QPageSize>
#include <QPdfWriter>
#include <QSaveFile>
#include <QStringList>
#include <QTextDocument>
#include <algorithm>
#include <array>

namespace jietuba::result_export {
namespace {
using text_table::Cell;
using text_table::Table;

const QString XML_HEADER = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
const QString RELATIONSHIPS = QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships");
const QString WORD_NAMESPACE = QStringLiteral("http://schemas.openxmlformats.org/wordprocessingml/2006/main");
const QString SHEET_NAMESPACE = QStringLiteral("http://schemas.openxmlformats.org/spreadsheetml/2006/main");

// Written without a clock, so the same result gives the same bytes: 1980-01-01 00:00.
constexpr quint16 DOS_TIME = 0;
constexpr quint16 DOS_DATE = (1 << 5) | 1;

// A4 with 2 cm margins, in twentieths of a point.
constexpr int PAGE_WIDTH = 11906;
constexpr int PAGE_HEIGHT = 16838;
constexpr int PAGE_MARGIN = 1134;

// The cell covering each grid position, as an index into the table's cells; -1 where none does.
struct Grid {
    int rows = 0, columns = 0;
    QVector<int> owner;
    int at(int row, int column) const { return owner[row * columns + column]; }
};

Grid grid_of(const Table &table) {
    Grid grid;
    grid.rows = std::max(0, table.rows);
    grid.columns = std::max(0, table.columns);
    grid.owner.fill(-1, grid.rows * grid.columns);
    for (int i = 0; i < table.cells.size(); ++i) {
        const Cell &cell = table.cells[i];
        const int row_end = std::min(cell.row + std::max(1, cell.row_span), grid.rows);
        const int column_end = std::min(cell.column + std::max(1, cell.column_span), grid.columns);
        for (int r = std::max(0, cell.row); r < row_end; ++r)
            for (int c = std::max(0, cell.column); c < column_end; ++c) grid.owner[r * grid.columns + c] = i;
    }
    return grid;
}

QStringList lines_of(QString text) {
    text.replace("\r\n", "\n").replace('\r', '\n');
    if (text.endsWith('\n')) text.chop(1);
    return text.isEmpty() ? QStringList() : text.split('\n');
}

Table table_of_text(const QString &text) {
    const QStringList lines = lines_of(text);
    Table table{int(lines.size()), 1, {}};
    for (int r = 0; r < lines.size(); ++r) table.cells.append(Cell{r, 0, 1, 1, lines[r], {}});
    return table;
}

bool xml_character(char32_t c) {
    return c == 0x9 || c == 0xA || c == 0xD || (c >= 0x20 && c <= 0xD7FF) || (c >= 0xE000 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0x10FFFF);
}

// Characters XML cannot hold are dropped.
QString xml_escape(const QString &text) {
    QString out;
    out.reserve(text.size());
    for (const char32_t c : text.toUcs4()) {
        if (!xml_character(c)) continue;
        switch (c) {
        case '&': out += QStringLiteral("&amp;"); break;
        case '<': out += QStringLiteral("&lt;"); break;
        case '>': out += QStringLiteral("&gt;"); break;
        case '"': out += QStringLiteral("&quot;"); break;
        default: out += QString::fromUcs4(&c, 1);
        }
    }
    return out;
}

// Columns a text takes: East Asian characters count double.
int display_width(const QString &text) {
    int widest = 0, line = 0;
    for (const QChar c : text) {
        if (c == '\n') {
            widest = std::max(widest, line);
            line = 0;
            continue;
        }
        const char16_t u = c.unicode();
        const bool wide = (u >= 0x1100 && u <= 0x115F) || (u >= 0x2E80 && u <= 0xA4CF) || (u >= 0xAC00 && u <= 0xD7A3) || (u >= 0xF900 && u <= 0xFAFF) ||
                          (u >= 0xFE30 && u <= 0xFE6F) || (u >= 0xFF00 && u <= 0xFF60) || (u >= 0xFFE0 && u <= 0xFFE6);
        line += wide ? 2 : 1;
    }
    return std::max(widest, line);
}

QByteArray utf8(const QString &text) { return text.toUtf8(); }

// ---- CSV ----

// A spreadsheet runs a cell starting so as a formula; an apostrophe in front keeps it text.
QString neutralized(const QString &text) {
    if (text.isEmpty()) return text;
    const QChar first = text[0];
    // A sign alone is a dash, and a signed number is a number.
    const bool sign = (first == '+' || first == '-') && text.size() > 1 && !text_table::parse_number(text);
    const bool formula = first == '=' || first == '@' || first == '\t' || first == '\r' || sign;
    return formula ? "'" + text : text;
}

QString csv_field(const QString &text) {
    const QString safe = neutralized(text);
    if (!safe.contains(',') && !safe.contains('"') && !safe.contains('\n') && !safe.contains('\r')) return safe;
    QString quoted = safe;
    quoted.replace('"', QStringLiteral("\"\""));
    return '"' + quoted + '"';
}

// ---- Word ----

// A tab and a line break are elements of their own.
QString word_runs(const QString &text) {
    QString out, segment;
    const auto flush = [&] {
        if (segment.isEmpty()) return;
        out += "<w:r><w:t xml:space=\"preserve\">" + xml_escape(segment) + "</w:t></w:r>";
        segment.clear();
    };
    for (const QChar c : text) {
        if (c == '\t') {
            flush();
            out += QStringLiteral("<w:r><w:tab/></w:r>");
        } else if (c == '\n') {
            flush();
            out += QStringLiteral("<w:r><w:br/></w:r>");
        } else if (c != '\r') {
            segment += c;
        }
    }
    flush();
    return out;
}

QString word_paragraphs(const QString &text) {
    QString out;
    for (const QString &line : lines_of(text)) out += line.isEmpty() ? QStringLiteral("<w:p/>") : "<w:p>" + word_runs(line) + "</w:p>";
    return out;
}

QString word_table(const Table &table) {
    const Grid grid = grid_of(table);
    if (grid.rows == 0) return QStringLiteral("<w:p/>");
    const int columns = std::max(1, grid.columns);
    const int column_width = (PAGE_WIDTH - 2 * PAGE_MARGIN) / columns;
    QString xml = "<w:tbl><w:tblPr><w:tblStyle w:val=\"TableGrid\"/><w:tblW w:w=\"5000\" w:type=\"pct\"/><w:tblLayout w:type=\"fixed\"/></w:tblPr><w:tblGrid>";
    for (int c = 0; c < columns; ++c) xml += QString("<w:gridCol w:w=\"%1\"/>").arg(column_width);
    xml += "</w:tblGrid>";
    for (int r = 0; r < grid.rows; ++r) {
        xml += "<w:tr>";
        for (int c = 0; c < grid.columns;) {
            const int index = grid.at(r, c);
            if (index < 0) {
                xml += QString("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/></w:tcPr><w:p/></w:tc>").arg(column_width);
                ++c;
                continue;
            }
            const Cell &cell = table.cells[index];
            const int span = std::max(1, std::min(cell.column + std::max(1, cell.column_span), grid.columns) - c);
            xml += QString("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/>").arg(column_width * span);
            if (span > 1) xml += QString("<w:gridSpan w:val=\"%1\"/>").arg(span);
            if (cell.row_span > 1) xml += r == cell.row ? "<w:vMerge w:val=\"restart\"/>" : "<w:vMerge/>";
            xml += "</w:tcPr>";
            const QString paragraphs = r == cell.row ? word_paragraphs(cell.text) : QString();
            xml += paragraphs.isEmpty() ? QStringLiteral("<w:p/>") : paragraphs;
            xml += "</w:tc>";
            c += span;
        }
        xml += "</w:tr>";
    }
    // A table needs a paragraph after it.
    return xml + "</w:tbl><w:p/>";
}

QByteArray word_document(const QVector<Section> &sections) {
    QString body;
    for (int i = 0; i < sections.size(); ++i) {
        const Section &section = sections[i];
        if (sections.size() > 1)
            body += QString("<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/>%1</w:pPr>%2</w:p>").arg(i ? "<w:pageBreakBefore/>" : "", word_runs(section.name));
        body += section.is_table() ? word_table(section.table) : word_paragraphs(section.text);
    }
    return utf8(XML_HEADER + "<w:document xmlns:w=\"" + WORD_NAMESPACE + "\"><w:body>" + body +
                QString("<w:sectPr><w:pgSz w:w=\"%1\" w:h=\"%2\"/><w:pgMar w:top=\"%3\" w:right=\"%3\" w:bottom=\"%3\" w:left=\"%3\" w:header=\"567\" w:footer=\"567\" w:gutter=\"0\"/></w:sectPr>")
                    .arg(PAGE_WIDTH).arg(PAGE_HEIGHT).arg(PAGE_MARGIN) +
                "</w:body></w:document>");
}

QByteArray word_styles() {
    const QString border = QStringLiteral("w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"auto\"");
    QString borders;
    for (const char *side : {"top", "left", "bottom", "right", "insideH", "insideV"}) borders += QString("<w:%1 %2/>").arg(side, border);
    return utf8(XML_HEADER + "<w:styles xmlns:w=\"" + WORD_NAMESPACE + "\">"
                "<w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"Calibri\" w:hAnsi=\"Calibri\" w:eastAsia=\"Microsoft YaHei\" w:cs=\"Calibri\"/>"
                "<w:sz w:val=\"21\"/><w:szCs w:val=\"21\"/><w:lang w:val=\"en-US\" w:eastAsia=\"zh-CN\"/></w:rPr></w:rPrDefault>"
                "<w:pPrDefault><w:pPr><w:spacing w:after=\"120\" w:line=\"276\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>"
                "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/><w:qFormat/></w:style>"
                "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/><w:qFormat/>"
                "<w:pPr><w:keepNext/><w:spacing w:before=\"240\" w:after=\"120\"/><w:outlineLvl w:val=\"0\"/></w:pPr>"
                "<w:rPr><w:b/><w:sz w:val=\"32\"/><w:szCs w:val=\"32\"/></w:rPr></w:style>"
                "<w:style w:type=\"table\" w:default=\"1\" w:styleId=\"TableNormal\"><w:name w:val=\"Normal Table\"/><w:uiPriority w:val=\"99\"/><w:semiHidden/><w:unhideWhenUsed/>"
                "<w:tblPr><w:tblInd w:w=\"0\" w:type=\"dxa\"/><w:tblCellMar><w:top w:w=\"0\" w:type=\"dxa\"/><w:left w:w=\"108\" w:type=\"dxa\"/>"
                "<w:bottom w:w=\"0\" w:type=\"dxa\"/><w:right w:w=\"108\" w:type=\"dxa\"/></w:tblCellMar></w:tblPr></w:style>"
                "<w:style w:type=\"table\" w:styleId=\"TableGrid\"><w:name w:val=\"Table Grid\"/><w:basedOn w:val=\"TableNormal\"/><w:uiPriority w:val=\"39\"/>"
                "<w:pPr><w:spacing w:after=\"0\" w:line=\"240\" w:lineRule=\"auto\"/></w:pPr><w:tblPr><w:tblBorders>" + borders + "</w:tblBorders></w:tblPr></w:style>"
                "</w:styles>");
}

// ---- Excel ----

// A name Excel accepts: 31 characters at most, none of []:*?/\, not empty, and different from the others in any case.
QStringList sheet_names(const QVector<Section> &sections) {
    QStringList names;
    const auto taken = [&names](const QString &name) {
        return std::any_of(names.begin(), names.end(), [&name](const QString &other) { return other.compare(name, Qt::CaseInsensitive) == 0; });
    };
    for (int i = 0; i < sections.size(); ++i) {
        QString name = sections[i].name;
        for (QChar &c : name)
            if (QStringLiteral("[]:*?/\\").contains(c)) c = '_';
        name = name.trimmed();
        while (name.startsWith('\'')) name.remove(0, 1);
        while (name.endsWith('\'')) name.chop(1);
        if (name.isEmpty()) name = QString("Sheet%1").arg(i + 1);
        name = name.left(31);
        const QString base = name;
        for (int n = 1; taken(name);) {
            const QString suffix = QString::number(++n);
            name = base.left(31 - suffix.size()) + suffix;
        }
        names << name;
    }
    return names;
}

// Points a line of text takes in a row, and the most lines one row is given (Excel's tallest row is 409.5).
constexpr double ROW_LINE_POINTS = 16.5;
constexpr int MAX_ROW_LINES = 24;

// Lines text takes wrapped in a cell width characters wide.
int wrapped_lines(const QString &text, int width) {
    const int room = std::max(1, width - 1);
    int lines = 0;
    for (const QString &line : text.split('\n')) lines += std::max(1, (display_width(line) + room - 1) / room);
    return lines;
}

QByteArray worksheet(const Section &section) {
    const bool bordered = section.is_table();
    const Table table = bordered ? section.table : table_of_text(section.text);
    const Grid grid = grid_of(table);
    QVector<int> widths(grid.columns, 8);
    for (const Cell &cell : table.cells)
        if (cell.column_span <= 1 && cell.column >= 0 && cell.column < grid.columns)
            widths[cell.column] = std::max(widths[cell.column], std::min(display_width(cell.text) + 2, bordered ? 60 : 100));
    QString xml = XML_HEADER + "<worksheet xmlns=\"" + SHEET_NAMESPACE + "\"><sheetFormatPr defaultRowHeight=\"15\"/>";
    if (grid.columns > 0) {
        xml += "<cols>";
        for (int c = 0; c < grid.columns; ++c) xml += QString("<col min=\"%1\" max=\"%1\" width=\"%2\" customWidth=\"1\"/>").arg(c + 1).arg(widths[c]);
        xml += "</cols>";
    }
    xml += "<sheetData>";
    QStringList merges;
    const QString style = bordered ? QStringLiteral(" s=\"1\"") : QString();
    for (int r = 0; r < grid.rows; ++r) {
        // Excel fits a row to its wrapped text except where a cell is merged across columns, so such a row gets its height here.
        int lines = 1;
        bool merged_across = false;
        for (int c = 0; c < grid.columns; ++c) {
            const int index = grid.at(r, c);
            if (index < 0 || table.cells[index].row != r || table.cells[index].column != c) continue;
            const Cell &cell = table.cells[index];
            const int last = std::min(cell.column + std::max(1, cell.column_span), grid.columns);
            int width = 0;
            for (int i = c; i < last; ++i) width += widths[i];
            lines = std::max(lines, wrapped_lines(cell.text, width));
            merged_across = merged_across || last - c > 1;
        }
        const QString height = merged_across && lines > 1 ? QString(" ht=\"%1\" customHeight=\"1\"").arg(std::min(lines, MAX_ROW_LINES) * ROW_LINE_POINTS) : QString();
        xml += QString("<row r=\"%1\"%2>").arg(QString::number(r + 1), height);
        for (int c = 0; c < grid.columns; ++c) {
            const int index = grid.at(r, c);
            const QString reference = text_table::column_name(c) + QString::number(r + 1);
            const Cell *cell = index >= 0 ? &table.cells[index] : nullptr;
            const bool origin = cell && cell->row == r && cell->column == c;
            if (origin && !cell->text.isEmpty()) {
                QString text = cell->text;
                text.replace("\r\n", "\n").replace('\r', '\n');
                xml += QString("<c r=\"%1\"%2 t=\"inlineStr\"><is><t xml:space=\"preserve\">%3</t></is></c>").arg(reference, style, xml_escape(text));
            } else if (bordered) {
                // Every position of a merged cell carries the border.
                xml += QString("<c r=\"%1\"%2/>").arg(reference, style);
            }
            if (origin && (cell->row_span > 1 || cell->column_span > 1)) {
                const int row_end = std::min(cell->row + std::max(1, cell->row_span), grid.rows);
                const int column_end = std::min(cell->column + std::max(1, cell->column_span), grid.columns);
                merges << reference + ":" + text_table::column_name(column_end - 1) + QString::number(row_end);
            }
        }
        xml += "</row>";
    }
    xml += "</sheetData>";
    if (!merges.isEmpty()) {
        xml += QString("<mergeCells count=\"%1\">").arg(merges.size());
        for (const QString &merge : merges) xml += "<mergeCell ref=\"" + merge + "\"/>";
        xml += "</mergeCells>";
    }
    return utf8(xml + "</worksheet>");
}

QByteArray sheet_styles() {
    return utf8(XML_HEADER + "<styleSheet xmlns=\"" + SHEET_NAMESPACE + "\">"
                "<fonts count=\"1\"><font><sz val=\"11\"/><name val=\"Calibri\"/><family val=\"2\"/></font></fonts>"
                "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
                "<borders count=\"2\"><border><left/><right/><top/><bottom/><diagonal/></border>"
                "<border><left style=\"thin\"><color auto=\"1\"/></left><right style=\"thin\"><color auto=\"1\"/></right>"
                "<top style=\"thin\"><color auto=\"1\"/></top><bottom style=\"thin\"><color auto=\"1\"/></bottom><diagonal/></border></borders>"
                "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
                "<cellXfs count=\"2\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
                "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyBorder=\"1\" applyAlignment=\"1\"><alignment vertical=\"top\" wrapText=\"1\"/></xf></cellXfs>"
                "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles>"
                "</styleSheet>");
}

// ---- PDF ----

QString html_text(const QString &text) {
    QString html;
    for (const QString &line : lines_of(text))
        html += "<p style=\"margin:0 0 4px 0; white-space:pre-wrap\">" + (line.isEmpty() ? QStringLiteral("&nbsp;") : line.toHtmlEscaped()) + "</p>";
    return html;
}

QString html_table(const Table &table) {
    const Grid grid = grid_of(table);
    QString html = "<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" width=\"100%\" style=\"border-collapse:collapse\">";
    for (int r = 0; r < grid.rows; ++r) {
        html += "<tr>";
        for (int c = 0; c < grid.columns; ++c) {
            const int index = grid.at(r, c);
            if (index >= 0 && (table.cells[index].row != r || table.cells[index].column != c)) continue;
            html += "<td valign=\"top\"";
            if (index >= 0) {
                const Cell &cell = table.cells[index];
                if (cell.row_span > 1) html += QString(" rowspan=\"%1\"").arg(cell.row_span);
                if (cell.column_span > 1) html += QString(" colspan=\"%1\"").arg(cell.column_span);
                html += ">" + cell.text.toHtmlEscaped().replace('\n', "<br>");
            } else {
                html += ">";
            }
            html += "</td>";
        }
        html += "</tr>";
    }
    return html + "</table>";
}
}

QString extension(Format format) {
    switch (format) {
    case Format::Pdf: return QStringLiteral(".pdf");
    case Format::Docx: return QStringLiteral(".docx");
    case Format::Xlsx: return QStringLiteral(".xlsx");
    case Format::Csv: return QStringLiteral(".csv");
    }
    return {};
}

quint32 crc32(const QByteArray &data) {
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 n = 0; n < 256; ++n) {
            quint32 c = n;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    quint32 crc = 0xFFFFFFFFu;
    for (const char byte : data) crc = table[(crc ^ quint8(byte)) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

QByteArray zip(const QVector<std::pair<QString, QByteArray>> &entries) {
    const auto put16 = [](QByteArray &to, quint16 value) {
        to.append(char(value & 0xFF));
        to.append(char(value >> 8));
    };
    const auto put32 = [&put16](QByteArray &to, quint32 value) {
        put16(to, quint16(value & 0xFFFF));
        put16(to, quint16(value >> 16));
    };
    // Bit 11: the names are UTF-8.
    constexpr quint16 FLAGS = 0x0800;
    QByteArray out, directory;
    for (const auto &[name, data] : entries) {
        const QByteArray name_bytes = name.toUtf8();
        const quint32 crc = crc32(data), size = quint32(data.size()), offset = quint32(out.size());
        put32(out, 0x04034B50);
        put16(out, 20);
        put16(out, FLAGS);
        put16(out, 0);
        put16(out, DOS_TIME);
        put16(out, DOS_DATE);
        put32(out, crc);
        put32(out, size);
        put32(out, size);
        put16(out, quint16(name_bytes.size()));
        put16(out, 0);
        out += name_bytes;
        out += data;
        put32(directory, 0x02014B50);
        put16(directory, 20);
        put16(directory, 20);
        put16(directory, FLAGS);
        put16(directory, 0);
        put16(directory, DOS_TIME);
        put16(directory, DOS_DATE);
        put32(directory, crc);
        put32(directory, size);
        put32(directory, size);
        put16(directory, quint16(name_bytes.size()));
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, offset);
        directory += name_bytes;
    }
    const quint32 directory_offset = quint32(out.size());
    out += directory;
    put32(out, 0x06054B50);
    put16(out, 0);
    put16(out, 0);
    put16(out, quint16(entries.size()));
    put16(out, quint16(entries.size()));
    put32(out, quint32(directory.size()));
    put32(out, directory_offset);
    put16(out, 0);
    return out;
}

QByteArray csv(const Section &section) {
    const Table table = section.is_table() ? section.table : table_of_text(section.text);
    const Grid grid = grid_of(table);
    QString text;
    for (int r = 0; r < grid.rows; ++r) {
        QStringList fields;
        for (int c = 0; c < grid.columns; ++c) {
            const int index = grid.at(r, c);
            const bool origin = index >= 0 && table.cells[index].row == r && table.cells[index].column == c;
            fields << (origin ? csv_field(table.cells[index].text) : QString());
        }
        text += fields.join(',') + "\r\n";
    }
    return QByteArray("\xEF\xBB\xBF") + text.toUtf8();
}

QByteArray docx(const QVector<Section> &sections) {
    const QString types = XML_HEADER +
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "<Override PartName=\"/word/settings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml\"/>"
        "</Types>";
    const QString package_rels = XML_HEADER +
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"" + RELATIONSHIPS + "/officeDocument\" Target=\"word/document.xml\"/></Relationships>";
    const QString document_rels = XML_HEADER +
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"" + RELATIONSHIPS + "/styles\" Target=\"styles.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"" + RELATIONSHIPS + "/settings\" Target=\"settings.xml\"/></Relationships>";
    // Without a compatibility mode Word opens the file as a document from an old version.
    const QString settings = XML_HEADER + "<w:settings xmlns:w=\"" + WORD_NAMESPACE + "\"><w:compat>"
        "<w:compatSetting w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" w:val=\"15\"/></w:compat></w:settings>";
    return zip({{"[Content_Types].xml", utf8(types)},
                {"_rels/.rels", utf8(package_rels)},
                {"word/document.xml", word_document(sections)},
                {"word/_rels/document.xml.rels", utf8(document_rels)},
                {"word/styles.xml", word_styles()},
                {"word/settings.xml", utf8(settings)}});
}

QByteArray xlsx(const QVector<Section> &sections) {
    const QStringList names = sheet_names(sections);
    QString types = XML_HEADER +
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>";
    QString workbook = XML_HEADER + "<workbook xmlns=\"" + SHEET_NAMESPACE + "\" xmlns:r=\"" + RELATIONSHIPS + "\"><sheets>";
    QString workbook_rels = XML_HEADER + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    for (int i = 0; i < sections.size(); ++i) {
        types += QString("<Override PartName=\"/xl/worksheets/sheet%1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>").arg(i + 1);
        workbook += QString("<sheet name=\"%1\" sheetId=\"%2\" r:id=\"rId%2\"/>").arg(xml_escape(names[i]), QString::number(i + 1));
        workbook_rels += QString("<Relationship Id=\"rId%1\" Type=\"%2/worksheet\" Target=\"worksheets/sheet%1.xml\"/>").arg(i + 1).arg(RELATIONSHIPS);
    }
    types += "</Types>";
    workbook += "</sheets></workbook>";
    workbook_rels += QString("<Relationship Id=\"rId%1\" Type=\"%2/styles\" Target=\"styles.xml\"/></Relationships>").arg(sections.size() + 1).arg(RELATIONSHIPS);
    const QString package_rels = XML_HEADER +
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"" + RELATIONSHIPS + "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>";
    QVector<std::pair<QString, QByteArray>> entries{{"[Content_Types].xml", utf8(types)},
                                                    {"_rels/.rels", utf8(package_rels)},
                                                    {"xl/workbook.xml", utf8(workbook)},
                                                    {"xl/_rels/workbook.xml.rels", utf8(workbook_rels)},
                                                    {"xl/styles.xml", sheet_styles()}};
    for (int i = 0; i < sections.size(); ++i) entries.append({QString("xl/worksheets/sheet%1.xml").arg(i + 1), worksheet(sections[i])});
    return zip(entries);
}

QByteArray pdf(const QVector<Section> &sections) {
    QString html = "<html><body>";
    for (int i = 0; i < sections.size(); ++i) {
        const Section &section = sections[i];
        if (sections.size() > 1)
            html += QString("<h2%1>%2</h2>").arg(i ? " style=\"page-break-before:always\"" : "", section.name.toHtmlEscaped());
        html += section.is_table() ? html_table(section.table) : html_text(section.text);
    }
    html += "</body></html>";
    QTextDocument document;
    QFont font = QGuiApplication::font();
    font.setPointSizeF(10.5);
    document.setDefaultFont(font);
    document.setHtml(html);
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    {
        // The file is complete once the writer is gone.
        QPdfWriter writer(&buffer);
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setPageMargins(QMarginsF(20, 20, 20, 20), QPageLayout::Millimeter);
        document.print(&writer);
    }
    return buffer.data();
}

bool save(const QString &path, Format format, const QVector<Section> &sections, QString *error) {
    if (error) error->clear();
    if (sections.isEmpty()) {
        if (error) *error = QStringLiteral("nothing to export");
        return false;
    }
    QByteArray bytes;
    switch (format) {
    case Format::Pdf: bytes = pdf(sections); break;
    case Format::Docx: bytes = docx(sections); break;
    case Format::Xlsx: bytes = xlsx(sections); break;
    case Format::Csv: bytes = csv(sections.first()); break;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (error) *error = file.errorString();
        file.cancelWriting();
        return false;
    }
    return true;
}
}
