#include "capture.h"
#include "scenes.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "camera_video.h"
#include "core/i18n.h"
#include "core/input_hub.h"
#include "core/native.h"
#include "core/ui_scale.h"
#include "gif/frame_recorder.h"
#include "gif/gifrecorder.h"
#include "gif/playback_toolbar.h"
#include "gif/record_toolbar.h"
#include "gif/record_window.h"
#include "settings/tool_settings.h"
#include "tools/toolbar.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QTemporaryDir>
#include <cmath>

namespace jietuba::demo {
namespace {
// Under the title bar of pages/player.html.
const QRect AREA(60, 92, 560, 366);

// A boat crossing the bay.
class Bay : public QWidget {
public:
    explicit Bay(const QImage &sea) : sea_(sea.scaled(AREA.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)) {
        setWindowFlags(Qt::FramelessWindowHint | Qt::Tool);
        clock_.start();
        connect(&timer_, &QTimer::timeout, this, qOverload<>(&QWidget::update));
        timer_.start(66);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.drawImage(0, 0, sea_);
        const double time = clock_.elapsed() / 1000.0;
        painter.translate(-60 + std::fmod(time * 34 + 90, width() + 120), 226 + 3 * std::sin(time * 3));
        painter.rotate(2.5 * std::sin(time * 2.2));
        painter.setPen(Qt::NoPen);
        const auto shape = [&](std::initializer_list<QPointF> points, const QColor &color) {
            painter.setBrush(color);
            painter.drawPolygon(QPolygonF(points));
        };
        shape({{-44, 0}, {48, 0}, {32, 24}, {-28, 24}}, "#e2574c");
        shape({{2, -4}, {2, -94}, {50, -10}}, Qt::white);
        shape({{-5, -8}, {-5, -80}, {-40, -14}}, "#ffe08a");
    }

private:
    QImage sea_;
    QElapsedTimer clock_;
    QTimer timer_;
};

QPushButton *button_with_tip(QWidget *toolbar, const char *tip, const char *context) {
    const QString text = i18n_tr(tip, context);
    for (auto *button : toolbar->findChildren<QPushButton *>())
        if (button->isVisible() && button->toolTip().startsWith(text)) return button;
    qFatal("demo: no button %s", tip);
}
}

bool record_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    arrange_toolbar(config, {}, {"cancel"});
    config->update_settings("arrow", {{"stroke_width", 9}});
    // The handles of a selected arrow would be recorded with it.
    config->set_auto_select_arrow(false);
    QTemporaryDir files;
    config->set_recording_save_location("custom");
    config->set_recording_save_path(files.path());
    // A video file stands in for the camera; the program reads it as it reads one, and its end is the camera's. It has
    // thirty pictures a second.
    QFile video(files.filePath("face.avi"));
    if (!video.open(QIODevice::WriteOnly)) return false;
    video.write(video_of(context.picture("record_face").scaled(320, 210, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).copy(40, 0, 240, 210).convertToFormat(QImage::Format_BGR888), 600));
    video.close();

    Stage stage(context.picture("record"));
    Bay bay(context.picture("record_sea"));
    bay.setGeometry(AREA);
    bay.show();
    stage.place({700, 400});
    stage.start(context.output);
    stage.wait(250);
    stage.move({480, 380});
    QImage desktop = stage.backdrop;
    QPainter(&desktop).drawImage(AREA.topLeft(), bay.grab().toImage());
    const QPointer<ScreenshotWindow> window = open_capture(stage, config, desktop, {{QRect(50, 40, 580, 428), {AREA}}});
    select_found(stage, window, {400, 330});
    stage.click(window->toolbar->gif_btn);
    auto *toolbar = stage.window_of<RecordToolbar>();
    toolbar->list_cameras = [&] { return std::vector<Camera>{{QDir::toNativeSeparators(video.fileName()), "Front camera"}}; };
    stage.wait(300);
    const auto tip = [&](const char *text) { return button_with_tip(toolbar, text, "GifRecordToolbar"); };
    stage.click_into(Stage::centre(tip("录制格式")), Qt::LeftButton, [&] { stage.click_action("WebP"); });
    stage.wait(200);
    stage.click_into(Stage::centre(tip("摄像头")), Qt::LeftButton, [&] { stage.click_action("Front camera"); });
    stage.wait(700);
    stage.click_into(Stage::centre(tip("按键显示")), Qt::LeftButton, [&] { stage.click_action(i18n_tr("只显示快捷键", "GifRecordToolbar")); });
    stage.wait(200);

    // The recorder's own pictures come from the real screen, which has nothing of this one: these take their place.
    auto *recorder = active_gif_window()->findChild<FrameRecorder *>();
    QElapsedTimer recorded;
    QTimer camera;
    QObject::connect(&camera, &QTimer::timeout, [&] {
        const auto store = recorder->store();
        if (!store) return;
        const QImage picture = QApplication::primaryScreen()->grabWindow(0, AREA.x() + 1, AREA.y() + 1, store->width(), store->height()).toImage().convertToFormat(QImage::Format_RGB888);
        QByteArray pixels;
        for (int y = 0; y < picture.height(); ++y) pixels.append(reinterpret_cast<const char *>(picture.constScanLine(y)), picture.width() * 3);
        char error[256] = {};
        jb_frame_store_push_rgb(store->handle(), reinterpret_cast<const uint8_t *>(pixels.constData()), static_cast<size_t>(pixels.size()), static_cast<uint32_t>(recorded.elapsed()), error, sizeof error);
    });
    stage.click(tip("开始录制"));
    qInfo() << "recording" << record_state_name(recorder->state());
    recorded.start();
    camera.start(66);
    stage.wait(300);
    stage.click(tip("箭头"));
    stage.drag({170, 160}, {288, 238}, 320);
    // Shortcuts pressed in the recorded program, as the listener for them tells.
    const auto shortcut = [&](int letter) {
        for (const auto &[key, pressed] : {std::pair(0xA2, true), std::pair(letter, true), std::pair(letter, false), std::pair(0xA2, false)}) {
            emit input_hub()->key("recording_keys", key, pressed, {"ctrl"}, 0);
            stage.wait(40);
        }
    };
    stage.wait(250);
    shortcut('C');
    stage.wait(500);
    shortcut('V');
    stage.wait(1500);
    camera.stop();
    stage.click(tip("停止录制"));

    // Played back with the shortcuts, the end cut off, and saved.
    auto *playback = stage.window_of<PlaybackToolbar>();
    stage.wait(400);
    const auto option = [&](const char *text) { return button_with_tip(playback, text, "GifPlaybackToolbar"); };
    stage.click(option("播放"));
    stage.wait(2600);
    auto *slider = playback->findChild<RangeSlider *>();
    const auto along = [&](double part) { return slider->mapToGlobal(QPointF(6 + part * (slider->width() - 12), slider->height() / 2.0)); };
    stage.drag(along(1), along(0.72), 380);
    stage.wait(300);
    stage.click(option("保存"));
    stage.wait(1800);
    const bool written = stage.stop();
    if (active_gif_window()) active_gif_window()->close_all();
    return written;
}
}
