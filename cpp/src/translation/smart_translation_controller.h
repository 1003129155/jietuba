#pragma once
#include "core/shortcut_manager.h"
#include <QElapsedTimer>
#include <QObject>
#include <QPoint>
#include <functional>
#include <memory>

namespace jietuba {
class ToolSettingsManager;
#ifdef Q_OS_MACOS
namespace mac {
class PasteboardSnapshot;
}
#endif

// What to do with the answer of the accessibility query for the selection.
enum class SelectionStep { Translate, Copy, GiveUp };
SelectionStep selection_step(bool secure_field, const QString &selected_text);

// Where a wait for the copy shortcut stands: nothing written yet keeps waiting until the limit; a write
// without text is given a moment, as programs empty the clipboard before they fill it. The limit keeps a
// probe with nothing selected under a second; a copy that comes later is still undone until COPY_WATCH_MS.
enum class CopyState { Waiting, Text, NotText, Nothing };
constexpr int COPY_LIMIT_MS = 400;
constexpr int COPY_WATCH_MS = 2000;
constexpr int COPY_SETTLE_MS = 150;
CopyState copy_state(bool written, bool has_text, int elapsed_ms, int since_written_ms);

// One-hotkey selected-text probe: sends a copy shortcut, then routes the copied text
// to the compact popup's translation mode, or opens its input mode when nothing
// usable arrives. On macOS it asks the focused element first, copies only when that
// says nothing, and puts the clipboard back.
class SmartTranslationController : public QObject, public SelectionTranslator {
    Q_OBJECT
public:
    static constexpr int COPY_DELAY_MS = 55;
    static constexpr int FALLBACK_READ_DELAY_MS = 120;
    static constexpr int PROBE_TIMEOUT_MS = 500;
    explicit SmartTranslationController(QObject *parent = nullptr);
    ~SmartTranslationController() override;
    bool probe_active() const { return probe_active_; }
    // Begins one non-blocking selection probe.
    void trigger();
    // The hotkey callback, recognizable by handlers that own a selection.
    SelectionTranslationHotkey hotkey() { return SelectionTranslationHotkey{this, [this] { trigger(); }}; }
    // Translates text from a caller owning its selection (self-drawn text layers the
    // clipboard shortcut cannot reach). Cancels any probe in flight.
    void translate_selection(const QString &text) override;
    // Consumes only the clipboard event belonging to an active probe.
    void on_clipboard_item(const QString &content_type, const QString &content);
    // Whether the shared clipboard history event stream is active; set by the
    // application. Unset means no monitoring, so the clipboard is read once instead.
    std::function<bool()> clipboard_monitor_available;

private:
    void dispatch_copy(int token);
    void read_clipboard_fallback(int token);
    // Sends Ctrl+Insert, the alternate copy shortcut, which does not raise SIGINT in consoles.
    static void send_copy_shortcut();
    void on_timeout(int token);
    bool is_current(int token) const { return probe_active_ && token == probe_token_; }
    QVariantMap translation_params() const;
    void open_compact(const QString &text);
    void open_compact_input(int token, const QString &reason);

    ToolSettingsManager *config_;
    bool probe_active_ = false;
    bool copy_dispatched_ = false;
    int probe_token_ = 0;
    QPoint cursor_position_;
#ifdef Q_OS_MACOS
    void query_selection(int token);
    void copy_when_released(int token);
    void await_copy(int token, std::shared_ptr<mac::PasteboardSnapshot> snapshot, QElapsedTimer since_copy, int written_at_ms);
    void undo_late_copy(int copy, std::shared_ptr<mac::PasteboardSnapshot> snapshot, QElapsedTimer since_copy);
    void log_step(const char *step) const;
    // From the copy shortcut until its wait is over.
    bool copy_pending_ = false;
    bool permission_explained_ = false;
    int copy_count_ = 0;
    QElapsedTimer probe_clock_;
#endif
};
}
