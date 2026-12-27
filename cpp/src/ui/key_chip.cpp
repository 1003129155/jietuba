#include "ui/key_chip.h"
#include "core/i18n.h"
#include "core/shortcut_manager.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "ui/fluent_lite/theme.h"
#include <QFontMetrics>
#include <QKeySequence>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "KeyChip"); }

#ifdef Q_OS_MACOS
// As the system's menus write them: symbols in this order, with nothing between.
const std::pair<const char *, const char *> MODIFIER_NAMES[] = {{"win", "⌃"}, {"meta", "⌃"}, {"alt", "⌥"}, {"shift", "⇧"}, {"ctrl", "⌘"}};
constexpr QLatin1StringView JOINER(""), PENDING(""), MENU_JOINER("");
#else
const std::pair<const char *, const char *> MODIFIER_NAMES[] = {{"ctrl", "Ctrl"}, {"shift", "Shift"}, {"alt", "Alt"}, {"win", "Win"}, {"meta", "Win"}};
constexpr QLatin1StringView JOINER(" + "), PENDING(" +"), MENU_JOINER("+");
#endif

// The part's place in MODIFIER_NAMES, or after them all.
qsizetype modifier_index(const QString &part) {
    return std::find_if(std::begin(MODIFIER_NAMES), std::end(MODIFIER_NAMES), [&](const auto &entry) { return part == QLatin1StringView(entry.first); }) - std::begin(MODIFIER_NAMES);
}

QString part_display(const QString &part) {
    if (const auto index = modifier_index(part); index < std::ssize(MODIFIER_NAMES)) return QString::fromUtf8(MODIFIER_NAMES[index].second);
    if (part == MOUSE_BUTTON_BACK) return tr_text("Mouse Back");
    if (part == MOUSE_BUTTON_FORWARD) return tr_text("Mouse Forward");
    if (part == MOUSE_BUTTON_MIDDLE) return i18n_tr("Middle", "InAppShortcut");
    const auto &parse_map = get_key_parse_map();
#ifdef Q_OS_MACOS
    if (const auto it = parse_map.find(part); it != parse_map.end()) return QKeySequence(*it).toString(QKeySequence::NativeText);
#endif
    if (const auto it = parse_map.find(part); it != parse_map.end() && get_key_display_map().contains(*it)) return get_key_display_map().value(*it);
    // Letters, digits and F keys in capitals; other rare key names capitalised.
    return part.size() <= 3 ? part.toUpper() : part.left(1).toUpper() + part.mid(1).toLower();
}
}

std::pair<QStringList, bool> shortcut_display_parts(const QString &value) {
    const QString text = value.trimmed().toLower();
    if (text.isEmpty()) return {{}, false};
    const bool pending = text.endsWith("+") && !text.endsWith("++");
    QStringList parts;
    for (const auto &part : text.split('+'))
        if (!part.isEmpty()) parts.append(part);
    if (text.endsWith("++")) parts.append("+");
#ifdef Q_OS_MACOS
    std::stable_sort(parts.begin(), parts.end(), [](const QString &a, const QString &b) { return modifier_index(a) < modifier_index(b); });
#endif
    QStringList display;
    for (const auto &part : parts) display.append(part_display(part));
    return {display, pending};
}

QString format_shortcut_text(const QString &value) {
    const auto [parts, pending] = shortcut_display_parts(value);
    return parts.join(JOINER) + (pending ? PENDING : QLatin1StringView());
}

QString shortcut_menu_text(const QString &value) { return shortcut_display_parts(value).first.join(MENU_JOINER); }

QFont key_chip_font(const QFont &base) {
    QFont font(base);
    font.setPixelSize(dialog_scaled(13));
    return font;
}

double paint_shortcut_parts(QPainter &painter, double x, double baseline, const QString &value, const QColor &text_color, const QColor &sep_color) {
    const auto [parts, pending] = shortcut_display_parts(value);
    const QFontMetrics metrics(painter.font());
    const QString sep = JOINER, tail = PENDING;
    for (int index = 0; index < parts.size(); ++index) {
        if (index) {
            painter.setPen(sep_color);
            painter.drawText(QPointF(x, baseline), sep);
            x += metrics.horizontalAdvance(sep);
        }
        painter.setPen(text_color);
        painter.drawText(QPointF(x, baseline), parts[index]);
        x += metrics.horizontalAdvance(parts[index]);
    }
    if (pending) {
        painter.setPen(sep_color);
        painter.drawText(QPointF(x, baseline), tail);
        x += metrics.horizontalAdvance(tail);
    }
    return x;
}

namespace {
// Left padding, then the plus and its gap before the text.
int add_chip_pad() { return dialog_scaled(12); }
int add_chip_text_offset() { return dialog_scaled(16); }
}

void paint_add_shortcut_chip(QPainter &painter, const QRectF &rect, const QColor &muted) {
    const QFontMetrics metrics(painter.font());
    const int radius = dialog_scaled(8);
    QColor border = muted;
    border.setAlphaF(border.alphaF() * 0.55);
    painter.setPen(QPen(border, 1.0, Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(rect, radius, radius);
    const int pad = add_chip_pad(), half = dialog_scaled(5);
    const QPointF center(rect.left() + pad + dialog_scaled(5), rect.center().y());
    painter.setPen(QPen(muted, 1.5, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(center.x() - half, center.y()), QPointF(center.x() + half, center.y()));
    painter.drawLine(QPointF(center.x(), center.y() - half), QPointF(center.x(), center.y() + half));
    painter.setPen(muted);
    const QRectF text_rect = rect.adjusted(pad + add_chip_text_offset(), 0, -pad, 0);
    painter.drawText(text_rect, Qt::AlignVCenter | Qt::AlignLeft, metrics.elidedText(tr_text("Add shortcut"), Qt::ElideRight, static_cast<int>(text_rect.width())));
}

int add_shortcut_chip_width(const QFontMetrics &metrics) {
    return metrics.horizontalAdvance(tr_text("Add shortcut")) + 2 * add_chip_pad() + add_chip_text_offset() + 1;
}

KeyChipLineEdit::KeyChipLineEdit(QWidget *parent) : QLineEdit(parent) {
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setFixedHeight(dialog_scaled(CHIP_HEIGHT));
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { update(); });
}

QSize KeyChipLineEdit::sizeHint() const { return QSize(dialog_scaled(CHIP_WIDTH), dialog_scaled(CHIP_HEIGHT)); }

QSize KeyChipLineEdit::minimumSizeHint() const { return QSize(dialog_scaled(96), dialog_scaled(CHIP_HEIGHT)); }

void KeyChipLineEdit::setErrorState(bool error) {
    if (error_ != error) {
        error_ = error;
        update();
    }
}

QRectF KeyChipLineEdit::clear_rect() const {
    const int side = height();
    return QRectF(width() - side, 0, side, side);
}

void KeyChipLineEdit::mouseMoveEvent(QMouseEvent *event) {
    const bool hover = !text().isEmpty() && clear_rect().contains(event->position());
    if (hover != hover_clear_) {
        hover_clear_ = hover;
        update();
    }
    QLineEdit::mouseMoveEvent(event);
}

void KeyChipLineEdit::leaveEvent(QEvent *event) {
    hover_clear_ = false;
    update();
    QLineEdit::leaveEvent(event);
}

void KeyChipLineEdit::enterEvent(QEnterEvent *event) {
    update();
    QLineEdit::enterEvent(event);
}

void KeyChipLineEdit::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && !text().isEmpty() && clear_rect().contains(event->position())) {
        event->accept();
        setText("");
        return;
    }
    QLineEdit::mousePressEvent(event);
}

void KeyChipLineEdit::paintEvent(QPaintEvent *) {
    const auto &t = get_ui_theme()->tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QFont chip_font = key_chip_font(font());
    painter.setFont(chip_font);
    const QFontMetrics metrics(chip_font);

    const int radius = dialog_scaled(8);
    const QRectF rect = QRectF(this->rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const int pad = dialog_scaled(12);
    const bool enabled = isEnabled();
    const bool focused = hasFocus();
    const auto [parts, pending] = shortcut_display_parts(text());
    const QColor muted = css_color(enabled ? t.fg_muted : t.fg_disabled);

    if (parts.isEmpty() && !pending && !focused) {
        paint_add_shortcut_chip(painter, rect, muted);
        return;
    }

    QColor fill, border;
    double width = 1.0;
    if (!enabled) {
        // As the shared inputs show a disabled field: a dimmer fill and a plain edge.
        fill = css_color(t.control_pressed), border = css_color(t.control_border);
    } else if (error_) {
        fill = css_color(t.danger_soft), border = css_color(t.danger);
    } else if (focused) {
        fill = css_color(t.control), border = css_color(t.accent), width = 1.5;
    } else {
        fill = css_color(underMouse() ? t.control_hover : t.control);
        border = css_color(underMouse() ? t.accent : t.control_border_bottom);
    }
    const double inset = width / 2;
    painter.setPen(QPen(border, width));
    painter.setBrush(fill);
    painter.drawRoundedRect(QRectF(this->rect()).adjusted(inset, inset, -inset, -inset), radius, radius);

    const QRectF clear = clear_rect();
    const double text_right = !text().isEmpty() ? clear.left() : rect.right() - pad;
    const int available = static_cast<int>(text_right - pad);
    const QColor text_color = css_color(enabled ? t.fg : t.fg_disabled), sep_color = muted;
    const double baseline = rect.center().y() + (metrics.ascent() - metrics.descent()) / 2.0;

    if (parts.isEmpty()) {
        painter.setPen(sep_color);
        painter.drawText(QPointF(pad, baseline), metrics.elidedText(tr_text("Press keys…"), Qt::ElideRight, available));
    } else {
        const QString full = format_shortcut_text(text());
        if (metrics.horizontalAdvance(full) > available) {
            painter.setPen(text_color);
            painter.drawText(QPointF(pad, baseline), metrics.elidedText(full, Qt::ElideRight, available));
        } else {
            paint_shortcut_parts(painter, pad, baseline, text(), text_color, sep_color);
        }
    }

    // A disabled chip cannot be cleared, so it shows no clear mark.
    if (!text().isEmpty() && enabled) {
        const QColor color = css_color(hover_clear_ ? t.fg : t.fg_muted);
        const int half = dialog_scaled(4);
        const QPointF center = clear.center();
        painter.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(QPointF(center.x() - half, center.y() - half), QPointF(center.x() + half, center.y() + half));
        painter.drawLine(QPointF(center.x() + half, center.y() - half), QPointF(center.x() - half, center.y() + half));
    }
}

StatusIcon::StatusIcon(QWidget *parent) : QWidget(parent) {
    const int side = dialog_scaled(STATUS_SIZE);
    setFixedSize(side, side);
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { update(); });
}

void StatusIcon::setState(const QString &state, const QString &tooltip) {
    if (state != "" && state != "ok" && state != "idle" && state != "error") throw std::invalid_argument(state.toStdString());
    state_ = state;
    setToolTip(tooltip);
    update();
}

void StatusIcon::paintEvent(QPaintEvent *) {
    if (state_.isEmpty()) return;
    const auto &t = get_ui_theme()->tokens();
    const QString color = state_ == "ok" ? t.success : state_ == "idle" ? t.status_idle : t.danger;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(css_color(color));
    const double side = std::min(width(), height());
    painter.drawEllipse(QRectF(0, 0, side, side));

    painter.setPen(QPen(Qt::white, std::max(1.6, side * 0.12), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    if (state_ == "ok") {
        QPainterPath path(QPointF(side * 0.29, side * 0.52));
        path.lineTo(side * 0.44, side * 0.66);
        path.lineTo(side * 0.71, side * 0.37);
        painter.drawPath(path);
    } else if (state_ == "idle") {
        painter.drawLine(QPointF(side * 0.31, side * 0.5), QPointF(side * 0.69, side * 0.5));
    } else {
        const double a = side * 0.35, b = side * 0.65;
        painter.drawLine(QPointF(a, a), QPointF(b, b));
        painter.drawLine(QPointF(b, a), QPointF(a, b));
    }
}
}
