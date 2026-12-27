#include "app/bootstrap.h"
#include "core/crash_handler.h"
#include "core/constants.h"
#include "core/platform_utils.h"
#include "ui/fluent_lite/frameless.h"
#include <QApplication>
#include <QScreen>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QWidget>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace jietuba;

namespace {
QString read_all(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

QString pid_file() { return QDir(QDir::tempPath()).filePath(QFileInfo(QCoreApplication::applicationFilePath()).fileName() + ".pid"); }

// A child process of this executable in one of the modes main() handles.
std::unique_ptr<QProcess> start_child(const QString &mode, const QString &app_data) {
    auto process = std::make_unique<QProcess>();
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("LOCALAPPDATA", app_data);
    process->setProcessEnvironment(environment);
    process->start(QCoreApplication::applicationFilePath(), {mode});
    return process;
}
}

// Process, window and registry helpers, crash logging and the single-instance rule, on the
// real system. Crashes and instances run as child processes of this executable.
class PlatformTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
private slots:
    void initTestCase() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        QVERIFY(dir_.isValid());
    }

    void startupApprovedSwitchIsRead() {
        const QString key = QString("Software\\jietuba_tests\\approved_%1").arg(QCoreApplication::applicationPid());
        const auto wkey = key.toStdWString();
        const auto cleanup = qScopeGuard([&wkey] { RegDeleteTreeW(HKEY_CURRENT_USER, wkey.c_str()); });
        // Task Manager writes 02 / 06 for enabled and 03 / 07 for disabled, followed by a timestamp.
        const std::pair<const wchar_t *, BYTE> values[] = {{L"On", 0x02}, {L"Off", 0x03}, {L"OnNew", 0x06}, {L"OffNew", 0x07}};
        for (const auto &[name, first] : values) {
            const BYTE data[12] = {first};
            QCOMPARE(RegSetKeyValueW(HKEY_CURRENT_USER, wkey.c_str(), name, REG_BINARY, data, sizeof(data)), LSTATUS(ERROR_SUCCESS));
        }
        QVERIFY(!startup_approved_disabled(wkey.c_str(), "On"));
        QVERIFY(startup_approved_disabled(wkey.c_str(), "Off"));
        QVERIFY(!startup_approved_disabled(wkey.c_str(), "OnNew"));
        QVERIFY(startup_approved_disabled(wkey.c_str(), "OffNew"));
        QVERIFY(!startup_approved_disabled(wkey.c_str(), "Missing"));
    }

    // Windows' recognized games are full exe paths; the game check answers on any desktop, quickly
    // enough for the UI thread.
    void copyIntoFolderRenamesTakenNamesAndSkipsMissingSources() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        QVERIFY(root.mkpath("source") && root.mkpath("folder"));
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        const QString source = root.filePath("source/a.txt");
        QVERIFY(write(source, "new"));
        QVERIFY(write(root.filePath("folder/a.txt"), "old"));
        QVERIFY(root.mkpath("source/sub"));
        QVERIFY(write(root.filePath("source/sub/inner.txt"), "inner"));
        const QString missing = root.filePath("source/gone.txt");
        bool done = false, ok = false;
        QStringList reported;
        Qt::HANDLE thread = nullptr;
        copy_into_folder({source, root.filePath("source/sub"), missing}, root.filePath("folder"), [&](bool copied, const QStringList &gone) {
            done = true;
            ok = copied;
            reported = gone;
            thread = QThread::currentThreadId();
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 30000);
        QVERIFY(ok);
        QCOMPARE(reported, QStringList{missing});
        QCOMPARE(thread, QThread::currentThreadId());
        // The file already there is kept; the copy takes a new name beside it. Folders are copied whole.
        QFile old(root.filePath("folder/a.txt"));
        QVERIFY(old.open(QIODevice::ReadOnly));
        QCOMPARE(old.readAll(), QByteArray("old"));
        const auto files = QDir(root.filePath("folder")).entryList(QDir::Files);
        QCOMPARE(files.size(), 2);
        QVERIFY(QFile::exists(root.filePath("folder/sub/inner.txt")));
    }

    // The entries come from the key given: those with a path, by key name; a key without one is skipped.
    void recognizedGamesComeFromTheirRegistryKey() {
        const QString root = QString("Software\\JietubaTests\\Games%1").arg(QCoreApplication::applicationPid());
        const QString children = root + "\\Children";
        auto cleanup = qScopeGuard([&] {
            RegDeleteTreeW(HKEY_CURRENT_USER, root.toStdWString().c_str());
            RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\JietubaTests");
        });
        const auto add = [&](const QString &name, const std::wstring &path) {
            HKEY key = nullptr;
            const auto full = (children + "\\" + name).toStdWString();
            QVERIFY(RegCreateKeyExW(HKEY_CURRENT_USER, full.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS);
            if (!path.empty())
                RegSetValueExW(key, L"MatchedExeFullPath", 0, REG_SZ, reinterpret_cast<const BYTE *>(path.c_str()), static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(key);
        };
        QVERIFY(recognized_game_executables(children).isEmpty());
        add("a", L"C:\\Games\\a.exe");
        add("b", L"");
        add("c", L"D:/Games/c.exe");
        QCOMPARE(recognized_game_executables(children), QStringList({"C:\\Games\\a.exe", "D:/Games/c.exe"}));
    }

    // A native fault writes the code and the stack to the fault log.
    void aNativeCrashIsLogged() {
        const QString app_data = dir_.filePath("native");
        auto child = start_child("--crash-native", app_data);
        QVERIFY(child->waitForFinished(30000));
        QVERIFY(child->exitStatus() == QProcess::CrashExit || child->exitCode() != 0);
        const auto log = read_all(QDir(app_data).filePath("Jietuba/Logs/" + FAULT_LOG_NAME));
        QVERIFY2(log.contains("--- session"), qPrintable(log));
        QVERIFY2(log.contains("Windows fatal exception: code 0xc0000005"), qPrintable(log));
        QVERIFY(log.contains("Native stack"));
        QVERIFY(QString::fromLocal8Bit(child->readAllStandardError()).contains("Windows fatal exception"));
    }

    // An uncaught C++ exception goes to the crash log with its type and message.
    void anUncaughtExceptionIsLogged() {
        const QString app_data = dir_.filePath("throw");
        auto child = start_child("--crash-throw", app_data);
        QVERIFY(child->waitForFinished(30000));
        QVERIFY(child->exitStatus() == QProcess::CrashExit || child->exitCode() != 0);
        const auto log = read_all(QDir(app_data).filePath("Jietuba/Logs/" + CRASH_LOG_NAME));
        QVERIFY2(log.contains("boom from the test"), qPrintable(log));
        QVERIFY(log.contains("runtime_error"));
    }

    // A new instance ends a confirmed older one and records itself; anything else is left alone.
    void aSecondInstanceEndsTheFirst() {
        QFile::remove(pid_file());
        const QString app_data = dir_.filePath("instance");
        auto first = start_child("--instance", app_data);
        QVERIFY(first->waitForReadyRead(10000));
        QCOMPARE(read_all(pid_file()).split('\n').first().toLongLong(), first->processId());
        auto second = start_child("--instance", app_data);
        QVERIFY(second->waitForReadyRead(10000));
        QVERIFY(first->waitForFinished(10000));
        QCOMPARE(read_all(pid_file()).split('\n').first().toLongLong(), second->processId());
        // A record of someone else's process (here: this test) is not acted on.
        QFile record(pid_file());
        QVERIFY(record.open(QIODevice::WriteOnly | QIODevice::Truncate));
        record.write(QByteArray::number(QCoreApplication::applicationPid()) + "\n12345\n");
        record.close();
        auto third = start_child("--instance", app_data);
        QVERIFY(third->waitForReadyRead(10000));
        QCOMPARE(second->state(), QProcess::Running);
        // A damaged record is rewritten.
        QVERIFY(record.open(QIODevice::WriteOnly | QIODevice::Truncate));
        record.write("not a pid\n");
        record.close();
        auto fourth = start_child("--instance", app_data);
        QVERIFY(fourth->waitForReadyRead(10000));
        QCOMPARE(read_all(pid_file()).split('\n').first().toLongLong(), fourth->processId());
        for (auto *child : {second.get(), third.get(), fourth.get()}) {
            child->kill();
            child->waitForFinished(5000);
        }
        QFile::remove(pid_file());
    }
};

int main(int argc, char **argv) {
    // Child modes, before Qt exists, as the application's own start-up runs.
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "--crash-native" || mode == "--crash-throw") {
        // No error dialogs from the system or the runtime in a test.
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        install_crash_hooks();
        if (mode == "--crash-throw") throw std::runtime_error("boom from the test");
        volatile int *null_pointer = nullptr;
        *null_pointer = 1;
        return 0;
    }
    if (mode == "--instance") {
        ensure_single_instance();
        std::fputs("ready\n", stdout);
        std::fflush(stdout);
        Sleep(30000);
        return 0;
    }
    QApplication app(argc, argv);
    PlatformTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "test_platform.moc"
