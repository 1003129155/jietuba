#include "annotation/annotation_toolbar.h"
#include "annotation/annotation_view.h"
#include "annotation/cursor_highlight.h"
#include "annotation/screen_annotation.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "capture/capture_service.h"
#include "core/input_hub.h"
#include "gif/drawing_view.h"
#include "gif/frame_recorder.h"
#include "gif/record_toolbar.h"
#include "gif/gifrecorder.h"
#include "gif/video_recorder.h"
#include "clipboard/controllers/paste_keystroke.h"
#include "pin/pin_manager.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "stub_input_hub.h"
#include "tools/controller.h"
#include "tools/number.h"
#include "tools/arrow_settings_panel.h"
#include "tools/number_settings_panel.h"
#include "tools/paint_settings_panel.h"
#include "tools/shape_settings_panel.h"
#include "tools/text_settings_panel.h"
#include "ui/toolbar_layout.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileSystemWatcher>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsTextItem>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QPixmapCache>
#include <QPointer>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QScreen>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QToolTip>
#include <QWheelEvent>
#include <qpa/qplatformnativeinterface.h>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

using namespace jietuba;
using Mode = ScreenAnnotation::Mode;

namespace {
bool offscreen() { return QGuiApplication::platformName() == "offscreen"; }

const QList<QRect> TWO_SCREENS = {QRect(0, 0, 1280, 720), QRect(1280, 0, 1024, 768)};

QJsonObject offscreen_config(const QList<QRect> &screens) {
    QJsonArray list;
    for (int i = 0; i < screens.size(); ++i) {
        const auto &rect = screens[i];
        list.append(QJsonObject{{"name", QString("Screen%1").arg(i + 1)}, {"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()}, {"height", rect.height()},
                                {"logicalDpi", 96}, {"logicalBaseDpi", 96}, {"dpr", 1.0}});
    }
    return QJsonObject{{"synchronousWindowSystemEvents", true}, {"windowFrameMargins", false}, {"screens", list}};
}

// The offscreen platform takes new screens at run time, as plugging or unplugging monitors does.
void set_offscreen_screens(const QList<QRect> &screens) {
    auto *native = QGuiApplication::platformNativeInterface();
    using SetConfiguration = void (*)(const QJsonObject &, QPlatformNativeInterface *);
    auto set = reinterpret_cast<SetConfiguration>(native->nativeResourceForIntegration("setConfiguration"));
    QVERIFY(set);
    set(offscreen_config(screens), native);
}

void send_mouse(QWidget *target, QEvent::Type type, const QPoint &local, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent event(type, QPointF(local), QPointF(target->mapToGlobal(local)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, modifiers);
    QApplication::sendEvent(target, &event);
}

void draw_stroke(AnnotationView *view, const QPoint &from = QPoint(100, 100), const QPoint &to = QPoint(260, 180)) {
    auto *viewport = view->viewport();
    send_mouse(viewport, QEvent::MouseButtonPress, from, Qt::LeftButton);
    for (int i = 1; i <= 4; ++i) send_mouse(viewport, QEvent::MouseMove, from + (to - from) * i / 4, Qt::LeftButton);
    send_mouse(viewport, QEvent::MouseButtonRelease, to, Qt::NoButton);
}

int drawing_count(AnnotationView *view) {
    int count = 0;
    auto *scene = view->scene_obj();
    for (auto *item : scene->items())
        if (!item->parentItem() && scene->is_drawing(item) && dynamic_cast<DrawingItemMixin *>(item)) ++count;
    return count;
}

// The "Ctrl cross-tool selection" setting for one case; a layer reads it as it is made, the screen layer
// again as each session starts.
struct CrossToolSelection {
    const bool before = get_tool_settings_manager()->get_cross_tool_selection_enabled();
    explicit CrossToolSelection(bool on) { get_tool_settings_manager()->set_cross_tool_selection_enabled(on); }
    ~CrossToolSelection() { get_tool_settings_manager()->set_cross_tool_selection_enabled(before); }
};

// The recording layer and its toolbar, wired as the recording window wires them.
struct RecordingLayer {
    GifDrawingView layer{QRect(0, 0, 400, 300)};
    RecordToolbar toolbar;
    RecordingLayer() {
        layer.set_panel_host(&toolbar);
        layer.set_tool_selector([this](const QString &tool_id) { return toolbar.select_tool(tool_id); });
        QObject::connect(&toolbar, &RecordToolbar::tool_selected, &layer, [this](const QString &tool_id) {
            layer.activate_tool(tool_id);
            toolbar.restore_active_tool_state(tool_id, &ctx(), layer.canvas_scene);
        });
        QObject::connect(&toolbar, &RecordToolbar::color_changed, &layer, &CanvasView::apply_toolbar_color);
        QObject::connect(&toolbar, &RecordToolbar::width_changed, &layer, [this](int width) { layer.apply_toolbar_width(width); });
        QObject::connect(&toolbar, &RecordToolbar::opacity_changed, &layer, [this](int opacity) { layer.apply_toolbar_opacity(opacity / 255.0); });
        QObject::connect(&toolbar, &RecordToolbar::line_style_changed, &layer, [this](const QString &style) { layer.apply_line_style_change_to_selection(style); });
        QObject::connect(&toolbar, &RecordToolbar::number_next_changed, &layer, [this](int next) { NumberTool::set_next_number_and_refresh(layer.canvas_scene, next); });
        QObject::connect(&toolbar, &RecordToolbar::number_style_changed, &layer, [this](const QString &style) {
            NumberTool::apply_style_change(style, &layer, layer.canvas_scene->undo_stack);
        });
        layer.set_passthrough(false);
        layer.show();
        toolbar.show();
    }
    ToolContext &ctx() { return layer.tool_controller()->ctx; }
    SmartEditController *selection() { return layer.smart_edit_controller.get(); }
    template <typename Item> Item *add(Item *item) {
        layer.canvas_scene->addItem(item);
        layer.undo_stack()->push(new AddItemCommand(layer.canvas_scene, ItemReference(item)));
        return item;
    }
    void click(const QPointF &scene_pos, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        const QPoint at = layer.mapFromScene(scene_pos);
        send_mouse(layer.viewport(), QEvent::MouseButtonPress, at, Qt::LeftButton, modifiers);
        send_mouse(layer.viewport(), QEvent::MouseButtonRelease, at, Qt::NoButton, modifiers);
    }
    void wheel(int delta, Qt::KeyboardModifiers modifiers = Qt::NoModifier, bool horizontal = false) {
        const QPointF at(200, 150);
        const QPoint angle = horizontal ? QPoint(delta, 0) : QPoint(0, delta);
        QWheelEvent event(at, layer.viewport()->mapToGlobal(at), {}, angle, Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
        QApplication::sendEvent(layer.viewport(), &event);
    }
};

#ifdef Q_OS_WIN
HWND hwnd_of(QWidget *widget) { return reinterpret_cast<HWND>(widget->winId()); }

LONG ex_style(QWidget *widget) { return GetWindowLongW(hwnd_of(widget), GWL_EXSTYLE); }

// A window's place from the top of the Z order; -1 when it is not there.
int z_index(QWidget *widget) {
    const HWND target = hwnd_of(widget);
    int index = 0;
    for (HWND hwnd = GetTopWindow(nullptr); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT), ++index)
        if (hwnd == target) return index;
    return -1;
}

// A real click: what Windows decides about activation is the point.
void real_click(const QPoint &global) {
    SetCursorPos(global.x(), global.y());
    INPUT inputs[2] = {};
    inputs[0].type = inputs[1].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(2, inputs, sizeof(INPUT));
}

// The test process may not own the foreground: attaching to the foreground thread lifts the lock.
bool bring_to_front(QWidget *widget) {
    const HWND hwnd = hwnd_of(widget);
    const DWORD this_thread = GetCurrentThreadId();
    const HWND foreground = GetForegroundWindow();
    const DWORD foreground_thread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const bool attached = foreground_thread && foreground_thread != this_thread && AttachThreadInput(this_thread, foreground_thread, TRUE);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (attached) AttachThreadInput(this_thread, foreground_thread, FALSE);
    return QTest::qWaitFor([hwnd] { return GetForegroundWindow() == hwnd; });
}

// Class, title and owner of a window's root, and the Qt class when it is one of ours.
QString window_class(HWND hwnd) {
    const HWND root = GetAncestor(hwnd, GA_ROOT);
    wchar_t name[256] = {}, title[256] = {};
    GetClassNameW(root, name, 256);
    GetWindowTextW(root, title, 256);
    DWORD pid = 0;
    GetWindowThreadProcessId(root, &pid);
    auto *widget = QWidget::find(reinterpret_cast<WId>(root));
    return QString("%1 \"%2\" pid %3 %4").arg(QString::fromWCharArray(name), QString::fromWCharArray(title)).arg(pid).arg(widget ? widget->metaObject()->className() : "");
}

struct ProcessCounters {
    DWORD gdi = 0, user = 0;
    SIZE_T heap_bytes = 0;
};

// Bytes allocated from the process heaps, large blocks included. Private bytes also count memory
// committed beyond that, free heap pages and the system's own, which comes and goes by over a
// megabyte between sessions that allocate the same.
SIZE_T heap_bytes_in_use() {
    std::vector<HANDLE> heaps(GetProcessHeaps(0, nullptr));
    DWORD count = 0;
    while ((count = GetProcessHeaps(static_cast<DWORD>(heaps.size()), heaps.data())) > heaps.size()) heaps.resize(count);
    heaps.resize(count);
    SIZE_T total = 0;
    for (HANDLE heap : heaps) {
        HEAP_SUMMARY summary{};
        summary.cb = sizeof(summary);
        if (HeapSummary(heap, 0, &summary)) total += summary.cbAllocated;
    }
    return total;
}

ProcessCounters process_counters() {
    ProcessCounters counters;
    counters.gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    counters.user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    counters.heap_bytes = heap_bytes_in_use();
    return counters;
}
#endif

QColor pixel_at(const QImage &image, const QRectF &image_rect, const QPoint &global) {
    return image.pixelColor(global - image_rect.topLeft().toPoint());
}

bool near_grey(const QColor &color, int level, int tolerance) {
    return std::abs(color.red() - level) <= tolerance && std::abs(color.green() - level) <= tolerance && std::abs(color.blue() - level) <= tolerance;
}

bool is_red(const QColor &color) { return color.red() > 180 && color.green() < 80 && color.blue() < 80; }

// The bounding rectangle of the screens, as the layer is expected to cover it.
QRect screens_bounds() {
    QRect bounds;
    for (auto *screen : QGuiApplication::screens()) bounds |= screen->geometry();
    return bounds;
}

// A point on the screen as the layer's viewport sees it.
QPoint on_layer(AnnotationView *view, const QPoint &global) { return view->viewport()->mapFromGlobal(global); }

// The pen's red at a point of the screen or a few pixels from it: a selected drawing's frame runs along
// the middle of its outline.
bool layer_shows_red(AnnotationView *view, const QPoint &global) {
    const QImage image = view->viewport()->grab().toImage();
    const QPoint at = on_layer(view, global);
    for (int dy = -3; dy <= 3; ++dy)
        for (int dx = -3; dx <= 3; ++dx)
            if (is_red(image.pixelColor(at + QPoint(dx, dy)))) return true;
    return false;
}

#ifdef Q_OS_WIN
// The last frame of a video file, decoded by Media Foundation's source reader.
QImage last_video_frame(const QString &path) {
    QImage frame;
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return frame;
    IMFAttributes *attributes = nullptr;
    IMFSourceReader *reader = nullptr;
    IMFMediaType *type = nullptr;
    const DWORD stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    if (SUCCEEDED(MFCreateAttributes(&attributes, 1)) && SUCCEEDED(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) &&
        SUCCEEDED(MFCreateSourceReaderFromURL(reinterpret_cast<LPCWSTR>(path.utf16()), attributes, &reader)) && SUCCEEDED(MFCreateMediaType(&type)) &&
        SUCCEEDED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) && SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) &&
        SUCCEEDED(reader->SetCurrentMediaType(stream, nullptr, type))) {
        IMFMediaType *current = nullptr;
        UINT32 width = 0, height = 0, default_stride = 0;
        if (SUCCEEDED(reader->GetCurrentMediaType(stream, &current))) {
            MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &width, &height);
            current->GetUINT32(MF_MT_DEFAULT_STRIDE, &default_stride);
            current->Release();
        }
        for (;;) {
            DWORD flags = 0;
            IMFSample *sample = nullptr;
            const bool read = SUCCEEDED(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample));
            if (sample) {
                IMFMediaBuffer *buffer = nullptr;
                BYTE *data = nullptr;
                DWORD length = 0;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)) && SUCCEEDED(buffer->Lock(&data, nullptr, &length))) {
                    // A negative default stride means the rows are stored bottom-up.
                    const qsizetype pitch = height ? static_cast<qsizetype>(length / height) : 0;
                    if (pitch >= static_cast<qsizetype>(width) * 4) {
                        const bool bottom_up = static_cast<INT32>(default_stride) < 0;
                        frame = QImage(static_cast<int>(width), static_cast<int>(height), QImage::Format_RGB32);
                        for (int y = 0; y < frame.height(); ++y)
                            memcpy(frame.scanLine(bottom_up ? frame.height() - 1 - y : y), data + y * pitch, width * 4);
                    }
                    buffer->Unlock();
                }
                if (buffer) buffer->Release();
                sample->Release();
            }
            if (!read || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        }
    }
    if (type) type->Release();
    if (reader) reader->Release();
    if (attributes) attributes->Release();
    MFShutdown();
    return frame;
}
#endif
}

class ScreenAnnotationTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir settings_dir_;
    QSettings *settings_ = nullptr;
    std::unique_ptr<ScreenAnnotation> annotation_;

    std::unique_ptr<StubHub> stub_;

    ScreenAnnotation &start() {
        annotation_ = std::make_unique<ScreenAnnotation>();
        stub_ = std::make_unique<StubHub>(CursorHighlight::WATCHER);
        annotation_->cursor_highlight()->set_hub(stub_->hub.get());
        annotation_->start();
        return *annotation_;
    }

    // Mode, layer, buttons and undo history agree after every operation.
    void check_consistent(ScreenAnnotation &annotation) {
        auto *toolbar = annotation.toolbar();
        QVERIFY(toolbar);
        const auto mode = annotation.mode();
        QCOMPARE(toolbar->pointer_btn->isChecked(), mode == Mode::PassThrough);
        QCOMPARE(toolbar->hide_btn->isChecked(), mode == Mode::Hidden);
        QCOMPARE(toolbar->current_tool.has_value(), mode == Mode::Drawing);
        auto *view = annotation.view();
        QVERIFY(view);
        QCOMPARE(view->geometry(), screens_bounds());
        QCOMPARE(view->isVisible(), mode != Mode::Hidden);
        QCOMPARE(view->passthrough(), mode != Mode::Drawing);
        QCOMPARE(view->scene_obj()->hit_rect->isVisible(), mode == Mode::Drawing);
        QCOMPARE(view->tool_controller()->current_tool_id(), mode == Mode::Drawing ? *toolbar->current_tool : QString("cursor"));
        QCOMPARE(view->board().has_value(), annotation.board_on());
        QCOMPARE(annotation.can_undo(), view->undo_stack()->canUndo());
        QCOMPARE(annotation.can_redo(), view->undo_stack()->canRedo());
    }

private slots:
    void initTestCase() {
        QVERIFY(settings_dir_.isValid());
        // The settings singleton reads a throwaway file, never the registry.
        settings_ = new QSettings(settings_dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        QCOMPARE(&get_tool_settings_manager(settings_)->settings(), settings_);
        // Most cases end a session and start afresh; keeping the drawings (on by default) has its own case.
        get_tool_settings_manager()->set_app_setting("screen_annotation_keep_drawings", false);
        get_tool_settings_manager()->set_app_setting("screen_annotation_toolbar_position", "bottom");
        if (offscreen()) QCOMPARE(QGuiApplication::screens().size(), 2);
    }

    void cleanup() {
        annotation_.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (offscreen() && QGuiApplication::screens().size() != 2) set_offscreen_screens(TWO_SCREENS);
    }

    void stopRemovesEveryWindow() {
        auto &annotation = start();
        annotation.select_tool("pen");
        draw_stroke(annotation.view());
        annotation.toggle_board();
        QList<QPointer<QWidget>> windows{annotation.view(), annotation.view()->board_window()};
        windows.append(annotation.toolbar());
        for (auto *window : annotation.toolbar()->floating_windows()) windows.append(window);
        annotation.stop();
        QCOMPARE(annotation.mode(), Mode::Off);
        QVERIFY(!annotation.toolbar());
        QVERIFY(!annotation.view());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        for (const auto &window : windows) QVERIFY(window.isNull());
        // A new session starts empty.
        annotation.start();
        QCOMPARE(drawing_count(annotation.view()), 0);
        QVERIFY(!annotation.can_undo());
    }

    void keptDrawingsComeBackNextSession() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("screen_annotation_keep_drawings", true);
        auto &annotation = start();
        annotation.select_tool("pen");
        auto *view = annotation.view();
        draw_stroke(view);
        annotation.stop();
        QCOMPARE(annotation.mode(), Mode::Off);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(annotation.view(), view);
        QVERIFY(!view->isVisible());
        annotation.start();
        QCOMPARE(annotation.view(), view);
        QVERIFY(view->isVisible());
        QCOMPARE(drawing_count(view), 1);
        // The undo step came along.
        annotation.undo();
        QCOMPARE(drawing_count(view), 0);
        annotation.redo();
        annotation.stop();
        // Turned off, the next session starts empty.
        config->set_app_setting("screen_annotation_keep_drawings", false);
        QPointer<AnnotationView> old = view;
        annotation.start();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(old.isNull());
        QCOMPARE(drawing_count(annotation.view()), 0);
        QVERIFY(!annotation.can_undo());
    }

    // Clearing without the pointer leaving first: the line is ended and cleared with the rest, so nothing
    // goes on placing into a removed line.
    void clearingEndsALineStillBeingPlaced() {
        const auto restore = qScopeGuard([] { get_tool_settings_manager()->reset_tool("arrow"); });
        get_tool_settings_manager()->update_settings("arrow", {{"draw_mode", "polyline"}});
        auto &annotation = start();
        annotation.select_tool("arrow");
        auto *view = annotation.view();
        auto *viewport = view->viewport();
        const auto place_line = [view, viewport](int y) {
            for (const QPoint node : {QPoint(110, y), QPoint(320, y)}) {
                send_mouse(viewport, QEvent::MouseButtonPress, node, Qt::LeftButton);
                send_mouse(viewport, QEvent::MouseButtonRelease, node, Qt::NoButton);
            }
            send_mouse(viewport, QEvent::MouseMove, QPoint(400, y + 70), Qt::NoButton);
            return view->tool_controller()->is_placing();
        };
        // The board's undoable clear.
        QVERIFY(place_line(230));
        annotation.clear_drawings();
        QVERIFY(!view->tool_controller()->is_placing());
        QCOMPARE(drawing_count(view), 0);
        send_mouse(viewport, QEvent::MouseMove, QPoint(420, 320), Qt::NoButton);
        QCOMPARE(drawing_count(view), 0);
        annotation.undo();
        QCOMPARE(drawing_count(view), 1);
        // The layer's own clear, which a recording starting over uses.
        QVERIFY(place_line(380));
        view->clear_all();
        QVERIFY(!view->tool_controller()->is_placing());
        send_mouse(viewport, QEvent::MouseMove, QPoint(420, 320), Qt::NoButton);
        QCOMPARE(drawing_count(view), 0);
        QVERIFY(!annotation.can_undo());
    }

    // The toolbar starts at the bottom centre, or where the last session left it.
    void toolbarStartsWhereItWasLeft() {
        auto *config = get_tool_settings_manager();
        auto &annotation = start();
        const QPoint home = annotation.toolbar()->pos();
        // Room to the left depends on the screen's width.
        const QPoint moved(home.x() / 2, home.y() - 300);
        annotation.toolbar()->move(moved);
        annotation.stop();
        QCOMPARE(config->get_app_setting("screen_annotation_toolbar_pos").toString(), QString("%1,%2").arg(moved.x()).arg(moved.y()));
        config->set_app_setting("screen_annotation_toolbar_position", "last");
        annotation.start();
        QCOMPARE(annotation.toolbar()->pos(), moved);
        annotation.stop();
        config->set_app_setting("screen_annotation_toolbar_position", "bottom");
        annotation.start();
        QCOMPARE(annotation.toolbar()->pos(), home);
        annotation.stop();
        config->set_app_setting("screen_annotation_toolbar_position", "last");
        // A place no screen has any more is brought back onto one.
        config->set_app_setting("screen_annotation_toolbar_pos", "-5000,-5000");
        annotation.start();
        QVERIFY(QGuiApplication::screenAt(annotation.toolbar()->geometry().center()));
        annotation.stop();
        config->set_app_setting("screen_annotation_toolbar_position", "bottom");
    }

    // The highlight lives on the hub's mouse events, so it works in pass-through: a disc around the
    // pointer, smaller while a button is held, and a ring for every press that is gone after a moment.
    void cursorHighlightShowsDiscAndRipples() {
#ifndef Q_OS_WIN
        QSKIP("the highlight hears the system's mouse events there, not the hub's");
#endif
        auto &annotation = start();
        QCOMPARE(annotation.mode(), Mode::PassThrough);
        annotation.set_cursor_highlight(true, false);
        auto *highlight = annotation.cursor_highlight();
        QVERIFY(highlight && highlight->enabled());
        QCOMPARE(stub_->native->mouse_watchers, QStringList{CursorHighlight::WATCHER});
        auto *view = annotation.view();
        const QPoint at = view->geometry().topLeft() + QPoint(400, 300);
        stub_->move_to(at);
        // Events cross threads queued; here they are delivered with the event loop.
        // It is already placed where the pointer was when it started.
        auto *light = view->pointer_light(false);
        QVERIFY(light && light->disc_visible());
        QTRY_COMPARE(light->disc_position(), QPointF(400, 300));
        QCOMPARE(light->ripple_count(), 0);
        QVERIFY(!light->disc_pressed());
        stub_->button(0, true, at);
        QTRY_COMPARE(light->ripple_count(), 1);
        QVERIFY(light->disc_pressed());
        // The right button adds its own ring; the disc stays small while any button is held.
        stub_->button(2, true, at);
        QTRY_COMPARE(light->ripple_count(), 2);
        stub_->button(0, false, at);
        QTRY_VERIFY(light->disc_pressed());
        stub_->button(2, false, at);
        QTRY_VERIFY(!light->disc_pressed());
        // Other buttons and other watchers' events make no ring.
        stub_->button(1, true, at);
        stub_->button(0, true, at, "someone else");
        QTest::qWait(50);
        QCOMPARE(light->ripple_count(), 2);
        stub_->button(1, false, at);
        // The rings run out by themselves, on a timer that stops with the last one.
        QTRY_COMPARE(light->ripple_count(), 0);
        // Not an annotation.
        QCOMPARE(drawing_count(view), 0);
        QVERIFY(!view->has_drawings());
        QVERIFY(!annotation.can_undo());
        // Off the screen the disc goes.
        stub_->move_to(view->geometry().bottomRight() + QPoint(50, 50));
        QTRY_VERIFY(!light->disc_visible());
        // Turning it off stops listening and takes the light off the layer.
        annotation.set_cursor_highlight(false, false);
        QVERIFY(stub_->native->mouse_watchers.isEmpty());
        QVERIFY(!view->pointer_light(false));
        QVERIFY(!annotation.toolbar()->highlight_btn->isChecked());
        stub_->button(0, true, at);
        QTest::qWait(50);
        QVERIFY2(!view->pointer_light(false), "a disabled highlight hears nothing");
    }

    // Another hook can keep the mouse events from ours: a live wallpaper does while the desktop has the
    // focus. The stub hub sends none here; the system's cursor location events still move the light.
    void cursorHighlightFollowsWithoutHookEvents() {
#ifndef Q_OS_WIN
        QSKIP("checks Windows window handles, input and process counters");
#else
        if (offscreen()) QSKIP("needs the real cursor");
        auto &annotation = start();
        annotation.set_cursor_highlight(true, false);
        auto *view = annotation.view();
        SetCursorPos(640, 610);
        QTRY_VERIFY(view->pointer_light(false) && view->pointer_light(false)->disc_position() == QPointF(640, 610));
        SetCursorPos(900, 700);
        QTRY_COMPARE(view->pointer_light(false)->disc_position(), QPointF(900, 700));
        annotation.set_cursor_highlight(false, false);
#endif
    }

    // A screenshot leaves the light out; the choice stays for the next session.
    void cursorHighlightStepsAsideForACapture() {
        auto *config = get_tool_settings_manager();
        auto &annotation = start();
        annotation.set_cursor_highlight(true);
        QVERIFY(annotation.cursor_highlight_enabled());
        annotation.prepare_for_capture();
        QVERIFY(!annotation.cursor_highlight_enabled());
        QVERIFY(!annotation.view()->pointer_light(false));
        QVERIFY(config->get_app_setting("screen_annotation_cursor_highlight", false).toBool());
        annotation.set_cursor_highlight(false);
    }

    void clearIsOneUndoStep() {
        auto &annotation = start();
        annotation.select_tool("pen");
        auto *view = annotation.view();
        draw_stroke(view);
        draw_stroke(view, QPoint(300, 300), QPoint(400, 320));
        annotation.clear_drawings();
        QCOMPARE(drawing_count(view), 0);
        annotation.undo();
        QCOMPARE(drawing_count(view), 2);
        annotation.redo();
        QCOMPARE(drawing_count(view), 0);
        annotation.undo();
        // Then the strokes in the order they were drawn.
        annotation.undo();
        QCOMPARE(drawing_count(view), 1);
        // Nothing to clear adds no step.
        annotation.undo();
        QVERIFY(!annotation.can_undo());
        annotation.clear_drawings();
        QVERIFY(!annotation.can_undo());
    }

    void hidingKeepsDrawings() {
        auto &annotation = start();
        auto *toolbar = annotation.toolbar();
        annotation.select_tool("pen");
        auto *view = annotation.view();
        draw_stroke(view);
        annotation.set_drawings_visible(false);
        QCOMPARE(annotation.mode(), Mode::Hidden);
        QVERIFY(!view->isVisible());
        QCOMPARE(drawing_count(view), 1);
        QVERIFY(toolbar->hide_btn->isChecked());
        QVERIFY(!toolbar->current_tool);
        toolbar->hide_btn->click();
        QCOMPARE(annotation.mode(), Mode::PassThrough);
        QVERIFY(view->isVisible());
        // Picking a tool while hidden shows the drawings again.
        annotation.set_drawings_visible(false);
        annotation.select_tool("rect");
        QCOMPARE(annotation.mode(), Mode::Drawing);
        QVERIFY(view->isVisible());
        QCOMPARE(drawing_count(view), 1);
    }

    // The layer follows the screens. Drawings keep their place on the desktop: those on a screen that is
    // unplugged wait off the desktop and are back with it, and a screen joining on the left moves none.
    void screensPluggedAndUnpluggedDuringSession() {
        if (!offscreen()) QSKIP("the offscreen platform changes its screens on request");
        get_tool_settings_manager()->update_settings("pen", {{"color", "#ff0000"}, {"stroke_width", 8}, {"opacity", 1.0}});
        auto &annotation = start();
        annotation.select_tool("pen");
        auto *view = annotation.view();
        QCOMPARE(view->geometry(), QRect(0, 0, 2304, 768));
        draw_stroke(view, QPoint(100, 100), QPoint(260, 100));
        draw_stroke(view, QPoint(1400, 100), QPoint(1560, 100));
        set_offscreen_screens({TWO_SCREENS[0]});
        QTRY_COMPARE(view->geometry(), TWO_SCREENS[0]);
        QCOMPARE(view->scene_obj()->sceneRect(), QRectF(TWO_SCREENS[0]));
        QCOMPARE(annotation.mode(), Mode::Drawing);
        QCOMPARE(drawing_count(view), 2);
        QVERIFY(QGuiApplication::screenAt(annotation.toolbar()->geometry().center()));
        // The steps stay too: the last one is the stroke off the desktop.
        annotation.undo();
        QCOMPARE(drawing_count(view), 1);
        annotation.redo();
        // Plugged back in, the screen has its drawing again and the tool goes on.
        set_offscreen_screens(TWO_SCREENS);
        QTRY_COMPARE(view->geometry(), QRect(0, 0, 2304, 768));
        QVERIFY(view->isVisible());
        QVERIFY(!view->passthrough());
        QCOMPARE(view->tool_controller()->current_tool_id(), QString("pen"));
        QVERIFY(layer_shows_red(view, QPoint(1480, 100)));
        // A resolution change resizes the layer.
        set_offscreen_screens({QRect(0, 0, 1600, 900), TWO_SCREENS[1].translated(320, 0)});
        QTRY_COMPARE(view->geometry(), QRect(0, 0, 2624, 900));
        QCOMPARE(view->scene_obj()->sceneRect(), QRectF(0, 0, 2624, 900));
        QCOMPARE(drawing_count(view), 2);
        check_consistent(annotation);
        // A screen to the left of the others: the layer grows left and the drawings stay put.
        set_offscreen_screens({TWO_SCREENS[0], TWO_SCREENS[1], QRect(-1024, 0, 1024, 768)});
        QTRY_COMPARE(view->geometry(), QRect(-1024, 0, 3328, 768));
        QCOMPARE(view->scene_obj()->sceneRect(), QRectF(-1024, 0, 3328, 768));
        QVERIFY(layer_shows_red(view, QPoint(180, 100)));
        QVERIFY(layer_shows_red(view, QPoint(1480, 100)));
        // Drawing there lands under the pointer.
        draw_stroke(view, on_layer(view, QPoint(-800, 200)), on_layer(view, QPoint(-640, 200)));
        QVERIFY(layer_shows_red(view, QPoint(-720, 200)));
        check_consistent(annotation);
        get_tool_settings_manager()->reset_tool("pen");
    }

    void randomOperationsKeepStateConsistent() {
        auto &annotation = start();
        QRandomGenerator rng(93);
        const QStringList tools = {"pen", "highlighter", "arrow", "number", "rect", "ellipse", "eraser", "text", "cursor", "mosaic"};
        const QStringList drawable = {"pen", "highlighter", "arrow", "number", "rect", "ellipse", "eraser"};
        for (int step = 0; step < 100; ++step) {
            switch (rng.bounded(11)) {
            case 0:
            case 1:
            case 2: annotation.select_tool(tools[rng.bounded(static_cast<int>(tools.size()))]); break;
            case 3: annotation.set_drawings_visible(annotation.mode() == Mode::Hidden); break;
            case 4:
            case 5:
                if (annotation.mode() == Mode::Drawing && drawable.contains(*annotation.toolbar()->current_tool)) {
                    const QPoint from(40 + rng.bounded(1600), 40 + rng.bounded(300));
                    draw_stroke(annotation.view(), from, from + QPoint(rng.bounded(-30, 120), rng.bounded(-30, 120)));
                }
                break;
            case 6: rng.bounded(2) ? annotation.undo() : annotation.redo(); break;
            case 7: annotation.clear_drawings(); break;
            case 8: annotation.prepare_for_capture(); break;
            case 9: annotation.toggle_board(); break;
            default:
                if (rng.bounded(3) == 0) {
                    annotation.stop();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    annotation.start();
                }
                break;
            }
            check_consistent(annotation);
            if (QTest::currentTestFailed()) qWarning("inconsistent after step %d", step);
            if (QTest::currentTestFailed()) return;
        }
    }

    // The session's keys: Esc ends drawing, undo, redo and delete act on the layer, the tool keys pick
    // tools, and none of them takes a key while a text is being edited.
    void sessionKeysDriveTheLayers() {
        auto &annotation = start();
        ScreenAnnotationShortcutHandler handler(&annotation);
        const auto press = [&](int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier, bool repeat = false) {
            QKeyEvent event(QEvent::KeyPress, key, modifiers, QString(), repeat);
            return handler.handle_key(&event);
        };
        annotation.select_tool("pen");
        auto *view = annotation.view();
        draw_stroke(view);
        QCOMPARE(drawing_count(view), 1);
        QVERIFY(press(Qt::Key_Z, Qt::ControlModifier));
        QCOMPARE(drawing_count(view), 0);
        QVERIFY(press(Qt::Key_Y, Qt::ControlModifier));
        QCOMPARE(drawing_count(view), 1);
        // Delete removes the selected drawing.
        QGraphicsItem *drawn = nullptr;
        for (auto *item : view->scene_obj()->items())
            if (!item->parentItem() && view->scene_obj()->is_drawing(item) && dynamic_cast<DrawingItemMixin *>(item)) drawn = item;
        QVERIFY(drawn);
        view->smart_edit_controller->select_item(drawn);
        QVERIFY(press(Qt::Key_Delete));
        QCOMPARE(drawing_count(view), 0);
        // A tool key picks the tool, unless it is only the key repeating.
        QVERIFY(press(Qt::Key_R));
        QCOMPARE(annotation.toolbar()->current_tool.value_or(QString()), QString("rect"));
        QVERIFY(press(Qt::Key_O, Qt::NoModifier, true));
        QCOMPARE(annotation.toolbar()->current_tool.value_or(QString()), QString("rect"));
        QVERIFY(press(Qt::Key_O));
        QCOMPARE(annotation.toolbar()->current_tool.value_or(QString()), QString("ellipse"));
        QVERIFY(!press(Qt::Key_F5));
        // The mouse buttons have no binding in a session.
        QMouseEvent click(QEvent::MouseButtonPress, QPointF(5, 5), QPointF(5, 5), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QVERIFY(!handler.handle_mouse(&click));
        // While a text is being edited the keys are the text's.
        annotation.select_tool("text");
        auto *text = new TextItem("", QPointF(150, 150), QFont(), Qt::red, false, true);
        view->scene()->addItem(text);
        // The scene gives its focus item the focus once its window is active; offscreen it never is.
        QEvent activate(QEvent::WindowActivate);
        QCoreApplication::sendEvent(view->scene(), &activate);
        QFocusEvent scene_focus(QEvent::FocusIn, Qt::OtherFocusReason);
        QCoreApplication::sendEvent(view->scene(), &scene_focus);
        text->setFocus();
        QVERIFY(view->is_text_editing());
        QVERIFY(!press(Qt::Key_Z, Qt::ControlModifier));
        QVERIFY(!press(Qt::Key_R));
        QVERIFY(view->is_text_editing());
        QVERIFY(press(Qt::Key_Escape));
        QCOMPARE(annotation.mode(), ScreenAnnotation::Mode::PassThrough);
        QVERIFY(!view->is_text_editing());
    }

    // Without Ctrl cross-tool selection, Ctrl still picks a pen stroke while the rectangle tool draws.
    // The paint panel and the wheel then restyle the stroke alone: neither the rectangle's nor the
    // pen's defaults change.
    void aStrokePickedWithTheRecordingRectToolKeepsTheToolsStyle() {
        const CrossToolSelection setting(false);
        auto *config = get_tool_settings_manager();
        const auto restore = qScopeGuard([config] {
            for (const char *tool : {"pen", "rect"}) config->reset_tool(tool);
        });
        config->update_settings("pen", {{"line_style", "solid"}});
        config->update_settings("rect", {{"color", "#FF0000"}, {"stroke_width", 3}, {"opacity", 1.0}, {"line_style", "solid"}});
        RecordingLayer recording;
        auto &toolbar = recording.toolbar;
        QVERIFY(toolbar.select_tool("rect"));
        const QColor red("#FF0000"), green("#00AA55"), blue("#1E5AFF");
        QCOMPARE(recording.ctx().stroke_width, 3.0);
        QPainterPath path(QPointF(100, 150));
        path.lineTo(300, 150);
        auto *stroke = recording.add(new StrokeItem(path, QPen(green, 5)));
        stroke->set_visual_opacity(0.4);
        recording.click(QPointF(200, 150), Qt::ControlModifier);
        QCOMPARE(recording.selection()->selected_item(), stroke);
        auto *paint = toolbar.paint_panel;
        QVERIFY(paint->isVisible());
        QVERIFY(!toolbar.shape_panel->isVisible());
        QVERIFY(!paint->mode_widget->isEnabled());
        QCOMPARE(paint->current_size, 5);
        QCOMPARE(paint->current_opacity, 102);
        QCOMPARE(paint->current_color.rgb(), green.rgb());

        paint->line_style_combo->setCurrentIndex(paint->line_style_combo->findData("dashed"));
        emit paint->color_changed(blue);
        paint->size_spin->setValue(8);
        recording.wheel(120);
        recording.wheel(-120, Qt::ControlModifier);
        QCOMPARE(stroke->get_line_style().value_or(QString()), QString("dashed"));
        QCOMPARE(stroke->get_color().value_or(QColor()).rgb(), blue.rgb());
        QCOMPARE(stroke->get_stroke_width().value_or(0), 9.0);
        QVERIFY(qAbs(stroke->get_visual_opacity().value_or(0) - 0.35) < 0.01);

        auto &ctx = recording.ctx();
        QCOMPARE(ctx.color.rgb(), red.rgb());
        QCOMPARE(ctx.stroke_width, 3.0);
        QCOMPARE(ctx.opacity, 1.0);
        auto *rect = config->get_tool_settings("rect");
        QCOMPARE(rect->get("line_style").toString(), QString("solid"));
        QCOMPARE(rect->get("color").toString().toUpper(), QString("#FF0000"));
        QCOMPARE(rect->get("stroke_width").toDouble(), 3.0);
        QCOMPARE(rect->get("opacity").toDouble(), 1.0);
        QCOMPARE(config->get_tool_settings("pen")->get("line_style").toString(), QString("solid"));

        recording.selection()->clear_selection();
        QVERIFY(toolbar.shape_panel->isVisible());
        QVERIFY(!paint->isVisible());
        QVERIFY(paint->mode_widget->isEnabled());
        QCOMPARE(toolbar.shape_panel->line_style(), QString("solid"));
        QCOMPARE(toolbar.shape_panel->current_size, 3);
        QCOMPARE(toolbar.shape_panel->current_color.rgb(), red.rgb());
    }

    // Switching to another program hands the mouse back; coming back changes nothing, and outside
    // drawing there is nothing to hand back.
    void leavingTheApplicationEndsDrawing() {
        auto &annotation = start();
        emit qGuiApp->applicationStateChanged(Qt::ApplicationInactive);
        QCOMPARE(annotation.mode(), ScreenAnnotation::Mode::PassThrough);
        annotation.select_tool("pen");
        emit qGuiApp->applicationStateChanged(Qt::ApplicationActive);
        QCOMPARE(annotation.mode(), ScreenAnnotation::Mode::Drawing);
        emit qGuiApp->applicationStateChanged(Qt::ApplicationInactive);
        QCOMPARE(annotation.mode(), ScreenAnnotation::Mode::PassThrough);
        check_consistent(annotation);
    }

    // Window styles and hit testing need real windows from here on.

    void passThroughLetsTheMouseThrough() {
#ifndef Q_OS_WIN
        QSKIP("checks Windows window handles, input and process counters");
#else
        if (offscreen()) QSKIP("needs real windows");
        QWidget below;
        below.setWindowFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
        below.setGeometry(QRect(QGuiApplication::primaryScreen()->geometry().center() - QPoint(100, 100), QSize(200, 200)));
        below.show();
        QVERIFY(QTest::qWaitForWindowExposed(&below));
        auto &annotation = start();
        const auto centre = below.geometry().center();
        const POINT point{centre.x(), centre.y()};
        auto *view = annotation.view();
        QVERIFY(ex_style(view) & WS_EX_LAYERED);
        QVERIFY(ex_style(view) & WS_EX_TRANSPARENT);
        const auto takes = [&point](QWidget *window) { return WindowFromPoint(point) == hwnd_of(window); };
        const auto taker = [&point] { return window_class(WindowFromPoint(point)); };
        QTRY_VERIFY2(takes(&below), qPrintable(taker()));
        annotation.select_tool("pen");
        QVERIFY(!(ex_style(view) & WS_EX_TRANSPARENT));
        // Drawing: the alpha 1 hit layer takes the point.
        QTRY_VERIFY2(takes(view), qPrintable(taker()));
        annotation.select_tool("cursor");
        QVERIFY(ex_style(view) & WS_EX_TRANSPARENT);
        QTRY_VERIFY2(takes(&below), qPrintable(taker()));
        // The toolbar never activates.
        QVERIFY(ex_style(annotation.toolbar()) & WS_EX_NOACTIVATE);
#endif
    }

    // The board covers this program's windows that are not kept on top and lies below the pins: they
    // show on it and take the mouse in pass-through, a tool draws over them, and a pin made while
    // drawing goes below the layers, which keep the keys.
    void pinsStayOnTheBoardUnderTheDrawings() {
#ifndef Q_OS_WIN
        QSKIP("checks Windows window handles, input and process counters");
#else
        if (offscreen()) QSKIP("needs real windows");
        const QRect area = QGuiApplication::primaryScreen()->geometry();
        QWidget plain;
        plain.setGeometry(QRect(area.topLeft() + QPoint(80, 80), QSize(240, 160)));
        plain.show();
        QVERIFY(QTest::qWaitForWindowExposed(&plain));
        QImage image(240, 160, QImage::Format_RGB32);
        image.fill(QColor(30, 90, 200));
        auto *pins = PinManager::instance();
        const QPoint pin_at = area.center() - QPoint(300, 80);
        QPointer<PinWindow> first = pins->create_pin(image, pin_at, get_tool_settings_manager());
        QVERIFY(QTest::qWaitForWindowExposed(first));
        auto &annotation = start();
        annotation.toolbar()->board_btn->click();
        QCOMPARE(annotation.mode(), Mode::Drawing);
        auto *view = annotation.view();
        auto *board = view->board_window();
        QVERIFY(board);
        QVERIFY(ex_style(board) & WS_EX_NOACTIVATE);
        QVERIFY(z_index(annotation.toolbar()) < z_index(view));
        QVERIFY(z_index(view) < z_index(first));
        QVERIFY(z_index(first) < z_index(board));
        QVERIFY(z_index(board) < z_index(&plain));
        // The hit layer darkens the pin by up to one level.
        const QPoint on_pin = first->geometry().center(), on_plain = plain.geometry().center();
        QTest::qWait(300);
        const auto [shot, shot_rect] = CaptureService().capture_all_screens();
        const QColor pin_pixel = pixel_at(shot, shot_rect, on_pin);
        QVERIFY2(std::abs(pin_pixel.red() - 30) <= 1 && std::abs(pin_pixel.green() - 90) <= 1 && std::abs(pin_pixel.blue() - 200) <= 1, qPrintable(pin_pixel.name()));
        const QColor plain_pixel = pixel_at(shot, shot_rect, on_plain);
        QVERIFY2(near_grey(plain_pixel, 255, 1), qPrintable(plain_pixel.name()));
        const auto root_at = [](const QPoint &at) { return GetAncestor(WindowFromPoint(POINT{at.x(), at.y()}), GA_ROOT); };
        annotation.select_tool("cursor");
        QTRY_VERIFY2(root_at(on_pin) == hwnd_of(first), qPrintable(window_class(root_at(on_pin))));
        QVERIFY2(root_at(on_plain) == hwnd_of(board), qPrintable(window_class(root_at(on_plain))));
        // A click on the board does not bring it above the pin.
        real_click(on_plain);
        QTest::qWait(200);
        QVERIFY(z_index(first) < z_index(board));
        annotation.select_tool("pen");
        QPointer<PinWindow> second = pins->create_pin(image, pin_at + QPoint(300, 0), get_tool_settings_manager());
        QVERIFY(z_index(view) < z_index(second));
        QVERIFY(z_index(second) < z_index(board));
        QTRY_VERIFY(annotation.owns_window(QWidget::find(reinterpret_cast<WId>(GetForegroundWindow()))));
        pins->close_all();
        annotation.stop();
#endif
    }

    void drawingGivesFocusBackToPreviousWindow() {
#ifndef Q_OS_WIN
        QSKIP("checks Windows window handles, input and process counters");
#else
        if (offscreen()) QSKIP("needs real windows");
        QWidget target;
        target.setWindowTitle("annotation focus target");
        target.setGeometry(200, 200, 320, 200);
        target.show();
        QVERIFY(QTest::qWaitForWindowExposed(&target));
        QVERIFY(bring_to_front(&target));
        auto &annotation = start();
        QTest::qWait(100);
        QVERIFY2(GetForegroundWindow() == hwnd_of(&target), qPrintable(window_class(GetForegroundWindow())));
        annotation.select_tool("pen");
        QTRY_VERIFY(annotation.owns_window(QWidget::find(reinterpret_cast<WId>(GetForegroundWindow()))));
        QTRY_VERIFY(annotation.owns_window(QApplication::activeWindow()));
        // Esc through the shortcut chain.
        QTest::keyClick(QApplication::activeWindow(), Qt::Key_Escape);
        QCOMPARE(annotation.mode(), Mode::PassThrough);
        QTRY_VERIFY2(GetForegroundWindow() == hwnd_of(&target), qPrintable(window_class(GetForegroundWindow())));
        // The pointer button and switching tools on the way.
        annotation.select_tool("rect");
        QTRY_VERIFY(annotation.owns_window(QWidget::find(reinterpret_cast<WId>(GetForegroundWindow()))));
        annotation.select_tool("arrow");
        annotation.toolbar()->pointer_btn->click();
        QTRY_VERIFY2(GetForegroundWindow() == hwnd_of(&target), qPrintable(window_class(GetForegroundWindow())));
        // Leaving the session from drawing as well.
        annotation.select_tool("pen");
        QTRY_VERIFY(annotation.owns_window(QWidget::find(reinterpret_cast<WId>(GetForegroundWindow()))));
        annotation.stop();
        QTRY_VERIFY2(GetForegroundWindow() == hwnd_of(&target), qPrintable(window_class(GetForegroundWindow())));
#endif
    }

    // While drawing, the toolbar and its panel stay above the layers and take real clicks, also after
    // a stroke: a layer that activates itself or is pressed comes to the top of the topmost windows.
    void toolbarTakesClicksWhileDrawing() {
#ifndef Q_OS_WIN
        QSKIP("checks Windows window handles, input and process counters");
#else
        if (offscreen()) QSKIP("needs real windows");
        auto &annotation = start();
        auto *toolbar = annotation.toolbar();
        const auto click = [](QWidget *button) {
            const QPoint at = button->mapToGlobal(button->rect().center());
            real_click(at);
            return at;
        };
        const auto window_at = [](const QPoint &at) { return GetAncestor(WindowFromPoint(POINT{at.x(), at.y()}), GA_ROOT); };
        QTest::qWait(200);
        click(toolbar->pen_btn);
        QTRY_COMPARE(annotation.mode(), Mode::Drawing);
        QTest::qWait(300);
        for (auto *button : {toolbar->rect_btn, toolbar->highlighter_btn}) {
            const QPoint at = button->mapToGlobal(button->rect().center());
            QVERIFY2(window_at(at) == hwnd_of(toolbar), qPrintable(window_class(window_at(at))));
            click(button);
            QTest::qWait(300);
        }
        QCOMPARE(toolbar->current_tool.value_or(QString()), QString("highlighter"));
        // A stroke on the layer, then the toolbar and the highlighter's panel again.
        auto *view = annotation.view();
        auto *screen = QGuiApplication::screenAt(toolbar->geometry().center());
        QVERIFY(screen);
        const QPoint from = screen->geometry().center() - QPoint(200, 100);
        SetCursorPos(from.x(), from.y());
        INPUT down = {};
        down.type = INPUT_MOUSE;
        down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        SendInput(1, &down, sizeof(INPUT));
        for (int i = 1; i <= 10; ++i) {
            SetCursorPos(from.x() + i * 20, from.y());
            QTest::qWait(10);
        }
        INPUT up = {};
        up.type = INPUT_MOUSE;
        up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &up, sizeof(INPUT));
        QTRY_COMPARE(drawing_count(view), 1);
        QTest::qWait(200);
        auto *panel = toolbar->paint_panel;
        QVERIFY(panel->isVisible());
        const QPoint mode_at = panel->rect_btn->mapToGlobal(panel->rect_btn->rect().center());
        QVERIFY2(window_at(mode_at) == hwnd_of(panel), qPrintable(window_class(window_at(mode_at))));
        click(panel->rect_btn);
        QTRY_COMPARE(get_tool_settings_manager()->get_tool_settings("highlighter")->get("draw_mode").toString(), QString("rect"));
        const QPoint pointer_at = toolbar->pointer_btn->mapToGlobal(toolbar->pointer_btn->rect().center());
        QVERIFY2(window_at(pointer_at) == hwnd_of(toolbar), qPrintable(window_class(window_at(pointer_at))));
        click(toolbar->pointer_btn);
        QTRY_COMPARE(annotation.mode(), Mode::PassThrough);
        annotation.stop();
        get_tool_settings_manager()->reset_tool("highlighter");
#endif
    }

    void captureTakesDrawingsWithoutHitLayerOrToolbar() {
        if (offscreen()) QSKIP("needs real windows");
        auto *config = get_tool_settings_manager();
        config->update_settings("pen", {{"color", "#ff0000"}, {"stroke_width", 8}, {"opacity", 1.0}});
        auto *screen = QGuiApplication::primaryScreen();
        // Mid grey: the alpha 1 hit layer darkens it by at most one level, and anything opaque shows.
        QWidget backdrop;
        // Topmost so no other window shows through; the layers are shown later and go above it.
        backdrop.setWindowFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
        backdrop.setStyleSheet("background: #808080;");
        backdrop.setGeometry(screen->geometry());
        backdrop.show();
        QVERIFY(QTest::qWaitForWindowExposed(&backdrop));
        auto &annotation = start();
        annotation.select_tool("pen");
        auto *view = annotation.view();
        const QRect area = screen->geometry();
        const QPoint from = on_layer(view, area.topLeft() + QPoint(area.width() / 4, area.height() / 3));
        const QPoint to = on_layer(view, area.topLeft() + QPoint(area.width() / 2, area.height() / 3));
        draw_stroke(view, from, to);
        QTest::qWait(300);
        const QPoint on_stroke = view->mapToGlobal((from + to) / 2);
        const QPoint off_stroke = area.topLeft() + QPoint(area.width() / 3, area.height() / 2);
        const QPoint on_toolbar = annotation.toolbar()->mapToGlobal(annotation.toolbar()->rect().center());
        // While drawing the hit layer darkens the screen by up to one level, so the exact check below can fail.
        const auto [drawing_image, drawing_rect] = CaptureService().capture_all_screens();
        const QColor drawing_off = pixel_at(drawing_image, drawing_rect, off_stroke);
        QVERIFY2(drawing_off.red() >= 127 && drawing_off.red() <= 128 && drawing_off.green() == drawing_off.red(), qPrintable(drawing_off.name()));
        annotation.prepare_for_capture();
        const auto [image, rect] = CaptureService().capture_all_screens();
        const auto stroke = pixel_at(image, rect, on_stroke);
        QVERIFY2(stroke.red() > 200 && stroke.green() < 60 && stroke.blue() < 60, qPrintable(stroke.name()));
        QCOMPARE(pixel_at(image, rect, off_stroke), QColor(128, 128, 128));
        // The toolbar is left out of captures.
        QCOMPARE(pixel_at(image, rect, on_toolbar), QColor(128, 128, 128));
        config->reset_tool("pen");
    }

    // GIF and MP4 recordings capture the screen like screenshots do: the drawings are in the frames, the
    // toolbar is not, even when it sits inside the recorded area.
    void recordingsTakeDrawingsWithoutToolbar() {
#ifndef Q_OS_WIN
        QSKIP("checks Windows window handles, input and process counters");
#else
        if (offscreen()) QSKIP("needs real windows");
        auto *config = get_tool_settings_manager();
        config->update_settings("pen", {{"color", "#ff0000"}, {"stroke_width", 8}, {"opacity", 1.0}});
        auto *screen = QGuiApplication::primaryScreen();
        QWidget backdrop;
        // Topmost so no other window shows through; the layers are shown later and go above it.
        backdrop.setWindowFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
        backdrop.setStyleSheet("background: #808080;");
        backdrop.setGeometry(screen->geometry());
        backdrop.show();
        QVERIFY(QTest::qWaitForWindowExposed(&backdrop));
        auto &annotation = start();
        annotation.select_tool("pen");
        auto *view = annotation.view();
        const QRect area = screen->geometry();
        const QPoint from = on_layer(view, area.topLeft() + QPoint(area.width() / 4, area.height() / 3));
        const QPoint to = on_layer(view, area.topLeft() + QPoint(area.width() / 2, area.height() / 3));
        draw_stroke(view, from, to);
        // The MP4 frame is 768 x 512: the decoder pads rows and columns to multiples of 16. It fits on a screen of 1024 x 768.
        const QRect region(view->mapToGlobal(from) - QPoint(96, 128), QSize(770, 514));
        auto *toolbar = annotation.toolbar();
        toolbar->move(region.topLeft() + QPoint(40, 320));
        annotation.prepare_for_capture();
        SetCursorPos(area.right(), area.bottom());
        QTest::qWait(300);
        QVERIFY(region.contains(toolbar->geometry()));
        const QPoint on_stroke = view->mapToGlobal((from + to) / 2) - region.topLeft();
        const QPoint off_stroke = QPoint(region.width() - 60, 150);
        const QPoint on_toolbar = toolbar->geometry().center() - region.topLeft();
        // origin: where the frame's top-left pixel is in the region.
        const auto check = [&](const QImage &frame, const QPoint &origin, const char *what) {
            QVERIFY2(!frame.isNull(), what);
            const QColor stroke = frame.pixelColor(on_stroke - origin), background = frame.pixelColor(off_stroke - origin);
            const QColor under_toolbar = frame.pixelColor(on_toolbar - origin);
            QVERIFY2(is_red(stroke), qPrintable(QString("%1 stroke %2").arg(what, stroke.name())));
            QVERIFY2(near_grey(background, 128, 10), qPrintable(QString("%1 background %2").arg(what, background.name())));
            QVERIFY2(near_grey(under_toolbar, 128, 10), qPrintable(QString("%1 toolbar %2").arg(what, under_toolbar.name())));
        };

        FrameRecorder gif;
        gif.set_fps(15);
        gif.set_rect(region);
        gif.start();
        QTest::qWait(600);
        gif.stop();
        auto store = gif.store();
        QVERIFY(store && store->frame_count() > 0);
        const QByteArray rgb = store->get_frame_rgb(store->frame_count() - 1);
        check(QImage(reinterpret_cast<const uchar *>(rgb.constData()), store->width(), store->height(), store->width() * 3, QImage::Format_RGB888).copy(),
              QPoint(0, 0), "gif");
        if (QTest::currentTestFailed()) return;
        const auto released = gif.release();
        if (released.valid()) released.wait();

        QTemporaryDir dir;
        const QString output = dir.filePath("annotation.mp4");
        VideoRecorder mp4(nullptr, {QStringLiteral(JIETUBA_APP_PATH), "--video-recorder-worker"});
        QSignalSpy ready(&mp4, &VideoRecorder::ready);
        QSignalSpy failed(&mp4, &VideoRecorder::failed);
        QSignalSpy finished(&mp4, &VideoRecorder::finished);
        RecordingOptions options;
        options.system_audio = false;
        options.cursor = false;
        QVERIFY(mp4.start(region, output, options));
        QVERIFY(ready.wait(30000) || !failed.isEmpty());
        if (!failed.isEmpty() && failed.at(0).at(0).toString() == "capture") QSKIP("No capture device here.");
        QVERIFY2(failed.isEmpty(), qPrintable(failed.isEmpty() ? QString() : failed.at(0).at(1).toString()));
        QTest::qWait(800);
        mp4.stop();
        QVERIFY(finished.wait(30000));
        QVERIFY2(failed.isEmpty(), qPrintable(failed.isEmpty() ? QString() : failed.at(0).at(1).toString()));
        // The MP4 path leaves out a one pixel border and a trailing odd pixel.
        const QImage video = last_video_frame(output);
        QCOMPARE(video.size(), QSize((region.width() - 2) & ~1, (region.height() - 2) & ~1));
        check(video, QPoint(1, 1), "mp4");
        if (QTest::currentTestFailed()) return;
        config->reset_tool("pen");
#endif
    }

    void startStopCyclesReleaseHandlesAndMemory() {
#ifndef Q_OS_WIN
        QSKIP("checks Windows window handles, input and process counters");
#else
        if (offscreen()) QSKIP("GDI and USER objects need real windows");
        StubHub stub(CursorHighlight::WATCHER);
        const auto cycle = [&stub](bool with_tools) {
            {
                ScreenAnnotation annotation;
                annotation.cursor_highlight()->set_hub(stub.hub.get());
                annotation.start();
                annotation.set_drawings_visible(false);
                annotation.set_drawings_visible(true);
                annotation.clear_drawings();
                if (with_tools) {
                    annotation.select_tool("pen");
                    draw_stroke(annotation.view());
                    annotation.toggle_board();
                    annotation.set_cursor_highlight(true, false);
                    annotation.cursor_highlight()->on_pointer(QPoint(60, 60));
                    annotation.select_tool("text");
                    annotation.select_tool("cursor");
                }
                annotation.stop();
            }
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QCoreApplication::processEvents();
            // Qt caches the icons and style parts it draws under the key of the pixmap or palette they
            // come from. Each session's widgets have new ones, so their entries are never found again and
            // stay until the cache's limit pushes them out: bounded, but only after thousands of sessions.
            QPixmapCache::clear();
            return process_counters();
        };
        // Sessions that allocate the same leave the heap within about 150 KB of each other.
        constexpr SIZE_T heap_allowance = 512 * 1024;
        // Windows, toolbar, panels and scenes: flat from the tenth session to the twentieth.
        std::vector<ProcessCounters> plain;
        for (int i = 1; i <= 20; ++i) {
            const auto counters = cycle(false);
            if (i == 1 || i == 10 || i == 20) plain.push_back(counters);
        }
        qInfo("without tool cursors: GDI %lu/%lu/%lu USER %lu/%lu/%lu heap KB %llu/%llu/%llu", plain[0].gdi, plain[1].gdi, plain[2].gdi, plain[0].user,
              plain[1].user, plain[2].user, static_cast<unsigned long long>(plain[0].heap_bytes / 1024),
              static_cast<unsigned long long>(plain[1].heap_bytes / 1024), static_cast<unsigned long long>(plain[2].heap_bytes / 1024));
        QVERIFY(plain[2].gdi <= plain[1].gdi);
        QVERIFY(plain[2].user <= plain[1].user);
        // A layer left behind keeps two USER objects (checked above; a hidden window has given back its
        // backing store).
        QVERIFY(plain[2].heap_bytes <= plain[1].heap_bytes + heap_allowance);
        // Every drawing tool cursor is a new pixmap cursor, which Qt keeps until it holds 50 and then drops
        // those not in use (QTBUG-43515): bounded, so the second fifty sessions peak no higher than the first.
        DWORD first_gdi = 0, first_user = 0, second_gdi = 0, second_user = 0;
        SIZE_T fiftieth = 0, last = 0;
        for (int i = 1; i <= 100; ++i) {
            const auto counters = cycle(true);
            auto &gdi = i <= 50 ? first_gdi : second_gdi;
            auto &user = i <= 50 ? first_user : second_user;
            gdi = std::max(gdi, counters.gdi);
            user = std::max(user, counters.user);
            if (i == 50) fiftieth = counters.heap_bytes;
            if (i == 100) last = counters.heap_bytes;
        }
        qInfo("with tool cursors, peak of sessions 1-50 / 51-100: GDI %lu/%lu USER %lu/%lu heap KB at 50/100 %llu/%llu", first_gdi, second_gdi, first_user,
              second_user, static_cast<unsigned long long>(fiftieth / 1024), static_cast<unsigned long long>(last / 1024));
        QVERIFY(second_gdi <= first_gdi + 3);
        QVERIFY(second_user <= first_user + 1);
        QVERIFY(last <= fiftieth + heap_allowance);
#endif
    }
};

int main(int argc, char **argv) {
    // The offscreen run gets two screens side by side, so the per-screen layers are tested without monitors.
    // Beside the working directory: platform options are separated by colons, so the path given
    // to the platform is relative and carries no drive letter.
    QTemporaryDir config_dir(QDir::current().filePath("annotation-screens-XXXXXX"));
    bool platform_given = false;
    for (int i = 1; i < argc; ++i) platform_given = platform_given || QByteArray(argv[i]) == "-platform";
    if (!platform_given && qgetenv("QT_QPA_PLATFORM") == "offscreen") {
        const QString path = config_dir.filePath("screens.json");
        QFile file(path);
        if (file.open(QIODevice::WriteOnly)) file.write(QJsonDocument(offscreen_config(TWO_SCREENS)).toJson());
        file.close();
        qputenv("QT_QPA_PLATFORM", ("offscreen:configfile=" + QDir::current().relativeFilePath(path)).toLocal8Bit());
    }
    QApplication app(argc, argv);
    ScreenAnnotationTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "test_screen_annotation.moc"
