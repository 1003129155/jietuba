#include "translation/smart_translation_controller.h"
#include "core/input_engine.h"
#include "core/logger.h"
#include "settings/tool_settings.h"
#include "translation/translation_manager.h"
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QTimer>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef Q_OS_MACOS
#include "core/background_tasks.h"
#include "core/mac_front_app.h"
#include "core/permissions.h"
#include "translation/mac_selection.h"
#include <QPointer>
#endif

namespace jietuba {
namespace {
int char_count(const QString &text) { return static_cast<int>(text.toUcs4().size()); }
#ifdef Q_OS_MACOS
constexpr int POLL_MS = 20;
// How long the hotkey's modifiers may stay down before the probe gives up.
constexpr int RELEASE_LIMIT_MS = 2000;
#endif
}

SelectionStep selection_step(bool secure_field, const QString &selected_text) {
    if (secure_field) return SelectionStep::GiveUp;
    return selected_text.trimmed().isEmpty() ? SelectionStep::Copy : SelectionStep::Translate;
}

CopyState copy_state(bool written, bool has_text, int elapsed_ms, int since_written_ms) {
    if (!written) return elapsed_ms < COPY_LIMIT_MS ? CopyState::Waiting : CopyState::Nothing;
    if (has_text) return CopyState::Text;
    return since_written_ms < COPY_SETTLE_MS ? CopyState::Waiting : CopyState::NotText;
}

SmartTranslationController::SmartTranslationController(QObject *parent) : QObject(parent), config_(get_tool_settings_manager()) {}

SmartTranslationController::~SmartTranslationController() = default;

void SmartTranslationController::trigger() {
#ifdef Q_OS_MACOS
    // The clipboard of a copy still under way is not to be taken for the user's.
    if (copy_pending_) return;
    probe_clock_.start();
#endif
    probe_token_ += 1;
    const int token = probe_token_;
    probe_active_ = true;
    copy_dispatched_ = false;
    cursor_position_ = QCursor::pos();
    log_debug(T("智能翻译探测开始: token={token}", {{"token", token}}), "Translation");
#ifdef Q_OS_MACOS
    if (permissions::allowed(permissions::Kind::Accessibility)) {
        query_selection(token);
        return;
    }
    // Typing needs no permission; the explanation is shown once.
    if (!permission_explained_) {
        permission_explained_ = true;
        permissions::ensure(permissions::Kind::Accessibility);
    }
    open_compact_input(token, "permission");
#else
    QTimer::singleShot(COPY_DELAY_MS, this, [this, token] { dispatch_copy(token); });
    QTimer::singleShot(PROBE_TIMEOUT_MS, this, [this, token] { on_timeout(token); });
#endif
}

#ifdef Q_OS_MACOS
void SmartTranslationController::query_selection(int token) {
    const auto process = static_cast<qint64>(mac::front_application());
    const QPointer<SmartTranslationController> self(this);
    try {
        background_tasks::start_thread([self, token, process] {
            const auto selection = mac::focused_selection(process);
            QMetaObject::invokeMethod(qApp, [self, token, selection] {
                if (!self || !self->is_current(token)) return;
                self->log_step("accessibility answered");
                switch (selection_step(selection.secure, selection.text)) {
                case SelectionStep::GiveUp: self->open_compact_input(token, "secure-field"); return;
                case SelectionStep::Copy: self->copy_when_released(token); return;
                case SelectionStep::Translate: break;
                }
                const auto text = selection.text.trimmed();
                self->probe_active_ = false;
                log_debug(T("智能翻译获取文本成功: {char_count} 字符", {{"char_count", char_count(text)}}), "Translation");
                self->open_compact(text);
                self->log_step("popup shown");
            }, Qt::QueuedConnection);
        }, "selection-query");
    } catch (const std::exception &error) {
        log_exception(error, T("智能翻译探测"));
        open_compact_input(token, "busy");
    }
}

void SmartTranslationController::copy_when_released(int token) {
    if (!is_current(token)) return;
    // Held modifiers would turn the copy shortcut into another one.
    if (mac::modifiers_held()) {
        if (probe_clock_.hasExpired(RELEASE_LIMIT_MS)) open_compact_input(token, "modifiers-held");
        else QTimer::singleShot(POLL_MS, this, [this, token] { copy_when_released(token); });
        return;
    }
    log_step("modifiers released");
    auto snapshot = std::make_shared<mac::PasteboardSnapshot>();
    copy_pending_ = true;
    ++copy_count_;
    QElapsedTimer since_copy;
    since_copy.start();
    mac::post_command_key(u'c');
    await_copy(token, std::move(snapshot), since_copy, -1);
}

void SmartTranslationController::await_copy(int token, std::shared_ptr<mac::PasteboardSnapshot> snapshot, QElapsedTimer since_copy, int written_at_ms) {
    const int elapsed_ms = static_cast<int>(since_copy.elapsed());
    const bool written = snapshot->changed();
    if (written && written_at_ms < 0) written_at_ms = elapsed_ms;
    const QString text = written ? snapshot->text().trimmed() : QString();
    const CopyState state = copy_state(written, !text.isEmpty(), elapsed_ms, written ? elapsed_ms - written_at_ms : 0);
    if (state == CopyState::Waiting) {
        QTimer::singleShot(POLL_MS, this, [this, token, snapshot, since_copy, written_at_ms] { await_copy(token, snapshot, since_copy, written_at_ms); });
        return;
    }
    copy_pending_ = false;
    if (written) snapshot->restore();
    else undo_late_copy(copy_count_, snapshot, since_copy);
    log_step(written ? "clipboard written" : "clipboard unchanged");
    if (!is_current(token)) return;
    if (state != CopyState::Text) {
        open_compact_input(token, state == CopyState::NotText ? "non-text" : "timeout");
        log_step("popup shown");
        return;
    }
    probe_active_ = false;
    log_debug(T("智能翻译获取文本成功: {char_count} 字符", {{"char_count", char_count(text)}}), "Translation");
    open_compact(text);
    log_step("popup shown");
}

void SmartTranslationController::undo_late_copy(int copy, std::shared_ptr<mac::PasteboardSnapshot> snapshot, QElapsedTimer since_copy) {
    // A later probe's copy is its own to handle.
    if (copy != copy_count_) return;
    if (snapshot->changed()) snapshot->restore();
    else if (!since_copy.hasExpired(COPY_WATCH_MS))
        QTimer::singleShot(POLL_MS, this, [this, copy, snapshot, since_copy] { undo_late_copy(copy, snapshot, since_copy); });
}

void SmartTranslationController::log_step(const char *step) const {
    log_debug(QString("Selection probe: %1 at %2 ms").arg(step).arg(probe_clock_.elapsed()), "Translation");
}
#endif

void SmartTranslationController::translate_selection(const QString &raw_text) {
    const auto text = raw_text.trimmed();
    if (text.isEmpty()) return;
    probe_token_ += 1;
    probe_active_ = false;
    copy_dispatched_ = false;
    cursor_position_ = QCursor::pos();
    log_debug(T("外部选区直接翻译: {char_count} 字符", {{"char_count", char_count(text)}}), "Translation");
    open_compact(text);
}

void SmartTranslationController::dispatch_copy(int token) {
    if (!is_current(token)) return;
    copy_dispatched_ = true;
    send_copy_shortcut();
    if (!(clipboard_monitor_available && clipboard_monitor_available()))
        QTimer::singleShot(FALLBACK_READ_DELAY_MS, this, [this, token] { read_clipboard_fallback(token); });
}

void SmartTranslationController::read_clipboard_fallback(int token) {
    // Reads once when clipboard history monitoring is intentionally unavailable.
    if (!is_current(token)) return;
    const auto text = QApplication::clipboard()->text().trimmed();
    if (!text.isEmpty()) {
        probe_active_ = false;
        log_debug(T("剪贴板监听未启用，直接读取当前文本: {char_count} 字符", {{"char_count", char_count(text)}}), "Translation");
        open_compact(text);
        return;
    }
    open_compact_input(token, "empty-clipboard");
}

void SmartTranslationController::send_copy_shortcut() {
#ifdef Q_OS_WIN
    keybd_event(VK_CONTROL, 0, 0, input::OWN_KEYS);
    keybd_event(VK_INSERT, 0, 0, input::OWN_KEYS);
    keybd_event(VK_INSERT, 0, KEYEVENTF_KEYUP, input::OWN_KEYS);
    keybd_event(VK_CONTROL, 0, KEYEVENTF_KEYUP, input::OWN_KEYS);
#endif
}

void SmartTranslationController::on_clipboard_item(const QString &content_type, const QString &content) {
    if (!probe_active_ || !copy_dispatched_) return;
    const int token = probe_token_;
    const auto text = content_type == "text" ? content.trimmed() : QString();
    if (content_type == "text" && !text.isEmpty()) {
        probe_active_ = false;
        log_debug(T("智能翻译获取文本成功: {char_count} 字符", {{"char_count", char_count(text)}}), "Translation");
        open_compact(text);
        return;
    }
    log_debug(T("智能翻译忽略非文本内容: {content_type_display}", {{"content_type_display", content_type.isEmpty() ? QString("unknown") : content_type}}),
              "Translation");
    open_compact_input(token, "non-text");
}

void SmartTranslationController::on_timeout(int token) {
    if (!is_current(token)) return;
    open_compact_input(token, "timeout");
}

QVariantMap SmartTranslationController::translation_params() const { return config_->get_translation_request_params(); }

void SmartTranslationController::open_compact(const QString &text) {
    TranslationManager::instance()->translate_compact(text, cursor_position_, translation_params());
}

void SmartTranslationController::open_compact_input(int token, const QString &reason) {
    if (!is_current(token)) return;
    probe_active_ = false;
    log_debug(T("智能翻译转入小窗手动输入: {reason}", {{"reason", reason}}), "Translation");
    TranslationManager::instance()->open_compact_input(cursor_position_, translation_params());
}
}
