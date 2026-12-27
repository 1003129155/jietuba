#include "clipboard/controllers/clipboard_controller.h"
#include "clipboard/core/kind_catalog.h"
#include "clipboard/core/line_icons.h"
#include "clipboard/core/manager.h"
#include "clipboard/core/text_transform.h"
#include "clipboard/services/file_payload_service.h"
#include "clipboard/services/group_service.h"
#include "clipboard/services/import_export_service.h"
#include "clipboard/services/manage_dialog_service.h"
#include "clipboard/ui/group_kind_style.h"
#include "clipboard/ui/image_item_actions.h"
#include "clipboard/ui/layout_scale.h"
#include "core/text_utils.h"
#include "core/ui_scale.h"
#include "settings/special_paste.h"
#include "settings/tool_settings.h"
#include "app/settings_ui/pages.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

using namespace jietuba;
using namespace jietuba::clipboard;

namespace {
QJsonObject load_fixture() {
    QFile file(JIETUBA_CLIPBOARD_FIXTURE_PATH);
    if (!file.open(QIODevice::ReadOnly)) qFatal("missing clipboard fixture");
    return QJsonDocument::fromJson(file.readAll()).object();
}

QJsonArray entries_json(const QList<special_paste::Entry> &entries) {
    QJsonArray result;
    for (const auto &[key, enabled] : entries) result.append(QJsonArray{key, enabled});
    return result;
}

QList<special_paste::Entry> entries_from(const QJsonArray &array) {
    QList<special_paste::Entry> result;
    for (const auto &value : array) result.append({value[0].toString(), value[1].toBool()});
    return result;
}

std::optional<QString> optional_string(const QJsonValue &value) { return value.isNull() ? std::nullopt : std::optional<QString>(value.toString()); }

// The fixtures name filter groups by their former types 3, 4 and 5 (text, image, file); now one type with a rule.
std::pair<int, std::optional<FilterRule>> group_args(const QJsonValue &fixture_type) {
    static const QHash<int, QString> kinds = {{3, "text"}, {4, "image"}, {5, "file"}};
    const int type = fixture_type.toInt();
    if (kinds.contains(type)) return {static_cast<int>(GroupType::FILTER), FilterRule::of_kind(kinds.value(type))};
    return {type, std::nullopt};
}

QString describe(const QJsonValue &value) {
    if (value.isArray()) return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    if (value.isObject()) return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    return QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
}
}

// Pure clipboard logic and the context menus against the Python version (generate_clipboard_fixtures.py).
class ClipboardParityTests : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QJsonObject fixture_;
    ToolSettingsManager *config_ = nullptr;

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        // Settings and the clipboard database live in the throwaway folder.
        config_ = get_tool_settings_manager(new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this));
        config_->set_clipboard_db_path(QDir::toNativeSeparators(dir_.filePath("clipboard/clipboard.db")));
        fixture_ = load_fixture();
    }

    void textTransformsMatchTheReference() {
        for (const auto &value : fixture_["transforms"].toArray()) {
            const auto c = value.toObject();
            const QString actual = TRANSFORM_REGISTRY().at(c["key"].toString())(c["input"].toString());
            QVERIFY2(actual == c["expected"].toString(), qPrintable(c["key"].toString() + ": " + describe(c["input"]) + " -> " + describe(actual) + " != " + describe(c["expected"])));
        }
        for (const auto &value : fixture_["sql_in"].toArray()) {
            const auto c = value.toObject();
            QCOMPARE(to_sql_in_clause(c["input"].toString(), c["max"].toInt()), c["expected"].toString());
        }
        const auto append = fixture_["append_time"].toObject();
        const QDateTime now = QDateTime::fromString(append["now"].toString(), Qt::ISODate);
        for (const auto &value : append["cases"].toArray()) {
            const auto c = value.toObject();
            QCOMPARE(append_current_time(c["input"].toString(), now), c["expected"].toString());
        }
    }

    // Expected values are hand-written: the reference's str.title() started a new word after
    // every apostrophe and digit.
    void capitalizeWordsKeepsApostrophesInsideWords() {
        QCOMPARE(capitalize_words("they're bill's friends from the UK"), QString("They're Bill's Friends From The Uk"));
        QCOMPARE(capitalize_words(QString::fromUtf8("it\u2019s o'neil's 1st café")), QString::fromUtf8("It\u2019s O'neil's 1st Café"));
        QCOMPARE(capitalize_words("'quoted' x'y rock'n'roll"), QString("'Quoted' X'y Rock'n'roll"));
        QCOMPARE(capitalize_words("123abc456DEF a-b c_d e.f"), QString("123abc456def A-B C_D E.F"));
        QCOMPARE(capitalize_words(QString::fromUtf8("中文abc 第2版 ÉCOLE élève")), QString::fromUtf8("中文Abc 第2版 École Élève"));
        // A combining accent stays part of its word.
        QCOMPARE(capitalize_words(QString::fromUtf8("cafe\u0301s ok")), QString::fromUtf8("Cafe\u0301s Ok"));
        QCOMPARE(capitalize_words(QString::fromUtf8("\U0001F642 emoji  \tline1\nline2")), QString::fromUtf8("\U0001F642 Emoji  \tLine1\nLine2"));
        QCOMPARE(capitalize_words(""), QString());
    }

    void leftCharsNeverSplitsASurrogatePair() {
        const QString text = QString::fromUtf8("a\U0001F642b\U0001F600");
        QCOMPARE(left_chars(text, 0), QString());
        QCOMPARE(left_chars(text, 1), QString("a"));
        QCOMPARE(left_chars(text, 2), QString::fromUtf8("a\U0001F642"));
        QCOMPARE(left_chars(text, 3), QString::fromUtf8("a\U0001F642b"));
        QCOMPARE(left_chars(text, 4), text);
        QCOMPARE(left_chars(text, 100), text);
        // A lone surrogate counts as one character.
        const QString lone = QString(QChar(0xD83D)) + "x";
        QCOMPARE(left_chars(lone, 1), QString(QChar(0xD83D)));
    }

    void filePayloadsMatchTheReference() {
#ifdef Q_OS_WIN
        const auto f = fixture_["file_payload"].toObject();
        for (const auto &value : f["normalize"].toArray()) QCOMPARE(normalize_file_path(value.toObject()["input"].toString()), value.toObject()["expected"].toString());
        for (const auto &value : f["build"].toArray()) QCOMPARE(build_file_payload(value.toObject()["input"].toString()), value.toObject()["expected"].toString());
        for (const auto &value : f["extract"].toArray())
            QVERIFY2(extract_first_file_path_from_content(optional_string(value.toObject()["input"])) == value.toObject()["expected"].toString(), qPrintable(describe(value.toObject()["input"])));
#else
        // The reference's paths are Windows ones; these are the same rules on this system's.
        QCOMPARE(normalize_file_path("  /Users/me/../me/b.txt  "), QString("/Users/me/b.txt"));
        QCOMPARE(normalize_file_path("relative/./dir/"), QString("relative/dir"));
        QCOMPARE(normalize_file_path("a/b/../../.."), QString(".."));
        QCOMPARE(build_file_payload("/Users/me/a.txt"), QString("{\"files\": [\"/Users/me/a.txt\"]}"));
        QCOMPARE(extract_first_file_path_from_content(QString("{\"files\": [\"/x/y.txt\", \"/z\"]}")), QString("/x/y.txt"));
        QCOMPARE(extract_first_file_path_from_content(QString("/raw/path.txt")), QString("/raw/path.txt"));
        for (const char *nothing : {"", "   ", "[1, 2]", "{\"other\": 1}", "\"just a string\"", "{\"files\": []}"})
            QCOMPARE(extract_first_file_path_from_content(QString(nothing)), QString());
#endif
    }

    void groupHelpersMatchTheReference() {
        const auto g = fixture_["groups"].toObject();
        for (const auto &value : g["kinds"].toArray()) QCOMPARE(group_kind(group_args(value.toObject()["type"]).first), value.toObject()["expected"].toString());
        for (const auto &value : g["accepts"].toArray())
            QCOMPARE(group_accepts(group_args(value.toObject()["type"]).first, value.toObject()["content_type"].toString()), value.toObject()["expected"].toBool());
        QList<Group> existing;
        for (const auto &value : g["existing"].toArray()) {
            Group group;
            group.id = value[0].toInteger();
            group.name = value[1].toString();
            existing.append(group);
        }
        for (const auto &value : g["name_exists"].toArray()) {
            const auto exclude = value.toObject()["exclude"].isNull() ? std::nullopt : std::optional<qint64>(value.toObject()["exclude"].toInteger());
            QCOMPARE(group_name_exists(existing, value.toObject()["name"].toString(), exclude), value.toObject()["expected"].toBool());
        }
        for (const auto &value : g["unique"].toArray()) {
            QSet<QString> used;
            for (const auto &name : value.toObject()["used"].toArray()) used.insert(name.toString());
            QCOMPARE(make_unique_group_name(value.toObject()["base"].toString(), used), value.toObject()["expected"].toString());
        }
    }

    void theKindCatalogNamesWhatTheCoreLists() {
        // Kinds are decided in the Rust core and presented from the catalog; a kind added on one side only fails here.
        QStringList catalog;
        for (const auto &kind : kind_catalog()) {
            catalog.append(kind.key);
            QVERIFY2(!kind.filter_icon.isEmpty(), qPrintable(kind.key));
        }
        QStringList native = native_filter_kinds();
        QVERIFY(native.contains("file:spreadsheet"));
        catalog.sort();
        native.sort();
        QCOMPARE(catalog, native);
    }

    void specialPasteEntriesMatchTheReference() {
        const auto s = fixture_["special_paste"].toObject();
        const auto options = s["options"].toArray();
        QCOMPARE(special_paste::BUILTIN_OPTIONS().size(), options.size());
        for (int i = 0; i < options.size(); ++i) {
            const auto &option = special_paste::BUILTIN_OPTIONS()[i];
            const auto expected = options[i].toObject();
            QCOMPARE(option.key, expected["key"].toString());
            QCOMPARE(QString::fromUtf8(option.label), expected["label"].toString());
            QCOMPARE(QString::fromUtf8(option.description), expected["description"].toString());
            QCOMPARE(option.content_type, expected["content_type"].toString());
            QCOMPARE(option.group, expected["group"].toString());
            QCOMPARE(option.enabled, expected["enabled"].toBool());
        }
        QCOMPARE(entries_json(special_paste::default_entries()), s["defaults"].toArray());
        for (const auto &value : s["normalize"].toArray())
            QVERIFY2(entries_json(special_paste::normalize(value.toObject()["input"])) == value.toObject()["expected"].toArray(), qPrintable(describe(value.toObject()["input"])));
        for (const auto &value : s["load"].toArray()) {
            config_->set_clipboard_special_paste(value.toObject()["raw"].toString());
            QVERIFY2(entries_json(special_paste::load(config_)) == value.toObject()["expected"].toArray(), qPrintable(value.toObject()["raw"].toString()));
        }
        // What save() stores is the reference's json.dumps text.
        special_paste::save(config_, entries_from(QJsonDocument::fromJson(s["saved"].toString().toUtf8()).array()));
        QCOMPARE(config_->get_clipboard_special_paste(), s["saved"].toString());
        config_->set_clipboard_special_paste("");
    }

    void separatorsTimeRangesAndFiltersMatchTheReference() {
        for (const auto &value : fixture_["separators"].toArray()) {
            QCOMPARE(escape_separator(value.toObject()["text"].toString()), value.toObject()["escaped"].toString());
            QCOMPARE(unescape_separator(value.toObject()["text"].toString()), value.toObject()["unescaped"].toString());
        }
        for (const auto &value : fixture_["time_ranges"].toArray()) {
            const auto parsed = ClipboardController::parse_time_range_text(value.toObject()["text"].toString());
            const QJsonValue actual = parsed ? QJsonValue(QJsonArray{parsed->first.toString(Qt::ISODate), parsed->second.toString(Qt::ISODate)}) : QJsonValue();
            QVERIFY2(actual == value.toObject()["expected"], qPrintable(value.toObject()["text"].toString() + " -> " + describe(actual)));
        }
        for (const auto &value : fixture_["save_filters"].toArray())
            QCOMPARE(format_from_save_filter(value.toObject()["path"].toString(), value.toObject()["filter"].toString()), value.toObject()["expected"].toString());
    }

    void csvMatchesTheReference() {
        const auto c = fixture_["csv"].toObject();
        for (const auto &value : c["format"].toArray()) {
            QStringList row;
            for (const auto &cell : value.toObject()["row"].toArray()) row << cell.toString();
            QCOMPARE(format_csv_row(row), value.toObject()["expected"].toString());
        }
        auto rows_json = [](const QList<QStringList> &rows) {
            QJsonArray result;
            for (const auto &row : rows) result.append(QJsonArray::fromStringList(row));
            return result;
        };
        for (const auto &value : c["parse"].toArray())
            QVERIFY2(rows_json(parse_csv(value.toObject()["content"].toString())) == value.toObject()["expected"].toArray(), qPrintable(describe(value.toObject()["content"])));
        int index = 0;
        for (const auto &value : c["import"].toArray()) {
            const QString path = dir_.filePath(QString("import_%1.csv").arg(index++));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(value.toObject()["content"].toString().toUtf8());
            file.close();
            QJsonArray actual;
            for (const auto &[group, content, title] : read_import_rows(path)) actual.append(QJsonArray{group, content, title});
            QVERIFY2(actual == value.toObject()["expected"].toArray(), qPrintable(describe(value.toObject()["content"])));
        }
    }

    // Exports in each offered encoding and imports of files saved in other encodings.
    void csvEncodingsMatchTheReference() {
        const auto c = fixture_["csv"].toObject();
        QStringList header;
        for (const auto &cell : c["header"].toArray()) header << cell.toString();
        QList<QStringList> rows;
        for (const auto &row : c["rows"].toArray()) {
            QStringList cells;
            for (const auto &cell : row.toArray()) cells << cell.toString();
            rows << cells;
        }
        int index = 0;
        QStringList differing;
        for (const auto &value : c["export_encoded"].toArray()) {
            const auto object = value.toObject();
            const QString encoding = object["encoding"].toString();
            const QString path = dir_.filePath(QString("export_%1.csv").arg(index++));
            write_csv_rows(path, header, rows, encoding);
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QByteArray actual = file.readAll();
            const QByteArray expected = QByteArray::fromBase64(object["bytes"].toString().toLatin1());
#ifndef Q_OS_WIN
            // The system's table also holds the wave dash, the double bar and the dash, and has the other code of a doubled character.
            if (encoding == "gbk") actual.replace("\xa1\xab\x20", "?\x20");
            if (encoding == "shift_jis") actual.replace("\x81\x60\x20", "?\x20").replace("\x81\x61", "?").replace("\x81\x5c", "?").replace("\xee\xe0", "\xfb\xfc");
#endif
            if (actual != expected) differing << encoding + "\n" + QString::fromLatin1(actual.toHex(' ')) + "\n" + QString::fromLatin1(expected.toHex(' '));
        }
        QVERIFY2(differing.isEmpty(), qPrintable(differing.join('\n')));
        for (const auto &value : c["import_encoded"].toArray()) {
            const auto object = value.toObject();
            const QByteArray data = QByteArray::fromBase64(object["bytes"].toString().toLatin1());
            const QString path = dir_.filePath(QString("import_encoded_%1.csv").arg(index++));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(data);
            file.close();
            QJsonArray actual;
            for (const auto &[group, content, title] : read_import_rows(path)) actual.append(QJsonArray{group, content, title});
            QVERIFY2(actual == object["expected"].toArray(),
                     qPrintable(QString::fromUtf8(data.toHex(' ') + "\n" + QJsonDocument(actual).toJson(QJsonDocument::Compact) + "\n" +
                                                  QJsonDocument(object["expected"].toArray()).toJson(QJsonDocument::Compact))));
        }
    }

    // Hand-written: the byte Windows reads as the euro sign, and back again.
    void aGbkFileKeepsTheEuroSign() {
        const QString path = dir_.filePath("euro.csv");
        write_csv_rows(path, {"group", "content", "title"}, {{QStringLiteral("中文"), QStringLiteral("测试 €100"), QStringLiteral("标题")}}, "gbk");
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains("\x20\x80" "100"));
        const auto rows = read_import_rows(path);
        QCOMPARE(rows.size(), 1);
        QCOMPARE(std::get<1>(rows[0]), QStringLiteral("测试 €100"));
    }

    // Hand-written: the system's reason and the path as Windows writes it.
    void csvErrorsNameTheReason() {
        const QString missing = dir_.filePath("no such folder/missing.csv");
        try {
            read_import_rows(missing);
            QFAIL("reading a missing file did not throw");
        } catch (const CsvError &e) {
            QCOMPARE(QString::fromUtf8(e.what()), "No such file or directory: " + QDir::toNativeSeparators(missing));
        }
        const QString broken = dir_.filePath("bare_carriage_return.csv");
        QFile file(broken);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("h1,h2\na\rb,c\n");
        file.close();
        try {
            read_import_rows(broken);
            QFAIL("a bare carriage return inside a field did not throw");
        } catch (const CsvError &e) {
            QCOMPARE(QString::fromUtf8(e.what()), QString("new-line character seen in unquoted field"));
        }
    }

    void damagedFileItemsShowAsAFile() {
        const QString file_text = QCoreApplication::translate("ClipboardWindow", "File");
        ClipboardItem item;
        item.content_type = "file";
        for (const char *content : {"not json", "[1]", "{\"files\": [1]}", "{\"files\": []}"}) {
            item.content = content;
            QCOMPARE(item.display_text(), file_text);
        }
#ifdef Q_OS_WIN
        item.content = "{\"files\": [\"C:\\\\a\\\\one.txt\", \"D:/b/two.png\"]}";
#else
        item.content = "{\"files\": [\"/a/one.txt\", \"/b/two.png\"]}";
#endif
        QCOMPARE(item.display_text(), QString("one.txt, two.png"));
    }
};

QTEST_MAIN(ClipboardParityTests)
#include "test_clipboard.moc"
