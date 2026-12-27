#include "capture.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "canvas/view.h"
#include "capture/msaa_element_finder.h"
#include "capture/window_finder.h"
#include "settings/tool_settings.h"
#include "tools/toolbar.h"
#include "ui/toolbar_layout.h"
#include <QJsonArray>

namespace jietuba::demo {
namespace {
std::array<int, 4> edges(const QRect &rect) { return {rect.left(), rect.top(), rect.left() + rect.width(), rect.top() + rect.height()}; }
}

void arrange_toolbar(ToolSettingsManager *config, const QStringList &shown, const QStringList &folded) {
    QJsonArray layout;
    for (const auto &key : toolbar_layout::default_order())
        layout.append(QJsonArray{key, shown.contains(key) ? toolbar_layout::SHOW : folded.contains(key) ? toolbar_layout::MORE : toolbar_layout::SCREENSHOT.default_mode(key)});
    toolbar_layout::save_layout(*config, layout);
}

ScreenshotWindow *open_capture(Stage &stage, ToolSettingsManager *config, const QImage &desktop, const QList<Target> &targets) {
    // The system's own windows are not asked for their controls.
    config->set_smart_selection_mode("window");
    config->set_magnifier_enabled(false);
    auto *window = new ScreenshotWindow(config, desktop, QRectF(desktop.rect()));
    auto *view = window->view;
    view->window_finder->windows.clear();
    QList<QRect> controls;
    for (const auto &target : targets) {
        view->window_finder->windows.push_back({static_cast<quintptr>(view->window_finder->windows.size() + 1), edges(target.rect), "window"});
        controls += target.controls;
    }
    view->smart_selection_drills_to_elements = true;
    view->use_element_finder(std::make_unique<MSAAElementFinder>(view, [controls](quintptr, int x, int y, bool) {
        std::vector<MSAAElementSnapshot> found;
        for (const auto &control : controls)
            if (control.contains(x, y)) found.push_back({edges(control), 0});
        return found;
    }));
    view->apply_smart_selection_rect(view->get_smart_selection_rect(stage.pointer()), false);
    stage.wait_until([&] { return window->isVisible(); });
    return window;
}

void select_found(Stage &stage, ScreenshotWindow *window, const QPointF &at) {
    stage.move(at);
    stage.wait(220);
    stage.click(at);
    stage.wait_until([&] { return window->toolbar->isVisible(); });
    stage.wait(150);
}
}
