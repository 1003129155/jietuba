#include "text_recognition/result_export.h"
#include <QDir>
#include <QFile>
#include <QMap>
#include <QTemporaryDir>
#include <QTest>
#include <QXmlStreamReader>

using namespace jietuba;
using namespace jietuba::result_export;
using namespace jietuba::text_table;

// Expected files are written out by hand; the readers below are independent of the writers.
namespace {
const QString WORD_NAMESPACE = QStringLiteral("http://schemas.openxmlformats.org/wordprocessingml/2006/main");

quint32 bitwise_crc32(const QByteArray &data) {
    quint32 crc = 0xFFFFFFFFu;
    for (const char byte : data) {
        crc ^= quint8(byte);
        for (int k = 0; k < 8; ++k) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

quint16 u16(const QByteArray &bytes, int at) { return quint16(quint8(bytes[at]) | quint8(bytes[at + 1]) << 8); }
quint32 u32(const QByteArray &bytes, int at) { return u16(bytes, at) | quint32(u16(bytes, at + 2)) << 16; }

struct Archive {
    QStringList names;
    QMap<QString, QByteArray> data;
};

// Reads the archive through its central directory, checking each entry's header, method and checksum.
Archive unzip(const QByteArray &zip) {
    Archive archive;
    const int end = zip.size() - 22;
    if (end < 0 || u32(zip, end) != 0x06054B50u) {
        QTest::qFail("no end of central directory", __FILE__, __LINE__);
        return archive;
    }
    const int count = u16(zip, end + 10);
    if (u16(zip, end + 8) != count || u32(zip, end + 12) + u32(zip, end + 16) != quint32(end)) QTest::qFail("directory does not end where the end record starts", __FILE__, __LINE__);
    int at = int(u32(zip, end + 16));
    for (int i = 0; i < count; ++i) {
        if (u32(zip, at) != 0x02014B50u) {
            QTest::qFail("bad central directory entry", __FILE__, __LINE__);
            break;
        }
        const quint16 flags = u16(zip, at + 8), method = u16(zip, at + 10);
        const quint32 crc = u32(zip, at + 16), compressed = u32(zip, at + 20), size = u32(zip, at + 24);
        const int name_length = u16(zip, at + 28), extra_length = u16(zip, at + 30), comment_length = u16(zip, at + 32);
        const int local = int(u32(zip, at + 42));
        const QString name = QString::fromUtf8(zip.mid(at + 46, name_length));
        if (u32(zip, local) != 0x04034B50u || u32(zip, local + 14) != crc || u32(zip, local + 22) != size) QTest::qFail("local header differs from the directory", __FILE__, __LINE__);
        const QByteArray content = zip.mid(local + 30 + u16(zip, local + 26) + u16(zip, local + 28), int(size));
        if (!(flags & 0x0800) || method != 0 || compressed != size || content.size() != int(size) || bitwise_crc32(content) != crc)
            QTest::qFail(qPrintable("bad entry " + name), __FILE__, __LINE__);
        archive.names << name;
        archive.data.insert(name, content);
        at += 46 + name_length + extra_length + comment_length;
    }
    return archive;
}

bool well_formed(const QByteArray &xml) {
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) reader.readNext();
    return !reader.hasError();
}

// Every part is XML that parses, has a content type, and every relationship points at a part.
void check_package(const QByteArray &zip) {
    const Archive archive = unzip(zip);
    QVERIFY(!archive.names.isEmpty());
    QCOMPARE(archive.names.first(), QString("[Content_Types].xml"));
    QStringList defaults, overrides;
    QXmlStreamReader types(archive.data["[Content_Types].xml"]);
    while (!types.atEnd()) {
        types.readNext();
        if (!types.isStartElement()) continue;
        if (types.name() == u"Default") defaults << types.attributes().value("Extension").toString();
        if (types.name() == u"Override") overrides << types.attributes().value("PartName").toString();
    }
    QVERIFY(!types.hasError());
    for (const QString &override_part : overrides) QVERIFY2(archive.names.contains(override_part.mid(1)), qPrintable(override_part));
    for (const QString &name : archive.names) {
        if (name.endsWith(".xml") || name.endsWith(".rels")) QVERIFY2(well_formed(archive.data[name]), qPrintable(name));
        if (name == "[Content_Types].xml") continue;
        QVERIFY2(overrides.contains("/" + name) || defaults.contains(QFileInfo(name).suffix()), qPrintable(name + " has no content type"));
        if (!name.endsWith(".rels")) continue;
        // x/_rels/y.rels belongs to x/y; the targets are relative to x.
        const QString directory = name.left(name.indexOf("_rels/") > 0 ? name.indexOf("_rels/") : 0);
        QXmlStreamReader rels(archive.data[name]);
        int relationships = 0;
        while (!rels.atEnd()) {
            rels.readNext();
            if (!rels.isStartElement() || rels.name() != u"Relationship") continue;
            ++relationships;
            const QString target = QDir::cleanPath(directory + rels.attributes().value("Target").toString());
            QVERIFY2(archive.names.contains(target), qPrintable(name + " points at " + target));
        }
        QVERIFY(relationships > 0);
    }
}

struct WordCell {
    int span = 1;
    QString merge;
    QString text;
};
struct WordDocument {
    QVector<QVector<WordCell>> rows;
    // Outside tables, in order.
    QStringList paragraphs, headings;
    int page_breaks = 0, tables = 0;
};

WordDocument read_word(const QByteArray &xml) {
    WordDocument document;
    QXmlStreamReader reader(xml);
    bool in_table = false, heading = false;
    QString paragraph;
    QStringList cell_paragraphs;
    while (!reader.atEnd()) {
        reader.readNext();
        const auto name = reader.name();
        if (reader.isStartElement()) {
            const QString value = reader.attributes().value(WORD_NAMESPACE, "val").toString();
            if (name == u"tbl") {
                in_table = true;
                ++document.tables;
            } else if (name == u"tr") {
                document.rows.append(QVector<WordCell>());
            } else if (name == u"tc") {
                document.rows.last().append(WordCell());
                cell_paragraphs.clear();
            } else if (name == u"gridSpan") {
                document.rows.last().last().span = value.toInt();
            } else if (name == u"vMerge") {
                document.rows.last().last().merge = value.isEmpty() ? QString("continue") : value;
            } else if (name == u"p") {
                paragraph.clear();
                heading = false;
            } else if (name == u"pStyle") {
                heading = value == "Heading1";
            } else if (name == u"pageBreakBefore") {
                ++document.page_breaks;
            } else if (name == u"t") {
                paragraph += reader.readElementText();
            } else if (name == u"tab") {
                paragraph += '\t';
            } else if (name == u"br") {
                paragraph += '\n';
            }
        } else if (reader.isEndElement()) {
            if (name == u"p") {
                if (in_table) cell_paragraphs << paragraph;
                else if (heading) document.headings << paragraph;
                else document.paragraphs << paragraph;
            } else if (name == u"tc") {
                document.rows.last().last().text = cell_paragraphs.join('\n');
            } else if (name == u"tbl") {
                in_table = false;
            }
        }
    }
    return document;
}

QString describe(const WordDocument &document) {
    QStringList rows;
    for (const auto &row : document.rows) {
        QStringList cells;
        for (const auto &cell : row)
            cells << cell.text + (cell.merge.isEmpty() ? QString() : "[" + cell.merge + "]") + (cell.span > 1 ? QString("(span %1)").arg(cell.span) : QString());
        rows << cells.join(" | ");
    }
    return rows.join('\n');
}

struct Sheet {
    // By cell reference.
    QMap<QString, QString> text, style, type;
    QStringList refs, merges;
    QVector<int> widths;
    // By row number; empty where the row has no height of its own.
    QMap<int, QString> heights;
};

Sheet read_sheet(const QByteArray &xml) {
    Sheet sheet;
    QXmlStreamReader reader(xml);
    QString reference;
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement()) continue;
        const auto attributes = reader.attributes();
        if (reader.name() == u"c") {
            reference = attributes.value("r").toString();
            sheet.refs << reference;
            sheet.style[reference] = attributes.value("s").toString();
            sheet.type[reference] = attributes.value("t").toString();
            sheet.text[reference] = QString();
        } else if (reader.name() == u"t") {
            sheet.text[reference] = reader.readElementText();
        } else if (reader.name() == u"mergeCell") {
            sheet.merges << attributes.value("ref").toString();
        } else if (reader.name() == u"col") {
            sheet.widths << attributes.value("width").toInt();
        } else if (reader.name() == u"row") {
            sheet.heights[attributes.value("r").toInt()] = attributes.value("ht").toString();
        }
    }
    return sheet;
}

Table table_of(int rows, int columns, std::initializer_list<Cell> cells) {
    Table table{rows, columns, {}};
    for (const Cell &cell : cells) table.cells.append(cell);
    return table;
}

Section text_section(const QString &name, const QString &text) {
    Section section;
    section.name = name;
    section.text = text;
    return section;
}

Section table_section(const QString &name, const Table &table) {
    Section section;
    section.name = name;
    section.table = table;
    return section;
}

// The cells of the merged-cell table the Word and Excel tests share.
Table merged_table() {
    return table_of(3, 3, {{0, 0, 1, 3, "Title"}, {1, 0, 2, 1, "a"}, {1, 1, 1, 1, "b\nc"}, {1, 2, 1, 1, "<&>"}, {2, 1, 1, 2, "007"}});
}
}

class ResultExportTests : public QObject {
    Q_OBJECT
private slots:
    void theChecksumIsTheStandardOne() {
        QCOMPARE(crc32(QByteArray("123456789")), 0xCBF43926u);
        QCOMPARE(crc32(QByteArray()), 0u);
        QByteArray pattern;
        for (int i = 0; i < 1000; ++i) pattern.append(char(i * 7 + i / 13));
        QCOMPARE(crc32(pattern), bitwise_crc32(pattern));
    }

    void anArchiveHoldsItsEntriesInOrderWithUtf8Names() {
        const QVector<std::pair<QString, QByteArray>> entries = {{"[Content_Types].xml", "<a/>"}, {QString::fromUtf8("文档/说明.txt"), "hello"}, {"empty", QByteArray()}};
        const QByteArray bytes = zip(entries);
        QVERIFY(bytes.startsWith(QByteArray("PK\x03\x04", 4)));
        const Archive archive = unzip(bytes);
        QCOMPARE(archive.names, QStringList({"[Content_Types].xml", QString::fromUtf8("文档/说明.txt"), "empty"}));
        QCOMPARE(archive.data[QString::fromUtf8("文档/说明.txt")], QByteArray("hello"));
        QCOMPARE(archive.data["empty"], QByteArray());
        // The same input gives the same bytes.
        QCOMPARE(zip(entries), bytes);
    }

    void csvQuotesWhatNeedsIt() {
        const Table table = table_of(2, 3, {{0, 0, 1, 1, "a,b"}, {0, 1, 1, 1, "say \"hi\""}, {0, 2, 1, 1, "x\ny"}, {1, 0, 1, 2, "wide"}, {1, 2, 1, 1, "=1+1"}});
        QCOMPARE(csv(table_section({}, table)), QByteArray("\xEF\xBB\xBF" "\"a,b\",\"say \"\"hi\"\"\",\"x\ny\"\r\nwide,,'=1+1\r\n"));
    }

    void csvKeepsSpreadsheetsFromRunningACellAsAFormula() {
        const QStringList cells = {"-5", "+86 138", "-", "@x", "--", "+", "=", "", "  ok", QString::fromUtf8("中文")};
        Table table{1, int(cells.size()), {}};
        for (int c = 0; c < cells.size(); ++c) table.cells.append(Cell{0, c, 1, 1, cells[c], {}});
        QCOMPARE(csv(table_section({}, table)), QByteArray("\xEF\xBB\xBF" "-5,'+86 138,-,'@x,'--,+,'=,,  ok,\xE4\xB8\xAD\xE6\x96\x87\r\n"));
    }

    void aTextIsOneCsvColumn() {
        QCOMPARE(csv(text_section({}, "one\r\ntwo, three\n")), QByteArray("\xEF\xBB\xBF" "one\r\n\"two, three\"\r\n"));
        QCOMPARE(csv(text_section({}, QString())), QByteArray("\xEF\xBB\xBF"));
    }

    void aWorkbookHasASheetPerSectionAndKeepsMergedCells() {
        const QByteArray bytes = xlsx({table_section("Original", merged_table()), text_section("Translation", "x\n\nz")});
        check_package(bytes);
        const Archive archive = unzip(bytes);
        QVERIFY(archive.data["xl/workbook.xml"].contains("<sheet name=\"Original\" sheetId=\"1\" r:id=\"rId1\"/><sheet name=\"Translation\" sheetId=\"2\" r:id=\"rId2\"/>"));

        const Sheet table = read_sheet(archive.data["xl/worksheets/sheet1.xml"]);
        QCOMPARE(table.refs, QStringList({"A1", "B1", "C1", "A2", "B2", "C2", "A3", "B3", "C3"}));
        QCOMPARE(table.text["A1"], QString("Title"));
        QCOMPARE(table.text["A2"], QString("a"));
        QCOMPARE(table.text["B2"], QString("b\nc"));
        QCOMPARE(table.text["C2"], QString("<&>"));
        // Text stays text: a leading zero is not lost.
        QCOMPARE(table.text["B3"], QString("007"));
        QCOMPARE(table.type["B3"], QString("inlineStr"));
        for (const QString &covered : {"B1", "C1", "A3", "C3"}) {
            QCOMPARE(table.text[covered], QString());
            QCOMPARE(table.type[covered], QString());
        }
        for (const QString &reference : table.refs) QCOMPARE(table.style[reference], QString("1"));
        QCOMPARE(table.merges, QStringList({"A1:C1", "A2:A3", "B3:C3"}));

        // Blank lines of a text have no cells, and it carries no border.
        const Sheet text = read_sheet(archive.data["xl/worksheets/sheet2.xml"]);
        QCOMPARE(text.refs, QStringList({"A1", "A3"}));
        QCOMPARE(text.text["A3"], QString("z"));
        QCOMPARE(text.style["A1"], QString());
        QVERIFY(text.merges.isEmpty());
    }

    void sheetNamesAreOnesExcelAccepts() {
        const QString long_name(40, 'n');
        const QByteArray bytes = xlsx({text_section("a/b:c", "1"), text_section("A_B_C", "2"), text_section(QString(), "3"), text_section("'quoted'", "4"), text_section(long_name, "5")});
        check_package(bytes);
        QString workbook = QString::fromUtf8(unzip(bytes).data["xl/workbook.xml"]);
        QStringList names;
        QXmlStreamReader reader(workbook);
        while (!reader.atEnd()) {
            reader.readNext();
            if (reader.isStartElement() && reader.name() == u"sheet") names << reader.attributes().value("name").toString();
        }
        QCOMPARE(names, QStringList({"a_b_c", "A_B_C2", "Sheet3", "quoted", long_name.left(31)}));
    }

    void columnsFitTheirTextWithEastAsianCharactersDouble() {
        const Table table = table_of(2, 3, {{0, 0, 1, 1, QString::fromUtf8("识别结果ABC")}, {0, 1, 1, 1, QString(100, 'x')}, {0, 2, 1, 1, "a"}, {1, 0, 1, 2, "a much wider cell across two columns"}});
        const Sheet sheet = read_sheet(unzip(xlsx({table_section({}, table)})).data["xl/worksheets/sheet1.xml"]);
        // 4 wide characters and 3 narrow ones, and two spare; the long one is capped; a short one has a minimum; the merged cell counts for none.
        QCOMPARE(sheet.widths, QVector<int>({13, 60, 8}));
    }

    void aMergedCellGetsTheRowHeightItsTextNeeds() {
        // Each column is 8 wide, 16 across both with 15 of it usable: 100 characters take 7 lines of 16.5 points.
        const Table table = table_of(4, 2, {{0, 0, 1, 2, QString(100, 'x')}, {1, 0, 1, 1, "a"}, {1, 1, 1, 1, "b"}, {2, 0, 1, 2, "short"}, {3, 0, 1, 2, "a\nb\nc"}});
        const Sheet sheet = read_sheet(unzip(xlsx({table_section({}, table)})).data["xl/worksheets/sheet1.xml"]);
        QCOMPARE(sheet.heights[1], QString("115.5"));
        // Rows Excel can fit itself are left to it.
        QCOMPARE(sheet.heights[2], QString());
        QCOMPARE(sheet.heights[3], QString());
        QCOMPARE(sheet.heights[4], QString("49.5"));
    }

    void aDocumentKeepsParagraphsTabsAndLineBreaks() {
        const QByteArray bytes = docx({text_section({}, QString("first\n\nsecond\twith tab & <b>\x01 end"))});
        check_package(bytes);
        // Word opens it as a current document, not as one from an old version.
        QVERIFY(unzip(bytes).data["word/settings.xml"].contains("compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" w:val=\"15\""));
        const WordDocument document = read_word(unzip(bytes).data["word/document.xml"]);
        QCOMPARE(document.paragraphs, QStringList({"first", "", "second\twith tab & <b> end"}));
        QVERIFY(document.headings.isEmpty());
        QCOMPARE(document.tables, 0);
    }

    void aWordTableKeepsMergedCells() {
        const Table table = table_of(2, 3, {{0, 0, 2, 1, "A"}, {0, 1, 1, 2, "B"}, {1, 1, 1, 1, "C"}, {1, 2, 1, 1, "D"}});
        const QByteArray bytes = docx({table_section({}, table)});
        check_package(bytes);
        const WordDocument document = read_word(unzip(bytes).data["word/document.xml"]);
        QCOMPARE(describe(document), QString("A[restart] | B(span 2)\n[continue] | C | D"));
        // A table is followed by a paragraph.
        QCOMPARE(document.tables, 1);
        QCOMPARE(document.paragraphs, QStringList({""}));
    }

    void aCellKeepsItsLines() {
        const WordDocument document = read_word(unzip(docx({table_section({}, merged_table())})).data["word/document.xml"]);
        QCOMPARE(describe(document), QString("Title(span 3)\na[restart] | b\nc | <&>\n[continue] | 007(span 2)"));
    }

    void severalSectionsGetHeadingsAndTheLaterOnesStartAPage() {
        const QByteArray bytes = docx({text_section("Original", "one"), table_section("Translation", table_of(1, 1, {{0, 0, 1, 1, "x"}}))});
        check_package(bytes);
        const WordDocument document = read_word(unzip(bytes).data["word/document.xml"]);
        QCOMPARE(document.headings, QStringList({"Original", "Translation"}));
        QCOMPARE(document.page_breaks, 1);
        QCOMPARE(document.paragraphs, QStringList({"one", ""}));
        // A lone section has none.
        QVERIFY(read_word(unzip(docx({text_section("Original", "one")})).data["word/document.xml"]).headings.isEmpty());
    }

    void aPdfStartsEachSectionOnANewPage() {
        const auto pages = [](const QByteArray &pdf_bytes) { return pdf_bytes.count("/Type /Page") - pdf_bytes.count("/Type /Pages"); };
        const QByteArray one = pdf({text_section("Original", "one line")});
        QVERIFY(one.startsWith("%PDF-"));
        QVERIFY(one.trimmed().endsWith("%%EOF"));
        QCOMPARE(pages(one), 1);
        const QByteArray two = pdf({text_section("Original", "one line"), table_section("Translation", merged_table())});
        QVERIFY(two.trimmed().endsWith("%%EOF"));
        QCOMPARE(pages(two), 2);
    }

    void savingWritesTheFileOrLeavesNothing() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QVector<Section> sections = {table_section("Original", merged_table())};
        const std::pair<Format, QByteArray> formats[] = {{Format::Pdf, "%PDF-"}, {Format::Docx, QByteArray("PK\x03\x04", 4)}, {Format::Xlsx, QByteArray("PK\x03\x04", 4)}, {Format::Csv, "\xEF\xBB\xBF"}};
        for (const auto &[format, magic] : formats) {
            const QString path = directory.filePath("result" + extension(format));
            QString error = "stale";
            QVERIFY2(save(path, format, sections, &error), qPrintable(error));
            QVERIFY(error.isEmpty());
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(file.readAll().startsWith(magic));
        }
        QCOMPARE(QDir(directory.path()).entryList(QDir::Files).size(), 4);
        // An existing file is replaced whole.
        QFile existing(directory.filePath("result.csv"));
        QVERIFY(existing.open(QIODevice::WriteOnly | QIODevice::Truncate));
        existing.write(QByteArray(100000, 'x'));
        existing.close();
        QVERIFY(save(existing.fileName(), Format::Csv, {text_section({}, "a")}));
        QCOMPARE(QFileInfo(existing.fileName()).size(), qint64(3 + 3));

        QString error;
        QVERIFY(!save(directory.filePath("missing/result.pdf"), Format::Pdf, sections, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QDir(directory.filePath("missing")).exists());
        QVERIFY(!save(directory.filePath("empty.csv"), Format::Csv, {}, &error));
        QVERIFY(!QFileInfo::exists(directory.filePath("empty.csv")));
        QCOMPARE(QDir(directory.path()).entryList(QDir::Files).size(), 4);
    }

    void formatsHaveTheirExtensions() {
        QCOMPARE(extension(Format::Pdf), QString(".pdf"));
        QCOMPARE(extension(Format::Docx), QString(".docx"));
        QCOMPARE(extension(Format::Xlsx), QString(".xlsx"));
        QCOMPARE(extension(Format::Csv), QString(".csv"));
    }
};

QTEST_MAIN(ResultExportTests)
#include "test_result_export.moc"
