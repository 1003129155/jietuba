#pragma once
#include <QString>
#include <atomic>
#include <functional>

class QFileDialog;
class QWidget;

// The files of recordings: written elsewhere, put in place and thrown away.
namespace jietuba {
// Takes a file into the recycle bin; false leaves it where it is. A stand-in for automated tests can take its place.
std::function<bool(const QString &path)> &recycle_bin();
// Throws a file away without making anything wait: into the recycle bin, or for good where that does not take it. One that
// is in use stays, and nobody is told how it went.
void discard_recording(const QString &path);
// Renames written to target and returns where it is now. A file already there is thrown away. Where it cannot be moved,
// written gets a free name.
QString put_recording(const QString &written, const QString &target);
bool on_same_drive(const QString &file, const QString &other);
enum class CopyEnd { Failed, Stopped, Done };
// Copies a file to a new one, which only a complete copy leaves behind. Safe to call on any thread.
CopyEnd copy_recording(const QString &from, const QString &to, const std::atomic_bool &stop, std::atomic<qint64> &copied);
// Not shown yet. It lets the name of an existing file pass.
QFileDialog *video_file_dialog(QWidget *parent, const QString &folder, const QString &name);
}
