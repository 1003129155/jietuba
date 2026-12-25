#include "video/worker_pipe.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <chrono>
#include <system_error>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <poll.h>
#include <unistd.h>
#endif

namespace jietuba::video {
namespace {
constexpr size_t MAX_MESSAGE = 16 * 1024;

#ifdef Q_OS_WIN
// Media Foundation is delay loaded so the app itself starts without the Media Feature Pack;
// a missing DLL is reported here, as the original reports a failed `import video_recorder`.
void require_media_foundation() {
    for (const wchar_t *dll : {L"mfplat.dll", L"mfreadwrite.dll", L"mf.dll"}) {
        if (!LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
            throw WorkerError("helper_missing", "DLL load failed while importing video_recorder: " +
                                                    std::system_category().message(static_cast<int>(GetLastError())));
    }
}

// How much of the data the pipe took; 0 when it is closed.
qsizetype write_some(HANDLE output, const char *data, qsizetype size) {
    DWORD written = 0;
    return WriteFile(output, data, static_cast<DWORD>(size), &written, nullptr) ? static_cast<qsizetype>(written) : 0;
}
#else
qsizetype write_some(int output, const char *data, qsizetype size) {
    ssize_t written = 0;
    do {
        written = write(output, data, static_cast<size_t>(size));
    } while (written < 0 && errno == EINTR);
    return std::max<ssize_t>(written, 0);
}
#endif

// The pipe may take a line in pieces.
void emit_line(Pipe output, const QByteArray &message) {
    if (static_cast<size_t>(message.size()) > MAX_MESSAGE) throw std::invalid_argument("Recording event exceeds 16384 bytes");
    const char *data = message.constData();
    qsizetype left = message.size();
    while (left > 0) {
        const qsizetype written = write_some(output, data, left);
        if (written == 0) throw std::runtime_error("Recording status pipe is closed");
        data += written;
        left -= written;
    }
}

#ifdef Q_OS_WIN
// The windowed executable has no C runtime streams; QProcess still passes the pipes as the standard handles.
HANDLE standard_handle(DWORD which) {
    HANDLE handle = GetStdHandle(which);
    if (handle == INVALID_HANDLE_VALUE || handle == nullptr) throw std::runtime_error("The standard handle is unavailable: " + std::to_string(GetLastError()));
    return handle;
}
#endif
}

#ifdef Q_OS_WIN
void prepare_process() {
    require_media_foundation();
    // The same physical pixel coordinates as the main program; this process never loads Qt widgets.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}
#else
void prepare_process() {
    // A parent that has gone shows in the result of the write instead.
    std::signal(SIGPIPE, SIG_IGN);
}
#endif

void emit_event(Pipe output, const char *event, const QByteArray &data_json) {
    emit_line(output, QByteArray(R"({"protocol":)") + QByteArray::number(PROTOCOL) + R"(,"event":")" + event + R"(","data":)" + data_json + "}\n");
}

void emit_error(Pipe output, const QString &code, const QString &message) {
    const QJsonObject data{{"code", code}, {"message", message.left(1024)}};
    emit_event(output, "error", QJsonDocument(data).toJson(QJsonDocument::Compact));
}

#ifdef Q_OS_WIN
std::optional<std::string> read_available(HANDLE input) {
    DWORD available = 0;
    if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) {
        const DWORD error = GetLastError();
        if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA || error == ERROR_PIPE_NOT_CONNECTED) return std::string();
        throw std::runtime_error("PeekNamedPipe failed: " + std::to_string(error));
    }
    if (!available) return std::nullopt;
    char buffer[4096];
    DWORD read = 0;
    if (!ReadFile(input, buffer, std::min<DWORD>(available, sizeof buffer), &read, nullptr)) throw std::runtime_error("ReadFile failed: " + std::to_string(GetLastError()));
    return std::string(buffer, read);
}
#else
std::optional<std::string> read_available(int input) {
    pollfd waiting{input, POLLIN, 0};
    if (poll(&waiting, 1, 0) <= 0) return std::nullopt;
    char buffer[4096];
    const ssize_t size = read(input, buffer, sizeof buffer);
    if (size < 0 && errno == EINTR) return std::nullopt;
    if (size < 0) throw std::runtime_error(std::string("read failed: ") + std::strerror(errno));
    return std::string(buffer, static_cast<size_t>(size));
}
#endif

int with_standard_pipes(const std::function<int(Pipe, Pipe)> &body) {
#ifdef Q_OS_WIN
    HANDLE output = nullptr;
    try {
        output = standard_handle(STD_OUTPUT_HANDLE);
    } catch (const std::exception &) {
        return 1;
    }
    HANDLE input = nullptr;
    try {
        input = standard_handle(STD_INPUT_HANDLE);
    } catch (const std::exception &error) {
        try {
            emit_error(output, "process_io", QString::fromUtf8(error.what()));
        } catch (const std::exception &) {
        }
        return 1;
    }
    return body(input, output);
#else
    return body(STDIN_FILENO, STDOUT_FILENO);
#endif
}

int report_failure(Pipe output, const std::function<void()> &body) {
    QString code = "backend";
    std::string message;
    try {
        body();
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
}

LineReader::LineReader(Pipe input, std::function<void(const QByteArray &)> line, std::function<void()> ended)
    : thread_([this, input, line = std::move(line), ended = std::move(ended)] {
          try {
              read(input, line);
          } catch (const std::exception &) {
              // A broken pipe ends the input as closing it does.
          }
          ended();
      }) {}

LineReader::~LineReader() {
    done_ = true;
    thread_.join();
}

void LineReader::read(Pipe input, const std::function<void(const QByteArray &)> &line) {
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
}
