#include "clipboard/core/storage_move.h"
#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QTemporaryDir>
#include <stdexcept>

namespace jietuba::clipboard {
namespace {
struct Entry {
    QString source;
    QString name;
    qint64 size;
    QDateTime modified;
};

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

bool inside(const QString &path, const QString &folder) {
    return path.compare(folder, Qt::CaseInsensitive) == 0 || path.startsWith(folder + "/", Qt::CaseInsensitive);
}

QList<Entry> collect(const QString &db) {
    QList<Entry> files;
    for (const char *suffix : {"", "-wal", "-shm"}) {
        const QFileInfo info(db + suffix);
        if (info.isFile()) files.append({info.filePath(), QString("clipboard.db") + suffix, info.size(), info.lastModified()});
    }
    const QDir images(QFileInfo(db).dir().filePath("images"));
    if (images.exists()) {
        QDirIterator it(images.path(), QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo info(it.next());
            files.append({info.filePath(), "images/" + images.relativeFilePath(info.filePath()), info.size(), info.lastModified()});
        }
    }
    return files;
}

void copy_file(const Entry &entry, const QString &path, qint64 &done, qint64 total,
               const std::function<void(qint64, qint64)> &progress) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) fail("Cannot create folder for " + path);
    QFile src(entry.source), dst(path);
    if (!src.open(QIODevice::ReadOnly)) fail(src.errorString() + ": " + entry.source);
    if (!dst.open(QIODevice::WriteOnly | QIODevice::NewOnly)) fail(dst.errorString() + ": " + path);
    QByteArray buffer(1024 * 1024, Qt::Uninitialized);
    qint64 copied = 0;
    for (;;) {
        const auto count = src.read(buffer.data(), buffer.size());
        if (count < 0) fail(src.errorString() + ": " + entry.source);
        if (!count) break;
        if (dst.write(buffer.constData(), count) != count) fail(dst.errorString() + ": " + path);
        copied += count;
        done += count;
        if (progress) progress(done, total);
    }
    if (copied != entry.size || src.error() != QFileDevice::NoError) fail("Incomplete copy of " + entry.source);
    if (!dst.flush() || dst.size() != entry.size) fail("Incomplete write to " + path);
    dst.setFileTime(entry.modified, QFileDevice::FileModificationTime);
    dst.setFileTime(QFileInfo(src).lastRead(), QFileDevice::FileAccessTime);
    dst.close();
    if (dst.error() != QFileDevice::NoError) fail(dst.errorString() + ": " + path);
}

void move_entry(const QDir &from, const QDir &to, const QString &name) {
    if (!QDir().rename(from.filePath(name), to.filePath(name))) fail("Cannot move " + from.filePath(name));
}
}

StorageMoveResult move_storage(const QString &source_db, const QString &target_dir,
                               const std::function<bool(const QString &)> &activate,
                               const std::function<void(qint64, qint64)> &progress) {
    const QFileInfo db(source_db);
    const QDir target(target_dir);
    const QString from = db.dir().canonicalPath(), to = target.canonicalPath();
    if (!db.isFile() || from.isEmpty() || to.isEmpty() || from.compare(to, Qt::CaseInsensitive) == 0 ||
        inside(to, from + "/images") || inside(from, to + "/images"))
        return {false, "Invalid clipboard storage paths: " + source_db + ", " + target_dir};

    QTemporaryDir staging(target.filePath(".clipboard_migration_tmp-XXXXXX"));
    QTemporaryDir backup(target.filePath(".clipboard_migration_backup-XXXXXX"));
    if (!staging.isValid() || !backup.isValid()) return {false, "Cannot prepare migration in " + target_dir};
    const QDir staged(staging.path()), saved(backup.path());
    const QStringList names{"clipboard.db", "clipboard.db-wal", "clipboard.db-shm", "images"};
    QStringList backed_up, installed;
    QList<Entry> files;
    try {
        files = collect(db.absoluteFilePath());
        qint64 total = 0, done = 0;
        for (const auto &entry : files) total += entry.size;
        for (const auto &entry : files) copy_file(entry, staged.filePath(entry.name), done, total, progress);
        if (!staged.exists("clipboard.db")) fail("Missing database: " + source_db);
        for (const auto &name : names) {
            if (!target.exists(name)) continue;
            move_entry(target, saved, name);
            backed_up.append(name);
        }
        for (const auto &name : names) {
            if (!staged.exists(name)) continue;
            move_entry(staged, target, name);
            installed.append(name);
        }
        const auto path = QDir::toNativeSeparators(target.absoluteFilePath("clipboard.db"));
        if (!activate(path)) fail("Cannot activate " + path);
    } catch (const std::exception &error) {
        QString message = QString::fromUtf8(error.what());
        // A backup failure must restore earlier entries without touching the locked one.
        for (auto it = installed.crbegin(); it != installed.crend(); ++it)
            if (target.exists(*it) && !QDir().rename(target.filePath(*it), staged.filePath(*it)))
                message += "\nCannot undo " + target.filePath(*it);
        for (auto it = backed_up.crbegin(); it != backed_up.crend(); ++it) {
            if (!QDir().rename(saved.filePath(*it), target.filePath(*it))) {
                backup.setAutoRemove(false);
                message += "\nBackup: " + saved.filePath(*it);
            }
        }
        return {false, message};
    }

    // The backup is removed recursively, which would follow a linked folder into the data it points at.
    for (const auto &name : backed_up) {
        const QFileInfo info(saved.filePath(name));
        if (info.isDir() && (info.isSymLink() || info.isJunction()) && !QDir().rmdir(info.filePath())) {
            backup.setAutoRemove(false);
            return {true, "Cannot remove " + info.filePath()};
        }
    }
    // Only the files that were copied; anything else in the old folder stays.
    for (const auto &entry : files)
        if (QFileInfo::exists(entry.source) && !QFile::remove(entry.source)) return {true, "Cannot remove " + entry.source};
    db.dir().rmdir("images");
    return {true, {}};
}
}
