#include "video/worker.h"
#include "core/native.h"
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#ifndef Q_OS_WIN
#include "video/mac_recorder.h"
#include <unistd.h>
#endif

namespace jietuba::video {
namespace {
constexpr size_t MAX_COMMAND = 2048;

// Top-level keys and their raw value text, so duplicate keys and non-integer protocols are caught.
std::vector<std::pair<QString, QByteArray>> top_level_fields(const QByteArray &line) {
    std::vector<std::pair<QString, QByteArray>> fields;
    int depth = 0;
    bool in_string = false, escaped = false;
    qsizetype key_start = -1, value_start = -1;
    QString key;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') {
                in_string = false;
                if (depth == 1 && value_start < 0 && key_start >= 0) {
                    key = QJsonDocument::fromJson("[" + line.mid(key_start, i - key_start + 1) + "]").array().at(0).toString();
                    key_start = -1;
                }
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            if (depth == 1 && value_start < 0) key_start = i;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (depth == 1 && value_start >= 0) fields.emplace_back(key, line.mid(value_start, i - value_start).trimmed());
            --depth;
        } else if (depth == 1 && c == ':') {
            value_start = i + 1;
        } else if (depth == 1 && c == ',') {
            if (value_start >= 0) fields.emplace_back(key, line.mid(value_start, i - value_start).trimmed());
            value_start = -1;
        }
    }
    return fields;
}

struct Arguments {
    std::string output;
    qint64 left = 0, top = 0, width = 0, height = 0;
    qint64 fps = 30, bitrate = 4000000;
    // Of the sounds, in percent.
    qint64 system_volume = 100, microphone_volume = 100;
    // Empty for none, "default", or a device id with its name.
    std::string microphone, microphone_name;
    std::string audio = "system", encoder = "auto", cursor = "on", capture = "dxgi";
};

qint64 parse_int(const std::string &name, const std::string &text) {
    bool ok = false;
    const qint64 value = QString::fromStdString(text).trimmed().toLongLong(&ok);
    if (!ok) throw std::invalid_argument("argument --" + name + ": invalid int value: '" + text + "'");
    return value;
}

Arguments parse_arguments(const std::vector<std::string> &argv) {
    Arguments args;
    std::set<std::string> seen;
    static const std::map<std::string, std::set<std::string>> choices{
        {"audio", {"system", "none"}}, {"encoder", {"auto", "software"}}, {"cursor", {"on", "off"}}, {"capture", {"dxgi", "gdi"}}};
    static const std::set<std::string> ints{"left", "top", "width", "height", "fps", "bitrate", "system-volume", "microphone-volume"};
    static const std::set<std::string> texts{"output", "microphone", "microphone-name"};
    for (size_t i = 0; i < argv.size(); ++i) {
        std::string token = argv[i], value;
        if (token.rfind("--", 0) != 0) throw std::invalid_argument("unrecognized arguments: " + token);
        const auto equals = token.find('=');
        std::string name = token.substr(2, equals == std::string::npos ? std::string::npos : equals - 2);
        if (!texts.count(name) && !ints.count(name) && !choices.count(name)) throw std::invalid_argument("unrecognized arguments: " + token);
        if (equals != std::string::npos) {
            value = token.substr(equals + 1);
        } else {
            if (i + 1 >= argv.size()) throw std::invalid_argument("argument --" + name + ": expected one argument");
            value = argv[++i];
        }
        seen.insert(name);
        if (name == "output") args.output = value;
        else if (name == "microphone") args.microphone = value;
        else if (name == "microphone-name") args.microphone_name = value;
        else if (const auto choice = choices.find(name); choice != choices.end()) {
            if (!choice->second.count(value)) throw std::invalid_argument("argument --" + name + ": invalid choice: '" + value + "'");
            if (name == "audio") args.audio = value;
            else if (name == "encoder") args.encoder = value;
            else if (name == "cursor") args.cursor = value;
            else args.capture = value;
        } else {
            const qint64 number = parse_int(name, value);
            if (name == "left") args.left = number;
            else if (name == "top") args.top = number;
            else if (name == "width") args.width = number;
            else if (name == "height") args.height = number;
            else if (name == "fps") args.fps = number;
            else if (name == "system-volume") args.system_volume = number;
            else if (name == "microphone-volume") args.microphone_volume = number;
            else args.bitrate = number;
        }
    }
    for (const char *required : {"output", "left", "top", "width", "height"})
        if (!seen.count(required)) throw std::invalid_argument(std::string("the following arguments are required: --") + required);
    return args;
}

template <class T>
T checked(qint64 value) {
    if (value < static_cast<qint64>(std::numeric_limits<T>::min()) || value > static_cast<qint64>(std::numeric_limits<T>::max()))
        throw std::overflow_error("int too large or negative to convert");
    return static_cast<T>(value);
}

// Runs once; the controls work from any thread. run takes the listener for events, which returns false when nobody
// reads them any more, and throws WorkerError.
#ifdef Q_OS_WIN
class Recorder {
public:
    using Listener = std::function<bool(const char *, const QByteArray &)>;
    explicit Recorder(const Arguments &args)
        : handle_(jb_video_recorder_new(args.output.c_str(), checked<int32_t>(args.left), checked<int32_t>(args.top), checked<uint32_t>(args.width),
                                        checked<uint32_t>(args.height), checked<uint32_t>(args.fps), checked<uint32_t>(args.bitrate), args.audio == "system",
                                        args.system_volume / 100.0F, microphone_id(args), args.microphone_name.c_str(), args.microphone_volume / 100.0F,
                                        args.encoder == "auto", args.cursor == "on", args.capture == "dxgi")) {}
    ~Recorder() { jb_video_recorder_free(handle_); }
    Recorder(const Recorder &) = delete;
    Recorder &operator=(const Recorder &) = delete;
    void pause() { jb_video_recorder_pause(handle_); }
    void resume() { jb_video_recorder_resume(handle_); }
    void stop() { jb_video_recorder_stop(handle_); }
    void cancel() { jb_video_recorder_cancel(handle_); }
    void run(const Listener &listener) {
        char code[64] = {};
        char message[1024] = {};
        const auto pass_on = [](const char *name, const char *json, void *user) { return (*static_cast<const Listener *>(user))(name, QByteArray(json)); };
        if (!jb_video_recorder_run(handle_, pass_on, const_cast<Listener *>(&listener), code, sizeof code, message, sizeof message)) throw WorkerError(code, message);
    }
private:
    static const char *microphone_id(const Arguments &args) {
        if (args.microphone.empty()) return nullptr;
        return args.microphone == "default" ? "" : args.microphone.c_str();
    }
    JbVideoRecorder *const handle_;
};
#else
class Recorder : public MacRecorder {
public:
    explicit Recorder(const Arguments &args) : MacRecorder(options_of(args)) {}
private:
    static MacRecorderOptions options_of(const Arguments &args) {
        MacRecorderOptions options;
        options.output = args.output;
        options.region = QRect(checked<int>(args.left), checked<int>(args.top), checked<int>(args.width), checked<int>(args.height));
        options.fps = checked<int>(args.fps);
        options.bitrate = checked<int>(args.bitrate);
        options.sound = args.audio == "system";
        options.sound_gain = args.system_volume / 100.0F;
        options.microphone_gain = args.microphone_volume / 100.0F;
        if (!args.microphone.empty()) options.microphone = {args.microphone, args.microphone_name};
        options.hardware = args.encoder == "auto";
        options.pointer = args.cursor == "on";
        options.program = getppid();
        return options;
    }
};
#endif

// Reads control commands on a separate thread while the recorder runs.
class Controls {
public:
    Controls(Pipe input, Recorder &recorder) : input_(input), recorder_(recorder) {}
    ~Controls() { close(); }
    void start() { thread_ = std::thread([this] { read(); }); }
    void close() {
        {
            std::lock_guard lock(mutex_);
            done_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    std::optional<std::string> error() const {
        std::lock_guard lock(mutex_);
        return error_;
    }
private:
    void invalid(const std::string &message) {
        {
            std::lock_guard lock(mutex_);
            error_ = message;
        }
        // A protocol failure still finalises the frames written so far, but never reports success.
        recorder_.stop();
    }
    // True when the command ends the control loop.
    bool command(const QByteArray &line) {
        QJsonParseError parse{};
        const auto document = QJsonDocument::fromJson(line, &parse);
        if (parse.error != QJsonParseError::NoError) throw std::invalid_argument(parse.errorString().toStdString());
        const auto fields = top_level_fields(line);
        std::map<QString, QByteArray> values;
        for (const auto &[key, raw] : fields)
            if (!values.emplace(key, raw).second) throw std::invalid_argument("Duplicate command field");
        static const std::set<QString> commands{"pause", "resume", "stop", "cancel"};
        const auto object = document.object();
        if (!document.isObject() || values.size() != 2 || !values.count("protocol") || !values.count("command") || values["protocol"] != QByteArray::number(PROTOCOL)
            || !object.value("command").isString() || !commands.count(object.value("command").toString()))
            throw std::invalid_argument("Invalid recording command");
        const QString name = object.value("command").toString();
        if (name == "pause") recorder_.pause();
        else if (name == "resume") recorder_.resume();
        else if (name == "stop") recorder_.stop();
        else recorder_.cancel();
        return name == "stop" || name == "cancel";
    }
    void read() {
        QByteArray line;
        try {
            while (true) {
                {
                    std::lock_guard lock(mutex_);
                    if (done_) return;
                }
                const auto chunk = read_available(input_);
                if (!chunk) {
                    std::unique_lock lock(mutex_);
                    wake_.wait_for(lock, std::chrono::milliseconds(10), [this] { return done_; });
                    continue;
                }
                if (chunk->empty()) {
                    if (!line.isEmpty()) invalid("Incomplete command at EOF");
                    else recorder_.stop();
                    return;
                }
                for (const char byte : *chunk) {
                    if (byte == '\n') {
                        if (command(line)) return;
                        line.clear();
                    } else {
                        if (static_cast<size_t>(line.size()) == MAX_COMMAND) throw std::invalid_argument("Command exceeds 2048 bytes");
                        line.append(byte);
                    }
                }
            }
        } catch (const std::exception &error) {
            invalid(error.what());
        }
    }
    const Pipe input_;
    Recorder &recorder_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool done_ = false;
    std::optional<std::string> error_;
    std::thread thread_;
};

int run(const std::vector<std::string> &argv, Pipe input, Pipe output) {
    std::unique_ptr<Recorder> recorder;
    std::unique_ptr<Controls> controls;
    try {
        prepare_process();
        recorder = std::make_unique<Recorder>(parse_arguments(argv));
        controls = std::make_unique<Controls>(input, *recorder);
        controls->start();
        recorder->run([&controls, output](const char *name, const QByteArray &json) {
            const std::string event = name;
            // Never reports success after a protocol failure.
            if (controls->error() && (event == "complete" || event == "cancelled")) return true;
            try {
                emit_event(output, name, json);
            } catch (const std::exception &) {
                return false;
            }
            return true;
        });
        controls->close();
        if (const auto error = controls->error()) {
            emit_error(output, "protocol", QString::fromStdString(*error));
            return 1;
        }
        return 0;
    } catch (const std::exception &error) {
        if (controls) controls->close();
        QString code;
        if (controls && controls->error()) code = "protocol";
        else if (const auto *worker = dynamic_cast<const WorkerError *>(&error)) code = QString::fromStdString(worker->code);
        else if (dynamic_cast<const std::invalid_argument *>(&error) || dynamic_cast<const std::overflow_error *>(&error)) code = "arguments";
        else code = "backend";
        try {
            emit_error(output, code, QString::fromUtf8(error.what()));
        } catch (const std::exception &) {
        }
        return 1;
    }
}
}

int worker_main(const std::vector<std::string> &args) {
    return with_standard_pipes([&args](Pipe input, Pipe output) { return run(args, input, output); });
}
}
