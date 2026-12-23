#include "app/capture_permission.h"
#include "capture/capture_service.h"
#include "core/i18n.h"
#include "ui/dialogs.h"
#include <QPointer>

namespace jietuba {
namespace {
QString permission_tr(const char *text) { return i18n_tr(text, "CapturePermission"); }
}

bool check_capture_permission() {
    if (screen_capture_allowed()) return true;
    show_capture_permission_dialog();
    return false;
}

QDialog *show_capture_permission_dialog() {
    static QPointer<QDialog> open;
    if (!open) {
        open = show_modeless_warning_dialog(
            nullptr, permission_tr("Screen Recording Permission Needed"),
            permission_tr("Capturing needs permission to record the screen. Allow jietuba in System Settings, then open jietuba again."), false,
            permission_tr("Open System Settings"), [] { request_screen_capture(); });
    }
    // Asked for by a shortcut or the tray, while another program is in front.
    open->raise();
    open->activateWindow();
    return open;
}
}
