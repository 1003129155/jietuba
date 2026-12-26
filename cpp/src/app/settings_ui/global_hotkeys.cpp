#include "app/settings_ui/global_hotkeys.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/theme.h"
#include "ui/hotkey_edit.h"
#include "ui/key_chip.h"
#include "app/settings_ui/dialog.h"
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>

namespace jietuba {
namespace {
int chip_pad() { return dialog_scaled(10); }
int chip_spacing() { return dialog_scaled(6); }

bool is_set(const HotkeyEdit *edit) {
    const QString text = edit->text().trimmed();
    return !text.isEmpty() && !text.endsWith('+');
}
}

HotkeyChipStrip::HotkeyChipStrip(const std::vector<HotkeyEdit *> &editors, QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    for (auto *slot : editors) {
        slots_.emplace_back(slot);
        const auto changed = [this] {
            updateGeometry();
            update();
        };
        connect(slot, &HotkeyEdit::textChanged, this, changed);
        connect(slot, &HotkeyEdit::statusChanged, this, changed);
    }
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { update(); });
}

std::vector<HotkeyEdit *> HotkeyChipStrip::set_slots() const {
    std::vector<HotkeyEdit *> result;
    for (const auto &slot : slots_)
        if (slot && is_set(slot)) result.push_back(slot.data());
    return result;
}

int HotkeyChipStrip::chip_width(const QString &value) const {
    return QFontMetrics(key_chip_font(font())).horizontalAdvance(format_shortcut_text(value)) + 2 * chip_pad();
}

int HotkeyChipStrip::more_width(int count) const { return QFontMetrics(key_chip_font(font())).horizontalAdvance(QString("+%1").arg(count)) + 2 * chip_pad(); }

QSize HotkeyChipStrip::sizeHint() const {
    const auto set = set_slots();
    if (set.empty()) return {add_shortcut_chip_width(QFontMetrics(key_chip_font(font()))), dialog_scaled(CHIP_HEIGHT)};
    int width = chip_spacing() * (static_cast<int>(set.size()) - 1);
    for (auto *slot : set) width += chip_width(slot->text());
    return {width, dialog_scaled(CHIP_HEIGHT)};
}

QSize HotkeyChipStrip::minimumSizeHint() const {
    const auto set = set_slots();
    if (set.size() <= 1) return sizeHint();
    return {chip_width(set.front()->text()) + chip_spacing() + more_width(static_cast<int>(set.size()) - 1), dialog_scaled(CHIP_HEIGHT)};
}

std::vector<HotkeyChipStrip::Chip> HotkeyChipStrip::chips() const {
    const auto set = set_slots();
    const double chip_height = dialog_scaled(CHIP_HEIGHT);
    const double top = (height() - chip_height) / 2.0;
    std::vector<Chip> list;
    if (set.empty()) {
        const double width = add_shortcut_chip_width(QFontMetrics(key_chip_font(font())));
        list.push_back({Kind::Add, QRectF(this->width() - width, top, width, chip_height)});
        return list;
    }
    const int count = static_cast<int>(set.size());
    std::vector<int> widths;
    int total = chip_spacing() * (count - 1);
    for (auto *slot : set) {
        widths.push_back(chip_width(slot->text()));
        total += widths.back();
    }
    // The first chips as many as fit beside "+N"; at least one, even when the strip is squeezed further.
    int shown = count;
    if (total > width()) {
        shown = 1;
        for (int keep = count - 1; keep >= 1; --keep) {
            int needed = more_width(count - keep);
            for (int index = 0; index < keep; ++index) needed += widths[index] + chip_spacing();
            if (needed <= width()) {
                shown = keep;
                break;
            }
        }
    }
    for (int index = 0; index < shown; ++index) list.push_back({Kind::Key, QRectF(0, top, widths[index], chip_height), set[index]});
    if (shown < count) list.push_back({Kind::More, QRectF(0, top, more_width(count - shown), chip_height), nullptr, count - shown});
    // Right-aligned, next to the edit button.
    double used = chip_spacing() * (static_cast<double>(list.size()) - 1);
    for (const auto &chip : list) used += chip.rect.width();
    double x = std::max(0.0, width() - used);
    for (auto &chip : list) {
        chip.rect.moveLeft(x);
        x += chip.rect.width() + chip_spacing();
    }
    return list;
}

QStringList HotkeyChipStrip::shown_values() const {
    QStringList values;
    for (const auto &chip : chips())
        if (chip.kind == Kind::Key) values.append(chip.slot->text());
    return values;
}

int HotkeyChipStrip::folded_count() const {
    for (const auto &chip : chips())
        if (chip.kind == Kind::More) return chip.folded;
    return 0;
}

int HotkeyChipStrip::chip_at(const QPointF &pos) const {
    const auto list = chips();
    for (int index = 0; index < static_cast<int>(list.size()); ++index)
        if (list[index].rect.contains(pos)) return index;
    return -1;
}

bool HotkeyChipStrip::event(QEvent *event) {
    if (event->type() != QEvent::ToolTip) return QWidget::event(event);
    auto *help = static_cast<QHelpEvent *>(event);
    const auto list = chips();
    const int index = chip_at(help->pos());
    QString tip;
    if (index >= 0 && list[index].kind == Kind::Key) {
        // Only what needs saying: why a key is red, or that another program uses it too.
        auto *slot = list[index].slot;
        if (slot->status_state() == "error" || slot->taken_over()) tip = slot->status_icon->toolTip();
    } else if (index >= 0 && list[index].kind == Kind::More) {
        const auto set = set_slots();
        QStringList names;
        for (int folded = static_cast<int>(set.size()) - list[index].folded; folded < static_cast<int>(set.size()); ++folded)
            names.append(format_shortcut_text(set[folded]->text()));
        tip = names.join('\n');
    }
    if (tip.isEmpty()) {
        QToolTip::hideText();
        event->ignore();
    } else {
        QToolTip::showText(help->globalPos(), tip, this, list[index].rect.toAlignedRect());
    }
    return true;
}

void HotkeyChipStrip::paintEvent(QPaintEvent *) {
    const auto &t = get_ui_theme()->tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setFont(key_chip_font(font()));
    const QFontMetrics metrics(painter.font());
    const int radius = dialog_scaled(8);
    const auto list = chips();
    for (int index = 0; index < static_cast<int>(list.size()); ++index) {
        const auto &chip = list[index];
        const bool hover = index == hover_;
        const QRectF rect = chip.rect.adjusted(0.5, 0.5, -0.5, -0.5);
        if (chip.kind == Kind::Add) {
            paint_add_shortcut_chip(painter, rect, css_color(hover ? t.accent : t.fg_muted));
            continue;
        }
        QColor fill = css_color(hover ? t.control_hover : t.control), border = css_color(hover ? t.accent : t.control_border_bottom);
        if (chip.kind == Kind::Key && chip.slot->status_state() == "error") fill = css_color(t.danger_soft), border = css_color(t.danger);
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(rect, radius, radius);
        const double baseline = rect.center().y() + (metrics.ascent() - metrics.descent()) / 2.0;
        const double x = chip.rect.left() + chip_pad();
        if (chip.kind == Kind::Key) {
            paint_shortcut_parts(painter, x, baseline, chip.slot->text(), css_color(t.fg), css_color(t.fg_muted));
        } else {
            painter.setPen(css_color(t.fg_muted));
            painter.drawText(QPointF(x, baseline), QString("+%1").arg(chip.folded));
        }
    }
}

void HotkeyChipStrip::mouseMoveEvent(QMouseEvent *event) {
    const int hover = chip_at(event->position());
    if (hover != hover_) {
        hover_ = hover;
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void HotkeyChipStrip::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) {
        emit activated(set_slots().empty());
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void HotkeyChipStrip::leaveEvent(QEvent *event) {
    hover_ = -1;
    update();
    QWidget::leaveEvent(event);
}

AddShortcutButton::AddShortcutButton(QWidget *parent) : QAbstractButton(parent) {
    setText(i18n_tr("Add shortcut", "KeyChip"));
    setCursor(Qt::PointingHandCursor);
    setFixedHeight(dialog_scaled(CHIP_HEIGHT));
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { update(); });
}

QSize AddShortcutButton::sizeHint() const { return {add_shortcut_chip_width(QFontMetrics(key_chip_font(font()))), dialog_scaled(CHIP_HEIGHT)}; }

QSize AddShortcutButton::minimumSizeHint() const { return sizeHint(); }

void AddShortcutButton::paintEvent(QPaintEvent *) {
    const auto &t = get_ui_theme()->tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setFont(key_chip_font(font()));
    paint_add_shortcut_chip(painter, QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), css_color(underMouse() || hasFocus() ? t.accent : t.fg_muted));
}

void AddShortcutButton::enterEvent(QEnterEvent *event) {
    update();
    QAbstractButton::enterEvent(event);
}

void AddShortcutButton::leaveEvent(QEvent *event) {
    update();
    QAbstractButton::leaveEvent(event);
}

GlobalHotkeysDialog::GlobalHotkeysDialog(const QString &title, const std::vector<HotkeyEdit *> &editors, QWidget *parent) : FluentDialog(parent) {
    setWindowTitle(title);
    for (auto *slot : editors) slots_.emplace_back(slot);
    const int count = static_cast<int>(slots_.size());
    auto *panel = new DialogPanel(body());
    rows_layout_ = new QVBoxLayout(panel);
    rows_layout_->setContentsMargins(dialog_scaled(16), dialog_scaled(14), dialog_scaled(12), dialog_scaled(14));
    rows_layout_->setSpacing(dialog_scaled(8));
    for (int slot = 0; slot < count; ++slot) {
        auto *edit = new HotkeyEdit(panel);
        edit->hide();
        if (slots_[slot]) {
            edit->set_hook_first(slots_[slot]->hook_first());
            edit->setText(slots_[slot]->text());
            edit->set_validation_error(slots_[slot]->validation_error());
        }
        edits_.push_back(edit);
    }
    add_row_ = new QWidget(panel);
    auto *add_layout = new QHBoxLayout(add_row_);
    add_layout->setContentsMargins(0, 0, 0, 0);
    add_layout->setSpacing(0);
    add_ = new AddShortcutButton(add_row_);
    add_layout->addWidget(add_, 1);
    // As wide as the key chips above, which have a status icon to their right.
    add_layout->addSpacing(dialog_scaled(STATUS_GAP + STATUS_SIZE));
    rows_layout_->addWidget(add_row_);
    rows_layout_->addStretch(1);
    // Tall enough for every slot, so adding or removing a row never resizes the window.
    const auto margins = rows_layout_->contentsMargins();
    panel->setFixedHeight(margins.top() + margins.bottom() + count * dialog_scaled(CHIP_HEIGHT) + (count - 1) * rows_layout_->spacing());
    bodyLayout()->addWidget(panel);
    bodyLayout()->addStretch(1);

    for (int slot = 0; slot < count; ++slot) {
        connect(edits_[slot], &HotkeyEdit::textChanged, this, [this, slot] { push(slot); });
        edits_[slot]->edit->installEventFilter(this);
        auto *source = slots_[slot].data();
        if (!source) continue;
        connect(source, &HotkeyEdit::textChanged, this, [this, slot] {
            pull(slot);
            refresh_rows();
        });
        connect(source, &HotkeyEdit::statusChanged, this, [this, slot] {
            if (slots_[slot]) edits_[slot]->set_validation_error(slots_[slot]->validation_error());
        });
    }
    connect(add_, &QAbstractButton::clicked, this, &GlobalHotkeysDialog::add_row);

    close_ = new PrimaryPushButton(settings_tr("Close"), this);
    close_->setDefault(true);
    connect(close_, &QPushButton::clicked, this, &QDialog::accept);
    setFooterButtons({}, {close_});

    for (int slot = 0; slot < count; ++slot)
        if (!edits_[slot]->text().isEmpty()) order_.push_back(slot);
    relayout();
    finish_controls();
    setFixedSize(std::max(dialog_scaled(400), sizeHint().width()), sizeHint().height());
    // Not on a row: focus there starts recording, which takes Esc.
    close_->setFocus();
}

std::vector<HotkeyEdit *> GlobalHotkeysDialog::rows() const {
    std::vector<HotkeyEdit *> result;
    for (int slot : order_) result.push_back(edits_[slot]);
    return result;
}

void GlobalHotkeysDialog::add_row() {
    for (int slot = 0; slot < static_cast<int>(edits_.size()); ++slot) {
        if (std::find(order_.begin(), order_.end(), slot) != order_.end()) continue;
        order_.push_back(slot);
        relayout();
        edits_[slot]->edit->setFocus(Qt::OtherFocusReason);
        return;
    }
}

bool GlobalHotkeysDialog::eventFilter(QObject *watched, QEvent *event) {
    // After the editor's own focus-out, which puts back the value before an unfinished prefix.
    if (event->type() == QEvent::FocusOut) QTimer::singleShot(0, this, [this] { refresh_rows(); });
    return FluentDialog::eventFilter(watched, event);
}

void GlobalHotkeysDialog::push(int slot) {
    if (pulling_) return;
    const QString text = edits_[slot]->text();
    // An unfinished prefix ("ctrl+") stays here; the page keeps the saved value meanwhile.
    if (text.endsWith('+')) return;
    auto *target = slots_[slot].data();
    if (!target || target->text() == text) return;
    target->setText(text);
    // Declining to move the key from another function puts back the old value.
    pull(slot);
}

void GlobalHotkeysDialog::pull(int slot) {
    auto *source = slots_[slot].data();
    if (!source || edits_[slot]->text() == source->text()) return;
    pulling_ = true;
    edits_[slot]->setText(source->text());
    pulling_ = false;
}

void GlobalHotkeysDialog::refresh_rows() {
    // The window's focus widget, which stays while another window is active.
    QWidget *focused = focusWidget();
    std::vector<int> next;
    for (int slot : order_)
        if (!edits_[slot]->text().isEmpty() || edits_[slot]->edit == focused) next.push_back(slot);
    for (int slot = 0; slot < static_cast<int>(edits_.size()); ++slot)
        if (!edits_[slot]->text().isEmpty() && std::find(next.begin(), next.end(), slot) == next.end()) next.push_back(slot);
    if (next == order_) return;
    order_ = std::move(next);
    relayout();
}

void GlobalHotkeysDialog::relayout() {
    for (auto *edit : edits_) rows_layout_->removeWidget(edit);
    int index = 0;
    QWidget *previous = nullptr;
    for (int slot : order_) {
        rows_layout_->insertWidget(index++, edits_[slot]);
        edits_[slot]->show();
        if (previous) setTabOrder(previous, edits_[slot]->edit);
        previous = edits_[slot]->edit;
    }
    for (int slot = 0; slot < static_cast<int>(edits_.size()); ++slot)
        if (std::find(order_.begin(), order_.end(), slot) == order_.end()) edits_[slot]->hide();
    add_row_->setVisible(order_.size() < edits_.size());
    if (previous) setTabOrder(previous, add_);
    setTabOrder(add_, close_);
}
}
