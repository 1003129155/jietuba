#pragma once
#include <Qt>
#include <functional>

namespace jietuba::mac {
// Makes GIF recordings take their pictures from the system's screen capture. Repeated calls do nothing.
void provide_recording_frames();
// The mouse buttons down now, in whichever program.
Qt::MouseButtons pressed_mouse_buttons();

// Reports the wheel turning over other programs' windows, on the GUI thread: 1 for up, -1 for down.
class WheelMonitor {
public:
    explicit WheelMonitor(std::function<void(int)> turned);
    ~WheelMonitor();
    WheelMonitor(const WheelMonitor &) = delete;
    WheelMonitor &operator=(const WheelMonitor &) = delete;
private:
    void *monitor_;
};
}
