#pragma once
#include "text_recognition/table.h"
#include <QHash>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <memory>

class QFrame;
class QStackedWidget;

namespace jietuba {
class CaptionLabel;
class OverlayTranslationWorker;
class RecognitionCommandButton;
class RecognitionCopyButton;
class RecognizedTableView;
class ResultZoom;
class TextEdit;
class TranslationService;
class TranslationWorker;
class TransparentToolButton;
class WaitBar;
struct TranslationResult;

// The recognition window's translation, under the result or beside it: the text in one request, as the
// translation window sends it, or the table cell by cell, each sent as a paragraph is in an
// overlay translation. What has no translation yet shows its source greyed until it arrives.
//
// Translations are kept per service and target language while the window is open: translating
// again sends the text only once it changed, and of the table only the cells that changed.
class RecognitionTranslationView : public QWidget {
    Q_OBJECT
public:
    explicit RecognitionTranslationView(QWidget *parent = nullptr);
    ~RecognitionTranslationView() override;
    // The configured service unless a test replaces it.
    std::function<std::shared_ptr<TranslationService>()> make_service;
    // Shows the target language and picks another.
    RecognitionCommandButton *language_button;
    // Translates the result again as it now reads; the window answers it.
    TransparentToolButton *retranslate_button;
    // Copies the translation; the window answers it. Usable once the view showing is translated.
    RecognitionCopyButton *copy_button;
    // Put the translation below the result or beside it; the current one is shown selected.
    TransparentToolButton *below_button, *beside_button;
    TextEdit *text_edit;
    ResultZoom *text_zoom;
    QFrame *table_card;
    RecognizedTableView *table_view;
    WaitBar *wait_bar;
    // Why some or all of it is left untranslated.
    CaptionLabel *notice_label;

    bool configured() const;
    void translate_text(const QString &text);
    void translate_table(const text_table::Table &table);
    // A run for that view finished for the current service and target language.
    bool translated(bool table) const;
    bool busy() const { return busy_with(false) || busy_with(true); }
    // A run for that view is in flight.
    bool busy_with(bool table) const { return table ? !worker_.isNull() : !text_worker_.isNull(); }
    // Stops the run in flight; what has arrived stays.
    void stop();
    // A new result: what was translated belongs to the old one. Remembered translations stay.
    void invalidate() {
        stop();
        text_scope_.clear();
        table_scope_.clear();
        update_copy_button();
    }
    void show_view(bool table);
    bool showing_table() const;
    // Beside the result its header lines up with the result's toolbar.
    void set_beside(bool beside);
    bool beside() const { return beside_; }
    bool has_selection() const;
    void clear_selection();
    // The text as shown, translated where it is.
    QString text() const;
    void apply_theme();
signals:
    void selection_changed();
    // The user picked another target language.
    void language_chosen();
    // The user picked the other place for the translation.
    void layout_chosen(bool beside);
    // A run ended, with or without a translation.
    void finished();
    // Part or all of the translation went to the clipboard from the pane itself: its menus or Ctrl+C.
    void copied();
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    enum class Kind { Text, Table };
    void on_text_translated(TranslationWorker *worker, const TranslationResult &result);
    void on_translated(int cell, const QString &translation);
    void on_finished(OverlayTranslationWorker *worker, bool success);
    // The run is over for its view: what to tell about it.
    void conclude(Kind kind, const QString &failure_notice);
    void flush();
    void render_text();
    void render_table();
    void show_wait_bar();
    // Each view has its own; the one showing is told.
    void set_notice(Kind kind, const QString &text);
    void show_notice();
    QString scope() const;
    QString target_lang() const;
    void update_language_button();
    void show_language_menu();
    void place_wait_bar();
    void update_copy_button();
    void update_layout_buttons();

    QFrame *header_ = nullptr;
    QStackedWidget *pages_ = nullptr;
    bool beside_ = false;
    std::shared_ptr<TranslationService> service_;
    // The table's run and the text's; one at a time.
    QPointer<OverlayTranslationWorker> worker_;
    QPointer<TranslationWorker> text_worker_;
    QString running_scope_;
    // Per block sent, its cell.
    QVector<int> sent_units_;
    // The translation is empty until it arrives.
    QString text_source_, text_translation_;
    text_table::Table table_;
    // Per cell of table_; empty while untranslated.
    QStringList cell_translations_;
    // Cells arrived that the table does not show yet.
    bool dirty_ = false;
    QTimer flush_timer_;
    // Per scope, the translation of each source text.
    QHash<QString, QHash<QString, QString>> remembered_;
    // The scope each view was last translated in to the end; empty until then.
    QString text_scope_, table_scope_;
    QString text_notice_, table_notice_;
};
}
