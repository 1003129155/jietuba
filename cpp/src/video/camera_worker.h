#pragma once
#include <string>
#include <vector>

// The camera shown while recording is read in a process of its own (--camera-worker <source> <memory>): a driver
// that hangs or leaks goes with it, and with it the camera's light. source is the symbolic link of a camera,
// its unique id on macOS, or a video file in its place; memory names the memory shared (core/shared_memory).
//
// Each {"command": "picture", "width", "height", "mirror"} is answered with one picture taken after it, cropped to
// that shape and scaled to it: RGB32 lines in the memory and the event "picture" with its size.
namespace jietuba::video {
struct CameraMode {
    int width = 0;
    int height = 0;
    double fps = 0;
    // 0: uncompressed, 1: single JPEG pictures, 2: a video stream.
    int compression = 0;
};
// The indices of the modes, best first: smooth, then nearest to 1280 x 720, then little to decode.
std::vector<int> camera_modes_by_preference(const std::vector<CameraMode> &modes);

int camera_main(const std::vector<std::string> &args);
}
