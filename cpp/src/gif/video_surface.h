#pragma once
#include <QSize>
#include <QWidget>
#include <memory>

// Shows a video's picture. On Windows another process draws it: it never passes through this one, which only holds the
// handle, so no graphics driver is loaded here. On macOS it is the system's player's.
namespace jietuba {
class VideoSurface : public QWidget {
    Q_OBJECT
public:
    explicit VideoSurface(QWidget *parent = nullptr);
    ~VideoSurface() override;
#ifdef Q_OS_WIN
    // handle is a composition surface of process_id with a picture of size, scaled to this
    // widget. False when it cannot be shown.
    bool show_surface(qint64 process_id, quintptr handle, const QSize &size);
#else
    // The picture of an AVPlayer, scaled to this widget.
    void show_player(void *player);
    // The first one is there; without a real window nothing shows, and none is to be waited for.
    bool has_picture() const;
#endif
    void clear_surface();
#ifdef Q_OS_WIN
protected:
    void resizeEvent(QResizeEvent *event) override;
#endif
private:
    struct Composition;
    std::shared_ptr<Composition> composition_;
#ifdef Q_OS_WIN
    void fit();
    QSize size_;
#endif
};
}
