#include "app/permission_guide.h"
#include "core/platform_utils.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/ui_scale.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/theme.h"
#include <QCoreApplication>
#include <QDir>
#include <QLabel>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTimer>

namespace jietuba {
namespace {
using permissions::Kind;

constexpr int CHECK_MS = 1000;
// How long "Allowed" stays before the window closes.
constexpr int ALLOWED_MS = 1200;

QString guide_tr(const char *text) { return i18n_tr(text, "PermissionGuide"); }

std::function<void()> &quit_program() {
    static std::function<void()> quit;
    return quit;
}

QString purpose(Kind kind) {
    switch (kind) {
    case Kind::ScreenRecording: return guide_tr("jietuba needs it to take screenshots and record the screen.");
    case Kind::Accessibility: return guide_tr("jietuba needs it for mouse shortcuts, to show pressed keys in recordings, to scroll pages and to paste into other programs.");
    }
    return {};
}

// Opens the program again once this process has ended; false when there is no bundle to open.
bool open_again_after_exit() {
#ifdef Q_OS_MACOS
    QDir bundle(QCoreApplication::applicationDirPath());
    if (!bundle.cdUp() || !bundle.cdUp() || !bundle.dirName().endsWith(".app")) return false;
    return QProcess::startDetached("/bin/sh", reopen_arguments(QCoreApplication::applicationPid(), bundle.absolutePath(), "/usr/bin/open", 600));
#else
    return true;
#endif
}

class PermissionGuide : public StandardDialog {
public:
    explicit PermissionGuide(Kind kind)
        : StandardDialog(nullptr, guide_tr("%1 Permission Needed").arg(permission_name(kind)),
                         purpose(kind) + "\n\n" + guide_tr("In System Settings, open Privacy & Security > %1 and turn on jietuba.").arg(permission_name(kind))),
          kind_(kind) {
        setAttribute(Qt::WA_DeleteOnClose);
        state_ = new QLabel(this);
        state_->setObjectName("permission_state");
        state_->setWordWrap(true);
        content_layout()->addWidget(state_);
        auto *open = button_box->addButton(guide_tr("Open System Settings"), QDialogButtonBox::AcceptRole);
        open->setObjectName("permission_open");
        connect(open, &QPushButton::clicked, this, [kind] { request_permission(kind); });
        if (kind == Kind::ScreenRecording) {
            auto *reopen = button_box->addButton(guide_tr("Reopen jietuba"), QDialogButtonBox::ActionRole);
            reopen->setObjectName("permission_reopen");
            connect(reopen, &QPushButton::clicked, this, [this] { try_reopen(); });
        }
        auto *later = button_box->addButton(guide_tr("Later"), QDialogButtonBox::RejectRole);
        later->setObjectName("permission_later");
        connect(later, &QPushButton::clicked, this, &QDialog::reject);
        show_state(false);
        auto *timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this, timer] {
            if (!permissions::allowed(kind_)) {
                show_state(false);
                return;
            }
            show_state(true);
            if (kind_ == Kind::ScreenRecording) return;
            timer->stop();
            QTimer::singleShot(ALLOWED_MS, this, &QDialog::accept);
        });
        timer->start(CHECK_MS);
    }
    Kind kind() const { return kind_; }

private:
    void show_state(bool allowed) {
        QString text = allowed ? guide_tr("✓ Allowed") : guide_tr("Not allowed yet");
        if (kind_ == Kind::ScreenRecording)
            text += "\n" + guide_tr("Screen recording works after jietuba is opened again.");
        if (state_->text() == text) return;
        state_->setText(text);
        const auto &tokens = ui_tokens(this);
        set_own_style(state_, QString("color: %1; font: %2px %3; background: transparent;")
                                  .arg(allowed ? tokens.accent_strong : tokens.fg_muted).arg(dialog_scaled(13)).arg(FONT_FAMILY));
        // The line may take more height in the new state; before the first show the layout sizes the window.
        if (isVisible()) resize(size().expandedTo(sizeHint()));
    }

    void try_reopen() {
        if (!reopen_program()) state_->setText(guide_tr("Could not reopen. Quit jietuba and open it again."));
    }

    Kind kind_;
    QLabel *state_ = nullptr;
};
}

QString permission_name(Kind kind) {
    switch (kind) {
    case Kind::ScreenRecording: return guide_tr("Screen & System Audio Recording");
    case Kind::Accessibility: return guide_tr("Accessibility");
    }
    return {};
}

void request_permission(Kind kind) {
    if (!permissions::allowed(kind)) permissions::ask_system(kind);
    permissions::open_settings(kind);
}

bool reopen_program() {
    if (!open_again_after_exit()) {
        log_warning(T("无法重新打开程序"), "Permissions");
        return false;
    }
    if (quit_program()) quit_program()();
    return true;
}

QStringList reopen_arguments(qint64 pid, const QString &bundle, const QString &opener, int tenths) {
    // Still running when the time is up: the quit was called off, and a second copy would end it.
    const QString script = "n=0; while kill -0 \"$1\" 2>/dev/null; do [ $n -lt \"$4\" ] || exit 0; sleep 0.1; n=$((n+1)); done; exec \"$3\" -n \"$2\"";
    return {"-c", script, "sh", QString::number(pid), bundle, opener, QString::number(tenths)};
}

QDialog *show_permission_guide(Kind kind) {
    static QPointer<PermissionGuide> open;
    if (open && open->kind() != kind) delete open;
    if (!open) open = new PermissionGuide(kind);
#ifdef Q_OS_MACOS
    // A window brings the program to the front only as it shows.
    else open->hide();
#endif
    // Asked for by a shortcut or the menu, while another program is in front.
    open->show();
    // This one may lie over the page a long screenshot is being taken of.
    if (kind == Kind::Accessibility) set_window_exclude_from_capture(static_cast<quintptr>(open->winId()), true);
    open->raise();
    open->activateWindow();
    return open;
}

void install_permission_guide(std::function<void()> quit) {
    quit_program() = std::move(quit);
    permissions::set_guide([](Kind kind) { show_permission_guide(kind); });
}
}
