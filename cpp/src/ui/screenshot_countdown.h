#pragma once
#include <QLabel>
#include <QTimer>

class QPaintEvent;
class QScreen;
class QShowEvent;

namespace jietuba {
class ScreenshotCountdown : public QLabel {
    Q_OBJECT
public:
    static constexpr int DEFAULT_SECONDS = 3;
    explicit ScreenshotCountdown(QScreen *screen, int seconds = DEFAULT_SECONDS);

signals:
    void finished();

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    QTimer timer_;
    int remaining_;
};
}
