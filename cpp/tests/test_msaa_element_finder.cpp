#include "capture/msaa_element_finder.h"
#include "capture/window_finder.h"
#include "canvas/scene.h"
#include "canvas/view.h"
#include "canvas/smart_selection_anim.h"
#include "app/initial_selection.h"
#include <QApplication>
#include <QCursor>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QMouseEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QProcess>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QTest>
#include "capture/capture_service.h"
#include "canvas/selection_model.h"
#include "core/constants.h"
#include "settings/tool_settings.h"
#include "app/screenshot_window.h"
#include <iostream>
#include <atomic>
#include <chrono>
#include <memory>
#include <semaphore>
#include <thread>
#ifdef Q_OS_WIN
#include <windows.h>
#include <oleacc.h>
#endif

using namespace jietuba;
using Elements = std::vector<MSAAElementSnapshot>;
namespace {
Elements elements(const QJsonArray &rows) {
    Elements result;
    for (const auto &row : rows) {
        const auto r = row.toArray();
        result.push_back({{r[0].toInt(), r[1].toInt(), r[2].toInt(), r[3].toInt()}, static_cast<int>(result.size())});
    }
    return result;
}
QJsonArray rects(const Elements &rows) {
    QJsonArray result;
    for (const auto &r : rows) result.append(QJsonArray{r.rect[0], r.rect[1], r.rect[2], r.rect[3]});
    return result;
}
QImage image() { QImage result(400, 300, QImage::Format_RGB32); result.fill(Qt::gray); return result; }
struct CursorRestore { QPoint point = QCursor::pos(); ~CursorRestore() { QCursor::setPos(point); } };
void setup_view(CanvasView &view, MSAAQuery query) {
    view.smart_selection_enabled = view.smart_selection_drills_to_elements = true;
    view.window_finder = std::make_unique<WindowFinder>();
    view.window_finder->windows = {{100, {0, 0, 300, 200}, "fixture"}};
    view.use_element_finder(std::make_unique<MSAAElementFinder>(&view, std::move(query)));
}
// A hover move in scene coordinates, through the view's own mouse handling. Late replies
// re-read the cursor, and scene coordinates are screen coordinates.
void hover(CanvasView &view, const QPointF &scene_pos) {
    QCursor::setPos(scene_pos.toPoint());
    const QPointF view_pos = view.mapFromScene(scene_pos);
    QMouseEvent event(QEvent::MouseMove, view_pos, QPointF(view.viewport()->mapToGlobal(view_pos.toPoint())), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &event);
}
#ifdef Q_OS_WIN
// A coverage run under full load can take seconds to start this executable or to get its answer.
constexpr int host_wait_ms = 60000;
// Whether a program known to be stuck is left alone. Asking it again would hold every answer for at least half a
// second; one that came sooner, out of a few, shows that it was not asked, however busy this machine is.
bool answers_without_asking(MSAAElementFinder &finder, quintptr hwnd, int x, int y) {
    for (int i = 0; i < 5; ++i) {
        if (!QTest::qWaitFor([&] { return finder.prepare_at(hwnd, x + i, y); })) return false;
        if (finder.last_elapsed_ms() < 400) return true;
    }
    return false;
}
// Starts this executable as a window host and returns the handles it prints.
QJsonObject start_host(QProcess &host, const QStringList &arguments) {
    host.start(QCoreApplication::applicationFilePath(), arguments);
    return host.waitForReadyRead(host_wait_ms) ? QJsonDocument::fromJson(host.readLine()).object() : QJsonObject();
}
// The hosts are this executable.
QString host_program() { return QFileInfo(QCoreApplication::applicationFilePath()).fileName(); }
// Accessibility clients on the desktop query a new window too; a host misbehaves only once armed.
bool arm(QProcess &host) {
    host.write("arm\n");
    return host.waitForReadyRead(host_wait_ms) && host.readLine().trimmed() == "armed";
}
HWND window_of(const QJsonObject &windows, const char *key) {
    return reinterpret_cast<HWND>(static_cast<quintptr>(windows[key].toDouble()));
}
QJsonArray window_rects(std::initializer_list<HWND> windows) {
    QJsonArray result;
    for (HWND window : windows) {
        RECT r{};
        GetWindowRect(window, &r);
        result.append(QJsonArray{int(r.left), int(r.top), int(r.right), int(r.bottom)});
    }
    return result;
}
#endif
}

class MSAATests : public QObject {
    Q_OBJECT
private slots:
    void pointCacheMatchesFixture() {
        QFile file(JIETUBA_MSAA_FIXTURE);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto fixture = QJsonDocument::fromJson(file.readAll()).object();
        for (const auto &value : fixture["cases"].toArray()) {
            const auto row = value.toObject();
            const auto point = row["point"].toArray(), minimum = row["min"].toArray();
            const auto answer = elements(row["rects"].toArray());
            MSAAElementFinder finder(nullptr, [answer](quintptr, int, int, bool) { return answer; });
            QTRY_VERIFY(finder.prepare_at(100, point[0].toInt(), point[1].toInt()));
            QCOMPARE(rects(finder.elements_at(100, point[0].toInt(), point[1].toInt(), QSize(minimum[0].toInt(), minimum[1].toInt()))), row["expected"].toArray());
        }
    }
#ifdef Q_OS_WIN
    void anotherProcessScrollBarIsAnsweredFromTheWindows() {
        QProcess host;
        const auto windows = start_host(host, {"--scroll-bar-host"});
        const HWND frame = window_of(windows, "frame"), bar = window_of(windows, "bar");
        RECT bar_rect{};
        QVERIFY(GetWindowRect(bar, &bar_rect));
        const int x = bar_rect.left + 4, y = bar_rect.top + 8;
        MSAAElementFinder finder;
        const auto hwnd = reinterpret_cast<quintptr>(frame);
        QTRY_VERIFY(finder.prepare_at(hwnd, x, y));
        QVERIFY2(finder.last_error().isEmpty(), qPrintable(finder.last_error()));
        QCOMPARE(rects(finder.elements_at(hwnd, x, y)), window_rects({bar, frame}));
        finder.close();
        host.closeWriteChannel();
        QVERIFY(host.waitForFinished(30000));
    }
    void stuckProviderIsAnsweredFromItsWindowAndHoldsNothingElse() {
        QObject context;
        QStringList reported;
        connect(&ElementExclusions::instance(), &ElementExclusions::troubled, &context, [&reported](const QString &program) { reported << program; });
        QProcess stuck_host, other_host;
        const HWND stuck = window_of(start_host(stuck_host, {"--stuck-host"}), "frame");
        const HWND other = window_of(start_host(other_host, {"--scroll-bar-host"}), "frame");
        RECT stuck_rect{}, other_rect{};
        QVERIFY(GetWindowRect(stuck, &stuck_rect) && GetWindowRect(other, &other_rect));
        const auto stuck_id = reinterpret_cast<quintptr>(stuck), other_id = reinterpret_cast<quintptr>(other);
        const int sx = stuck_rect.left + 50, sy = stuck_rect.top + 50, ox = other_rect.left + 50, oy = other_rect.top + 50;
        // The host hands out its accessible object and then stops answering calls on it.
        QVERIFY(arm(stuck_host));
        MSAAElementFinder finder;
        QTRY_VERIFY(finder.prepare_at(stuck_id, sx, sy));
        QCOMPARE(rects(finder.elements_at(stuck_id, sx, sy)), window_rects({stuck}));
        // The same screenshot goes on to another program.
        QTRY_VERIFY(finder.prepare_at(other_id, ox, oy));
        QCOMPARE(rects(finder.elements_at(other_id, ox, oy)), window_rects({other}));
        // A later screenshot is answered without calling the stuck program again.
        MSAAElementFinder later;
        QVERIFY(answers_without_asking(later, stuck_id, sx + 10, sy));
        QCOMPARE(rects(later.elements_at(stuck_id, sx + 10, sy)), window_rects({stuck}));
        // Held for seconds, the program is reported once.
        QTRY_COMPARE(reported, QStringList{host_program()});
        finder.close();
        later.close();
        stuck_host.kill();
        QVERIFY(stuck_host.waitForFinished(30000));
        other_host.closeWriteChannel();
        QVERIFY(other_host.waitForFinished(30000));
        QTest::qWait(300);
        QCOMPARE(reported, QStringList{host_program()});
    }
    void excludedProgramIsAnsweredFromItsWindowWithoutBeingRead() {
        const auto restore = qScopeGuard([] { ElementExclusions::instance().set_programs({}); });
        ElementExclusions::instance().set_programs({host_program().toUpper()});
        // Reading it would hold the answer for at least half a second. A busy machine gets another try with a new program.
        bool unread = false;
        for (int i = 0; i < 3 && !unread; ++i) {
            QProcess host;
            const HWND frame = window_of(start_host(host, {"--stuck-host"}), "frame");
            RECT r{};
            QVERIFY(GetWindowRect(frame, &r));
            const auto id = reinterpret_cast<quintptr>(frame);
            QVERIFY(arm(host));
            MSAAElementFinder excluded;
            QTRY_VERIFY(excluded.prepare_at(id, r.left + 50, r.top + 50));
            QCOMPARE(rects(excluded.elements_at(id, r.left + 50, r.top + 50)), window_rects({frame}));
            unread = excluded.last_elapsed_ms() < 400;
            excluded.close();
            host.kill();
            QVERIFY(host.waitForFinished(30000));
        }
        QVERIFY(unread);
    }
    void crashWhileReadIsReportedButAnOrdinaryExitIsNot() {
        QObject context;
        QStringList reported;
        connect(&ElementExclusions::instance(), &ElementExclusions::troubled, &context, [&reported](const QString &program) { reported << program; });
        // -1 shares a crash's high bits; STATUS_ACCESS_VIOLATION is the exit status a crash leaves.
        for (const auto &[code, expected] : {std::pair{QString("0"), QStringList{}}, std::pair{QString::number(0xFFFFFFFFu), QStringList{}},
                                             std::pair{QString::number(0xC0000005u), QStringList{host_program()}}}) {
            QProcess host;
            const HWND frame = window_of(start_host(host, {"--exiting-host", code}), "frame");
            RECT r{};
            QVERIFY(GetWindowRect(frame, &r));
            const auto id = reinterpret_cast<quintptr>(frame);
            MSAAElementFinder finder;
            QVERIFY(arm(host));
            QTRY_VERIFY(finder.prepare_at(id, r.left + 50, r.top + 50));
            QTRY_COMPARE(host.state(), QProcess::NotRunning);
            QTest::qWait(500);
            QCOMPARE(reported, expected);
            finder.close();
        }
    }
#endif
    void levelsAreClippedByScrollAreasAndWindowsOnly() {
        // A document taller than its scroll area, a row hanging out of a plain group, the window.
        const std::vector<ElementFrame> frames{{{20, 40, 120, 60}}, {{10, 0, 300, 900}}, {{10, 30, 300, 200}, true},
                                               {{0, 45, 310, 210}}, {{0, 0, 320, 220}, true}};
        QCOMPARE(rects(element_levels(frames, 50, 50)),
                 (QJsonArray{QJsonArray{20, 40, 120, 60}, QJsonArray{10, 30, 300, 200}, QJsonArray{0, 45, 310, 210}, QJsonArray{0, 0, 320, 220}}));
        // Levels that do not hold the point are left out, equal ones are listed once.
        QCOMPARE(rects(element_levels(frames, 50, 35)), (QJsonArray{QJsonArray{10, 30, 300, 200}, QJsonArray{0, 0, 320, 220}}));
        QVERIFY(element_levels(frames, 400, 50).empty());
    }
    void aSurfaceBiggerThanItsWindowBelongsToOneBehind() {
        const std::array<int, 4> menu{100, 50, 300, 250};
        QVERIFY(element_in_window(menu, menu));
        QVERIFY(element_in_window(menu, {99, 49, 301, 252}));
        QVERIFY(element_in_window(menu, {120, 60, 280, 200}));
        QVERIFY(!element_in_window(menu, {0, 0, 800, 600}));
    }
    void staleInflightResultCannotReplaceNewPoint() {
        MSAAElementFinder finder(nullptr, [](quintptr, int x, int, bool) {
            std::this_thread::sleep_for(std::chrono::milliseconds(x == 20 ? 35 : 1));
            return Elements{{{x - 5, 10, x + 5, 40}, 0}};
        });
        finder.elements_at(100, 20, 20);
        finder.elements_at(100, 80, 20);
        QTRY_VERIFY(finder.prepare_at(100, 80, 20));
        QTest::qWait(45);
        QJsonArray expected;
        expected.append(QJsonArray{75, 10, 85, 40});
        QCOMPARE(rects(finder.elements_at(100, 80, 20)), expected);
        QVERIFY(finder.elements_at(200, 80, 20).empty());
        finder.close();
    }
    void closeDiscardsPendingReply() {
        MSAAElementFinder finder(nullptr, [](quintptr, int, int, bool) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return Elements{{{10, 10, 40, 40}, 0}};
        });
        QSignalSpy changed(&finder, &MSAAElementFinder::cache_updated);
        finder.elements_at(100, 20, 20);
        finder.close();
        QTest::qWait(45);
        QCOMPARE(changed.count(), 0);
        QVERIFY(finder.elements_at(100, 20, 20).empty());
    }
    void firstGateTimesOutAndCancelInvalidatesItsTimers() {
        CursorRestore restore;
        QCursor::setPos(20, 20);
        CanvasScene scene(image(), QRectF(0, 0, 400, 300));
        CanvasView view(&scene);
        // The gate opens although the answer is still out.
        const auto released = std::make_shared<std::counting_semaphore<>>(0);
        const auto release = qScopeGuard([released] { released->release(8); });
        setup_view(view, [released](quintptr, int, int, bool) {
            released->acquire();
            return Elements{};
        });
        InitialSelectionGate gate;
        QSignalSpy ready(&gate, &InitialSelectionGate::ready);
        QElapsedTimer timer;
        timer.start();
        gate.start(&view);
        QTRY_COMPARE(ready.count(), 1);
        QVERIFY(timer.elapsed() >= InitialSelectionGate::WAIT_MS - 20);
        QCOMPARE(view.get_smart_selection_rect(QPointF(20, 20)), QRectF(0, 0, 300, 200));
        gate.start(&view);
        gate.cancel();
        QTest::qWait(InitialSelectionGate::WAIT_MS + 50);
        QCOMPARE(ready.count(), 1);
    }
};
namespace {
int benchmark() {
    std::unique_ptr<MSAAElementFinder> finder = std::make_unique<MSAAElementFinder>();
    std::cout << "{\"ready\":\"cpp_qt\"}" << std::endl;
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto command = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        if (command["stop"].toBool()) return 0;
        if (command["reset"].toBool()) finder = std::make_unique<MSAAElementFinder>();
        const auto hwnd = static_cast<quintptr>(command["hwnd"].toDouble());
        QJsonArray rows;
        for (const auto &p : command["points"].toArray()) {
            const auto point = p.toArray();
            const int x = point[0].toInt(), y = point[1].toInt();
            QEventLoop loop;
            QTimer timeout;
            timeout.setSingleShot(true);
            QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
            const auto connection = QObject::connect(finder.get(), &MSAAElementFinder::cache_updated, &loop, &QEventLoop::quit);
            QElapsedTimer timer;
            timer.start();
            finder->request_refresh_if_needed(hwnd, x, y);
            timeout.start(5000);
            loop.exec();
            const auto ms = timer.nsecsElapsed() / 1e6;
            QObject::disconnect(connection);
            const auto answer = finder->elements_at(hwnd, x, y);
            rows.append(QJsonObject{{"ms", ms}, {"backend_ms", finder->last_elapsed_ms()}, {"rects", rects(answer)}, {"error", finder->last_error()}});
        }
        std::cout << QJsonDocument(QJsonObject{{"rows", rows}}).toJson(QJsonDocument::Compact).constData() << std::endl;
    }
    return 0;
}
class FirstPaint : public QObject {
public:
    QElapsedTimer timer;
    QJsonArray samples;
    bool recorded = false;
    int round = 0;
    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() == QEvent::Paint && QByteArray(object->metaObject()->className()).endsWith("MaskOverlayWidget") && !recorded) {
            recorded = true;
            auto *window = qobject_cast<ScreenshotWindow *>(object->parent());
            const auto r = window->scene->selection_model->rect();
            samples.append(QJsonObject{{"first_paint_ms", timer.nsecsElapsed() / 1e6}, {"round", round},
                                      {"rect", QJsonArray{r.left(), r.top(), r.left() + r.width(), r.top() + r.height()}},
                                      {"backend_ms", window->view->element_finder ? window->view->element_finder->last_elapsed_ms() : -1}});
        }
        return false;
    }
};
int first_frame(QApplication &app) {
    const auto args = app.arguments();
    CursorRestore restore;
    QCursor::setPos(args[2].toInt(), args[3].toInt());
    QTemporaryDir directory;
    QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
    auto *config = get_tool_settings_manager(&settings);
    config->set_smart_selection_mode("element");
    config->set_smart_selection_animation(true);
    config->set_app_setting("ocr_enabled", false);
    config->set_screenshot_save_enabled(false);
    const auto captured = CaptureService().capture_all_screens();
    FirstPaint observer;
    app.installEventFilter(&observer);
    app.setQuitOnLastWindowClosed(false);
    std::function<void()> start;
    start = [&] {
        ++observer.round;
        observer.recorded = false;
        observer.timer.start();
        auto *window = new ScreenshotWindow(config, captured.first, captured.second);
        QTimer::singleShot(300, &app, [&, window] {
            window->cleanup_and_close();
            window->deleteLater();
            if (observer.round < 3) QTimer::singleShot(80, &app, start);
            else app.quit();
        });
    };
    start();
    app.exec();
    app.removeEventFilter(&observer);
    std::cout << QJsonDocument(QJsonObject{{"samples", observer.samples}}).toJson(QJsonDocument::Compact).constData() << std::endl;
    return observer.samples.isEmpty() ? 1 : 0;
}
#ifdef Q_OS_WIN
HANDLE host_input_closed = nullptr;
std::atomic<bool> host_armed{false};
// Hands out the window's accessible object, then stops answering until the test closes its input.
LRESULT CALLBACK stuck_window(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_GETOBJECT && static_cast<LONG>(lparam) == OBJID_CLIENT && host_armed) {
        IAccessible *accessible = nullptr;
        if (SUCCEEDED(CreateStdAccessibleObject(hwnd, OBJID_CLIENT, IID_PPV_ARGS(&accessible)))) {
            const LRESULT result = LresultFromObject(IID_IAccessible, wparam, accessible);
            accessible->Release();
            PostMessageW(hwnd, WM_APP, 0, 0);
            return result;
        }
    }
    if (message == WM_APP) WaitForSingleObject(host_input_closed, INFINITE);
    return DefWindowProcW(hwnd, message, wparam, lparam);
}
UINT host_exit_code = 0;
// Ends the process with the given status as soon as its accessibility is asked for.
LRESULT CALLBACK exiting_window(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_GETOBJECT && host_armed) TerminateProcess(GetCurrentProcess(), host_exit_code);
    return DefWindowProcW(hwnd, message, wparam, lparam);
}
enum class Host { ScrollBar, Stuck, Exiting };
// Windows owned by this helper process, off screen, until the test closes its input: a frame over a
// scroll bar control, a frame whose accessibility provider stops answering, or one that ends the process.
int window_host(Host kind) {
    const auto instance = GetModuleHandleW(nullptr);
    host_input_closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const wchar_t *type_name = kind == Host::Stuck ? L"JietubaStuckProvider" : kind == Host::Exiting ? L"JietubaExitingProvider" : L"Static";
    if (kind != Host::ScrollBar) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        WNDCLASSW type{};
        type.lpfnWndProc = kind == Host::Stuck ? stuck_window : exiting_window;
        type.hInstance = instance;
        type.lpszClassName = type_name;
        RegisterClassW(&type);
    }
    const int left = kind == Host::Stuck ? -2600 : kind == Host::Exiting ? -2200 : -3000;
    HWND frame = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, type_name, L"", WS_POPUP | WS_VISIBLE, left, -3000, 300, 200, nullptr, nullptr, instance, nullptr);
    HWND bar = kind != Host::ScrollBar ? nullptr : CreateWindowExW(0, L"ScrollBar", L"", WS_CHILD | WS_VISIBLE | SBS_HORZ, 0, 180, 300, 20, frame, nullptr, instance, nullptr);
    if (!frame || (kind == Host::ScrollBar && !bar)) return 1;
    std::cout << QJsonDocument(QJsonObject{{"frame", double(reinterpret_cast<quintptr>(frame))}, {"bar", double(reinterpret_cast<quintptr>(bar))}})
                     .toJson(QJsonDocument::Compact).constData() << std::endl;
    const DWORD thread = GetCurrentThreadId();
    std::thread([thread] {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (line != "arm") continue;
            host_armed = true;
            std::cout << "armed" << std::endl;
        }
        SetEvent(host_input_closed);
        PostThreadMessageW(thread, WM_QUIT, 0, 0);
    }).detach();
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    DestroyWindow(frame);
    return 0;
}
#endif
}
int main(int argc, char **argv) {
    QApplication app(argc, argv);
#ifdef Q_OS_WIN
    if (app.arguments().contains("--scroll-bar-host")) return window_host(Host::ScrollBar);
    if (app.arguments().contains("--stuck-host")) return window_host(Host::Stuck);
    if (const int at = app.arguments().indexOf("--exiting-host"); at >= 0) {
        host_exit_code = app.arguments().value(at + 1).toUInt();
        return window_host(Host::Exiting);
    }
#endif
    if (app.arguments().contains("--benchmark")) return benchmark();
    if (app.arguments().contains("--first-frame")) return first_frame(app);
    MSAATests test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_msaa_element_finder.moc"
