#pragma once
#include "ui/fluent_lite/fluent_dialog.h"
#include <QAbstractButton>
#include <QPointer>
#include <QRectF>
#include <QStringList>
#include <QWidget>
#include <vector>

class QPushButton;
class QVBoxLayout;

// The global hotkeys of one function on the shortcut page: the values stay in one HotkeyEdit per
// slot, which the page saves and validates as before; a row shows them as key chips and a dialog edits them.
namespace jietuba {
class HotkeyEdit;

// The set hotkeys as key chips, in slot order; chips that do not fit fold into "+N".
class HotkeyChipStrip : public QWidget {
    Q_OBJECT
public:
    explicit HotkeyChipStrip(const std::vector<HotkeyEdit *> &editors, QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    // The values drawn at the current width, and how many of the rest went into "+N".
    QStringList shown_values() const;
    int folded_count() const;
signals:
    // A click; add when no hotkey is set and the strip shows the add chip.
    void activated(bool add);
protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
private:
    enum class Kind { Key, More, Add };
    struct Chip {
        Kind kind;
        QRectF rect;
        HotkeyEdit *slot = nullptr;
        int folded = 0;
    };
    std::vector<HotkeyEdit *> set_slots() const;
    std::vector<Chip> chips() const;
    int chip_width(const QString &value) const;
    int more_width(int count) const;
    int chip_at(const QPointF &pos) const;
    std::vector<QPointer<HotkeyEdit>> slots_;
    int hover_ = -1;
};

// The dashed "+ Add shortcut" button.
class AddShortcutButton : public QAbstractButton {
    Q_OBJECT
public:
    explicit AddShortcutButton(QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
};

// Edits one function's hotkeys, one row per set slot. A change goes straight to the page's editor of
// that slot, which saves it and may ask to move the key from another function, so there is only Close.
// A row left empty disappears once it loses focus; the add button opens the next free slot.
class GlobalHotkeysDialog : public FluentDialog {
    Q_OBJECT
public:
    GlobalHotkeysDialog(const QString &title, const std::vector<HotkeyEdit *> &editors, QWidget *parent = nullptr);
    // The editors shown, top to bottom.
    std::vector<HotkeyEdit *> rows() const;
    AddShortcutButton *add_button() const { return add_; }
    QPushButton *close_button() const { return close_; }
    // Shows the next free slot's row and starts recording into it.
    void add_row();
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    void push(int slot);
    void pull(int slot);
    void refresh_rows();
    void relayout();
    std::vector<QPointer<HotkeyEdit>> slots_;
    std::vector<HotkeyEdit *> edits_;
    std::vector<int> order_;
    QVBoxLayout *rows_layout_;
    QWidget *add_row_;
    AddShortcutButton *add_;
    QPushButton *close_;
    bool pulling_ = false;
};
}
