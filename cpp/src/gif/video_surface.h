#pragma once
#include <QSize>
#include <QWidget>
#include <memory>

// Shows the picture another process draws. It never passes through this one, which only
// holds the handle, so no graphics driver is loaded here.
namespace jietuba {
class VideoSurface : public QWidget {
    Q_OBJECT
public:
    explicit VideoSurface(QWidget *parent = nullptr);
    ~VideoSurface() override;
    // handle is a composition surface of process_id with a picture of size, scaled to this
    // widget. False when it cannot be shown.
    bool show_surface(qint64 process_id, quintptr handle, const QSize &size);
    void clear_surface();
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    struct Composition;
    void fit();
    std::unique_ptr<Composition> composition_;
    QSize size_;
};
}
