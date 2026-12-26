#pragma once
#include "gif/admin_front_watch.h"
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>
#include <optional>
#include <set>
#include <vector>

// The keys pressed during a recording, on the recording's own clock.
namespace jietuba {
class InputHub;

// What a key types is read from the keyboard layout, which is only done on Windows.
#ifdef Q_OS_WIN
constexpr bool KEY_DISPLAY_SUPPORTED = true;
#else
constexpr bool KEY_DISPLAY_SUPPORTED = false;
#endif

// Which keys a recording takes down; the others are never kept.
enum class KeyDisplay { Off, Shortcuts, All };

// One press, as a viewer is shown it: the caps of a shortcut or special key, or the text it typed.
struct KeyStroke {
    // Milliseconds; end is when the key was let go, as far as that was seen.
    int start = 0, end = 0;
    // The modifiers, then the key.
    QStringList caps;
    QString text;
    // Modifiers held with no key pressed.
    bool only_modifiers = false;
    // Sent again by a key held down.
    bool repeat = false;
    // Takes the last typed character away.
    bool deletes = false;
};

// Whether the recording was asked for its keys, and what was pressed.
struct RecordedKeys {
    bool wanted = false;
    std::vector<KeyStroke> strokes;
};

struct TypedText {
    QString text;
    // A dead key, whose accent goes on what is typed next.
    bool accent = false;
};

// What a key types on the keyboard layout of the window in front, or nothing. Leaves a dead key that waits there alone.
TypedText typed_text(quint32 vk, bool shift, bool alt_gr, bool caps_lock);
// text typed after the accent of a dead key. The system may have put it on already, depending on whether the program in
// front has taken the key by then.
QString with_accent(const QString &accent, const QString &text);
// What is printed on a key, on the same layout; empty for keys that are not shown.
QString key_label(quint32 vk);

class KeyTracker : public QObject {
    Q_OBJECT
public:
    // Modifiers show on their own once held for this long, in milliseconds.
    static constexpr int HOLD_MS = 300;
    explicit KeyTracker(QObject *parent = nullptr);
    ~KeyTracker() override;
    // Drops the keys of the last recording and listens. clock tells the recording's time in milliseconds.
    void start(KeyDisplay wanted, std::function<int()> clock);
    // Keys pressed while paused are not kept.
    void set_paused(bool paused);
    // Keeps the strokes.
    void stop();
    // start() without listening.
    void reset(KeyDisplay wanted);
    // Takes a key; held names the modifiers held before a press.
    void add(int time, quint32 vk, bool pressed, const QStringList &held);
    // As CursorTracker::shift().
    void shift(int ms, int since = 0);
    RecordedKeys recorded() const { return {wanted_ != KeyDisplay::Off, strokes_}; }
    // Replaced in tests. What is typed into this program's own windows is not kept.
    std::function<bool()> own_window_in_front;
    std::function<TypedText(quint32 vk, bool shift, bool alt_gr, bool caps_lock)> typed = typed_text;
signals:
    // Once in a recording: the keys typed there do not come here.
    void admin_in_front();
private:
    struct Hold {
        int start;
        QStringList caps;
    };
    void on_key(const QString &watcher, int vk, bool pressed, const QStringList &held);
    // Win and Alt go to the system, such as Alt+Tab from the toolbar.
    bool for_own_window(const QStringList &held) const;
    // held without the Ctrl that belongs to AltGr.
    QStringList without_alt_gr_ctrl(QStringList held) const;
    // AltGr, or the right Alt of a layout without it.
    bool alt_gr_down() const;
    void add_modifier(int time, const QString &name, const QStringList &held);
    void add_press(int time, quint32 vk, const QStringList &held);
    void end_hold(int time, bool released);
    void end_all(int time);
    // Forgets modifiers let go where that was not seen, as in an administrator program.
    void drop_released(const QStringList &held);

    KeyDisplay wanted_ = KeyDisplay::Off;
    std::vector<KeyStroke> strokes_;
    std::function<int()> clock_;
    bool paused_ = false;
    bool caps_lock_ = false;
    // Modifier keys seen going down, to tell the sides apart.
    std::set<quint32> down_;
    // Of a dead key, until the next key.
    QString accent_;
    // Modifiers held without a key so far.
    std::optional<Hold> hold_;
    // The key pressed last while it is down, when it was last sent, and its stroke if it stays shown.
    quint32 last_key_ = 0;
    int last_time_ = 0;
    std::optional<size_t> last_stroke_;
    AdminFrontWatch admin_watch_;
    QPointer<InputHub> input_hub_;
    QMetaObject::Connection connection_;
};
}
