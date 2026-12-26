#pragma once
#include <QString>
#include <vector>

// The cameras that can be shown while recording.
namespace jietuba {
#ifdef Q_OS_WIN
constexpr bool CAMERA_SUPPORTED = true;
#else
constexpr bool CAMERA_SUPPORTED = false;
#endif

struct Camera {
    // Empty for none.
    QString id;
    QString name;
};

// The connected ones, without opening any; none when Windows cannot list them.
std::vector<Camera> connected_cameras();
}
