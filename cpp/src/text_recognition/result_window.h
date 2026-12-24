#pragma once
#include "ocr/ocr_manager.h"
#include "text_recognition/result_export.h"
#include "text_recognition/table.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/frameless.h"
#include "ui/toast.h"
#include <QImage>
#include <QPointer>
#include <QRect>
#include <functional>
#include <map>
#include <memory>
#include <optional>

class QFrame;
class QMenu;
class QSplitter;
class QStackedWidget;
class QTimer;

namespace jietuba {
class CaptionLabel;
class FormulaRecognizer;
class LabeledSwitch;
class OriginalImageView;
class RecognitionStatusIcon;
class RecognitionTranslationView;
class RecognizeThread;
class RecognizedTableView;
class ResultZoom;
class SegmentedWidget;
class TextEdit;
class TitleBarPinButton;

class RecognitionCommandButton : public TransparentPushButton {
    Q_OBJECT
public:
    RecognitionCommandButton(const QString &text, const IconSource &icon, bool menu, QWidget *parent = nullptr);
    QSize sizeHint() const override;
    // The width with the label, whichever way the button shows.
    int labelled_width() const;
    int icon_width() const;
    // Drops the label and the arrow, and shows the label as the tooltip instead.
    void set_icon_only(bool on);
    bool icon_only() const { return icon_only_; }
protected:
    QString style_sheet() const override;
    void paintEvent(QPaintEvent *event) override;
private:
    bool menu_;
    bool icon_only_ = false;
};

// Copy, which shows "Copied" for a moment after a copy; as wide as the longer of the two.
class RecognitionCopyButton : public RecognitionCommandButton {
    Q_OBJECT
public:
    explicit RecognitionCopyButton(QWidget *parent = nullptr);
    QSize sizeHint() const override;
    // Never narrower than both words, once the window's scale is applied.
    void fix_width() { setMinimumWidth(sizeHint().width()); }
    void show_copied();
private:
    QTimer *restore_timer_;
};

// Text recognition result: the recognized text in an editable box with a copy button.
//
// Recognition runs on a worker thread and the window shows "Recognizing..." first:
// the screenshot UI has already closed, and an empty screen is a worse wait. The
// text is editable once in, since recognition errors are easier to fix in place.
//
// Layout re-renders from the original lines every time, so switching modes never
// drifts. Re-rendering goes through the undo stack: after the user edits and then
// changes the layout, one Ctrl+Z brings the edits back.
//
// The original image can sit on the left, its text selectable as on a pin; what the result
// side selects is shaded on it. Turning it on or off splits the window's width rather than
// resizing the window; with it on, a new window opens wide enough for both.
//
// The window has one selection at a time: selecting on the image clears the result side's
// selection and the other way round. Copy and the status take whichever selection there is,
// and everything without one.
//
// The Translate switch puts the translation under the result, splitting the result side's
// height. It starts off in every window, so nothing is sent unasked; while it is on, a view
// shown for the first time is translated, and edits are translated again only from the button
// beside the target language. Selecting translated text shades nothing on the image, since it comes from
// no place there; a translated cell shades its source cell.
//
// When the lines form a table, a Text | Table switch appears in the title bar. The table
// view keeps its own edits and undo stack; Copy and copy-on-close take whichever view is
// showing. The view last chosen opens next time a table is found.
//
// Export, beside Copy, writes the view showing as a PDF or Word document, and a table also as an
// Excel workbook or CSV. With the translation showing and done for that view it goes along: a
// second sheet or part, in CSV a second file. Export is off while that translation is arriving.
//
// Closing only drops the result; the thread runs to completion (see recognizer).
class TextRecognitionWindow : public FrostedFramelessDialog {
    Q_OBJECT
public:
    static constexpr int WIDTH = 718;
    static constexpr int HEIGHT = 580;
    // The result side's width when the window opens with the original image beside it.
    static constexpr int RESULT_WIDTH_BESIDE_IMAGE = 598;
    enum class Mode { Text, Formula };
    explicit TextRecognitionWindow(const QImage &image, QWidget *parent = nullptr, const std::optional<QRect> &anchor = std::nullopt,
                                   Mode mode = Mode::Text);
    ~TextRecognitionWindow() override;
    TitleBarPinButton *pin_button;
    CaptionLabel *status_label;
    TextEdit *text_edit;
    RecognitionCommandButton *layout_button;
    RecognitionCopyButton *copy_button;
    RecognitionCommandButton *export_button;
    LabeledSwitch *copy_directly_switch;
    // When enabled, Copy also closes the window.
    LabeledSwitch *close_after_copy_switch;
    // 仅从公式入口打开时创建，独立保留编辑和撤销记录。
    TextEdit *formula_edit = nullptr;
    SegmentedWidget *view_switch;
    RecognizedTableView *table_view;
    // Both null without an image.
    LabeledSwitch *original_switch = nullptr;
    OriginalImageView *original_view = nullptr;
    QSplitter *splitter;
    LabeledSwitch *translate_switch;
    RecognitionTranslationView *translation;
    // The result's column, then the translation below it or beside it.
    QSplitter *result_splitter;
    bool showing_table() const;
    bool showing_formula() const;
    // What an export takes: the view showing, then its translation when that is showing and done.
    QVector<result_export::Section> export_sections() const;
    // Writes export_sections() to path, saying so or why not; a CSV's translation goes to a file beside it.
    bool export_to(result_export::Format format, const QString &path);
    // Shows a recognition result: what the recognition thread reports. reason is empty on
    // success; table is empty unless the lines form one; result places the text on the image.
    void on_recognized(const QVector<OcrTextLine> &lines, const QString &reason, const text_table::Table &table, const OcrResult &result = {});
protected:
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    // Dragging an edge ends with the new size kept for the next window.
    bool nativeEvent(const QByteArray &event_type, void *message, qintptr *result) override;
private:
    void apply_theme();
    void apply_text_theme();
    // Places by the configured position at the size last dragged, else the default, shrinking on small screens.
    void place();
    // Keeps the size for the window opened the same way (with the original image beside the result or without).
    void remember_size() const;
    bool resized_by_edge_ = false;
    // On macOS, where the system tells of the drag instead of the messages.
    std::shared_ptr<void> edge_resize_watch_;
    void on_toggle_pin(bool checked);
    void update_pin_tooltip();
    void show_layout_menu();
    // Rebuilt on every open from the current settings, so check states need no syncing.
    QMenu *build_layout_menu();
    void set_layout_mode(const QString &mode);
    void set_remove_spaces(bool enabled);
    void set_punctuation(const QString &punctuation);
    void relayout();
    // Replaces the text through the cursor rather than setPlainText, so re-rendering
    // enters the undo stack; also updates the character count.
    void show_result(const QString &text);
    // chosen: the user picked the view, which then opens next time.
    void set_view(const QString &view, bool chosen);
    void start_text_recognition(const QImage &image);
    void open_formula();
    void on_formula_recognized(const QString &latex);
    void trim_after_close();
    TextEdit *current_editor() const { return showing_formula() ? formula_edit : text_edit; }
    void update_status();
    void set_original_visible(bool visible);
    void set_translation_visible(bool visible);
    // Translates the view showing, unless it is already translated and again is false.
    void translate_view(bool again);
    bool translation_shown() const;
    void on_translation_selection_changed();
    // The result's share as last dragged.
    void apply_translation_split();
    // The share stays as it was; the window widens only where the controls need it.
    void set_translation_beside(bool beside);
    // After the window grew to its minimum.
    void stay_on_screen();
    // Shades on the image what the text or table selection came from.
    void update_highlight();
    bool result_has_selection() const;
    void on_result_selection_changed();
    void on_image_selection_changed();
    // Keeps text_sources_ in step with edits: typed text comes from nowhere in the image.
    void on_text_changed(int position, int removed, int added);
    // After every change: an undo or redo back to a state seen before takes that state's
    // sources, since reinserted text would otherwise come from nowhere.
    void record_text_state();
    // Widens the window once so the table fits, up to most of the screen.
    void fit_table_width();
    void copy();
    void show_export_menu();
    // Asks where to write, then exports.
    void export_as(result_export::Format format);
    // On with a result in the text or table view, off while its translation is arriving.
    void update_export_button();
    // Labels Export where the toolbar has the room, else leaves its icon.
    void fit_export_label();
    // The translation's own Copy: its selection, or all of it.
    void copy_translation();
    void put_translation_on_clipboard();
    // Closes after a copy when so set, otherwise says Copied on the button.
    void after_copy(RecognitionCopyButton *button);

    std::optional<QRect> anchor_;
    QVector<OcrTextLine> lines_;
    bool recognized_ = false;
    QString text_error_;
    QPointer<FormulaRecognizer> pending_formula_;
    // Per UTF-16 unit of the text box, the recognized character it shows.
    QVector<OcrCharSource> text_sources_;
    bool filling_text_ = false;
    struct TextState {
        QString text;
        QVector<OcrCharSource> sources;
    };
    // By the number of undo steps behind each state; the text tells a state on another branch.
    std::map<int, TextState> text_states_;
    text_table::Table table_;
    QPointer<RecognizeThread> thread_;
    QStackedWidget *pages_ = nullptr;
    QFrame *table_card_ = nullptr;
    RecognitionStatusIcon *status_icon_ = nullptr;
    ResultZoom *text_zoom_ = nullptr;
    bool table_fitted_ = false;
    // Closing from Copy: the clipboard already holds the result.
    bool closing_after_copy_ = false;
    // The last copy took the translation, which copy-on-close leaves on the clipboard.
    bool translation_copied_ = false;
    // Release working pages after a translation or formula result window closes.
    bool trim_on_destroy_ = false;
    // The translation had the focus last, so Copy without a selection takes it.
    bool translation_focused_ = false;
    bool syncing_scroll_ = false;
};

// Shows "Recognizing..." while recognizing, then copies the result and shows the
// count; on failure the clipboard is left alone.
class RecognitionToast : public Toast {
    Q_OBJECT
public:
    explicit RecognitionToast(const QImage &image);
private:
    void on_recognized(const QVector<OcrTextLine> &lines, const QString &reason, const text_table::Table &table);
};

// Recognizes image and opens the result window; the screenshot toolbar's text
// recognition button. anchor is the recognized region on screen (global), which
// the window position setting refers to.
TextRecognitionWindow *show_text_recognition(const QImage &image, const std::optional<QRect> &anchor = std::nullopt,
                                             TextRecognitionWindow::Mode mode = TextRecognitionWindow::Mode::Text);
// 取图前检查，缺少模型时让用户保留当前选区。提示里的「去下载」先调 leaving（截图借此关掉自己），
// 再打开模型管理。
bool check_formula_model(QWidget *parent, std::function<void()> leaving = {});
// 打开「管理 OCR 模型」；由 MainApp 设置，截图和钉图够不到设置窗口。未设置时按钮什么也不做。
void set_formula_model_opener(std::function<void()> opener);
void recognize_formula_image(const QImage &image, bool copy_directly, const std::optional<QRect> &anchor = std::nullopt);
// Recognizes image and copies the text, reporting only next to the cursor; used
// when the "copy recognized text directly" shortcut behaviour is on. A table is copied
// instead when the table view was the last one chosen.
RecognitionToast *copy_text_recognition(const QImage &image);
}
