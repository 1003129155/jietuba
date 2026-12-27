#pragma once
#include "core/ui_theme.h"
#include <QAbstractButton>
#include <QScrollArea>
#include <QWidget>
#include <vector>

class QVBoxLayout;

namespace jietuba {
class EllipsisAnimator;
class ReadingEdit;
class SpeechButton;
class VectorToolButton;

// An engine's name over its result; with a choice of engines a click on it folds or unfolds the result.
class EngineHeader : public QAbstractButton {
    Q_OBJECT
public:
    explicit EngineHeader(QWidget *parent = nullptr);
    void set_foldable(bool foldable);
    void set_open(bool open);
    void apply_palette(const DashboardPalette &palette);
    // Where the name is drawn, elided when it is wider.
    QRect name_rect() const;
    // The free space on the right, less what a scroll bar beside it takes.
    void set_right_margin(int margin);

    VectorToolButton *speak_button;
    VectorToolButton *copy_button;
protected:
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    void lay_out();
    const DashboardPalette *palette_;
    bool foldable_ = false;
    bool open_ = false;
    int right_margin_ = 0;
};

// One engine in the translation window: its header and, unfolded, its result with the tools for it.
class EngineSection : public QWidget {
    Q_OBJECT
public:
    enum class State { EMPTY, LOADING, RESULT, FAILED };
    static constexpr int HEADER_HEIGHT = 44;
    explicit EngineSection(const QString &engine_id, QWidget *parent = nullptr);
    const QString &engine_id() const { return engine_id_; }
    QString name() const;
    void set_name(const QString &name);
    void set_foldable(bool foldable) { header->set_foldable(foldable); }
    void set_open(bool open);
    bool is_open() const { return open_; }
    // Grows with every unfolding: the section unfolded last has the highest.
    int opened_at() const { return opened_at_; }
    State state() const { return state_; }
    void clear();
    // lang_code is the language asked for.
    void set_loading(const QString &lang_code);
    void set_result(const QString &text, const QString &lang_code);
    void set_error(const QString &message);
    // The language its text is in, or was asked for.
    QString text_lang() const { return lang_code_; }
    QString speakable_text() const;
    void apply_palette(const DashboardPalette &palette);
    void retranslate();
    void set_divided(bool divided);
    // What a scroll bar beside the section takes from the space right of its text.
    void set_scroll_bar_width(int width);

    EngineHeader *header;
    ReadingEdit *view;
    VectorToolButton *copy_button;
    VectorToolButton *speak_button;
    SpeechButton *speech;
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    void set_state(State state, const QString &text);
    void copy_result();

    QString engine_id_;
    State state_ = State::EMPTY;
    QString lang_code_;
    QString error_;
    bool open_ = false;
    bool divided_ = false;
    int opened_at_ = 0;
    const DashboardPalette *palette_;
    EllipsisAnimator *dots_;
    void lay_out_body();
    int scroll_bar_width_ = 0;
    QVBoxLayout *body_;
};

// The engines one below another. Spare height goes to the last unfolded one, so the folded ones after it lie at the bottom;
// what does not fit is scrolled.
class EngineList : public QScrollArea {
    Q_OBJECT
public:
    explicit EngineList(QWidget *parent = nullptr);
    void set_sections(const std::vector<EngineSection *> &sections);
    // After a section was folded or unfolded.
    void refresh();
    void show_section(EngineSection *section);
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    std::vector<EngineSection *> sections_;
    QVBoxLayout *layout_;
};
}
