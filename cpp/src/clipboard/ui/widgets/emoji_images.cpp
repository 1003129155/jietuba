#include "clipboard/ui/widgets/emoji_images.h"
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFont>
#include <QPainter>
#include <QThread>
#include <algorithm>
#include <cmath>

namespace jietuba::clipboard {
namespace {
// Emoji a worker draws before handing them over: big enough to keep the hand-overs few, small enough for the
// ones in view to show up a few at a time.
constexpr int BATCH = 6;
}

EmojiImages::EmojiImages(QObject *parent) : QObject(parent) {
    pool_.setMaxThreadCount(std::clamp(QThread::idealThreadCount() - 1, 1, 6));
    // Idle workers end soon, and the glyph caches Qt keeps per thread go with them.
    pool_.setExpiryTimeout(10000);
    ready_timer_.setSingleShot(true);
    ready_timer_.setInterval(16);
    connect(&ready_timer_, &QTimer::timeout, this, &EmojiImages::ready);
}

EmojiImages::~EmojiImages() {
    {
        QMutexLocker lock(&shared_.mutex);
        shared_.stopped = true;
        shared_.queue.clear();
    }
    pool_.waitForDone();
}

void EmojiImages::set_size(int glyph_px, int side_px, qreal dpr) {
    {
        QMutexLocker lock(&shared_.mutex);
        if (shared_.glyph_px == glyph_px && shared_.side_px == side_px && qFuzzyCompare(shared_.dpr, dpr)) return;
        ++shared_.generation;
        shared_.queue.clear();
        shared_.pending.clear();
        shared_.glyph_px = glyph_px;
        shared_.side_px = side_px;
        shared_.dpr = dpr;
    }
    images_.clear();
}

void EmojiImages::clear() {
    {
        QMutexLocker lock(&shared_.mutex);
        ++shared_.generation;
        shared_.queue.clear();
        shared_.pending.clear();
    }
    images_.clear();
}

void EmojiImages::request(const QStringList &emojis, bool urgent) {
    {
        QMutexLocker lock(&shared_.mutex);
        if (shared_.glyph_px <= 0) return;
        QStringList front;
        for (const QString &emoji : emojis) {
            if (images_.contains(emoji)) continue;
            if (!shared_.pending.contains(emoji)) {
                shared_.pending.insert(emoji);
                if (urgent) front.append(emoji);
                else shared_.queue.append(emoji);
            } else if (urgent && shared_.queue.removeOne(emoji)) {
                front.append(emoji);
            }
        }
        if (!front.isEmpty()) shared_.queue = front + shared_.queue;
    }
    start_workers();
}

void EmojiImages::start_workers() {
    QMutexLocker lock(&shared_.mutex);
    while (shared_.running < pool_.maxThreadCount() && shared_.running * BATCH < shared_.queue.size()) {
        ++shared_.running;
        // The destructor waits for the workers, so `this` outlives them; a hand-over still queued when it goes is dropped.
        pool_.start([this] {
            for (;;) {
                QStringList batch;
                int generation = 0, glyph = 0, side = 0;
                qreal dpr = 1.0;
                {
                    QMutexLocker worker_lock(&shared_.mutex);
                    if (shared_.stopped || shared_.queue.isEmpty()) {
                        --shared_.running;
                        return;
                    }
                    batch = shared_.queue.mid(0, BATCH);
                    shared_.queue.remove(0, batch.size());
                    generation = shared_.generation;
                    glyph = static_cast<int>(std::lround(shared_.glyph_px * shared_.dpr));
                    side = static_cast<int>(std::lround(shared_.side_px * shared_.dpr));
                    dpr = shared_.dpr;
                }
                QFont font;
                font.setFamilies({"Segoe UI Emoji", "Apple Color Emoji", "Noto Color Emoji"});
                font.setPixelSize(glyph);
                QList<std::pair<QString, QImage>> drawn;
                for (const QString &emoji : batch) {
                    QImage image(side, side, QImage::Format_ARGB32_Premultiplied);
                    image.fill(Qt::transparent);
                    QPainter painter(&image);
                    painter.setFont(font);
                    painter.drawText(image.rect(), Qt::AlignCenter, emoji);
                    painter.end();
                    image.setDevicePixelRatio(dpr);
                    drawn.append({emoji, image});
                }
                QMetaObject::invokeMethod(this, [this, generation, drawn] { deliver(generation, drawn); }, Qt::QueuedConnection);
            }
        });
    }
}

void EmojiImages::deliver(int generation, const QList<std::pair<QString, QImage>> &batch) {
    QMutexLocker lock(&shared_.mutex);
    if (generation != shared_.generation) return;
    for (const auto &[emoji, image] : batch) {
        images_.insert(emoji, image);
        shared_.pending.remove(emoji);
    }
    lock.unlock();
    if (!ready_timer_.isActive()) ready_timer_.start();
}

bool EmojiImages::wait_until_idle(int timeout_ms) {
    const QDeadlineTimer deadline(timeout_ms);
    while (!deadline.hasExpired()) {
        QCoreApplication::processEvents();
        bool idle = false;
        {
            QMutexLocker lock(&shared_.mutex);
            idle = shared_.queue.isEmpty() && shared_.running == 0 && shared_.pending.isEmpty();
        }
        if (idle) return true;
        QThread::msleep(5);
    }
    return false;
}
}
