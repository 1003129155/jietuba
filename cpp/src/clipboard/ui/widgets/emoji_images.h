#pragma once
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

namespace jietuba::clipboard {

// Emoji drawn once into images by worker threads. A color emoji glyph takes several milliseconds to rasterize,
// on the CPU and the GPU alike, so a screenful drawn as text stalls the page; drawn images cost almost nothing.
class EmojiImages : public QObject {
    Q_OBJECT
public:
    explicit EmojiImages(QObject *parent = nullptr);
    ~EmojiImages() override;
    // The glyph's pixel size and the square image's side, in logical pixels at this device pixel ratio;
    // a change drops every image.
    void set_size(int glyph_px, int side_px, qreal dpr);
    // Null while it is still being drawn.
    QImage image(const QString &emoji) const { return images_.value(emoji); }
    int count() const { return static_cast<int>(images_.size()); }
    // Queues the emoji not drawn yet; urgent ones, the ones in view, are drawn before the rest.
    void request(const QStringList &emojis, bool urgent);
    // Drops the images and the queue; requests start over.
    void clear();
    // Waits for the queue to run out, for tests.
    bool wait_until_idle(int timeout_ms);

signals:
    // Images arrived; coalesced to one per frame.
    void ready();

private:
    // What the workers share with the main thread. Declared before the pool, so it outlives the workers.
    struct Shared {
        QMutex mutex;
        QStringList queue;
        // Queued or being drawn.
        QSet<QString> pending;
        int generation = 0;
        int glyph_px = 0;
        int side_px = 0;
        qreal dpr = 1.0;
        int running = 0;
        bool stopped = false;
    };
    void start_workers();
    void deliver(int generation, const QList<std::pair<QString, QImage>> &batch);
    Shared shared_;
    QHash<QString, QImage> images_;
    QThreadPool pool_;
    QTimer ready_timer_;
};
}
