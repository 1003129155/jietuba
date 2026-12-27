#include "video/player_worker.h"
#include "core/native.h"
#include "video/worker_pipe.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <atomic>
#include <future>
#include <memory>
#ifndef Q_OS_WIN
#include "video/mac_exporter.h"
#endif

namespace jietuba::video {
namespace {
#ifdef Q_OS_WIN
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

class Exporter {
public:
    explicit Exporter(const JbVideoExportTask &task) : task_(jb_video_export_new(&task), jb_video_export_free) {
        if (!task_) throw WorkerError("arguments", "The export task is not valid");
    }
    void cancel() { jb_video_export_cancel(task_.get()); }
    void run(Pipe output) {
        report_events(output, [this](auto... report) { return jb_video_export_run(task_.get(), report...); });
    }
private:
    const std::unique_ptr<JbVideoExport, decltype(&jb_video_export_free)> task_;
};
#else
class Exporter : public MacExporter {
public:
    using MacExporter::MacExporter;
    void run(Pipe output) {
        MacExporter::run([output](const char *name, const QByteArray &json) { emit_event(output, name, json); });
    }
};
#endif

std::unique_ptr<Exporter> export_task(const QByteArray &line) {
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
    return std::make_unique<Exporter>(native);
}

void run_export(Pipe input, Pipe output) {
    std::promise<QByteArray> first;
    // Shared with the reader, which may see the end of the input before the task is made.
    std::atomic<Exporter *> running = nullptr;
    std::atomic_bool ended = false, taken = false;
    std::unique_ptr<Exporter> task;
    const LineReader reader(
        input,
        [&](const QByteArray &line) {
            if (!taken.exchange(true)) first.set_value(line);
        },
        [&] {
            ended = true;
            if (!taken.exchange(true)) first.set_value({});
            if (auto *exporter = running.load()) exporter->cancel();
        });
    task = export_task(first.get_future().get());
    running = task.get();
    if (ended) task->cancel();
    task->run(output);
}
}

int player_main(const std::vector<std::string> &args) {
    return with_standard_pipes([&args](Pipe input, Pipe output) {
        return report_failure(output, [&] {
            prepare_process();
#ifdef Q_OS_WIN
            if (args.size() == 2 && args[0] == "play") return play(args[1], input, output);
#endif
            if (args.size() == 1 && args[0] == "export") return run_export(input, output);
            throw WorkerError("arguments", "Expected: play <file> or export");
        });
    });
}
}
