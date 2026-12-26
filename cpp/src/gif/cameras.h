#pragma once
#include <QString>
#include <functional>
#include <vector>

class QObject;

// The cameras that can be shown while recording.
namespace jietuba {
struct Camera {
    // Empty for none.
    QString id;
    QString name;
};

// The connected ones, without opening any; none when the system cannot list them.
std::vector<Camera> connected_cameras();
// Calls settled once the user has been asked for the camera, at once where that is not needed; not if context goes first.
// GUI thread.
void ask_for_camera(QObject *context, std::function<void()> settled);
}
