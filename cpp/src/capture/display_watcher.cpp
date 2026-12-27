#include "capture/display_watcher.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QScreen>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include "capture/mac_screen.h"
#endif

namespace jietuba {
#ifdef Q_OS_WIN
class DisplayChangeFilter : public QAbstractNativeEventFilter {
public:
    explicit DisplayChangeFilter(std::function<void()> on_message) : on_message_(std::move(on_message)) {}
    bool nativeEventFilter(const QByteArray &event_type, void *message, qintptr *) override {
        if ((event_type == "windows_generic_MSG" || event_type == "windows_dispatcher_MSG") && static_cast<MSG *>(message)->message == WM_DISPLAYCHANGE)
            on_message_();
        return false;
    }
private:
    std::function<void()> on_message_;
};
#else
// The screens' own signals report every change here, so no message is watched.
class DisplayChangeFilter : public QAbstractNativeEventFilter {
public:
    bool nativeEventFilter(const QByteArray &, void *, qintptr *) override { return false; }
};
#endif

DisplayChangeWatcher::DisplayChangeWatcher(std::function<void()> on_change, QObject *parent, int settle_ms) : QObject(parent), timer_(this) {
    timer_.setSingleShot(true);
    timer_.setInterval(settle_ms);
    connect(&timer_, &QTimer::timeout, this, [on_change = std::move(on_change)] { on_change(); });
#ifdef Q_OS_WIN
    window_ = std::make_unique<QWindow>();
    window_->create();
    filter_ = std::make_unique<DisplayChangeFilter>([this] { timer_.start(); });
    QCoreApplication::instance()->installNativeEventFilter(filter_.get());
#else
    const auto changed = [this] { timer_.start(); };
    const auto watch = [this, changed](QScreen *screen) { connect(screen, &QScreen::geometryChanged, this, changed); };
    for (auto *screen : QGuiApplication::screens()) watch(screen);
    connect(qGuiApp, &QGuiApplication::screenAdded, this, [watch, changed](QScreen *screen) {
        watch(screen);
        changed();
    });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, changed);
    connect(qGuiApp, &QGuiApplication::primaryScreenChanged, this, changed);
#ifdef Q_OS_MACOS
    wake_watch_ = mac::watch_screens_woke(changed);
#endif
#endif
}

DisplayChangeWatcher::~DisplayChangeWatcher() { close(); }

void DisplayChangeWatcher::close() {
    if (filter_ && QCoreApplication::instance()) QCoreApplication::instance()->removeNativeEventFilter(filter_.get());
#ifndef Q_OS_WIN
    wake_watch_.reset();
    if (qGuiApp) {
        qGuiApp->disconnect(this);
        for (auto *screen : QGuiApplication::screens()) screen->disconnect(this);
    }
#endif
    timer_.stop();
    if (window_) window_->destroy();
}
}
