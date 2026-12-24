#pragma once
#include "ui/fluent_lite/control_style.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QSlider>
#include <QSpinBox>
#include <QTextEdit>

class QKeyEvent;

namespace jietuba {
QString input_qss(const QWidget *widget = nullptr);
// The same input look for a multi-line QTextEdit used as an input box (not for read-only text views):
// normal, hover, focus and disabled.
QString text_edit_qss(const QWidget *widget = nullptr);

// Enter in a number box, once the box has taken its value, goes on to the next number box of scope and stays in the
// last one. False when the key or the focus is something else; true means the window's default button is not pressed.
bool enter_in_number_box(const QWidget *scope, const QKeyEvent *event);

// Inside a scroll area the wheel scrolls the area and never changes the value or takes the focus; elsewhere it still
// steps the value. The inputs below do this themselves; plain Qt combo boxes, number boxes and sliders have to ask.
void leave_wheel_to_scroll_area(QWidget *control);

class ComboBox : public QComboBox {
    Q_OBJECT
public:
    // Room for the popup arrow plus a readable entry.
    static constexpr int BASE_MIN_WIDTH = 96;
    explicit ComboBox(QWidget *parent = nullptr);
    Q_INVOKABLE void _apply_theme();
    // One input height whatever the style reports, so a combo lines up with the buttons beside it.
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    // Off for a combo too narrow for its longest entry beside the chevron: the entry is then centred over the whole box.
    void setChevronVisible(bool visible);
    bool chevronVisible() const { return chevron_; }
    // Where the current entry is drawn beside the chevron, and elided when it is wider.
    QRect text_rect() const;
    // Drawn by fluent_control_style() until it needs its style sheet: the popup, editing, or
    // another sheet's rule for it. The sheet is not given up again.
    bool paints_itself() const { return painted_; }
    ControlBox control_box(QStyle::State state) const;
    void showPopup() override;
protected:
    bool event(QEvent *event) override;
    // The current entry is left-aligned with a chevron on the right.
    void paintEvent(QPaintEvent *event) override;
private:
    bool wants_painting() const;
    void use_style_sheet();
    bool chevron_ = true;
    bool painted_ = false;
    bool sheet_chosen_ = false;
};

class LineEdit : public QLineEdit {
    Q_OBJECT
public:
    explicit LineEdit(QWidget *parent = nullptr, bool use_default_style = true);
    Q_INVOKABLE void _apply_theme();
    // Drawn by fluent_control_style() until it needs its style sheet: an action or clear button
    // beside the text, or another sheet's rule for it.
    bool paints_itself() const { return painted_; }
    ControlBox control_box(QStyle::State state) const;
protected:
    bool event(QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
private:
    bool wants_painting() const;
    void use_style_sheet();
    bool themed_;
    bool painted_ = false;
    bool sheet_chosen_ = false;
};

// QTextEdit with the shared context menu; the caller owns its body style.
class TextEdit : public QTextEdit {
    Q_OBJECT
public:
    using QTextEdit::QTextEdit;
protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
};

class SpinBox : public QSpinBox {
    Q_OBJECT
public:
    explicit SpinBox(QWidget *parent = nullptr);
    Q_INVOKABLE void _apply_theme();
};

// A horizontal slider with its value beside it, for a setting card's control column.
class ValueSlider : public QWidget {
    Q_OBJECT
public:
    explicit ValueSlider(QWidget *parent = nullptr);
    int value() const { return slider_->value(); }
    void setValue(int value) { slider_->setValue(value); }
    void setRange(int minimum, int maximum);
    QSlider *slider() const { return slider_; }
    QLabel *valueLabel() const { return value_label_; }
    Q_INVOKABLE void _apply_theme();
signals:
    void valueChanged(int value);
private:
    QSlider *slider_;
    QLabel *value_label_;
};

class DoubleSpinBox : public QDoubleSpinBox {
    Q_OBJECT
public:
    explicit DoubleSpinBox(QWidget *parent = nullptr);
    Q_INVOKABLE void _apply_theme();
};
}
