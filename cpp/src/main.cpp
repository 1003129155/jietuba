#include "app/bootstrap.h"
#include "video/camera_worker.h"
#include "video/player_worker.h"
#include "video/worker.h"
#include <QString>
#include <algorithm>
#include <string>
#include <vector>
#ifndef _WIN32
#include <stdlib.h>
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace {
#ifdef Q_OS_WIN
// The UTF-8 command line; argv is in the ANSI code page and would mangle non-ASCII output paths.
std::vector<std::string> utf8_arguments(int, char **) {
    std::vector<std::string> args;
    int count = 0;
    LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wide) return args;
    for (int i = 0; i < count; ++i) args.push_back(QString::fromWCharArray(wide[i]).toStdString());
    LocalFree(wide);
    return args;
}
#else
std::vector<std::string> utf8_arguments(int argc, char **argv) { return {argv, argv + argc}; }
#endif
}

int main(int argc, char **argv) {
    // The recording workers branch off before Qt starts.
    const std::string first = argc > 1 ? argv[1] : "";
    const auto worker_arguments = [&] {
        const auto args = utf8_arguments(argc, argv);
        return std::vector<std::string>(args.begin() + std::min<size_t>(2, args.size()), args.end());
    };
#ifdef Q_OS_MACOS
    if (first == "--probe-reexec") {
        if (!getenv("MallocLargeCache")) {
            setenv("MallocLargeCache", "0", 1);
            execv(argv[0], argv);
        }
        argc = 1;
        argv[1] = nullptr;
    }
#endif
    if (first == "--video-recorder-worker") return jietuba::video::worker_main(worker_arguments());
#ifdef Q_OS_WIN
    if (first == "--video-player-worker") return jietuba::video::player_main(worker_arguments());
    if (first == "--camera-worker") return jietuba::video::camera_main(worker_arguments());
#endif
    return jietuba::run(argc, argv);
}
