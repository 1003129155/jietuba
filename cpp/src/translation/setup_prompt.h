#pragma once
#include <functional>

class QDialog;
class QWidget;

namespace jietuba {
// Opens the settings window at the translation page; MainApp installs it. A capture or a pin cannot
// reach that window itself. Without an opener the request is dropped.
void set_translation_settings_opener(std::function<void()> opener);
void open_translation_settings();
// Says the engine is not set up and offers its settings, window-modal over parent and without waiting.
// Open Settings runs leaving first, after the dialog has closed, so a capture can close itself.
QDialog *ask_to_set_up_translation(QWidget *parent, std::function<void()> leaving = {});
}
