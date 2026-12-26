#pragma once
#include <QFrame>
#include <QList>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QTimer>
#include <QWidget>
#include <optional>

namespace jietuba {
class DashboardPinButton;
class EllipsisAnimator;
class InputHub;
class MenuButton;
class ReadingEdit;
class SpeechButton;
class VectorToolButton;
struct DashboardPalette;
struct TranslationEngine;

// One compact, always-editable window for both selected and typed text. Entry
// points differ only in whether the popup takes keyboard focus on show
// (activate): selection translation must not steal focus, or the source
// application's selection and caret are lost.
class TranslationPopup : public QWidget {
    Q_OBJECT
public:
    static constexpr int WIDTH = 420;
    static constexpr int MAX_HEIGHT = 560;
    static constexpr int SOURCE_MAX_HEIGHT = 132;
    static constexpr int RESULT_MAX_HEIGHT = 320;

    static constexpr const char *WATCHER = "translation_popup";

    explicit TranslationPopup(QWidget *parent = nullptr);
    ~TranslationPopup() override;
    // Tests feed the clicks from a stub hub.
    void set_input_hub(InputHub *hub) { hub_ = hub; }
    // Set the target language from outside.
    void set_target_lang(const QString &lang_code);
    const QString &current_target_lang() const { return target_lang_; }
    // source_text empty means the user will type it, so the result area stays
    // hidden. position defaults to the cursor. activate moves keyboard focus into
    // the popup; keep it false for selection translation.
    void show_popup(const QString &source_text = {}, std::optional<QPoint> position = std::nullopt, bool activate = false);
    void show_result(const QString &translated_text, const QString &detected_lang = {});
    void show_error(const QString &message);
    // The engines to choose from and the one in use; ready is off while that one lacks its credentials.
    void set_engines(const QList<TranslationEngine> &engines, const QString &current, bool ready);
    void set_theme(const QString &theme_name);

    MenuButton *engine_button = nullptr;
    // Checked, the popup stays open; unchecked, a click outside it or switching windows closes it.
    DashboardPinButton *pin_button = nullptr;
    VectorToolButton *close_button = nullptr;
    ReadingEdit *source_edit = nullptr;
    ReadingEdit *result_edit = nullptr;
    MenuButton *lang_button = nullptr;
    VectorToolButton *copy_button = nullptr;
    VectorToolButton *settings_button = nullptr;
    VectorToolButton *full_button = nullptr;
    VectorToolButton *speak_source_button = nullptr;
    VectorToolButton *speak_result_button = nullptr;

    quint64 source_speech_token() const;
    quint64 result_speech_token() const;
    // The language the last translation detected for this exact text, else a guess from its script.
    QString source_text_lang() const;

signals:
    void open_full_requested(const QString &source_text, const QString &translated_text, const QString &error_text, const QString &detected_lang);
    void manual_translate_requested(const QString &text);
    void manual_input_changed();
    void target_lang_changed(const QString &lang_code);
    void engine_chosen(const QString &engine_id);

protected:
    void paintEvent(QPaintEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void build_ui();
    ReadingEdit *make_text_view(const QString &object_name, bool editable = false);
    // The entry picked from a menu above or below the button, empty for none or the one already in use.
    QString pick(QWidget *button, const QList<QPair<QString, QString>> &entries, const QString &current);
    void show_lang_menu();
    void show_engine_menu();
    // Asks again after the language or the engine changed.
    void translate_again();
    // Fills the original box without triggering auto-translation.
    void set_source_text(const QString &text);
    // Reveals the result area in its pending state.
    void enter_loading();
    // Collapses the result area while there is nothing to translate.
    void hide_result();
    void focus_source_input();
    void on_source_changed();
    void request_manual_translation();
    void refresh_result_style();
    void fit_text_view(ReadingEdit *view, int width, int maximum);
    void fit_content();
    void place_near(const QPoint &position);
    void show_animated();
    void copy_translation();
    void open_full();
    void hide_popup();
    void on_toggle_pin(bool pinned);
    void show_pin(bool pinned);
    // The global mouse watcher behind translation_popup_auto_close, on only while the popup shows.
    void watch_outside_clicks(bool on);
    void on_global_press(const QPoint &global);
    QString speakable_result() const;
    void refresh_speech();

    const DashboardPalette *palette_;
    QString source_text_;
    QString translated_text_;
    QString error_text_;
    // Guards textChanged while the popup fills the box programmatically.
    bool suppress_auto_ = false;
    bool backend_ready_ = true;
    QList<QPair<QString, QString>> engines_;
    QString engine_;
    QWidget *source_band_ = nullptr;
    // The buttons on the top right corner of the original.
    QWidget *source_tools_ = nullptr;
    std::optional<QPoint> drag_offset_;
    QString target_lang_ = "ZH";
    EllipsisAnimator *loading_dots_ = nullptr;
    QTimer *manual_debounce_ = nullptr;
    QPropertyAnimation *fade_ = nullptr;
    SpeechButton *source_speech_ = nullptr;
    SpeechButton *result_speech_ = nullptr;
    QString detected_lang_;
    QString detected_for_text_;
    // The target language the shown translation was made for.
    QString result_lang_;
    InputHub *hub_ = nullptr;
    QMetaObject::Connection press_connection_;
    bool watching_ = false;
};
}
