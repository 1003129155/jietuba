#pragma once
#include "core/ui_theme.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/titlebar.h"
#include <QAbstractButton>
#include <QComboBox>
#include <functional>
#include <memory>

namespace jietuba {
class SpeechService;

// The controls the translation window and the translation popup share, all wearing the dashboard palette.
constexpr int WINDOW_CORNER_RADIUS = 8;
constexpr int CONTROL_CORNER_RADIUS = 4;
// Free space left and right of the text in both windows.
constexpr int TEXT_SIDE_MARGIN = 22;

// Fills a style sheet template: @name is a palette entry, @sN is dialog_scaled(N),
// @stroke one scaled pixel, @control_radius the scaled radius.
QString fill_dashboard_sheet(QString sheet, const DashboardPalette &p);

// Crisp icon button drawn by Qt instead of a font glyph. Icons: copy, check, trash, speak, stop, unfold, fold, expand,
// stacked, beside.
class VectorToolButton : public QAbstractButton {
    Q_OBJECT
public:
    VectorToolButton(const QString &icon_name, const QString &tooltip, QWidget *parent = nullptr);
    void set_tooltip(const QString &tooltip);
    void set_icon(const QString &icon_name);
    QString icon_name() const { return icon_name_; }
    void apply_palette(const DashboardPalette &palette);
    // Fills with the danger colour under the pointer, as a window's close button does.
    void set_danger(bool on) { danger_ = on; }
protected:
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    bool danger_ = false;
    QString icon_name_;
    const DashboardPalette *palette_;
};

// Drives one speak/stop button for one text. Every button has its own owner on the
// process-wide speech service, so starting one silences the others.
class SpeechButton : public QObject {
    Q_OBJECT
public:
    SpeechButton(VectorToolButton *button, std::function<QString()> text, std::function<QString()> lang_code);
    quint64 token() const { return token_; }
    bool speaking() const;
    void refresh();
    void stop();
private:
    SpeechService *service();
    void toggle();

    VectorToolButton *button_;
    std::function<QString()> text_;
    std::function<QString()> lang_code_;
    const quint64 token_;
    SpeechService *service_ = nullptr;
};

// Pin toggle wearing the dashboard palette instead of the app theme.
class DashboardPinButton : public TitleBarPinButton {
    Q_OBJECT
public:
    using TitleBarPinButton::TitleBarPinButton;
    void apply_palette(const DashboardPalette &palette);
protected:
    std::pair<QColor, QColor> colors() const override;
private:
    const DashboardPalette *palette_ = &dashboard_dark();
};

// A text with a chevron behind it that opens a menu; without a choice it is a plain label.
class MenuButton : public QAbstractButton {
    Q_OBJECT
public:
    MenuButton(int font_px, bool accent, QWidget *parent = nullptr);
    void set_text(const QString &text);
    void set_choice(bool choice);
    void set_accent(bool accent);
    bool has_choice() const { return choice_; }
    // The text is elided beyond this width, with the full one in the tooltip.
    void set_max_text_width(int width);
    void apply_palette(const DashboardPalette &palette);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
protected:
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    const DashboardPalette *palette_ = &dashboard_dark();
    bool accent_;
    bool choice_ = true;
    int max_text_width_ = QWIDGETSIZE_MAX;
};

// The language lists: as wide as the chosen entry and its chevron, with a list below as wide as its longest entry.
class LanguageCombo : public QComboBox {
    Q_OBJECT
public:
    explicit LanguageCombo(QWidget *parent = nullptr);
    void apply_palette(const DashboardPalette &palette);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
    void showPopup() override;
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    const DashboardPalette *palette_ = &dashboard_dark();
};

// A text box with room between its lines and paragraphs. Plain text only.
class ReadingEdit : public TextEdit {
    Q_OBJECT
public:
    explicit ReadingEdit(QWidget *parent = nullptr);
    // The height of all of its text at a width of its own.
    int text_height(int width) const;
    int line_height() const;
    // Free space right of the text, which the scroll bar takes part of without narrowing the text.
    void set_right_space(int space);
    // Ends the first line this much before the others, for controls lying on the top right corner.
    void set_first_line_gap(int gap);
    // As high as its text instead of scrolling it.
    void grow_with_text();
    bool hasHeightForWidth() const override { return grows_; }
    int heightForWidth(int width) const override { return text_height(width); }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
protected:
    void changeEvent(QEvent *event) override;
private:
    void space_lines();
    void lay_out_right_space();
    bool grows_ = false;
    int right_space_ = 0;
    int first_line_gap_ = 0;
    // A copy to measure at other widths, dropped when the text or its font changes.
    mutable std::unique_ptr<QTextDocument> probe_;
};
}
