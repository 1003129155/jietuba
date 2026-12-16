#include "core/instance_request.h"
#include "core/explorer_menu_contract.h"
#include "core/logger.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace jietuba {
namespace {
// A request longer than this is not one the program wrote.
constexpr int MAX_REQUEST_FILES = 4096;
constexpr int MAX_ID_LENGTH = 64;
constexpr int MAX_PATH_LENGTH = 32767;
}

bool is_pin_path(const QString &path) {
    if (path.size() < 3 || path.size() > MAX_PATH_LENGTH) return false;
    for (const QChar c : path)
        if (c == QLatin1Char('"') || c.unicode() < 0x20 || c.unicode() == 0x7F) return false;
    const bool drive = path[0].unicode() < 128 && path[0].isLetter() && path[1] == QLatin1Char(':') && (path[2] == QLatin1Char('\\') || path[2] == QLatin1Char('/'));
    const bool unc = path.startsWith(QLatin1String("\\\\")) && path[2] != QLatin1Char('\\');
    return drive || unc;
}

PinArguments parse_pin_arguments(const QStringList &args) {
    const QString option = QString::fromWCharArray(explorer_menu::PIN_ARGUMENT);
    PinArguments result;
    bool seen = false;
    for (int i = 0; i < args.size(); ++i) {
        if (args[i] != option) continue;
        seen = true;
        if (i + 1 >= args.size() || !is_pin_path(args[i + 1])) {
            log_warning(T("--pin 后面的路径不合法，整批丢弃"), "SingleInstance");
            return {};
        }
        result.files.append(args[++i]);
    }
    result.requested = seen;
    return result;
}

CaptureRequest CaptureRequest::fullscreen_hotkey(const QString &action) {
    // 快捷键复制有轻提示，命令行和鼠标拖选仍静默复制。未知配置回退到复制。
    CaptureRequest request;
    request.area = Area::Full;
    request.action = action == "quick_save" || action == "copy_save" || action == "pin" || action == "edit" ? action : QString("fullscreen_copy");
    return request;
}

const QStringList &capture_request_actions() {
    static const QStringList actions = {"copy", "pin", "copy_pin", "quick_save", "ocr", "translate", "scan_code", "long_screenshot", "record", "edit"};
    return actions;
}

bool is_valid_capture_request(const CaptureRequest &request) {
    if (!request.action.isEmpty() && !capture_request_actions().contains(request.action)) return false;
    const bool region = request.area == CaptureRequest::Area::Region;
    if (region != !request.region.isNull()) return false;
    if (region && (request.region.width() <= 0 || request.region.height() <= 0)) return false;
    return request.delay >= 0 && request.delay <= CaptureRequest::MAX_DELAY;
}

namespace {
std::optional<QRect> parse_region(const QString &text) {
    const auto parts = text.split(',');
    if (parts.size() != 4) return std::nullopt;
    int values[4];
    for (int i = 0; i < 4; ++i) {
        bool ok = false;
        values[i] = parts[i].trimmed().toInt(&ok);
        if (!ok) return std::nullopt;
    }
    if (values[2] <= 0 || values[3] <= 0) return std::nullopt;
    return QRect(values[0], values[1], values[2], values[3]);
}
}

CaptureArguments parse_capture_arguments(const QStringList &input) {
    CaptureArguments result;
    auto &request = result.request;
    const auto invalid = [&result](const QString &option) {
        log_warning(T("命令行参数 {option} 不合法，不截图", {{"option", option}}), "SingleInstance");
        result.valid = false;
        return result;
    };
    QStringList args = input;
    bool full = false, region_given = false;
    for (int i = 0; i < args.size(); ++i) {
        const QString arg = args[i];
        if (arg == "--capture") {
            result.requested = true;
        } else if (arg.startsWith("--capture=")) {
            result.requested = true;
            request.action = arg.mid(QStringLiteral("--capture=").size());
            if (!capture_request_actions().contains(request.action)) return invalid(arg);
        } else if (arg == "--full") {
            result.requested = full = true;
            request.area = CaptureRequest::Area::Full;
        } else if (arg == "--region" || arg == "--delay" || arg == "--save") {
            result.requested = true;
            if (i + 1 >= args.size()) return invalid(arg);
            QString value = args[++i];
            if (arg == "--region") {
                const auto region = parse_region(value);
                if (!region) return invalid(arg);
                region_given = true;
                request.area = CaptureRequest::Area::Region;
                request.region = *region;
            } else if (arg == "--delay") {
                bool ok = false;
                request.delay = value.toInt(&ok);
                if (!ok || request.delay < 0 || request.delay > CaptureRequest::MAX_DELAY) return invalid(arg);
            } else {
                // A quoted folder ending in a backslash, as file managers pass the current one ("C:\dir\"),
                // arrives with its closing quote escaped: the quote and every argument after it are in this one.
                // No path holds a quote, so what follows it goes back among the arguments.
                if (const auto quote = value.indexOf('"'); quote >= 0) {
                    const auto rest = value.mid(quote + 1).split(' ', Qt::SkipEmptyParts);
                    value.truncate(quote);
                    for (int k = 0; k < rest.size(); ++k) args.insert(i + 1 + k, rest[k]);
                }
                if (value.trimmed().isEmpty()) return invalid(arg);
                request.save_folder = QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(value).absoluteFilePath()));
            }
        }
    }
    if (full && region_given) return invalid("--full --region");
    return result;
}

bool pin_clipboard_requested(const QStringList &args) { return args.contains(QStringLiteral("--pin-clipboard")); }

QString new_request_id() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

namespace {
const char *area_name(CaptureRequest::Area area) {
    switch (area) {
    case CaptureRequest::Area::Full: return "full";
    case CaptureRequest::Area::Region: return "region";
    case CaptureRequest::Area::Select: break;
    }
    return "select";
}

bool is_whole_number(const QJsonValue &value) { return value.isDouble() && value.toDouble() == static_cast<double>(value.toInt()); }

std::optional<CaptureRequest> parse_capture(const QJsonValue &value) {
    if (value == QJsonValue(true)) return CaptureRequest{};
    if (!value.isObject()) return std::nullopt;
    const auto object = value.toObject();
    CaptureRequest request;
    if (object.contains("action")) {
        if (!object.value("action").isString()) return std::nullopt;
        request.action = object.value("action").toString();
    }
    const auto area = object.value("area").toString("select");
    if (area == "full") request.area = CaptureRequest::Area::Full;
    else if (area == "region") request.area = CaptureRequest::Area::Region;
    else if (area != "select") return std::nullopt;
    if (object.contains("region")) {
        const auto values = object.value("region").toArray();
        if (values.size() != 4 || !std::all_of(values.begin(), values.end(), [](const QJsonValue &v) { return is_whole_number(v); })) return std::nullopt;
        request.region = QRect(values[0].toInt(), values[1].toInt(), values[2].toInt(), values[3].toInt());
        if (request.region.isNull()) return std::nullopt;
    }
    if (object.contains("delay")) {
        if (!is_whole_number(object.value("delay"))) return std::nullopt;
        request.delay = object.value("delay").toInt();
    }
    if (!is_valid_capture_request(request)) return std::nullopt;
    return request;
}

std::optional<PinFiles> parse_files(const QJsonValue &value) {
    if (!value.isArray()) return std::nullopt;
    const auto array = value.toArray();
    if (array.isEmpty() || array.size() > MAX_REQUEST_FILES) return std::nullopt;
    PinFiles pin;
    for (const auto &file : array) {
        if (!file.isString() || !is_pin_path(file.toString())) return std::nullopt;
        pin.files.append(file.toString());
    }
    return pin;
}

std::optional<InstanceAction> parse_action(const QJsonObject &object) {
    // JSON can name several; a request asks for one.
    if (int(object.contains("files")) + int(object.contains("capture")) + int(object.contains("pin_clipboard")) != 1) return std::nullopt;
    if (object.contains("files")) return parse_files(object.value("files"));
    if (object.contains("capture")) return parse_capture(object.value("capture"));
    if (object.value("pin_clipboard") != QJsonValue(true)) return std::nullopt;
    return PinClipboard{};
}
}

QByteArray pack_request(const InstanceRequest &request) {
    QJsonObject object{{"id", request.id}};
    if (const auto *pin = std::get_if<PinFiles>(&request.action)) {
        object.insert("files", QJsonArray::fromStringList(pin->files));
    } else if (const auto *capture = std::get_if<CaptureRequest>(&request.action)) {
        QJsonObject options;
        if (!capture->action.isEmpty()) options.insert("action", capture->action);
        if (capture->area != CaptureRequest::Area::Select) options.insert("area", area_name(capture->area));
        if (capture->area == CaptureRequest::Area::Region) {
            const auto &r = capture->region;
            options.insert("region", QJsonArray{r.x(), r.y(), r.width(), r.height()});
        }
        if (capture->delay) options.insert("delay", capture->delay);
        object.insert("capture", options.isEmpty() ? QJsonValue(true) : QJsonValue(options));
    } else {
        object.insert("pin_clipboard", true);
    }
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

std::optional<InstanceRequest> parse_request(const QByteArray &data) {
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return std::nullopt;
    const auto object = document.object();
    const auto id = object.value("id");
    if (!id.isString() || id.toString().isEmpty() || id.toString().size() > MAX_ID_LENGTH) return std::nullopt;
    auto action = parse_action(object);
    if (!action) return std::nullopt;
    return InstanceRequest{id.toString(), std::move(*action)};
}

bool RecentRequestIds::remember(const QString &id) {
    if (std::find(ids_.begin(), ids_.end(), id) != ids_.end()) return false;
    ids_.push_back(id);
    if (static_cast<int>(ids_.size()) > CAPACITY) ids_.pop_front();
    return true;
}

QStringList unique_pin_paths(const QStringList &files) {
    QStringList unique;
    QSet<QString> seen;
    for (const auto &file : files) {
        const QString key = QDir::fromNativeSeparators(file).toLower();
        if (seen.contains(key)) continue;
        seen.insert(key);
        unique.append(file);
    }
    return unique;
}
}
