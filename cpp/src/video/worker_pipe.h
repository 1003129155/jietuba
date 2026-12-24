#pragma once
#include <QByteArray>
#include <QString>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

// What the worker processes of this executable share: commands arrive as JSON lines on
// stdin, events leave as JSON lines on stdout.
namespace jietuba::video {
#ifdef Q_OS_WIN
// A HANDLE.
using Pipe = void *;
#else
using Pipe = int;
#endif
constexpr int PROTOCOL = 1;

// A failure carrying the stable error code reported to the parent.
struct WorkerError : std::runtime_error {
    WorkerError(std::string code, const std::string &message) : std::runtime_error(message), code(std::move(code)) {}
    std::string code;
};

// Throws WorkerError "helper_missing" when the system has no media components.
void prepare_process();
// Throw when the parent no longer reads.
void emit_event(Pipe output, const char *event, const QByteArray &data_json);
void emit_error(Pipe output, const QString &code, const QString &message);
// Reads by available bytes, so stopping does not wait for the parent to close stdin.
// nullopt: nothing yet; empty: end of input.
std::optional<std::string> read_available(Pipe input);
// Runs body(input, output) on the standard handles and returns its exit code.
int with_standard_pipes(const std::function<int(Pipe input, Pipe output)> &body);
}
