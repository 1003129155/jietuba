#include "logic_tests.h"
#include <QApplication>
#include <QFile>
#include <algorithm>
#include <vector>

// The suites that share nothing with each other and need no windows of the program, in one program: under coverage a
// program takes far longer to start than all of these take to run. Names of suites or test functions on the command
// line run only those.
namespace {
struct Suite {
    QString name;
    const QMetaObject *type;
    int (*run)(const QStringList &);

    bool has(const QString &function) const { return type->indexOfMethod(QByteArray(function.toLatin1() + "()").constData()) >= type->methodOffset(); }
};

std::vector<Suite> &suites() {
    static std::vector<Suite> all;
    return all;
}

void move_into(const QString &part, const QString &whole) {
    QFile from(part), to(whole);
    if (from.open(QIODevice::ReadOnly) && to.open(QIODevice::Append)) to.write(from.readAll());
    from.close();
    from.remove();
}
}

bool add_logic_suite(const QMetaObject &suite, int (*run)(const QStringList &)) {
    suites().push_back({suite.className(), &suite, run});
    return true;
}

int main(int argc, char **argv) {
    const QApplication app(argc, argv);
    // Each suite writes a report of its own, or it would replace the one before.
    QStringList options, names;
    QString report, format;
    const auto arguments = QCoreApplication::arguments();
    for (qsizetype i = 1; i < arguments.size(); ++i) {
        const auto known = [&](const Suite &suite) { return suite.name == arguments[i] || suite.has(arguments[i]); };
        if (arguments[i] == "-o" && i + 1 < arguments.size()) {
            const auto target = arguments[++i];
            report = target.section(',', 0, -2);
            format = target.section(',', -1);
            QFile::remove(report);
        } else if (std::any_of(suites().begin(), suites().end(), known)) {
            names << arguments[i];
        } else {
            options << arguments[i];
        }
    }
    int failed = 0;
    for (const auto &suite : suites()) {
        QStringList functions;
        for (const auto &name : names)
            if (suite.has(name)) functions << name;
        if (!names.isEmpty() && functions.isEmpty() && !names.contains(suite.name)) continue;
        const auto part = report + '.' + suite.name;
        const QStringList output = report.isEmpty() ? QStringList() : QStringList{"-o", part + ',' + format};
        if (suite.run(QStringList(arguments.first()) + options + output + functions)) ++failed;
        if (!report.isEmpty()) move_into(part, report);
    }
    return failed;
}
