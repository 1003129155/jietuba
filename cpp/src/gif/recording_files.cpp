#include "gif/recording_files.h"
#include "core/background_tasks.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/save_locations.h"
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QStorageInfo>
#include <filesystem>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "GifRecordWindow"); }

constexpr qint64 COPY_BLOCK = 4 << 20;

// Never copies, as QFile::rename() does for a file that is in use.
bool rename_file(const QString &from, const QString &to) {
    if (QFileInfo::exists(to)) return false;
    std::error_code error;
    std::filesystem::rename(QFileInfo(from).filesystemAbsoluteFilePath(), QFileInfo(to).filesystemAbsoluteFilePath(), error);
    return !error;
}
}

std::function<bool(const QString &path)> &recycle_bin() {
    static std::function<bool(const QString &path)> take = [](const QString &path) { return QFile::moveToTrash(path); };
    return take;
}

void discard_recording(const QString &path) {
    try {
        background_tasks::start_thread([take = recycle_bin(), path] { if (!take(path)) QFile::remove(path); }, "DiscardRecording");
    } catch (const std::exception &error) {
        log_exception(error, "DiscardRecording");
    }
}

QString put_recording(const QString &written, const QString &target) {
    const QFileInfo info(target);
    const QString folder = info.absolutePath(), name = info.completeBaseName(), suffix = "." + info.suffix();
    QString replaced;
    if (info.exists()) {
        replaced = save_locations::first_free_path(folder, name + "_original", suffix);
        if (!rename_file(target, replaced)) replaced.clear();
    }
    if (rename_file(written, target)) {
        if (!replaced.isEmpty()) discard_recording(replaced);
        return target;
    }
    if (!replaced.isEmpty()) rename_file(replaced, target);
    const QString beside = save_locations::first_free_path(folder, name, suffix);
    return rename_file(written, beside) ? beside : written;
}

bool on_same_drive(const QString &file, const QString &other) {
    return QStorageInfo(QFileInfo(file).absolutePath()).rootPath() == QStorageInfo(QFileInfo(other).absolutePath()).rootPath();
}

CopyEnd copy_recording(const QString &from, const QString &to, const std::atomic_bool &stop, std::atomic<qint64> &copied) {
    QFile source(from), target(to);
    if (!source.open(QIODevice::ReadOnly) || !target.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return CopyEnd::Failed;
    QByteArray block(COPY_BLOCK, Qt::Uninitialized);
    CopyEnd end = CopyEnd::Stopped;
    while (!stop) {
        const qint64 size = source.read(block.data(), block.size());
        if (size > 0 && target.write(block.constData(), size) == size) {
            copied += size;
            continue;
        }
        end = size == 0 && target.flush() ? CopyEnd::Done : CopyEnd::Failed;
        break;
    }
    target.close();
    if (end != CopyEnd::Done) target.remove();
    return end;
}

QFileDialog *video_file_dialog(QWidget *parent, const QString &folder, const QString &name) {
    auto *dialog = new QFileDialog(parent, tr_text("保存 MP4 视频"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setFileMode(QFileDialog::AnyFile);
    dialog->setNameFilter(tr_text("MP4 视频 (*.mp4)"));
    dialog->setOption(QFileDialog::DontConfirmOverwrite, true);
    dialog->setDirectory(QDir::toNativeSeparators(folder));
    dialog->selectFile(name);
    dialog->setDefaultSuffix("mp4");
    return dialog;
}
}
