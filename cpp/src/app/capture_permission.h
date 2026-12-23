#pragma once
class QDialog;

namespace jietuba {
// Whether capturing can go ahead. Where the system has not allowed this program to record the screen,
// says so in place of a capture without any windows, and returns false.
bool check_capture_permission();
// The message itself; one at a time, brought forward when it is already open.
QDialog *show_capture_permission_dialog();
}
