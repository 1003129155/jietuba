#include "capture.h"
#include "scenes.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "core/ui_scale.h"
#include "pin/pin_manager.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "stitch/auto_scroll.h"
#include "stitch/scroll_toolbar.h"
#include "stitch/scroll_window.h"
#include "tools/toolbar.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QPainter>
#include <QSignalBlocker>
#include <QVariantAnimation>
#include <QWheelEvent>

namespace jietuba::demo {
namespace {
// Under the title bar of pages/reader.html.
const QRect PAGE(50, 88, 500, 462);

// The article, scrolled by the wheel; the capture takes its frames from the windows on the screen, this one among them.
class Article : public QWidget {
public:
    explicit Article(const QImage &page) : page_(page) {
        setWindowFlags(Qt::FramelessWindowHint | Qt::Tool);
        glide_.setDuration(150);
        glide_.setEasingCurve(QEasingCurve::OutCubic);
        connect(&glide_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            // Every step is a new picture of the whole page in the GIF.
            if (glide_.currentTime() < glide_.duration() && drawn_.isValid() && drawn_.elapsed() < 60) return;
            top_ = value.toInt();
            drawn_.start();
            update();
        });
        connect(&glide_, &QVariantAnimation::finished, this, [this] {
            if (scrolled) scrolled();
        });
    }
    void scroll_by(int pixels) {
        const int to = std::clamp(top_ + pixels, 0, page_.height() - height());
        glide_.stop();
        {
            // It reports the new end as it is set, before it starts.
            const QSignalBlocker blocker(glide_);
            glide_.setStartValue(top_);
            glide_.setEndValue(to);
        }
        glide_.start();
    }
    std::function<void()> scrolled;

protected:
    void paintEvent(QPaintEvent *) override { QPainter(this).drawImage(0, -top_, page_); }
    void wheelEvent(QWheelEvent *event) override {
        scroll_by(-event->angleDelta().y());
        event->accept();
    }

private:
    QImage page_;
    int top_ = 0;
    QVariantAnimation glide_;
    QElapsedTimer drawn_;
};

// The system tells the capture that its area has changed by comparing the real screen, which has nothing of this one.
// An explicit instantiation may name a private member.
template <auto MEMBER>
struct Opener {
    friend auto capture_when_still() { return MEMBER; }
};
auto capture_when_still();
}
template struct Opener<&ScrollCaptureWindow::capture_when_still>;

bool scroll_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    arrange_toolbar(config, {}, {"cancel"});
    const QImage page = context.picture("scroll_page");
    QImage desktop = context.picture("scroll");
    QPainter(&desktop).drawImage(PAGE.topLeft(), page, QRect(QPoint(0, 0), PAGE.size()));

    Stage stage(context.picture("scroll"));
    Article article(page);
    article.setGeometry(PAGE);
    article.show();
    stage.place({640, 500});
    stage.start(context.output);
    stage.wait(200);
    stage.move({420, 420});
    const QPointer<ScreenshotWindow> window = open_capture(stage, config, desktop, {{QRect(40, 36, 520, 524), {PAGE}}});
    select_found(stage, window, {330, 330});
    stage.click(window->toolbar->long_screenshot_btn);
    auto *capture = stage.window_of<ScrollCaptureWindow>();
    stage.passes_through = [&](QWidget *widget) { return widget == capture && capture->capture_rect.contains(stage.pointer().toPoint()); };
    article.scrolled = [&] { (capture->*capture_when_still())({}); };
    stage.wait_until([&] { return capture->screenshots > 0; });
    stage.wait(250);

    // By hand first, then by itself to the end.
    stage.move({330, 330});
    for (int i = 0; i < 3; ++i) {
        stage.wheel(-1);
        stage.wait(230);
    }
    stage.click(capture->toolbar->auto_scroll_btn);
    article.scrolled = {};
    for (int i = 0; i < 11; ++i) {
        article.scroll_by(150);
        stage.wait(STEP_INTERVAL_MS);
    }
    stage.wait(300);
    stage.click(capture->toolbar->pin_btn);
    stage.wait_until([&] { return !PinManager::instance()->get_all_pins().isEmpty(); });
    const QPointF middle(PinManager::instance()->get_all_pins().first()->geometry().center());
    stage.wait(250);
    stage.drag(middle, QPointF(720, middle.y()), 380);
    stage.wait(1800);
    return stage.stop();
}
}
