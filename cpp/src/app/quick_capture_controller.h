#pragma once
#include "barcode/reader.h"
#include <QEventLoopLocker>
#include <QImage>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QStringList>
#include <QThread>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// Global mouse shortcuts: drag a selection with modifiers held while the desktop stays
// live; on release the region is captured and the bound action runs.
namespace jietuba {
class MainApp;
class QuickCaptureInput;
class QuickCaptureOverlay;
class SystemCursor;
class Toast;
class ToolSettingsManager;

// Quick capture has no canvas of its own to display an overlay.
void translate_quick_capture(const QImage &image, const QPoint &position, ToolSettingsManager *config);

// The physical-pixel desktop: Qt scaling is off, so capture coordinates are physical.
QRect desktop_bounds();
// The overlay is hidden on the GUI thread; the worker waits one composition so the frame
// is not captured.
void flush_desktop();
// The full-screen capture hotkey's success sound; tests replace it so nothing sounds.
void set_capture_sound_for_test(std::function<void()> player);
// The shutter sound as a WAV file.
QByteArray capture_sound_wave();

class QuickCaptureWorker : public QThread {
    Q_OBJECT
public:
    QuickCaptureWorker(const QRect &region, const QString &action, QObject *parent = nullptr) : QThread(parent), region(region), action(action) {}
    QRect region;
    QString action;
    bool include_cursor = false;
    // Plays the success sound once the screen is taken, before the image is handed over.
    bool sound = false;
    // From the full-screen hotkey, whose message switch applies.
    bool full_screen = false;
    std::shared_ptr<SystemCursor> cursor;
    // Written by the worker before captured is emitted; read on the GUI thread after.
    std::vector<DecodedCode> codes;
signals:
    void captured(const QImage &image, const QRectF &bounds);
    void failed(const QString &message);
protected:
    void run() override;
private:
    // The application lives until the capture is delivered; the worker is deleted on the GUI thread after that.
    QEventLoopLocker hold_;
};

// Holds the input hook, one transparent overlay and at most one capture thread.
class QuickCaptureController : public QObject {
    Q_OBJECT
public:
    explicit QuickCaptureController(MainApp *main_app);
    bool busy() const { return active_.has_value() || worker_ != nullptr; }
    // Applies the saved settings, including the tray's "disable global hotkeys".
    void refresh();
    void suspend();
    // From queueing a normal capture until its window exists, mouse shortcuts do nothing.
    void set_capture_pending(bool pending);
    // Called when a capture is queued and when sessions start or end. The only
    // application-modal window is the welcome wizard, during which this is suspended.
    void sync_input_availability();
    void cancel();
    void close();
    // A capture of region with nothing dragged (the command line's --full and --region, the full-screen hotkey).
    // Takes the actions of capture_request_actions(), copy_save, which copies and always saves, and copy_only,
    // which never saves: quick save writes the file only, and recording opens the capture over region to record
    // it; ignored while busy or blocked. full_screen adds the full-screen hotkey's sound and message, and its pin
    // is not auto-saved.
    void capture_area(const QRect &region, const QString &action, bool full_screen = false);
    MainApp *main_app;
    QuickCaptureInput *input;
    QuickCaptureOverlay *overlay = nullptr;
private:
    bool blocked() const;
    void on_input(const QString &kind, int token, int x, int y);
    void on_moved(int token);
    bool hide_selection();
    // Requested once the capture thread has exited; a new drag or a normal capture
    // postpones it through the shared busy check.
    void schedule_working_set_trim();
    void capture(const QRect &region);
    void deliver(const QImage &screen_image, const QRectF &bounds);
    void open_normal_capture(const QImage &image, const QRectF &bounds, std::shared_ptr<SystemCursor> cursor, const QRect &region,
                             const QString &action_after_selection = {});
    // Into the save folder without asking, as the toolbar's quick save.
    // original is the capture before the watermark, null when none was added.
    // Saves in the background. Only a full-screen save with its message switched on reports success, in the
    // corner of region's screen; a failure is reported by the save.
    void quick_save(const QImage &image, const QImage &original, bool full_screen, const QRect &region);
    void worker_finished(QuickCaptureWorker *worker);
    void on_failure(const QString &message, bool full_screen = false);

    std::optional<int> active_;
    QuickCaptureWorker *worker_ = nullptr;
    bool result_valid_ = false;
    bool closed_ = false;
    bool enabled_ = false;
    std::vector<std::pair<std::pair<QStringList, QString>, QString>> actions_;
    QString active_action_;
    bool active_full_screen_ = false;
    // The last capture's message; closed before the next capture so it is not taken with it.
    QPointer<Toast> capture_toast_;
    QPoint start_;
    QRect bounds_;
    bool capture_pending_ = false;
};
}
