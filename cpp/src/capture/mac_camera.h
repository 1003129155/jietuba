#pragma once
#include <QImage>
#include <QString>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Cameras on macOS. Implemented in mac_camera.mm.
namespace jietuba::mac {
struct CameraDevice {
    // Stays the same when the camera is plugged in again.
    QString id;
    QString name;
};
// The connected ones, an iPhone in reach included, without opening any.
std::vector<CameraDevice> cameras();
// Has the system ask the user for the camera if it never has; answered is called when that is settled, on any thread.
void ask_for_camera(std::function<void()> answered);

// code is one the recording messages know, such as "camera_denied".
struct CameraError : std::runtime_error {
    CameraError(std::string code, const std::string &message) : std::runtime_error(message), code(std::move(code)) {}
    std::string code;
};

struct CameraMode {
    int width = 0;
    int height = 0;
    double fps = 0;
    int compression = 0;
};

// One open camera, or a video file in its place, given by its path. Main thread of a process that needs it for nothing
// else: it waits there. Everything throws CameraError.
class CameraReader {
public:
    // choose orders the camera's modes, best first.
    CameraReader(const QString &source, const std::function<std::vector<int>(const std::vector<CameraMode> &)> &choose);
    ~CameraReader();
    CameraReader(const CameraReader &) = delete;
    CameraReader &operator=(const CameraReader &) = delete;
    // The next picture, RGB32.
    QImage read();
    struct Source;
private:
    std::unique_ptr<Source> source_;
};
}
