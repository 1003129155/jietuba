#pragma once
#include <QList>
#include <QRect>
#include <QStringList>

class QImage;

namespace jietuba {
class ScreenshotWindow;
class ToolSettingsManager;
}

namespace jietuba::demo {
class Stage;

// A window in the picture of the desktop, and the controls in it that the capture finds.
struct Target {
    QRect rect;
    QList<QRect> controls;
};

// The capture toolbar with the default buttons, but these shown and those folded.
void arrange_toolbar(ToolSettingsManager *config, const QStringList &shown, const QStringList &folded);
// Opens the capture over desktop as its hotkey does; the first target is the topmost window.
ScreenshotWindow *open_capture(Stage &stage, ToolSettingsManager *config, const QImage &desktop, const QList<Target> &targets);
// Clicks at, which selects what the capture has found there, and waits for the toolbar.
void select_found(Stage &stage, ScreenshotWindow *window, const QPointF &at);
}
