#pragma once
#include "ui/motion.h"
#include <QLabel>
#include <QPoint>
#include <QPointer>
#include <QPropertyAnimation>
#include <QRect>
#include <QTimer>
#include <QWidget>

namespace jietuba {
// One line of feedback next to the cursor: takes no focus and no mouse input, then
// fades out by itself. Reports results of shortcuts that skip a result window; the
// user goes back to the source application to paste, so focus must stay there.
//
// Shown on construction; after finish() it stays HOLD_MS, then fades and deletes
// itself. Callers waiting for a result construct it first and finish() later;
// one-off messages use show_toast.
class Toast : public QWidget {
    Q_OBJECT
public:
    static constexpr int HOLD_MS = 1500;
    static constexpr int FADE_MS = motion::MID_MS;
    static constexpr int MAX_TEXT_WIDTH = 360;
    // corner_area: at its bottom right instead of beside the cursor.
    explicit Toast(const QString &text, const QRect &corner_area = {});
    // Line breaks collapse to spaces and long text is elided: one line only.
    void set_text(const QString &text);
    // Lines shown whole, for what takes more than one.
    void set_lines(const QStringList &lines);
    void finish();
    void finish(const QString &text);
    // Shows new text again from the start, also while fading out.
    void show_again(const QString &text, const QRect &corner_area);
    QLabel *label;
private:
    void fade_to(qreal opacity);
    void fade_out();
    // Below right of the cursor, flipped above it at the screen's bottom edge; or in the corner.
    void place();
    // Follows the cursor at the moment of appearing, not afterwards.
    QPoint anchor_;
    QRect corner_area_;
    bool finished_ = false;
    QTimer hold_;
    QPointer<QPropertyAnimation> fade_;
};

Toast *show_toast(const QString &text);
// At the bottom right of corner_area, where a game's cursor locked in the middle does not put it
// over the picture. While one is still on screen it shows the new text instead of stacking another.
Toast *show_corner_toast(const QString &text, const QRect &corner_area);
}
