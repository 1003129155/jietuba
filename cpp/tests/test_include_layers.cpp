// Which folder of src/ includes which must not grow: the pairs are compared with
// tests/fixtures/include_layers_baseline.txt and must match exactly, so a dependency removed is recorded in the
// baseline and a new one fails the test. Files directly in src/ count as app, the folder that wires the others
// together. Three rules hold whatever the baseline says: core and settings, the bottom layer, include only each
// other; ui, the controls every feature draws with, includes only those two; nothing includes app.
// JIETUBA_LAYERS_BASELINE_WRITE=<path> writes the current pairs there, to regenerate the baseline.
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QtTest>
#include <map>
#include <set>
#include <utility>

namespace {
const QStringList BOTTOM_LAYER = {"core", "settings"};

// The quoted includes of a source as written, without those commented out.
QStringList quoted_includes(const QString &source) {
    static const QRegularExpression pattern("^[ \\t]*#[ \\t]*include[ \\t]*\"([^\"]+)\"", QRegularExpression::MultilineOption);
    QStringList paths;
    auto matches = pattern.globalMatch(source);
    while (matches.hasNext()) paths.append(matches.next().captured(1));
    return paths;
}

// The folder of src/ that a path under it belongs to.
QString folder_of(const QString &relative_path) {
    const auto slash = relative_path.indexOf('/');
    return slash < 0 ? QStringLiteral("app") : relative_path.left(slash);
}

using Pair = std::pair<QString, QString>;

// Each (including folder, included folder) pair with one include that makes it. An include is looked up beside
// the including file, then from src/, as the compiler does; one found in neither is generated or a library's.
std::map<Pair, QString> scan_sources() {
    const QDir root(JIETUBA_LAYERS_SOURCE_DIR);
    std::map<Pair, QString> pairs;
    QDirIterator files(root.absolutePath(), {"*.cpp", "*.h", "*.inc", "*.mm"}, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const auto path = files.next();
        const auto relative = root.relativeFilePath(path);
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) continue;
        for (const auto &include : quoted_includes(QString::fromUtf8(file.readAll()))) {
            const auto beside = QDir::cleanPath(QFileInfo(path).dir().filePath(include));
            QString target;
            if (QFileInfo(beside).isFile()) target = root.relativeFilePath(beside);
            else if (QFileInfo(root.filePath(include)).isFile()) target = QDir::cleanPath(include);
            else continue;
            const Pair pair{folder_of(relative), folder_of(target)};
            if (pair.first != pair.second) pairs.try_emplace(pair, QString("src/%1 includes %2").arg(relative, include));
        }
    }
    return pairs;
}

std::set<Pair> read_baseline(QStringList *problems) {
    std::set<Pair> baseline;
    QFile file(JIETUBA_LAYERS_BASELINE_PATH);
    if (!file.open(QIODevice::ReadOnly)) {
        problems->append(QString("cannot read the baseline %1").arg(JIETUBA_LAYERS_BASELINE_PATH));
        return baseline;
    }
    QString previous;
    for (const auto &raw : QString::fromUtf8(file.readAll()).split('\n')) {
        const auto line = raw.trimmed();
        if (line.isEmpty()) continue;
        const auto parts = line.split(" -> ");
        if (parts.size() != 2) {
            problems->append(QString("baseline line is not '<folder> -> <folder>': %1").arg(line));
            continue;
        }
        if (!previous.isEmpty() && !(previous < line)) problems->append(QString("baseline is not sorted, or repeats a line, at %1").arg(line));
        previous = line;
        baseline.insert({parts[0], parts[1]});
    }
    return baseline;
}
}

class IncludeLayerTests : public QObject {
    Q_OBJECT
private slots:
    void folderDependenciesStayAtTheBaseline() {
        const auto current = scan_sources();
        const auto write_to = qEnvironmentVariable("JIETUBA_LAYERS_BASELINE_WRITE");
        if (!write_to.isEmpty()) {
            QStringList lines;
            for (const auto &entry : current) lines.append(entry.first.first + " -> " + entry.first.second);
            lines.sort();
            QFile out(write_to);
            QVERIFY2(out.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(write_to));
            out.write((lines.join('\n') + '\n').toUtf8());
            qInfo().noquote() << "include layer baseline written to" << write_to;
            return;
        }
        QStringList problems;
        const auto baseline = read_baseline(&problems);
        for (const auto &[pair, example] : current)
            if (!baseline.count(pair))
                problems.append(QString("%1 now depends on %2 (%3): move the code to the folder that may use both, or hand it what it needs")
                                    .arg(pair.first, pair.second, example));
        for (const auto &pair : baseline)
            if (!current.count(pair)) problems.append(QString("%1 no longer depends on %2: remove the line from the baseline").arg(pair.first, pair.second));
        QVERIFY2(problems.isEmpty(), qPrintable("\n" + problems.join('\n')));
    }

    void coreAndSettingsIncludeOnlyEachOther() {
        QStringList problems;
        for (const auto &[pair, example] : scan_sources())
            if (BOTTOM_LAYER.contains(pair.first) && !BOTTOM_LAYER.contains(pair.second)) problems.append(example);
        QVERIFY2(problems.isEmpty(), qPrintable("\n" + problems.join('\n')));
    }

    // A window that needs a feature belongs with that feature, or in app when it needs several.
    void uiIncludesOnlyTheBottomLayer() {
        QStringList problems;
        for (const auto &[pair, example] : scan_sources())
            if (pair.first == "ui" && !BOTTOM_LAYER.contains(pair.second)) problems.append(example);
        QVERIFY2(problems.isEmpty(), qPrintable("\n" + problems.join('\n')));
    }

    void nothingIncludesApp() {
        QStringList problems;
        for (const auto &[pair, example] : scan_sources())
            if (pair.second == "app") problems.append(example);
        QVERIFY2(problems.isEmpty(), qPrintable("\n" + problems.join('\n')));
    }

    void theIncludeRules_data() {
        QTest::addColumn<QString>("source");
        QTest::addColumn<QStringList>("expected");
        QTest::newRow("quoted") << "#include \"core/logger.h\"\n" << QStringList{"core/logger.h"};
        QTest::newRow("angle brackets are libraries") << "#include <QString>\n#include <vector>\n" << QStringList{};
        QTest::newRow("commented out") << "// #include \"ui/toast.h\"\n" << QStringList{};
        QTest::newRow("indented, spaces after the hash") << "  #  include \"pin/pin_window.h\"\n" << QStringList{"pin/pin_window.h"};
        QTest::newRow("several, CRLF") << "#include \"canvas/scene.h\"\r\n#include <QDir>\r\n#include \"main_app.h\"\r\n" << QStringList{"canvas/scene.h", "main_app.h"};
        QTest::newRow("inside a string") << "const char *s = \"#include \\\"ui/toast.h\\\"\";\n" << QStringList{};
    }

    void theIncludeRules() {
        QFETCH(QString, source);
        QFETCH(QStringList, expected);
        QCOMPARE(quoted_includes(source), expected);
    }

    void theFolderRules() {
        QCOMPARE(folder_of("core/logger.h"), QString("core"));
        QCOMPARE(folder_of("clipboard/ui/windows/clipboard_window.h"), QString("clipboard"));
        QCOMPARE(folder_of("app/bootstrap.h"), QString("app"));
        QCOMPARE(folder_of("app/settings_ui/dialog.h"), QString("app"));
        QCOMPARE(folder_of("main_app.h"), QString("app"));
    }
};

QTEST_MAIN(IncludeLayerTests)
#include "test_include_layers.moc"
