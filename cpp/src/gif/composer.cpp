#include "gif/composer.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "ui/dialogs.h"
#include "ui/wait_bar.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryFile>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "GifRecorder"); }
}

ComposeWorker::ComposeWorker(ComposeOptions options) : options_(std::move(options)) { options_.speed_multiplier = std::max(0.1, options_.speed_multiplier); }

void ComposeWorker::cancel() {
    cancel_ = true;
    if (options_.store) options_.store->cancel_export();
}

void ComposeWorker::run() {
    try {
        if (!options_.store) {
            emit finished(false, ComposeResult(), true);
            return;
        }
        const auto result = compose();
        emit finished(true, result, false);
    } catch (const std::exception &e) {
        log_error(T("GIF 合成失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
        emit finished(false, ComposeResult(), false);
    }
}

ComposeResult ComposeWorker::compose() {
    const bool need_bytes = !options_.path.has_value();
    const bool is_webp = options_.format == gifrecorder::AnimationFormat::WebP;
    QString out_path;
    if (need_bytes) {
        QTemporaryFile temp(QDir(QDir::tempPath()).filePath(is_webp ? "jietuba_XXXXXX.webp" : "jietuba_XXXXXX.gif"));
        temp.setAutoRemove(false);
        if (!temp.open()) throw std::runtime_error(temp.errorString().toStdString());
        out_path = temp.fileName();
        temp.close();
    } else {
        out_path = *options_.path;
    }
    const bool ok = do_compose(out_path);
    if (!ok) {
        QFile temp(out_path);
        if (need_bytes && !temp.remove()) log_exception(temp.errorString() + ": " + out_path, T("GIF 取消后删除临时文件"));
        return {};
    }
    if (!need_bytes) return out_path;
    QFile file(out_path);
    QByteArray bytes;
    if (file.open(QIODevice::ReadOnly)) bytes = file.readAll();
    file.close();
    if (!file.remove()) log_exception(file.errorString() + ": " + out_path, T("GIF 读取后删除临时文件"));
    return bytes;
}

bool ComposeWorker::do_compose(const QString &out_path) {
    // The output size: scaled to gif_width with an even height, or the original.
    int gif_width = options_.gif_width;
    int gif_height = 0;
    const auto &store = *options_.store;
    if (gif_width > 0 && store.width() > 0) {
        const double ratio = static_cast<double>(gif_width) / store.width();
        gif_height = std::max(2, static_cast<int>(store.height() * ratio));
        gif_height = gif_height % 2 == 0 ? gif_height : gif_height - 1;
    } else {
        gif_width = store.width();
        gif_height = store.height();
    }
    log_info(T("导出动图: {width}x{height}", {{"width", gif_width}, {"height", gif_height}}), "GIF");

    // Returning false cancels.
    auto progress = [this](size_t done, size_t total) {
        emit this->progress(static_cast<int>(done), static_cast<int>(total));
        return !cancel_;
    };
    try {
        const bool with_cursor = options_.cursor_sprites && options_.cursor_infos && !options_.cursor_infos->empty();
        store.export_animation(options_.format, out_path, gif_width, gif_height, 0, options_.frame_start, options_.frame_end, progress,
                               with_cursor ? &*options_.cursor_sprites : nullptr, with_cursor ? &*options_.cursor_infos : nullptr, options_.speed_multiplier,
                               options_.pictures);
    } catch (const std::exception &e) {
        if (QString::fromUtf8(e.what()).contains("cancelled")) return false;
        log_error(T("动图导出失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
        return false;
    }
    const QFileInfo info(out_path);
    const double size_kb = info.isFile() ? info.size() / 1024.0 : 0.0;
    log_info(T("动图导出完成: {out_path} ({size_kb:.1f} KB)", {{"out_path", out_path}, {"size_kb", size_kb}}), "GIF");
    return true;
}

ComposerProgressDialog::ComposerProgressDialog(QWidget *) : QFrame(nullptr) {
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    set_keeps_front(*this);
    bar_ = new WaitBar(this);
    setFixedSize(bar_->size());
}

void ComposerProgressDialog::start(ComposeOptions options, QPoint center) {
    move(center.x() - width() / 2, center.y() - height() / 2);
    qRegisterMetaType<ComposeResult>();
    auto *thread = new QThread;
    auto *worker = new ComposeWorker(std::move(options));
    worker->moveToThread(thread);
    connect(thread, &QThread::started, worker, &ComposeWorker::run);
    // Deleted in its own thread as the thread finishes: once the thread has ended, a deleteLater never runs.
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &ComposeWorker::progress, bar_, &WaitBar::set_progress);
    connect(worker, &ComposeWorker::finished, this, &ComposerProgressDialog::on_finished);
    thread_ = thread;
    worker_ = worker;
    thread->start();
    show();
}

void ComposerProgressDialog::cancel() {
    if (worker_) worker_->cancel();
}

void ComposerProgressDialog::on_finished(bool ok, const ComposeResult &result, bool unavailable) {
    worker_ = nullptr;
    if (thread_) {
        thread_->quit();
        thread_->wait();
        thread_->deleteLater();
        thread_ = nullptr;
    }
    hide();
    if (!ok && unavailable)
        show_modeless_warning_dialog(nullptr, tr_text("gifrecorder unavailable"),
                            tr_text("The gifrecorder module was not found, so the GIF cannot be exported.\n\nMake sure gifrecorder is installed correctly."));
    deleteLater();
    emit composed(ok ? result : ComposeResult());
}
}
