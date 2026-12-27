// Linked into every test executable. Settings, data and logs are shared with the Python
// version, so a test that forgets its own throwaway settings must still not reach the
// user's: before main() this points the defaults (settings store, %LOCALAPPDATA%,
// %APPDATA%, desktop, autostart) at a temporary folder.
#include "ui/motion.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtCore/qtestsupport_core.h>
#include <QtGlobal>
#include <memory>
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
const QString SANDBOX_PREFIX = "jietuba-test-";

// Files still open at exit (a database, a process that crashed on purpose) keep a sandbox
// from being removed then; a later run removes it once it is a day old.
void remove_stale_sandboxes() {
    const auto cutoff = QDateTime::currentDateTime().addDays(-1);
    for (const auto &info : QDir(QDir::tempPath()).entryInfoList({SANDBOX_PREFIX + "*"}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (info.isSymLink() || info.isJunction() || info.lastModified() >= cutoff) continue;
        QDir(info.absoluteFilePath()).removeRecursively();
    }
}

struct TestSandbox {
    std::unique_ptr<QTemporaryDir> dir;
    TestSandbox() {
#ifdef Q_OS_WIN
        // Also when a test runs without ctest's launcher: a process it starts that misses a DLL
        // fails instead of opening a system dialog that outlives the test. Children inherit this.
        SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#endif
        // A wait ends as soon as what it waits for is there, so a generous limit costs nothing. On a busy machine
        // what the program leaves to threads of low priority can take long. A failed wait goes on for twice as long
        // to tell what would have been enough, all within the five minutes a test function has.
        QTest::defaultTryTimeout = std::chrono::minutes(1);
        // Transitions run in tests whatever this machine's animation setting is.
        jietuba::motion::set_enabled_override(true);
        // A child process started by a test keeps its parent's sandbox and environment.
        if (!qEnvironmentVariableIsEmpty("JIETUBA_TEST_SANDBOX")) return;
        remove_stale_sandboxes();
        dir = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/" + SANDBOX_PREFIX + "XXXXXX");
        if (!dir->isValid()) qFatal("test sandbox: no temporary folder");
        const QDir root(dir->path());
        root.mkpath("LocalAppData");
        root.mkpath("AppData");
        qputenv("JIETUBA_TEST_SANDBOX", QDir::toNativeSeparators(dir->path()).toLocal8Bit());
        qputenv("LOCALAPPDATA", QDir::toNativeSeparators(root.filePath("LocalAppData")).toLocal8Bit());
        qputenv("APPDATA", QDir::toNativeSeparators(root.filePath("AppData")).toLocal8Bit());
#ifdef Q_OS_MACOS
        // Foundation and QDir take the home folder from these, so settings, the desktop and the other
        // user folders are the sandbox's.
        root.mkpath("Home/Library/Preferences");
        const QByteArray home = QFile::encodeName(root.filePath("Home"));
        qputenv("HOME", home);
        qputenv("CFFIXED_USER_HOME", home);
#endif
    }
};

const TestSandbox sandbox;
}
