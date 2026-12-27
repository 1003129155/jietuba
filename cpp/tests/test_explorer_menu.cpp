// Explorer's "pin to screen" entry: the command line, the hand-over between processes, the registry
// verbs of the portable build and the preference file of the packaged one.
#include "core/explorer_menu.h"
#include "core/i18n.h"
#include "core/instance_inbox.h"
#include "core/instance_request.h"
#include "core/package_identity.h"
#include "core/pin_request_queue.h"
#include "core/text_file.h"
#include "settings/tool_settings.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUuid>
#include <atomic>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#else
#include <CoreFoundation/CoreFoundation.h>
#endif

using namespace jietuba;
using explorer_menu::Menu;
using explorer_menu::Mode;

namespace {
// The arguments after the program name, split as the program splits its own command line.
#ifdef Q_OS_WIN
QStringList split_command_line(const QString &command_line) {
    QStringList args;
    int count = 0;
    LPWSTR *wide = CommandLineToArgvW(reinterpret_cast<LPCWSTR>(command_line.utf16()), &count);
    for (int i = 1; i < count; ++i) args.append(QString::fromWCharArray(wide[i]));
    LocalFree(wide);
    return args;
}
#endif

CaptureRequest capture_of(const QString &action, CaptureRequest::Area area = CaptureRequest::Area::Select, const QRect &region = {}, int delay = 0) {
    CaptureRequest request;
    request.action = action;
    request.area = area;
    request.region = region;
    request.delay = delay;
    return request;
}

// ---- Registry helpers ----

QString key_path(const QString &root, const QString &relative) { return root + "\\" + relative; }

#ifdef Q_OS_WIN
bool key_exists(const QString &path) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.toStdWString().c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

// The value of a key; name empty for its default value. Null when the key or value is missing.
QString key_value(const QString &path, const QString &name = {}) {
    wchar_t buffer[2048] = {};
    DWORD size = sizeof(buffer);
    const std::wstring wide_name = name.toStdWString();
    if (RegGetValueW(HKEY_CURRENT_USER, path.toStdWString().c_str(), name.isEmpty() ? nullptr : wide_name.c_str(), RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
        return {};
    return QString::fromWCharArray(buffer);
}

#else
// No registry: the menu entry is never written.
bool key_exists(const QString &) { return false; }
#endif

using Batches = QList<QStringList>;
Batches batches_of(std::initializer_list<QStringList> lists) { return Batches(lists); }
using Actions = QList<InstanceAction>;
Actions actions_of(const QList<InstanceRequest> &requests) {
    Actions actions;
    for (const auto &request : requests) actions << request.action;
    return actions;
}
InstanceRequest pin_request(const QStringList &files) { return {new_request_id(), PinFiles{files}}; }
// A handler adding the files of each request to got.
std::function<void(const InstanceRequest &)> collect_files(Batches &got) {
    return [&got](const InstanceRequest &request) { got << std::get<PinFiles>(request.action).files; };
}

QString random_name() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

const QStringList IMAGE_EXTENSIONS = {"png", "jpg", "jpeg", "jpe", "jfif", "bmp", "dib", "gif", "webp", "tif", "tiff", "ico", "svg"};
const QStringList TEXT_EXTENSIONS = {"txt", "md", "markdown", "log", "csv", "json", "xml", "html", "htm"};

// Paths this system accepts, as C++ literals to join with a name; the JSON ones are escaped once more.
#ifdef Q_OS_WIN
#define C_DRIVE "C:\\"
#define D_DRIVE "D:\\"
#define C_JSON "C:\\\\"
#define NET_PATH "\\\\s\\h\\c.txt"
#define UNC_PATH "\\\\server\\share\\c.txt"
#define SLASH_PATH "D:/b.jpg"
#define RESPELLED_2 "c:/2.png"
#define APPS_DIR "C:\\Apps\\"
#else
#define C_DRIVE "/"
#define D_DRIVE "/d/"
#define C_JSON "/"
#define NET_PATH "/s/h/c.txt"
#define UNC_PATH "/Volumes/share/c.txt"
#define SLASH_PATH "/d/b.jpg"
#define RESPELLED_2 "/2.PNG"
#define APPS_DIR "/Apps/"
#endif

const QString LITE_EXE = APPS_DIR "jietuba_lite.exe";
const QString FULL_EXE = APPS_DIR "jietuba_pp.exe";

// Holds a mutex on a thread of its own until told to let go; threads, not objects, own mutexes.
class RemoteHolder {
public:
    explicit RemoteHolder(const QString &instance_name) {
        thread_ = std::thread([this, instance_name] {
            PrimaryInstance primary(instance_name);
            held_ = primary.try_claim(0);
            ready_ = true;
            while (!stop_) QThread::msleep(5);
            primary.release();
        });
        while (!ready_) QThread::msleep(1);
    }
    bool held() const { return held_; }
    void stop() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }
    ~RemoteHolder() { stop(); }
private:
    std::thread thread_;
    std::atomic_bool ready_{false}, stop_{false}, held_{false};
};
}

namespace {
struct TestRoot {
    QString root = "Software\\jietuba_tests\\" + random_name();
    int notified = 0;
    explorer_menu::Environment environment;
    TestRoot() {
        environment.classes_root = root + "\\Classes";
        environment.notify = [this] { ++notified; };
    }
    ~TestRoot() {
#ifdef Q_OS_WIN
        RegDeleteTreeW(HKEY_CURRENT_USER, root.toStdWString().c_str());
        // The shared parent goes too once nothing else is under it.
        RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\jietuba_tests");
#endif
    }
    QString verb(const QString &ext, const QString &exe = LITE_EXE) const { return key_path(environment.classes_root, explorer_menu::verb_key(ext, exe)); }
};
}

class ExplorerMenuTests : public QObject {
    Q_OBJECT
private:
    QString language_;
    bool had_packaged_override_ = false;
private slots:
    void initTestCase() { language_ = I18nManager::get_current_language(); }
    void cleanupTestCase() { I18nManager::load_language(language_); }
    void cleanup() { set_packaged_for_test(std::nullopt); }

    // ---- The command line ----

    void pinOptionsRepeatAndKeepTheirOrderAndDuplicates() {
        const auto args = parse_pin_arguments({"--pin", C_DRIVE "a.png", "--other", "--pin", SLASH_PATH, "--pin", UNC_PATH, "--pin", C_DRIVE "a.png"});
        QVERIFY(args.requested);
        QCOMPARE(args.files, QStringList({C_DRIVE "a.png", SLASH_PATH, UNC_PATH, C_DRIVE "a.png"}));
    }

    void oneInvalidPathDiscardsTheWholeBatch() {
        const QStringList bad = {"relative\\a.png", "a.png", "C:a.png", "\\\\", "\\\\\\a", QString(C_DRIVE "a") + QChar(7) + ".png", QString(C_DRIVE "a") + QChar(0x7F), "--pin", ""
#ifdef Q_OS_WIN
                                 , C_DRIVE "a\"b.png"
#endif
        };
        for (const auto &path : bad) {
            const auto args = parse_pin_arguments({"--pin", C_DRIVE "good.png", "--pin", path});
            QVERIFY2(!args.requested && args.files.isEmpty(), qPrintable(path));
        }
        // A --pin with nothing after it.
        QVERIFY(!parse_pin_arguments({"--pin", C_DRIVE "good.png", "--pin"}).requested);
    }

    // ---- The message ----

    void malformedRequestsAreRefused() {
        QVERIFY(!parse_request({}));
        QVERIFY(!parse_request("not json"));
        QVERIFY(!parse_request("[]"));
        QVERIFY(!parse_request("{\"files\":[\"" C_JSON "a.png\"]}"));
        QVERIFY(!parse_request("{\"id\":\"\",\"files\":[\"" C_JSON "a.png\"]}"));
        QVERIFY(!parse_request("{\"id\":\"x\",\"files\":[]}"));
        QVERIFY(!parse_request("{\"id\":\"x\",\"files\":\"" C_JSON "a.png\"}"));
        QVERIFY(!parse_request("{\"id\":\"x\",\"files\":[5]}"));
        QVERIFY(!parse_request("{\"id\":\"x\",\"files\":[\"" C_JSON "a.png\",\"relative.png\"]}"));
        QVERIFY(!parse_request("{\"id\":7,\"files\":[\"" C_JSON "a.png\"]}"));
        const QByteArray long_id = QByteArray("{\"id\":\"") + QByteArray(65, 'a') + QByteArray("\",\"files\":[\"" C_JSON "a.png\"]}");
        QVERIFY(!parse_request(long_id));
        QJsonArray many;
        for (int i = 0; i < 4097; ++i) many.append(C_DRIVE "a.png");
        QVERIFY(!parse_request(QJsonDocument(QJsonObject{{"id", "x"}, {"files", many}}).toJson()));
    }

    void captureOptionsAreReadFromTheCommandLine() {
        QCOMPARE(parse_capture_arguments({"--capture=ocr"}).request, capture_of("ocr"));
        QCOMPARE(parse_capture_arguments({"--full", "--capture=pin"}).request, capture_of("pin", CaptureRequest::Area::Full));
        // Screens left of or above the primary one have negative coordinates.
        QCOMPARE(parse_capture_arguments({"--region", "-1920,-40,800,600"}).request, capture_of({}, CaptureRequest::Area::Region, QRect(-1920, -40, 800, 600)));
        QCOMPARE(parse_capture_arguments({"--capture", "--delay", "5"}).request, capture_of({}, CaptureRequest::Area::Select, {}, 5));
        QCOMPARE(parse_capture_arguments({"--save", D_DRIVE "shots/"}).request.save_folder, QString(D_DRIVE "shots"));
        for (const auto &action : capture_request_actions()) QVERIFY(parse_capture_arguments({"--capture=" + action}).valid);
        // An option of a capture asks for one by itself.
        for (const QStringList &args : {QStringList{"--full"}, {"--region", "0,0,10,10"}, {"--delay", "1"}, {"--save", D_DRIVE "shots"}}) {
            const auto parsed = parse_capture_arguments(args);
            QVERIFY(parsed.requested && parsed.valid);
            QVERIFY(parsed.request.action.isEmpty());
        }
    }

    // A file manager's current folder ends in a backslash; quoted, its closing quote comes escaped.
    void aFolderEndingInABackslashKeepsTheOptionsAfterIt() {
#ifndef Q_OS_WIN
        QSKIP("Windows command-line quoting");
#else
        const auto split = split_command_line("jietuba.exe --save \"D:\\my shots\\\" --capture=pin --full");
        QCOMPARE(split.size(), 2);
        const auto parsed = parse_capture_arguments(split);
        QVERIFY(parsed.valid);
        QCOMPARE(parsed.request.save_folder, QString("D:\\my shots"));
        QCOMPARE(parsed.request.action, QString("pin"));
        QCOMPARE(parsed.request.area, CaptureRequest::Area::Full);
        QCOMPARE(parse_capture_arguments(split_command_line("jietuba.exe --capture --save \"D:\\shots\\\"")).request.save_folder, QString("D:\\shots"));
#endif
    }

    void aCaptureRequestCarriesNoFiles() {
        const auto data = pack_request({"c1", CaptureRequest{}});
        QVERIFY(!data.contains("\"files\""));
        // A capture as from the hotkey reads as earlier builds wrote and read it.
        QVERIFY(data.contains("\"capture\":true"));
        const auto parsed = parse_request(data);
        QVERIFY(parsed);
        QCOMPARE(parsed->id, QString("c1"));
        QCOMPARE(parsed->action, InstanceAction(CaptureRequest{}));
    }

    // ---- The window of the primary instance ----

    void theInboxHandsRequestsToItsHandler() {
        const QString name = "inbox-" + random_name();
        InstanceInbox inbox(name);
        QVERIFY(inbox.valid());
        QList<InstanceRequest> got;
        inbox.set_handler([&got](const InstanceRequest &request) { got << request; });
        const auto result = send_request(name, {"r1", PinFiles{{C_DRIVE "a.png", C_DRIVE "b.txt"}}}, 2000);
        QCOMPARE(result, SendResult::Delivered);
        QCOMPARE(actions_of(got), Actions({PinFiles{{C_DRIVE "a.png", C_DRIVE "b.txt"}}}));
        QCOMPARE(send_request(name, {"c1", capture_of("ocr", CaptureRequest::Area::Full)}, 2000), SendResult::Delivered);
        QCOMPARE(send_request(name, {"k1", PinClipboard{}}, 2000), SendResult::Delivered);
        QCOMPARE(actions_of(got), Actions({PinFiles{{C_DRIVE "a.png", C_DRIVE "b.txt"}}, capture_of("ocr", CaptureRequest::Area::Full), PinClipboard{}}));
    }

    void aRequestSentAgainIsTakenButNotHandedOverTwice() {
        const QString name = "inbox-" + random_name();
        InstanceInbox inbox(name);
        int calls = 0;
        inbox.set_handler([&calls](const InstanceRequest &) { ++calls; });
        const InstanceRequest request{"same", PinFiles{{C_DRIVE "a.png"}}};
        QCOMPARE(send_request(name, request, 2000), SendResult::Delivered);
        QCOMPARE(send_request(name, request, 2000), SendResult::Delivered);
        QCOMPARE(calls, 1);
        QCOMPARE(send_request(name, {"other", PinFiles{{C_DRIVE "a.png"}}}, 2000), SendResult::Delivered);
        QCOMPARE(calls, 2);
        const InstanceRequest capture{"capture", CaptureRequest{}};
        QCOMPARE(send_request(name, capture, 2000), SendResult::Delivered);
        QCOMPARE(send_request(name, capture, 2000), SendResult::Delivered);
        QCOMPARE(calls, 3);
    }

    // File pins wait in order; of the captures and clipboard pins, repeats of one key press, the last waits.
    void requestsBeforeTheHandlerWaitForIt() {
        const QString name = "inbox-" + random_name();
        InstanceInbox inbox(name);
        QCOMPARE(send_request(name, {"1", PinFiles{{C_DRIVE "one.png"}}}, 2000), SendResult::Delivered);
        QCOMPARE(send_request(name, {"c1", CaptureRequest{}}, 2000), SendResult::Delivered);
        QCOMPARE(send_request(name, {"2", PinFiles{{C_DRIVE "two.png"}}}, 2000), SendResult::Delivered);
        QCOMPARE(send_request(name, {"k1", PinClipboard{}}, 2000), SendResult::Delivered);
        QCOMPARE(send_request(name, {"c2", capture_of("pin")}, 2000), SendResult::Delivered);
        QList<InstanceRequest> got;
        inbox.set_handler([&got](const InstanceRequest &request) { got << request; });
        QCOMPARE(actions_of(got), Actions({PinFiles{{C_DRIVE "one.png"}}, PinFiles{{C_DRIVE "two.png"}}, capture_of("pin")}));
        QCOMPARE(got.last().id, QString("c2"));
        QCOMPARE(send_request(name, {"c3", CaptureRequest{}}, 2000), SendResult::Delivered);
        QCOMPARE(got.size(), 4);
    }

    void messagesThatAreNotRequestsAreRefused() {
#ifndef Q_OS_WIN
        QSKIP("the inbox is a window only on Windows");
#else
        const QString name = "inbox-" + random_name();
        InstanceInbox inbox(name);
        int calls = 0;
        inbox.set_handler([&calls](const InstanceRequest &) { ++calls; });
        HWND window = FindWindowExW(HWND_MESSAGE, nullptr, L"jietuba.PinRequest", name.toStdWString().c_str());
        QVERIFY(window);
        const auto send = [window](ULONG_PTR magic, const QByteArray &payload) {
            COPYDATASTRUCT data = {magic, static_cast<DWORD>(payload.size()), const_cast<char *>(payload.constData())};
            return SendMessageW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data));
        };
        const QByteArray good = pack_request({"m1", PinFiles{{"C:\\a.png"}}});
        QCOMPARE(send(0x4A544250, "garbage"), static_cast<LRESULT>(FALSE));
        QCOMPARE(send(1234, good), static_cast<LRESULT>(FALSE));
        QCOMPARE(calls, 0);
        QCOMPARE(send(0x4A544250, good), static_cast<LRESULT>(TRUE));
        QCOMPARE(calls, 1);
#endif
    }

    // ---- Which process is the primary instance ----

    void theMutexHasOneHolder() {
        const QString name = "primary-" + random_name();
        PrimaryInstance first(name);
        QVERIFY(!first.holds());
        QVERIFY(first.try_claim(0));
        QVERIFY(first.holds());
        // Claiming again does not nest.
        QVERIFY(first.try_claim(0));
        {
            RemoteHolder other(name);
            QVERIFY(!other.held());
        }
        first.release();
        QVERIFY(!first.holds());
        RemoteHolder after(name);
        QVERIFY(after.held());
        QVERIFY(!first.try_claim(0));
    }

    void aHolderThatEndsLeavesTheMutexToTheNextClaimer() {
#ifndef Q_OS_WIN
        QSKIP("outside Windows the claim is a lock file held by the process, not by a thread");
#else
        const QString name = "primary-" + random_name();
        // Never released, never deleted: the thread ending is what frees it.
        PrimaryInstance *abandoned = nullptr;
        std::thread([&] {
            abandoned = new PrimaryInstance(name);
            abandoned->try_claim(0);
        }).join();
        QVERIFY(abandoned->holds());
        PrimaryInstance next(name);
        QVERIFY(next.try_claim(0));
        delete abandoned;
#endif
    }

    // ---- Where a --pin start goes ----

    void withARunningInstanceTheFilesGoToItsWindow() {
        const QString name = "route-" + random_name();
        InstanceInbox inbox(name);
        Batches got;
        inbox.set_handler(collect_files(got));
        PrimaryInstance primary(name);
        QCOMPARE(route_request(primary, pin_request({C_DRIVE "a.png", C_DRIVE "b.png"}), {}, name), RequestRoute::Delivered);
        QCOMPARE(got, batches_of({QStringList{C_DRIVE "a.png", C_DRIVE "b.png"}}));
        // Delivering does not make this process the primary one.
        QVERIFY(!primary.holds());
    }

    void aStartingInstanceGetsTheFilesOnceItsWindowExists() {
        const QString name = "route-" + random_name();
        // Holds the mutex already, as an instance that is still starting does.
        RemoteHolder holder(name);
        QVERIFY(holder.held());
        std::atomic<int> route{-1};
        std::thread sender([&route, name] {
            PrimaryInstance primary(name);
            route = static_cast<int>(route_request(primary, pin_request({C_DRIVE "late.png"}), {5000, 1000, 20, {}}, name));
        });
        QTest::qWait(200);
        QCOMPARE(route.load(), -1);
        InstanceInbox inbox(name);
        Batches got;
        inbox.set_handler(collect_files(got));
        // The sender's message needs this thread's message loop.
        QElapsedTimer waited;
        waited.start();
        while (route < 0 && waited.elapsed() < 30000) {
            QTest::qWait(10);
#ifndef Q_OS_WIN
            // The offscreen platform's event loop leaves the run loop out.
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
#endif
        }
        sender.join();
        QCOMPARE(route.load(), static_cast<int>(RequestRoute::Delivered));
        QCOMPARE(got, batches_of({QStringList{C_DRIVE "late.png"}}));
    }

    void withAdminModeTheElevatedInstanceIsStartedFirstAndItsWindowAwaited() {
        const QString name = "route-" + random_name();
        PrimaryInstance primary(name);
        std::unique_ptr<InstanceInbox> elevated;
        Batches got;
        int starts = 0;
        RouteOptions options;
        options.start_elevated = [&] {
            ++starts;
            // The mutex was let go for the elevated instance before this was called.
            RemoteHolder probe(name);
            if (!probe.held()) return false;
            probe.stop();
            elevated = std::make_unique<InstanceInbox>(name);
            elevated->set_handler(collect_files(got));
            return true;
        };
        QCOMPARE(route_request(primary, pin_request({C_DRIVE "a.png"}), options, name), RequestRoute::Delivered);
        QCOMPARE(starts, 1);
        QCOMPARE(got, batches_of({QStringList{C_DRIVE "a.png"}}));
        QVERIFY(!primary.holds());
    }

    void whenTheElevatedInstanceCannotStartThisProcessTakesOver() {
        const QString name = "route-" + random_name();
        PrimaryInstance primary(name);
        int starts = 0;
        RouteOptions options;
        options.start_elevated = [&starts] {
            ++starts;
            return false;
        };
        QCOMPARE(route_request(primary, pin_request({C_DRIVE "a.png"}), options, name), RequestRoute::Primary);
        QCOMPARE(starts, 1);
        QVERIFY(primary.holds());
    }

    // ---- Where a --capture or --pin-clipboard start goes ----

    void withOnlyACaptureOnceProcessRunningItTakesTheRequest() {
        const QString name = "route-" + random_name();
        InstanceInbox once(capture_once_inbox_name(name));
        QList<InstanceRequest> got;
        once.set_handler([&got](const InstanceRequest &request) { got << request; });
        PrimaryInstance primary(name);
        QVERIFY(hand_over_once_request(primary, {new_request_id(), PinClipboard{}}, name));
        QCOMPARE(actions_of(got), Actions({PinClipboard{}}));
        // The mutex it claimed on the way stays free for a normal start.
        QVERIFY(!primary.holds());
        RemoteHolder normal_start(name);
        QVERIFY(normal_start.held());
    }

    // The process started for files becomes the resident instance rather than give them to one that ends soon.
    void filesNeverGoToACaptureOnceProcess() {
        const QString name = "route-" + random_name();
        InstanceInbox once(capture_once_inbox_name(name));
        int calls = 0;
        once.set_handler([&calls](const InstanceRequest &) { ++calls; });
        PrimaryInstance primary(name);
        QCOMPARE(route_request(primary, pin_request({C_DRIVE "a.png"}), {}, name), RequestRoute::Primary);
        QCOMPARE(calls, 0);
    }

    // ---- Batches ----

    void requestsWithinTheQuietTimeArriveAsOneBatch() {
        Batches batches;
        PinRequestQueue queue([&batches](const QStringList &files) { batches << files; }, 60);
        queue.add({C_DRIVE "1.png"});
        QTest::qWait(20);
        queue.add({C_DRIVE "2.png", C_DRIVE "1.png"});
        QTest::qWait(20);
        queue.add({C_DRIVE "3.TXT", RESPELLED_2});
        QCOMPARE(batches.size(), 0);
        QTRY_COMPARE(batches.size(), 1);
        QCOMPARE(batches[0], QStringList({C_DRIVE "1.png", C_DRIVE "2.png", C_DRIVE "3.TXT"}));
        // Later requests start a batch of their own.
        queue.add({C_DRIVE "4.png"});
        QTRY_COMPARE(batches.size(), 2);
        QCOMPARE(batches[1], QStringList({C_DRIVE "4.png"}));
        QTest::qWait(150);
        QCOMPARE(batches.size(), 2);
    }

    // ---- Text files ----

    void textIsReadByItsByteOrderMarkOrAsUtf8() {
        const QString text = QString("abc ") + QChar(0x4E2D) + QChar(0x6587) + " " + QChar(0x00E9);
        const QByteArray utf8 = text.toUtf8();
        QCOMPARE(decode_text_bytes(utf8), text);
        QCOMPARE(decode_text_bytes("\xEF\xBB\xBF" + utf8), text);
        QByteArray le("\xFF\xFE", 2), be("\xFE\xFF", 2), le32("\xFF\xFE\x00\x00", 4);
        for (const QChar c : text) {
            le.append(static_cast<char>(c.unicode() & 0xFF)).append(static_cast<char>(c.unicode() >> 8));
            be.append(static_cast<char>(c.unicode() >> 8)).append(static_cast<char>(c.unicode() & 0xFF));
            le32.append(static_cast<char>(c.unicode() & 0xFF)).append(static_cast<char>(c.unicode() >> 8)).append(QByteArray(2, '\0'));
        }
        QCOMPARE(decode_text_bytes(le), text);
        QCOMPARE(decode_text_bytes(be), text);
        QCOMPARE(decode_text_bytes(le32), text);
        QCOMPARE(decode_text_bytes({}), QString());
    }

    void bytesThatAreNotUtf8AreReadInTheFallbackEncoding() {
        // 0xE9 alone is not UTF-8; in Latin 1 it is an e with an acute accent.
        QCOMPARE(decode_text_bytes("caf\xE9", QStringConverter::Latin1), QString("caf") + QChar(0x00E9));
        QVERIFY(!decode_text_bytes("caf\xE9", QStringConverter::Latin1).contains(QChar::ReplacementCharacter));
        // A file that is valid UTF-8 never takes the fallback.
        QCOMPARE(decode_text_bytes(QString(QChar(0x00E9)).toUtf8(), QStringConverter::Latin1), QString(QChar(0x00E9)));
    }

    void aFileLongerThanTheLimitIsCutAtACharacter() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&dir](const QString &name, const QByteArray &data) {
            QFile file(dir.filePath(name));
            if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) return QString();
            return dir.filePath(name);
        };
        const QString han = QString(QChar(0x4E2D)) + QChar(0x6587) + QChar(0x4E2D) + QChar(0x6587);
        // "ab" and four three-byte characters: 14 bytes. Seven bytes end inside the second character.
        const auto cut = load_text_file(write("cut.txt", "ab" + han.toUtf8()), QStringConverter::Latin1, 7);
        QVERIFY(cut);
        QVERIFY(cut->truncated);
        QCOMPARE(cut->text, QString("ab") + QChar(0x4E2D));
        // Eight bytes end between characters.
        const auto whole = load_text_file(write("whole.txt", "ab" + han.toUtf8()), QStringConverter::Latin1, 8);
        QVERIFY(whole && whole->truncated);
        QCOMPARE(whole->text, QString("ab") + QChar(0x4E2D) + QChar(0x6587));
        // Exactly the limit is not too long.
        const auto exact = load_text_file(write("exact.txt", "12345"), QStringConverter::Latin1, 5);
        QVERIFY(exact && !exact->truncated);
        QCOMPARE(exact->text, QString("12345"));
        const auto longer = load_text_file(write("longer.txt", "123456"), QStringConverter::Latin1, 5);
        QVERIFY(longer && longer->truncated);
        QCOMPARE(longer->text, QString("12345"));
        // The default limit is 64 KiB.
        QCOMPARE(TEXT_FILE_LIMIT, qint64(64 * 1024));
        const auto big = load_text_file(write("big.log", QByteArray(TEXT_FILE_LIMIT + 10, 'x')));
        QVERIFY(big && big->truncated);
        QCOMPARE(big->text.size(), int(TEXT_FILE_LIMIT));
        const auto empty = load_text_file(write("empty.txt", {}));
        QVERIFY(empty && empty->text.isEmpty() && !empty->truncated);
        QVERIFY(!load_text_file(dir.filePath("missing.txt")));
        QVERIFY(!load_text_file(dir.path()));
    }

    // ---- The registry ----

    void picturesGetAVerbWithTitleIconAndCommand() {
#ifndef Q_OS_WIN
        QSKIP("the Explorer menu is registry entries");
#else
        TestRoot test;
        const Menu menu{Mode::Images, "Pin it here", LITE_EXE};
        QVERIFY(explorer_menu::reconcile_registry(menu, test.environment));
        QCOMPARE(test.notified, 1);
        for (const auto &ext : IMAGE_EXTENSIONS) {
            const QString verb = test.verb(ext);
            QCOMPARE(key_value(verb), QString("Pin it here"));
            QCOMPARE(key_value(verb, "Icon"), QString("\"C:\\Apps\\jietuba_lite.exe\",0"));
            QCOMPARE(key_value(verb, "MultiSelectModel"), QString("Document"));
            QCOMPARE(key_value(verb, "JietubaExe"), LITE_EXE);
            QCOMPARE(key_value(verb + "\\command"), QString("\"C:\\Apps\\jietuba_lite.exe\" --pin \"%1\""));
        }
        for (const auto &ext : TEXT_EXTENSIONS) QVERIFY2(!key_exists(test.verb(ext)), qPrintable(ext));
        // The verb is named after the executable and sits where Explorer looks for a type's verbs.
        QVERIFY(key_exists(key_path(test.environment.classes_root, "SystemFileAssociations\\.png\\shell\\jietuba.jietuba_lite.Pin\\command")));
#endif
    }

    void narrowerModesRemoveTheirKeysAndNothingElse() {
#ifndef Q_OS_WIN
        QSKIP("the Explorer menu is registry entries");
#else
        TestRoot test;
        // Something of the system's or another program's beside ours, in the same type's key.
        HKEY foreign = nullptr;
        const QString foreign_path = key_path(test.environment.classes_root, "SystemFileAssociations\\.txt\\shell\\other.verb");
        QCOMPARE(RegCreateKeyExW(HKEY_CURRENT_USER, foreign_path.toStdWString().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &foreign, nullptr), static_cast<LONG>(ERROR_SUCCESS));
        RegCloseKey(foreign);
        QVERIFY(explorer_menu::reconcile_registry({Mode::ImagesAndText, "Pin it", LITE_EXE}, test.environment));
        QVERIFY(explorer_menu::reconcile_registry({Mode::Images, "Pin it", LITE_EXE}, test.environment));
        QCOMPARE(test.notified, 2);
        QVERIFY(!key_exists(test.verb("txt")));
        QVERIFY(!key_exists(test.verb("json")));
        QVERIFY(key_exists(foreign_path));
        QVERIFY(key_exists(test.verb("png")));
        // Types that held only our verb lose their keys altogether.
        QVERIFY(!key_exists(key_path(test.environment.classes_root, "SystemFileAssociations\\.json")));
        QVERIFY(key_exists(key_path(test.environment.classes_root, "SystemFileAssociations\\.txt\\shell")));
        QVERIFY(explorer_menu::reconcile_registry({Mode::Off, "Pin it", LITE_EXE}, test.environment));
        for (const auto &ext : IMAGE_EXTENSIONS) QVERIFY2(!key_exists(key_path(test.environment.classes_root, "SystemFileAssociations\\." + ext)), qPrintable(ext));
        QVERIFY(key_exists(foreign_path));
        QCOMPARE(test.notified, 3);
        // Turned off again: nothing left to remove, nothing announced.
        QVERIFY(!explorer_menu::reconcile_registry({Mode::Off, "Pin it", LITE_EXE}, test.environment));
        QCOMPARE(test.notified, 3);
#endif
    }

    void aNewTitleOrPlaceIsWrittenOverTheOldOne() {
#ifndef Q_OS_WIN
        QSKIP("the Explorer menu is registry entries");
#else
        TestRoot test;
        QVERIFY(explorer_menu::reconcile_registry({Mode::Images, "Old title", LITE_EXE}, test.environment));
        QVERIFY(explorer_menu::reconcile_registry({Mode::Images, "New title", LITE_EXE}, test.environment));
        QCOMPARE(key_value(test.verb("gif")), QString("New title"));
        QCOMPARE(test.notified, 2);
        const QString moved = "D:\\Elsewhere\\jietuba_lite.exe";
        QVERIFY(explorer_menu::reconcile_registry({Mode::Images, "New title", moved}, test.environment));
        QCOMPARE(key_value(test.verb("gif"), "Icon"), QString("\"D:\\Elsewhere\\jietuba_lite.exe\",0"));
        QCOMPARE(key_value(test.verb("gif") + "\\command"), QString("\"D:\\Elsewhere\\jietuba_lite.exe\" --pin \"%1\""));
        QCOMPARE(key_value(test.verb("gif"), "JietubaExe"), moved);
        QCOMPARE(test.notified, 3);
#endif
    }

    void theSavedChoiceMakesTheMenu() {
#ifndef Q_OS_WIN
        QSKIP("the Explorer menu is registry entries");
#else
        TestRoot test;
        QTemporaryDir dir;
        QSettings store(dir.filePath("settings.ini"), QSettings::IniFormat);
        ToolSettingsManager config(store);
        QCOMPARE(config.get_explorer_context_menu(), QString("off"));
        QVERIFY(I18nManager::load_language("en"));
        explorer_menu::sync(config, test.environment);
        QVERIFY(!key_exists(test.root));
        config.set_explorer_context_menu("images_text");
        explorer_menu::sync(config, test.environment);
        const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        const QString verb = test.verb("png", exe);
        QCOMPARE(key_value(verb), QString("Pin to Screen with jietuba"));
        QVERIFY(key_exists(test.verb("md", exe)));
        // A new language rewrites the text.
        QVERIFY(I18nManager::load_language("zh"));
        explorer_menu::sync(config, test.environment);
        QCOMPARE(key_value(verb), QString::fromUtf8("用截图吧钉到屏幕"));
        config.set_explorer_context_menu("images");
        explorer_menu::sync(config, test.environment);
        QVERIFY(!key_exists(test.verb("md", exe)));
        QVERIFY(key_exists(verb));
        config.set_explorer_context_menu("off");
        explorer_menu::sync(config, test.environment);
        QVERIFY(!key_exists(verb));
        QVERIFY(!key_exists(test.root + "\\Classes\\SystemFileAssociations\\.png"));
#endif
    }

    // ---- The packaged build ----

    void thePackagedBuildWritesThePreferenceFileNotTheRegistry() {
        TestRoot test;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        test.environment.preference_path = dir.filePath("LocalState/explorer_menu.txt");
        set_packaged_for_test(true);
        explorer_menu::apply({Mode::ImagesAndText, "Pin it", FULL_EXE}, test.environment);
        QFile file(test.environment.preference_path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("images_text\nPin it\njietuba_pp.exe\n"));
        file.close();
        QVERIFY(!key_exists(test.root));
        QCOMPARE(test.notified, 0);
        // Turned off, the command hides itself.
        explorer_menu::apply({Mode::Off, "Pin it", FULL_EXE}, test.environment);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("off\nPin it\njietuba_pp.exe\n"));
        file.close();
        // The title is one line, whatever it holds, and any language survives as UTF-8.
        explorer_menu::apply({Mode::Images, QString::fromUtf8("用截图吧\n钉到屏幕\r"), FULL_EXE}, test.environment);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QString::fromUtf8("images\n用截图吧 钉到屏幕 \njietuba_pp.exe\n").toUtf8());
    }
};

QTEST_MAIN(ExplorerMenuTests)
#include "test_explorer_menu.moc"
