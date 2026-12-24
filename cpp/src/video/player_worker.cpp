#include "video/player_worker.h"
#include <QtGlobal>
#ifdef Q_OS_WIN
#include "core/native.h"
#include "video/worker_pipe.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

namespace jietuba::video {
namespace {
// Hands on each line of input from its own thread, then reports the end of the input once.
class LineReader {
public:
    LineReader(Pipe input, std::function<void(const QByteArray &)> line, std::function<void()> ended)
        : thread_([this, input, line = std::move(line), ended = std::move(ended)] {
              try {
                  read(input, line);
              } catch (const std::exception &) {
                  // A broken pipe ends the input as closing it does.
              }
              ended();
          }) {}
    ~LineReader() {
        done_ = true;
        thread_.join();
    }
private:
    void read(Pipe input, const std::function<void(const QByteArray &)> &line) {
        QByteArray pending;
        while (!done_) {
            const auto chunk = read_available(input);
            if (!chunk) {
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
                continue;
            }
            if (chunk->empty()) return;
            const qsizetype known = pending.size();
            pending.append(chunk->data(), static_cast<qsizetype>(chunk->size()));
            for (qsizetype end = pending.indexOf('\n', known); end >= 0; end = pending.indexOf('\n')) {
                line(pending.left(end));
                pending.remove(0, end + 1);
            }
        }
    }
    std::atomic_bool done_ = false;
    std::thread thread_;
};

// Runs a native call that reports events to output, and throws its failure as a WorkerError.
void report_events(Pipe output, const std::function<bool(JbVideoEventCallback, void *, char *, size_t, char *, size_t)> &call) {
    char code[64] = {};
    char message[1024] = {};
    const auto pass_on = [](const char *name, const char *json, void *user) {
        try {
            emit_event(*static_cast<Pipe *>(user), name, json);
        } catch (const std::exception &) {
            return false;
        }
        return true;
    };
    if (!call(pass_on, &output, code, sizeof code, message, sizeof message)) throw WorkerError(code, message);
}

void play(const std::string &path, Pipe input, Pipe output) {
    const std::unique_ptr<JbVideoPlayer, decltype(&jb_video_player_free)> player(jb_video_player_new(), jb_video_player_free);
    const LineReader reader(
        input,
        [&player](const QByteArray &line) {
            const auto command = QJsonDocument::fromJson(line).object();
            const auto name = command.value("command").toString();
            const auto number = [&command](const char *key) { return command.value(QLatin1String(key)).toInteger(); };
            if (name == "play" || name == "pause") jb_video_player_play(player.get(), name == "play");
            else if (name == "seek") jb_video_player_seek(player.get(), number("time"));
            else if (name == "range") jb_video_player_set_range(player.get(), number("start"), number("end"));
            else if (name == "rate") jb_video_player_set_rate(player.get(), command.value("value").toDouble(1));
            else if (name == "mute") jb_video_player_set_muted(player.get(), command.value("value").toBool());
        },
        [&player] { jb_video_player_close(player.get()); });
    report_events(output, [&](auto... report) { return jb_video_player_run(player.get(), path.c_str(), report...); });
}

using ExportHandle = std::unique_ptr<JbVideoExport, decltype(&jb_video_export_free)>;

ExportHandle export_task(const QByteArray &line) {
    const auto task = QJsonDocument::fromJson(line).object();
    std::vector<QByteArray> pixels;
    std::vector<JbVideoImage> images;
    for (const auto item : task.value("images").toArray()) {
        const auto image = item.toObject();
        pixels.push_back(QByteArray::fromBase64(image.value("rgba").toString().toLatin1()));
        const auto width = static_cast<uint32_t>(image.value("width").toInt()), height = static_cast<uint32_t>(image.value("height").toInt());
        if (pixels.back().size() != static_cast<qsizetype>(width) * height * 4) throw WorkerError("arguments", "An image has the wrong size");
        images.push_back({width, height, reinterpret_cast<const uint8_t *>(pixels.back().constData())});
    }
    std::vector<JbVideoMark> marks;
    for (const auto mark : task.value("marks").toArray())
        marks.push_back({mark[0].toInteger(), mark[1].toInteger(), static_cast<uint32_t>(mark[2].toInt()), mark[3].toInt(), mark[4].toInt()});
    const auto source = task.value("source").toString().toUtf8(), output = task.value("output").toString().toUtf8();
    const JbVideoExportTask native{source.constData(), output.constData(), task.value("start").toInteger(), task.value("end").toInteger(),
                                   task.value("rate").toDouble(1), static_cast<uint32_t>(task.value("fps").toInt()),
                                   static_cast<uint32_t>(task.value("bitrate").toInt()), task.value("audio").toBool(), task.value("hardware").toBool(),
                                   images.data(), images.size(), marks.data(), marks.size()};
    ExportHandle handle(jb_video_export_new(&native), jb_video_export_free);
    if (!handle) throw WorkerError("arguments", "The export task is not valid");
    return handle;
}

void run_export(Pipe input, Pipe output) {
    std::promise<QByteArray> first;
    // Shared with the reader, which may see the end of the input before the task is made.
    std::atomic<JbVideoExport *> running = nullptr;
    std::atomic_bool ended = false, taken = false;
    ExportHandle task(nullptr, jb_video_export_free);
    const LineReader reader(
        input,
        [&](const QByteArray &line) {
            if (!taken.exchange(true)) first.set_value(line);
        },
        [&] {
            ended = true;
            if (!taken.exchange(true)) first.set_value({});
            if (auto *handle = running.load()) jb_video_export_cancel(handle);
        });
    task = export_task(first.get_future().get());
    running = task.get();
    if (ended) jb_video_export_cancel(task.get());
    report_events(output, [&](auto... report) { return jb_video_export_run(task.get(), report...); });
}
}

int player_main(const std::vector<std::string> &args) {
    return with_standard_pipes([&args](Pipe input, Pipe output) {
        QString code = "backend";
        std::string message;
        try {
            prepare_process();
            if (args.size() == 2 && args[0] == "play") play(args[1], input, output);
            else if (args.size() == 1 && args[0] == "export") run_export(input, output);
            else throw WorkerError("arguments", "Expected: play <file> or export");
            return 0;
        } catch (const WorkerError &error) {
            code = QString::fromStdString(error.code);
            message = error.what();
        } catch (const std::exception &error) {
            message = error.what();
        }
        try {
            emit_error(output, code, QString::fromStdString(message));
        } catch (const std::exception &) {
        }
        return 1;
    });
}
}
#endif
