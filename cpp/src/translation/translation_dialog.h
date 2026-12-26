#pragma once
#include "translation/engine_sections.h"
#include "translation/ui/controls.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/frameless.h"
#include <QFrame>
#include <QLabel>
#include <QList>
#include <QPushButton>
#include <optional>
#include <utility>
#include <vector>

class QGridLayout;
class QHBoxLayout;

namespace jietuba {
struct TranslationEngine {
    QString id;
    QString name;
};

// Always-on-top and layout controls on the left, the settings and the caption buttons on the right, no title in between.
class DashboardTitleBar : public FluentTitleBar {
    Q_OBJECT
public:
    static constexpr int HEIGHT = 42;
    explicit DashboardTitleBar(QWidget *parent);
    void update_translations();
    void apply_palette(const DashboardPalette &palette);
    // The button offers the layout the window is not in.
    void show_layout(bool beside);
    DashboardPinButton *pin_button;
    VectorToolButton *layout_button;
    VectorToolButton *settings_button;
protected:
    void apply_caption_colors() override;
    void apply_layout_metrics() override;
private:
    const DashboardPalette *palette_ = &dashboard_dark();
    bool beside_ = false;
};

class SourceEdit : public ReadingEdit {
    Q_OBJECT
public:
    using ReadingEdit::ReadingEdit;
signals:
    void translate_shortcut();
protected:
    void keyPressEvent(QKeyEvent *event) override;
};

// Translation window keeping the manager-facing API: the original, the languages and one section per engine, either
// one below another or with the original on the left. A new text is asked of one engine only; unfolding another one
// asks it as well and leaves the results already there.
class TranslationDialog : public FramelessWindow {
    Q_OBJECT
public:
    // Before scaling; the original above the translation, and beside it.
    static constexpr QSize MINIMUM_SIZE{400, 480};
    static constexpr QSize DEFAULT_SIZE{460, 680};
    static constexpr QSize MINIMUM_SIZE_BESIDE{720, 420};
    static constexpr QSize DEFAULT_SIZE_BESIDE{940, 600};
    explicit TranslationDialog(const QString &original_text = {}, const QString &translated_text = {}, QWidget *parent = nullptr,
                               std::optional<QPoint> position = std::nullopt, const QString &source_lang = "auto", const QString &target_lang = "ZH");
    // The size the saved layout opens in, the one last dragged to or the default, reduced to the screen when possible.
    static std::pair<int, int> initial_size_for_available_geometry(const QRect &available_geometry);

    // The engines to list. The unfolded one stays while it is listed and holds something; otherwise current takes its place.
    void set_engines(const QList<TranslationEngine> &engines, const QString &current);
    // An empty engine_id means the current engine in these.
    void set_translation_result(const QString &translated_text, const QString &detected_lang = {}, const QString &engine_id = {});
    void set_translation_error(const QString &error_msg, const QString &engine_id = {});
    // A new text is on its way to this engine: only it is unfolded, and the other results are dropped.
    void set_loading(const QString &engine_id = {});
    void clear_results();
    void set_busy(bool busy);
    // While a capture is recognized there is no source to edit or send yet.
    void set_recognizing(bool recognizing);
    // With an engine_id, dropped when that engine no longer waits for a result.
    void on_translation_finished(bool success, const QString &translated_text, const QString &error, const QString &detected_lang = {},
                                 const QString &engine_id = {});
    QString get_source_lang() const;
    QString get_target_lang() const;
    // Shows a target language chosen elsewhere without saving it back.
    void set_target_lang(const QString &lang);
    void update_content(const QString &text, const QString &target_lang = {}, const QString &source_lang = {});
    void set_theme(const QString &theme_name);
    bool is_beside() const { return beside_; }
    // Changes the layout and the size with it; the top left corner stays where the screen allows it.
    void set_beside(bool beside);
    quint64 speech_token() const { return current_->speech->token(); }
    quint64 source_speech_token() const { return source_speech_->token(); }
    QString target_text_lang() const { return current_->text_lang(); }
    // The source combo's language, else the language the last translation detected for
    // this exact text, else a guess from its script.
    QString source_text_lang() const;
    const std::vector<EngineSection *> &sections() const { return sections_; }
    // The engine last unfolded, which the next text goes to.
    EngineSection *current_section() const { return current_; }

    QString original_text;
    QString translated_text;
    QString source_lang;
    QString target_lang;
    DashboardTitleBar *dashboard_title_bar = nullptr;
    LanguageCombo *source_language = nullptr;
    LanguageCombo *target_language = nullptr;
    QPushButton *swap_button = nullptr;
    QWidget *source_pane = nullptr;
    SourceEdit *source_edit = nullptr;
    VectorToolButton *copy_source_button = nullptr;
    VectorToolButton *clear_source_button = nullptr;
    VectorToolButton *speak_source_button = nullptr;
    QLabel *character_count = nullptr;
    // Below the original; beside the translation, at the right end of the language band.
    PrimaryPushButton *translate_button = nullptr;
    EngineList *engine_list = nullptr;
    // The current engine's.
    ReadingEdit *target_edit = nullptr;
    VectorToolButton *copy_target_button = nullptr;
    VectorToolButton *speak_target_button = nullptr;

signals:
    void translate_requested(const QString &text, const QString &source_lang, const QString &target_lang);
    // The text already asked of another engine, to be asked of this one too.
    void engine_requested(const QString &engine_id, const QString &text, const QString &source_lang, const QString &target_lang);
    // The user unfolded this engine, or folded the one they had moved on to.
    void engine_chosen(const QString &engine_id);

protected:
    bool nativeEvent(const QByteArray &event_type, void *message, qintptr *result) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    struct Request {
        QString text, source, target;
        // The source language shown once the engine had detected it.
        QString detected;
    };
    static QSize minimum_size(bool beside);
    static QSize opening_size(bool beside, const QRect &available);
    void remember_size() const;
    void place_initial_window(std::optional<QPoint> position);
    void build_ui();
    void build_source_pane();
    void build_language_band();
    void arrange();
    void fit_band_sides();
    void fit_source();
    VectorToolButton *tool_button(const QString &icon_name, const QString &tooltip);
    static void set_combo_data(QComboBox *combo, const QString &value, const QString &fallback);
    EngineSection *section_of(const QString &engine_id) const;
    EngineSection *add_section(const TranslationEngine &engine);
    void make_current(EngineSection *section);
    void on_section_clicked(EngineSection *section);
    bool waits_for_result() const;
    bool shows_the_asked_text() const;
    void swap_languages();
    void request_translation();
    void update_count();
    void retranslate_ui();
    // Its width fits both of its texts, so neither moves the row.
    void label_translate_button(bool busy);
    void on_target_lang_changed(int index);
    void on_toggle_pin(bool checked);
    void update_pin_tooltip();
    void copy_source();
    static QString style_sheet(const DashboardPalette &p);

    QString detected_source_lang_;
    const DashboardPalette *palette_ = &dashboard_dark();
    std::vector<VectorToolButton *> tool_buttons_;
    QGridLayout *body_ = nullptr;
    QHBoxLayout *source_text_ = nullptr;
    QFrame *band_ = nullptr;
    // The translate button's two places, and the room that balances it in the band.
    QWidget *button_below_ = nullptr;
    QWidget *band_right_ = nullptr;
    QWidget *band_left_ = nullptr;
    QFrame *divider_ = nullptr;
    bool beside_ = false;
    bool is_on_top_ = false;
    bool resized_by_edge_ = false;
    std::vector<EngineSection *> sections_;
    EngineSection *current_ = nullptr;
    // The engine the translate button waits for.
    EngineSection *busy_ = nullptr;
    // What the results shown were asked for.
    std::optional<Request> asked_;
    SpeechButton *source_speech_ = nullptr;
    // The source text the detected language belongs to.
    QString detected_for_text_;
    // The source language shown was detected rather than chosen.
    bool source_detected_ = false;
};

// Compatibility class used by TranslationManager.
class TranslationLoadingDialog : public TranslationDialog {
    Q_OBJECT
public:
    explicit TranslationLoadingDialog(const QString &original_text = {}, QWidget *parent = nullptr, std::optional<QPoint> position = std::nullopt,
                                      const QString &source_lang = "auto", const QString &target_lang = "ZH");
};
}
