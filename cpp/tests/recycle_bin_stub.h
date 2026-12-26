#pragma once
#include "core/background_tasks.h"
#include "gif/recording_files.h"
#include "ui/dialogs.h"
#include <QApplication>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMutex>
#include <QPushButton>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <atomic>
#include <functional>

// Stands in for the recycle bin of whoever runs the tests: a folder.
class RecycleBin {
public:
    RecycleBin() {
        jietuba::recycle_bin() = [this](const QString &path) {
            called.release();
            if (hangs) resume.acquire();
            QMutexLocker lock(&mutex_);
            if (full || !QFile::rename(path, dir_.filePath(QFileInfo(path).fileName()))) return false;
            taken_ << QFileInfo(path).fileName();
            return true;
        };
    }
    ~RecycleBin() {
        resume.release(100);
        (void)QTest::qWaitFor([] { return !jietuba::background_tasks::busy(); }, 10000);
        jietuba::recycle_bin() = std::move(real_);
    }
    QStringList taken() const {
        QMutexLocker lock(&mutex_);
        return taken_;
    }
    QString path(const QString &name) const { return dir_.filePath(name); }
    std::atomic_bool full = false, hangs = false;
    QSemaphore called, resume;
private:
    std::function<bool(const QString &)> real_ = jietuba::recycle_bin();
    QTemporaryDir dir_;
    mutable QMutex mutex_;
    QStringList taken_;
};

// Answers the next modal question.
inline void answer_question(bool yes) {
    auto *poll = new QTimer(qApp);
    QObject::connect(poll, &QTimer::timeout, qApp, [poll, yes] {
        auto *dialog = qobject_cast<jietuba::StandardDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        poll->stop();
        poll->deleteLater();
        for (auto *button : dialog->button_box->buttons()) {
            const auto role = dialog->button_box->buttonRole(button);
            if ((role == QDialogButtonBox::YesRole || role == QDialogButtonBox::AcceptRole) == yes) return button->click();
        }
    });
    poll->start(10);
}
