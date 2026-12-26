#include "ui/toast.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/theme.h"
#include <QApplication>
#include <QCursor>
#include <QPropertyAnimation>
#include <QRegularExpression>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace jietuba {
Toast::Toast(const QString &text, const QRect &corner_area) : QWidget(nullptr), corner_area_(corner_area) {
    setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowTransparentForInput);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_DeleteOnClose, true);

    const auto &t = ui_tokens();
    label = new QLabel(this);
    label->setTextFormat(Qt::PlainText);
    label->setStyleSheet(QString("QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: %4px; padding: %5px %6px; font: %7px %8; }")
                             .arg(t.popup_background, t.fg, t.window_border)
                             .arg(dialog_scaled(8))
                             .arg(dialog_scaled(6))
                             .arg(dialog_scaled(12))
                             .arg(dialog_scaled(13))
                             .arg(FONT_FAMILY));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(label);

    hold_.setSingleShot(true);
    hold_.setInterval(HOLD_MS);
    connect(&hold_, &QTimer::timeout, this, &Toast::fade_out);
    anchor_ = QCursor::pos();
    set_text(text);
    if (motion::duration(FADE_MS) > 0) setWindowOpacity(0.0);
    show();
    fade_to(1.0);
}

void Toast::set_text(const QString &text) {
    label->ensurePolished();
    static const QRegularExpression whitespace(R"(\s+)", QRegularExpression::UseUnicodePropertiesOption);
    const auto line = text.split(whitespace, Qt::SkipEmptyParts).join(' ');
    label->setText(label->fontMetrics().elidedText(line, Qt::ElideRight, dialog_scaled(MAX_TEXT_WIDTH)));
    adjustSize();
    place();
}

void Toast::set_lines(const QStringList &lines) {
    label->setText(lines.join('\n'));
    adjustSize();
    place();
}

void Toast::finish(const QString &text) {
    set_text(text);
    finish();
}

void Toast::finish() {
    if (finished_) return;
    finished_ = true;
    hold_.start();
}

void Toast::show_again(const QString &text, const QRect &corner_area) {
    corner_area_ = corner_area;
    finished_ = false;
    hold_.stop();
    set_text(text);
    fade_to(1.0);
}

void Toast::fade_to(qreal opacity) {
    if (fade_) {
        fade_->disconnect(this);
        fade_->stop();
    }
    const int duration = motion::duration(FADE_MS);
    if (duration <= 0 && opacity > 0) {
        setWindowOpacity(opacity);
        return;
    }
    auto *fade = new QPropertyAnimation(this, "windowOpacity", this);
    fade->setDuration(std::max(1, duration));
    fade->setStartValue(windowOpacity());
    fade->setEndValue(opacity);
    if (opacity <= 0) connect(fade, &QPropertyAnimation::finished, this, &QWidget::close);
    fade_ = fade;
    fade->start(QAbstractAnimation::DeleteWhenStopped);
}

void Toast::fade_out() { fade_to(0.0); }

void Toast::place() {
    const int offset = dialog_scaled(16);
    if (corner_area_.isValid()) {
        // The text can be wider than a small area at the edge of the screen.
        const auto *screen = QApplication::screenAt(corner_area_.center());
        const QPoint least = screen ? screen->geometry().topLeft() : corner_area_.topLeft();
        move(std::max(corner_area_.right() + 1 - offset - width(), least.x()), std::max(corner_area_.bottom() + 1 - offset - height(), least.y()));
        return;
    }
    auto *screen = QApplication::screenAt(anchor_);
    if (!screen) screen = QApplication::primaryScreen();
    const auto area = screen->availableGeometry();
    const int x = std::min(anchor_.x() + offset, area.right() - width());
    int y = anchor_.y() + offset;
    if (y + height() > area.bottom()) y = anchor_.y() - offset - height();
    move(std::max(x, area.left()), std::max(y, area.top()));
}

Toast *show_toast(const QString &text) {
    auto *toast = new Toast(text);
    toast->finish();
    return toast;
}

Toast *show_corner_toast(const QString &text, const QRect &corner_area) {
    static QPointer<Toast> current;
    // One that finished fading is closed and about to be deleted.
    if (current && current->isVisible()) current->show_again(text, corner_area);
    else current = new Toast(text, corner_area);
    current->finish();
    return current;
}
}
