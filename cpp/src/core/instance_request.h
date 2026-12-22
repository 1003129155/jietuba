#pragma once
#include <QByteArray>
#include <QRect>
#include <QString>
#include <QStringList>
#include <deque>
#include <optional>
#include <variant>

// What a new process asks the running instance to do: pin files (an Explorer menu entry), capture
// (--capture and its options) or pin the clipboard (--pin-clipboard), on the command line of the new
// process and then in a message to the running one.
namespace jietuba {
// A path the pin command accepts: absolute and free of control characters; on Windows with a drive
// letter or as a UNC path, and free of quotes.
bool is_pin_path(const QString &path);

struct PinArguments {
    // At least one --pin is on the command line and every path after it is valid.
    bool requested = false;
    // In command line order, duplicates kept.
    QStringList files;
};
// args are the arguments without the program name. One invalid path discards the whole batch,
// and the process then starts as it would without --pin.
PinArguments parse_pin_arguments(const QStringList &args);

struct CaptureRequest {
    enum class Area { Select, Full, Region };
    // Most seconds of countdown: the countdown shows two digits.
    static constexpr int MAX_DELAY = 60;
    // Empty: the capture toolbar, as from the hotkey. Otherwise one of capture_request_actions(), run
    // once the area is known in place of the toolbar.
    QString action;
    // Select: the user drags it. Full: the screen under the cursor. Region: region, in physical pixels of the
    // virtual desktop. Full and Region take the screen without showing the capture.
    Area area = Area::Select;
    QRect region;
    // Seconds of countdown before the screen is taken.
    int delay = 0;
    // Where this capture's images are saved, with auto-save on whatever the settings say; empty for the
    // settings. Never sent to the running instance: such a capture runs in a process of its own.
    QString save_folder;
    bool operator==(const CaptureRequest &) const = default;
};
// The actions --capture=<action> takes: the global mouse shortcuts' capture actions, quick save and recording.
const QStringList &capture_request_actions();
// The fields a message may carry are valid: a known action, a region with an area to it, a delay in range.
bool is_valid_capture_request(const CaptureRequest &request);

struct CaptureArguments {
    // --capture, --capture=<action>, --full, --region, --delay or --save is among the arguments.
    bool requested = false;
    // False when one of them is malformed; the process then does nothing.
    bool valid = true;
    CaptureRequest request;
};
// args are the arguments without the program name. --region takes x,y,width,height, --delay seconds and
// --save a folder, relative ones resolved against the current directory.
CaptureArguments parse_capture_arguments(const QStringList &args);
// --pin-clipboard is among args.
bool pin_clipboard_requested(const QStringList &args);

// Files to pin, in command line order.
struct PinFiles {
    QStringList files;
    bool operator==(const PinFiles &) const = default;
};
struct PinClipboard {
    bool operator==(const PinClipboard &) const = default;
};
using InstanceAction = std::variant<PinFiles, CaptureRequest, PinClipboard>;

struct InstanceRequest {
    // Tells a resent message from a new one.
    QString id;
    InstanceAction action;
};
QString new_request_id();
// UTF-8 JSON: {"id": ..., "files": [...]}, {"id": ..., "pin_clipboard": true}, or {"id": ..., "capture": ...}
// with true for a capture as from the hotkey (what earlier builds send and take) and an object of its options
// otherwise.
QByteArray pack_request(const InstanceRequest &request);
// Nothing for malformed data, a missing id, any invalid path or capture option, or a message asking for
// more than one thing.
std::optional<InstanceRequest> parse_request(const QByteArray &data);

// The last few request ids seen.
class RecentRequestIds {
public:
    static constexpr int CAPACITY = 64;
    // False when id was already among them; otherwise remembers it.
    bool remember(const QString &id);
private:
    std::deque<QString> ids_;
};

// Order kept, the first spelling of each path kept; paths differing only in case or in the kind
// of slash are one file.
QStringList unique_pin_paths(const QStringList &files);
}
