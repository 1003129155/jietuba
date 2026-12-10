#include "text_recognition/translation_view.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "text_recognition/result_window.h"
#include "text_recognition/result_zoom.h"
#include "text_recognition/table_view.h"
#include "translation/languages.h"
#include "translation/overlay_translation_worker.h"
#include "translation/service.h"
#include "translation/translation_manager.h"
#include "translation/worker.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/text_context_menu.h"
#include "ui/fluent_lite/theme.h"
#include "ui/wait_bar.h"
#include <QFrame>
#include <QAction>
#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QPainter>
#include <QRegularExpression>
#include <QStackedWidget>
#include <QTextCursor>
#include <QVBoxLayout>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace jietuba {
namespace {
// Often enough to read as arriving one by one, seldom enough to lay the pane out once per batch.
constexpr int FLUSH_INTERVAL_MS = 33;
// A wait shorter than this shows no bar.
constexpr int WAIT_BAR_DELAY_MS = 200;

bool blank(const QString &text) { return text.trimmed().isEmpty(); }

// A place for the translation; the current one sits on the accent's soft fill, as a selected tab does.
class PlaceButton : public TransparentToolButton {
public:
    using TransparentToolButton::TransparentToolButton;
    void set_current(bool current) {
        current_ = current;
        update();
    }
protected:
    void paintEvent(QPaintEvent *event) override {
        if (current_) {
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(css_color(ui_tokens(this).accent_soft));
            const int radius = widget_scaled(this, INPUT_RADIUS);
            painter.drawRoundedRect(rect(), radius, radius);
        }
        TransparentToolButton::paintEvent(event);
    }
private:
    bool current_ = false;
};

// Numbers, dates, amounts, links and addresses read the same in every language: they stay as
// they are and are not sent. Text with words around them is still sent; links and addresses are
// ASCII only, since Chinese and Japanese put words right against them without a space.
bool translatable(const QString &text) {
    static const QRegularExpression literal(
        R"(^(?:(?:https?://|www\.)[!-~]+|[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+|\d{2,4}年\d{1,2}月(?:\d{1,2}日)?|(?:USD|CNY|RMB|EUR|JPY|GBP)\s*[-+\d.,]+)$)",
        QRegularExpression::CaseInsensitiveOption);
    const auto points = text.toUcs4();
    return std::any_of(points.cbegin(), points.cend(), [](char32_t point) { return QChar::isLetter(point); }) &&
           !literal.match(text.trimmed()).hasMatch();
}
}

RecognitionTranslationView::RecognitionTranslationView(QWidget *parent) : QWidget(parent) {
    make_service = [] { return create_default_translation_service(); };

    auto *header = header_ = new QFrame(this);
    header->setObjectName("translationHeader");
    auto *header_layout = new QHBoxLayout(header);
    language_button = new RecognitionCommandButton(QString(), FluentIcon::Language, true, header);
    configure_dialog_control(*language_button);
    language_button->setToolTip(i18n_tr("Target language", "TranslationPanel"));
    connect(language_button, &QPushButton::clicked, this, &RecognitionTranslationView::show_language_menu);
    header_layout->addWidget(language_button);
    retranslate_button = new TransparentToolButton(FluentIcon::Sync, header);
    configure_dialog_control(*retranslate_button);
    retranslate_button->setBaseMetrics(28, 14);
    retranslate_button->setToolTip(i18n_tr("Translate again", "TextRecognitionWindow"));
    header_layout->addSpacing(dialog_scaled(2));
    header_layout->addWidget(retranslate_button);
    header_layout->addStretch();
    const auto layout_button = [this, header, header_layout](FluentIcon icon, const char *tip, bool beside) {
        auto *button = new PlaceButton(icon, header);
        configure_dialog_control(*button);
        button->setBaseMetrics(28, 16);
        button->setToolTip(i18n_tr(tip, "TextRecognitionWindow"));
        connect(button, &QAbstractButton::clicked, this, [this, beside] {
            if (beside != beside_) emit layout_chosen(beside);
        });
        header_layout->addWidget(button);
        return button;
    };
    below_button = layout_button(FluentIcon::DockBottom, "Translation below", false);
    beside_button = layout_button(FluentIcon::DockRight, "Translation on the right", true);
    header_layout->addSpacing(dialog_scaled(6));
    copy_button = new RecognitionCopyButton(header);
    configure_dialog_control(*copy_button);
    copy_button->fix_width();
    copy_button->setToolTip(i18n_tr("Copy Translation", "TranslationDialog"));
    copy_button->setEnabled(false);
    header_layout->addWidget(copy_button);

    text_edit = new TextEdit(this);
    text_edit->setReadOnly(true);
    text_edit->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    text_edit->document()->setUndoRedoEnabled(false);
    text_zoom = new ResultZoom(text_edit);
    connect(text_edit, &QTextEdit::selectionChanged, this, &RecognitionTranslationView::selection_changed);
    // The mouse's menu goes to the viewport, the keyboard's and Ctrl+C to the editor.
    text_edit->installEventFilter(this);
    text_edit->viewport()->installEventFilter(this);

    table_card = new QFrame(this);
    table_card->setObjectName("tableCard");
    table_view = new RecognizedTableView(table_card);
    table_view->set_read_only(true);
    auto *card_layout = new QVBoxLayout(table_card);
    card_layout->setContentsMargins(0, 0, 0, 0);
    card_layout->addWidget(table_view);
    connect(table_view, &QTableWidget::itemSelectionChanged, this, &RecognitionTranslationView::selection_changed);
    connect(table_view, &RecognizedTableView::copied, this, &RecognitionTranslationView::copied);

    pages_ = new QStackedWidget(this);
    pages_->addWidget(text_edit);
    pages_->addWidget(table_card);

    notice_label = new CaptionLabel(this);
    configure_dialog_control(*notice_label);
    notice_label->setWordWrap(true);
    notice_label->setContentsMargins(dialog_scaled(20), dialog_scaled(4), dialog_scaled(20), dialog_scaled(8));
    notice_label->hide();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(header);
    layout->addWidget(pages_, 1);
    layout->addWidget(notice_label);

    wait_bar = new WaitBar(this, QSize(dialog_scaled(160), std::max(4, dialog_scaled(6))));
    wait_bar->hide();

    flush_timer_.setSingleShot(true);
    flush_timer_.setInterval(FLUSH_INTERVAL_MS);
    connect(&flush_timer_, &QTimer::timeout, this, &RecognitionTranslationView::flush);
    update_language_button();
    set_beside(false);
}

void RecognitionTranslationView::set_beside(bool beside) {
    beside_ = beside;
    // Beside the result, the toolbar's margins and divider, so both rows end on one line.
    header_->layout()->setContentsMargins(dialog_scaled(12), dialog_scaled(5), dialog_scaled(12), beside ? dialog_scaled(5) : 0);
    header_->setStyleSheet(beside ? QString("#translationHeader { background: transparent; border-bottom: 1px solid %1; }").arg(ui_tokens(this).divider)
                                  : QString("#translationHeader { background: transparent; }"));
    update_layout_buttons();
}

void RecognitionTranslationView::update_layout_buttons() {
    const auto &t = ui_tokens(this);
    for (auto *button : {below_button, beside_button}) {
        const bool current = (button == beside_button) == beside_;
        static_cast<PlaceButton *>(button)->set_current(current);
        button->setIcon(tinted_icon(button == beside_button ? FluentIcon::DockRight : FluentIcon::DockBottom, current ? t.accent_text : t.fg));
    }
}

RecognitionTranslationView::~RecognitionTranslationView() { stop(); }

bool RecognitionTranslationView::configured() const {
    try {
        const auto service = make_service();
        return service && service->is_configured();
    } catch (const std::exception &) {
        return false;
    }
}

QString RecognitionTranslationView::target_lang() const {
    return get_tool_settings_manager()->get_translation_request_params().value("target_lang", "ZH").toString().toUpper();
}

QString RecognitionTranslationView::scope() const {
    return QStringList{get_tool_settings_manager()->get_translation_provider(), target_lang()}.join(u'\x1f');
}

bool RecognitionTranslationView::translated(bool table) const {
    const auto &done = table ? table_scope_ : text_scope_;
    return !done.isEmpty() && done == scope();
}

void RecognitionTranslationView::translate_text(const QString &text) {
    stop();
    update_language_button();
    text_scope_.clear();
    running_scope_ = scope();
    set_notice(Kind::Text, {});
    text_source_ = text;
    text_translation_ = translatable(text) ? remembered_[running_scope_].value(text) : text;
    render_text();
    show_view(false);
    if (!text_translation_.isEmpty() || blank(text)) {
        conclude(Kind::Text, {});
        return;
    }
    // As the translation window sends it: the service sees every sentence whole, line breaks and all.
    const auto params = get_tool_settings_manager()->get_translation_request_params();
    const TranslationRequest request(text, params.value("target_lang").toString(), std::nullopt, params.value("preserve_formatting").toBool(), 10,
                                     {{"split_sentences", params.value("split_sentences")}});
    auto *worker = new TranslationWorker(*make_service(), request);
    text_worker_ = worker;
    connect(worker, &TranslationWorker::finished_signal, this, [this, worker](const TranslationResult &result) { on_text_translated(worker, result); });
    show_wait_bar();
    TranslationManager::instance()->start_worker(worker);
    update_copy_button();
}

void RecognitionTranslationView::on_text_translated(TranslationWorker *worker, const TranslationResult &result) {
    if (worker != text_worker_) return;
    text_worker_ = nullptr;
    wait_bar->dismiss();
    if (!result.success || result.translated_text.isEmpty()) {
        set_notice(Kind::Text, result.error_message.isEmpty() ? i18n_tr("Translation failed", "TranslationDialog") : result.error_message);
        update_copy_button();
        emit finished();
        return;
    }
    text_translation_ = result.translated_text;
    remembered_[running_scope_].insert(text_source_, text_translation_);
    render_text();
    conclude(Kind::Text, {});
}

void RecognitionTranslationView::translate_table(const text_table::Table &table) {
    stop();
    update_language_button();
    table_scope_.clear();
    running_scope_ = scope();
    set_notice(Kind::Table, {});
    table_ = table;
    const auto &known = remembered_[running_scope_];
    cell_translations_.clear();
    QVector<int> units;
    for (int i = 0; i < table_.cells.size(); ++i) {
        const auto &text = table_.cells[i].text;
        cell_translations_ << (translatable(text) ? known.value(text) : text);
        if (!blank(text) && cell_translations_.back().isEmpty()) units << i;
    }
    render_table();
    show_view(true);
    if (units.isEmpty()) {
        conclude(Kind::Table, {});
        return;
    }
    service_ = make_service();
    // Without a parent: its thread ends on its own and may outlive the window.
    auto *worker = new OverlayTranslationWorker(QImage(), get_tool_settings_manager()->get_translation_request_params(), service_);
    QVector<OverlayTextBlock> blocks;
    sent_units_ = units;
    for (const int unit : units) {
        OverlayTextBlock block;
        block.source = table_.cells[unit].text;
        blocks << block;
    }
    worker->set_blocks(blocks);
    worker_ = worker;
    // A worker that was stopped is disconnected first, so nothing it queued lands here.
    connect(worker, &OverlayTranslationWorker::block_translated, this, [this, worker](int index, const QString &text) {
        if (worker == worker_ && index >= 0 && index < sent_units_.size()) on_translated(sent_units_[index], text);
    });
    // It runs back and forth until the first answer: one request still out has no progress to show.
    connect(worker, &OverlayTranslationWorker::progress_changed, this, [this, worker](int done, int total) {
        if (worker == worker_ && done > 0) wait_bar->set_progress(done, total);
    });
    connect(worker, &OverlayTranslationWorker::finished_signal, this, [this, worker](bool success) { on_finished(worker, success); });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    show_wait_bar();
    worker->start();
    update_copy_button();
}

void RecognitionTranslationView::show_wait_bar() {
    wait_bar->set_progress(0, 0);
    place_wait_bar();
    wait_bar->show_after(WAIT_BAR_DELAY_MS);
}

void RecognitionTranslationView::on_translated(int cell, const QString &text) {
    cell_translations_[cell] = text;
    if (!text.isEmpty()) remembered_[running_scope_].insert(table_.cells[cell].text, text);
    dirty_ = true;
    if (!flush_timer_.isActive()) flush_timer_.start();
}

void RecognitionTranslationView::on_finished(OverlayTranslationWorker *worker, bool success) {
    if (worker != worker_) return;
    worker_ = nullptr;
    flush();
    wait_bar->dismiss();
    if (!success) {
        set_notice(Kind::Table, worker->error_text());
        update_copy_button();
        emit finished();
        return;
    }
    // The monthly quota is counted here: the settings it reads belong to the GUI thread.
    try {
        if (service_) service_->record_usage(*service_->provider(), worker->translated_chars());
    } catch (const std::exception &) {
    }
    conclude(Kind::Table, worker->failure_notice());
}

void RecognitionTranslationView::conclude(Kind kind, const QString &failure_notice) {
    (kind == Kind::Text ? text_scope_ : table_scope_) = running_scope_;
    if (!failure_notice.isEmpty()) {
        set_notice(kind, failure_notice);
    } else {
        // Nothing differs from its source: the text is already in the target language.
        const auto differs = [](const QString &source, const QString &translation) { return translation.trimmed() != source.trimmed(); };
        bool changed = false, any = false;
        if (kind == Kind::Text) {
            any = translatable(text_source_);
            changed = differs(text_source_, text_translation_);
        }
        for (int i = 0; kind == Kind::Table && i < table_.cells.size() && !changed; ++i) {
            if (!translatable(table_.cells[i].text)) continue;
            any = true;
            changed = differs(table_.cells[i].text, cell_translations_[i]);
        }
        if (any && !changed) set_notice(kind, i18n_tr("Nothing to translate: the text is already in the target language.", "ActionTools"));
    }
    update_copy_button();
    emit finished();
}

void RecognitionTranslationView::stop() {
    flush_timer_.stop();
    dirty_ = false;
    wait_bar->dismiss();
    if (!busy()) return;
    // Disconnected first, so nothing a stopped worker queued lands here.
    if (auto *worker = std::exchange(worker_, nullptr).data()) {
        disconnect(worker, nullptr, this, nullptr);
        worker->abort();
    }
    if (auto *worker = std::exchange(text_worker_, nullptr).data()) {
        disconnect(worker, nullptr, this, nullptr);
        worker->abort();
    }
    update_copy_button();
}

void RecognitionTranslationView::update_copy_button() { copy_button->setEnabled(!busy_with(showing_table()) && translated(showing_table())); }

void RecognitionTranslationView::flush() {
    flush_timer_.stop();
    if (std::exchange(dirty_, false)) render_table();
}

void RecognitionTranslationView::render_text() {
    const bool done = !text_translation_.isEmpty();
    QTextCharFormat format;
    if (!done) format.setForeground(css_color(ui_tokens(this).fg_disabled));
    text_edit->clear();
    QTextCursor(text_edit->document()).insertText(done ? text_translation_ : text_source_, format);
    text_edit->moveCursor(QTextCursor::Start);
}

void RecognitionTranslationView::render_table() {
    auto shown = table_;
    for (int i = 0; i < shown.cells.size(); ++i)
        if (!cell_translations_[i].isEmpty()) shown.cells[i].text = cell_translations_[i];
    table_view->update_table(shown);
    const QBrush pending(css_color(ui_tokens(this).fg_disabled));
    for (int i = 0; i < shown.cells.size(); ++i) {
        auto *item = table_view->item(shown.cells[i].row, shown.cells[i].column);
        if (!item) continue;
        if (cell_translations_[i].isEmpty() && !blank(table_.cells[i].text))
            item->setForeground(pending);
        else
            item->setData(Qt::ForegroundRole, QVariant());
    }
}

void RecognitionTranslationView::show_view(bool table) {
    pages_->setCurrentWidget(table ? static_cast<QWidget *>(table_card) : text_edit);
    // The other view's run goes on unseen; coming back to it, its wait has already been long.
    if (busy_with(table)) {
        place_wait_bar();
        wait_bar->show();
    } else {
        wait_bar->dismiss();
    }
    show_notice();
    update_copy_button();
}

bool RecognitionTranslationView::showing_table() const { return pages_->currentWidget() == table_card; }

bool RecognitionTranslationView::has_selection() const {
    return showing_table() ? !table_view->selectedRanges().isEmpty() : text_edit->textCursor().hasSelection();
}

void RecognitionTranslationView::clear_selection() {
    auto cursor = text_edit->textCursor();
    if (cursor.hasSelection()) {
        cursor.clearSelection();
        text_edit->setTextCursor(cursor);
    }
    if (!table_view->selectedRanges().isEmpty()) table_view->clearSelection();
}

QString RecognitionTranslationView::text() const { return text_edit->toPlainText(); }

void RecognitionTranslationView::set_notice(Kind kind, const QString &text) {
    (kind == Kind::Text ? text_notice_ : table_notice_) = text;
    show_notice();
}

void RecognitionTranslationView::show_notice() {
    const auto &text = showing_table() ? table_notice_ : text_notice_;
    notice_label->setText(text);
    notice_label->setVisible(!text.isEmpty());
}

bool RecognitionTranslationView::eventFilter(QObject *watched, QEvent *event) {
    if (watched != text_edit && watched != text_edit->viewport()) return QWidget::eventFilter(watched, event);
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->matches(QKeySequence::Copy) && text_edit->textCursor().hasSelection()) {
        emit copied();
    } else if (event->type() == QEvent::ContextMenu) {
        // The editor's own menu, its Copy told as Ctrl+C is.
        auto *menu = create_text_context_menu(text_edit);
        for (auto *action : menu->actions())
            if (action->objectName() == "edit-copy") connect(action, &QAction::triggered, this, &RecognitionTranslationView::copied);
        menu->exec(static_cast<QContextMenuEvent *>(event)->globalPos());
        menu->deleteLater();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void RecognitionTranslationView::apply_theme() {
    set_beside(beside_);
    // The greyed sources follow the theme.
    if (!text_source_.isEmpty()) {
        const int position = text_edit->textCursor().position();
        render_text();
        auto cursor = text_edit->textCursor();
        cursor.setPosition(std::min(position, text_edit->document()->characterCount() - 1));
        text_edit->setTextCursor(cursor);
    }
    if (!table_.cells.isEmpty()) render_table();
    table_view->apply_theme();
}

void RecognitionTranslationView::update_language_button() {
    const auto code = target_lang();
    QString name = code;
    for (const auto &[value, label] : translation_languages())
        if (value == code) name = label;
    language_button->setText(name);
    language_button->setMinimumWidth(language_button->sizeHint().width());
}

void RecognitionTranslationView::show_language_menu() {
    auto *menu = new QMenu(this);
    const auto current = target_lang();
    for (const auto &[code, name] : translation_languages()) {
        auto *action = menu->addAction(name);
        action->setCheckable(true);
        action->setChecked(code == current);
        connect(action, &QAction::triggered, this, [this, code] {
            if (code == target_lang()) return;
            get_tool_settings_manager()->set_translation_target_lang(code);
            update_language_button();
            emit language_chosen();
        });
    }
    style_popup_menu(menu, ui_tokens(this));
    menu->exec(language_button->mapToGlobal(QPoint(0, language_button->height() + dialog_scaled(3))));
    menu->deleteLater();
}

void RecognitionTranslationView::place_wait_bar() {
    const auto area = pages_->geometry();
    wait_bar->center_on(QPoint(area.center().x(), area.bottom() - dialog_scaled(16)));
}

void RecognitionTranslationView::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    place_wait_bar();
}
}
