#include "gif/playback_controller.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "gif/key_effects.h"
#include "gif/playback_toolbar.h"
#include "settings/tool_settings.h"
#include "ui/toast.h"
#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileInfo>
#include <QMimeData>
#include <QUrl>
#include <utility>

namespace jietuba {
namespace {
// What the clipboard holds stays in memory.
constexpr qint64 MAX_COPIED_BYTES = 100 << 20;
}

PlaybackController::PlaybackController(const QRect &rect, RepositionFn reposition_fn, QObject *parent)
    : QObject(parent), rect_(rect), reposition_fn_(std::move(reposition_fn)) {}

PlaybackController::~PlaybackController() { PlaybackController::teardown(); }

void PlaybackController::prepare_layer(QWidget &layer) {
    layer.setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    set_keeps_front(layer);
}

void PlaybackController::set_keys(RecordedKeys keys, const QRect &area, double density) {
    if (!keys.wanted) return;
    keys_ = std::move(keys);
    density_ = density;
    keys_layer_ = new MarkOverlay({}, density);
    keys_layer_->setGeometry(area);
    keys_layer_->set_shown(true);
}

void PlaybackController::show_keys(KeyPlace place) {
    keys_layer_->set_marks(place == KeyPlace::Hidden ? PictureMarks() : key_effects(keys_.strokes, keys_layer_->size() * density_, place == KeyPlace::Top, density_));
}

void PlaybackController::show_layers(QWidget *picture, QWidget *mouse, PlaybackToolbar *toolbar) {
    picture_ = picture;
    mouse_ = mouse;
    playback_toolbar_ = toolbar;
    connect(toolbar, &PlaybackToolbar::play_pause, this, [this] { toggle_play(); });
    connect(toolbar, &PlaybackToolbar::speed_changed, this, [this](double speed) {
        log_debug(T("回放速度: {speed}", {{"speed", speed}}), "GIF");
        set_speed(speed);
    });
    connect(toolbar, &PlaybackToolbar::seek_requested, this, [this](int position) { seek(position); });
    connect(toolbar, &PlaybackToolbar::trim_changed, this, [this](int start, int end) { set_trim(start, end); });
    connect(toolbar, &PlaybackToolbar::save_requested, this, [this] { save(); });
    connect(toolbar, &PlaybackToolbar::copy_requested, this, [this] { copy(); });
    connect(toolbar, &PlaybackToolbar::rerecord, this, &PlaybackController::rerecord);
    connect(toolbar, &PlaybackToolbar::close_requested, this, [this] { close(); });
    if (keys_layer_) {
        toolbar->set_keys(!keys_.strokes.empty(), get_tool_settings_manager()->get_recording_keys_at_top() ? KeyPlace::Top : KeyPlace::Bottom);
        show_keys(toolbar->key_place());
        connect(toolbar, &PlaybackToolbar::key_place_selected, this, [this](KeyPlace place) {
            if (place != KeyPlace::Hidden) get_tool_settings_manager()->set_recording_keys_at_top(place == KeyPlace::Top);
            show_keys(place);
        });
    }

    picture->show();
    if (keys_layer_) {
        keys_layer_->show();
        raise_in_place(*keys_layer_);
    }
    mouse->show();
    raise_in_place(*mouse);
    toolbar->show();
    if (!reposition_fn_) return;
    reposition_fn_(toolbar);
    // After the toolbar has taken its new size.
    connect(&get_ui_scale(), &UIScaleManager::scale_changed, this, [this] {
        if (playback_toolbar_) reposition_fn_(playback_toolbar_);
    });
}

void PlaybackController::teardown() {
    if (playback_toolbar_) disconnect(playback_toolbar_, nullptr, this, nullptr);
    // This may run inside one of the toolbar's own signals.
    for (QWidget *widget : {static_cast<QWidget *>(playback_toolbar_), mouse_, static_cast<QWidget *>(keys_layer_), picture_}) {
        if (!widget) continue;
        widget->hide();
        widget->deleteLater();
    }
    playback_toolbar_ = nullptr;
    keys_layer_ = nullptr;
    mouse_ = picture_ = nullptr;
}

void PlaybackController::drop() {
    teardown();
    deleteLater();
}

void PlaybackController::close() {
    if (exporting_) {
        cancel_export();
        return;
    }
    // The second click of a double click on "cancel" finds the same button closing again.
    if (export_stopped_.isValid() && !export_stopped_.hasExpired(QApplication::doubleClickInterval())) return;
    emit close_requested();
}

void PlaybackController::rerecord() {
    if (exporting_ || !playback_toolbar_) return;
    log_info(T("重新录制（回放控制器）"), "GIF");
    emit rerecord_requested();
}

void PlaybackController::begin_export() {
    exporting_ = true;
    playback_toolbar_->set_saving(true);
}

void PlaybackController::end_export(bool done) {
    exporting_ = false;
    if (done || close_after_export_) {
        emit finished();
        return;
    }
    export_stopped_.start();
    if (playback_toolbar_) playback_toolbar_->set_saving(false);
}

void PlaybackController::copy_file(const QString &path, const QString &mime_type) {
    auto *mime = new QMimeData;
    mime->setUrls({QUrl::fromLocalFile(path)});
    if (!mime_type.isEmpty() && QFileInfo(path).size() <= MAX_COPIED_BYTES) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            log_error(T("复制到剪贴板失败: {e}", {{"e", file.errorString()}}), "GIF");
            delete mime;
            return;
        }
        const QByteArray bytes = file.readAll();
        mime->setData(mime_type, bytes);
        log_info(T("已复制到剪贴板 [{mime_type}], 大小={size} bytes", {{"mime_type", mime_type}, {"size", static_cast<qlonglong>(bytes.size())}}), "GIF");
    }
    QApplication::clipboard()->setMimeData(mime);
}

void PlaybackController::tell_saved(const QString &path) { show_toast(i18n_tr("Saved: %1", "Action").replace("%1", QFileInfo(path).fileName())); }
}
