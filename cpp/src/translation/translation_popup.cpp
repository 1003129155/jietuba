#include "translation/translation_popup.h"
#include "core/i18n.h"
#include "core/input_hub.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "translation/languages.h"
#include "translation/setup_prompt.h"
#include "translation/speech_service.h"
#include "translation/translation_dialog.h"
#include "translation/ui/controls.h"
#include "translation/ui/widgets.h"
#include "ui/motion.h"
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QScrollBar>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "TranslationDialog"); }

QString language_name(const QString &code) {
    for (const auto &[entry_code, name] : translation_languages())
        if (entry_code == code) return name;
    return {};
}

constexpr int SIDE_MARGIN = 20;
// Between the scroll bar of the translation and the edge.
constexpr int SCROLL_MARGIN = 5;
constexpr int SOURCE_TOP_MARGIN = 12;
// Between the first line of the original and the buttons beside it.
constexpr int SOURCE_TOOLS_GAP = 14;
constexpr int SOURCE_MIN_LINES = 2;
constexpr int ENGINE_NAME_WIDTH = 130;

// Holds the buttons lying on the original. Text scrolled up under them fades into the strip's own colour.
class SourceTools : public QWidget {
public:
    SourceTools(const DashboardPalette *const &palette, QScrollBar *bar, QWidget *parent) : QWidget(parent), palette_(palette), bar_(bar) {
        connect(bar, &QScrollBar::valueChanged, this, qOverload<>(&QWidget::update));
    }
protected:
    void paintEvent(QPaintEvent *) override {
        if (bar_->value() == 0) return;
        QColor strip(palette_->band), clear = strip;
        clear.setAlpha(0);
        QLinearGradient fade(0, 0, dialog_scaled(SOURCE_TOOLS_GAP), 0);
        fade.setColorAt(0, clear);
        fade.setColorAt(1, strip);
        // Clear of the window's outline.
        QPainter(this).fillRect(rect().adjusted(0, dialog_scaled(SOURCE_TOP_MARGIN), -std::max(1, dialog_scaled(1)), 0), fade);
    }
private:
    const DashboardPalette *const &palette_;
    QScrollBar *bar_;
};
}

TranslationPopup::TranslationPopup(QWidget *parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint), palette_(&dashboard_dark()) {
    setObjectName("translationPopup");
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setFixedWidth(dialog_scaled(WIDTH));

    build_ui();
    set_theme("dark");

    loading_dots_ = new EllipsisAnimator(this, [this](const QString &text) { result_edit->setPlainText(text); });

    manual_debounce_ = new QTimer(this);
    manual_debounce_->setSingleShot(true);
    manual_debounce_->setInterval(450);
    connect(manual_debounce_, &QTimer::timeout, this, &TranslationPopup::request_manual_translation);

    fade_ = new QPropertyAnimation(this, "windowOpacity", this);
    refresh_speech();
}

TranslationPopup::~TranslationPopup() { watch_outside_clicks(false); }

void TranslationPopup::build_ui() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // No window title: the free space around the texts and in the footer works as the drag handle.
    source_band_ = new QWidget(this);
    auto *band = new QGridLayout(source_band_);
    band->setContentsMargins(0, 0, 0, 0);
    source_edit = make_text_view("popupSource", true);
    source_edit->set_right_space(dialog_scaled(SIDE_MARGIN - SCROLL_MARGIN));
    source_edit->setPlaceholderText(tr_text("Enter text to translate..."));
    connect(source_edit, &QTextEdit::textChanged, this, &TranslationPopup::on_source_changed);
    auto *source_holder = new QVBoxLayout;
    source_holder->setContentsMargins(dialog_scaled(SIDE_MARGIN), dialog_scaled(SOURCE_TOP_MARGIN), dialog_scaled(SCROLL_MARGIN), dialog_scaled(12));
    source_holder->addWidget(source_edit);
    band->addLayout(source_holder, 0, 0);

    speak_source_button = new VectorToolButton("speak", tr_text("Read Aloud"), this);
    source_speech_ = new SpeechButton(speak_source_button, [this] { return source_edit->toPlainText().trimmed(); }, [this] { return source_text_lang(); });
    // Editing the text being read stops it, whether typed or filled in by a new selection.
    connect(source_edit, &QTextEdit::textChanged, source_speech_, [this] {
        source_speech_->stop();
        source_speech_->refresh();
    });
    pin_button = new DashboardPinButton(this);
    configure_dialog_control(*pin_button);
    pin_button->set_compact(true);
    // A click leaves the caret in the text being typed.
    pin_button->setFocusPolicy(Qt::TabFocus);
    connect(pin_button, &QAbstractButton::clicked, this, &TranslationPopup::on_toggle_pin);
    close_button = new QPushButton(QString::fromUtf8("×"), this);
    close_button->setObjectName("popupClose");
    close_button->setCursor(Qt::PointingHandCursor);
    close_button->setFixedSize(dialog_scaled(28), dialog_scaled(26));
    close_button->setAccessibleName(tr_text("Close"));
    connect(close_button, &QPushButton::clicked, this, &TranslationPopup::hide_popup);
    source_tools_ = new SourceTools(palette_, source_edit->verticalScrollBar(), source_band_);
    auto *buttons = new QHBoxLayout(source_tools_);
    buttons->setContentsMargins(dialog_scaled(SOURCE_TOOLS_GAP), dialog_scaled(8), dialog_scaled(8), 0);
    buttons->setSpacing(0);
    buttons->addWidget(speak_source_button);
    buttons->addWidget(pin_button);
    buttons->addSpacing(dialog_scaled(2));
    buttons->addWidget(close_button);
    band->addWidget(source_tools_, 0, 0, Qt::AlignTop | Qt::AlignRight);
    source_tools_->raise();
    root->addWidget(source_band_);

    result_edit = make_text_view("popupResult");
    result_edit->set_right_space(dialog_scaled(SIDE_MARGIN - SCROLL_MARGIN));
    auto *result_holder = new QVBoxLayout;
    result_holder->setContentsMargins(dialog_scaled(SIDE_MARGIN), dialog_scaled(14), dialog_scaled(SCROLL_MARGIN), dialog_scaled(2));
    result_holder->addWidget(result_edit);
    root->addLayout(result_holder);

    auto *footer = new QHBoxLayout;
    footer->setContentsMargins(dialog_scaled(10), dialog_scaled(6), dialog_scaled(10), dialog_scaled(8));
    footer->setSpacing(0);
    engine_button = new MenuButton(13, true, this);
    connect(engine_button, &QAbstractButton::clicked, this, &TranslationPopup::show_engine_menu);
    lang_button = new MenuButton(13, false, this);
    lang_button->set_text(QString::fromUtf8("中文"));
    lang_button->setToolTip(tr_text("Switch target language"));
    connect(lang_button, &QAbstractButton::clicked, this, &TranslationPopup::show_lang_menu);
    footer->addWidget(engine_button);
    footer->addWidget(lang_button);
    footer->addStretch(1);
    speak_result_button = new VectorToolButton("speak", tr_text("Read Aloud"), this);
    result_speech_ = new SpeechButton(speak_result_button, [this] { return speakable_result(); }, [this] { return result_lang_; });
    copy_button = new VectorToolButton("copy", tr_text("Copy Translation"), this);
    connect(copy_button, &QAbstractButton::clicked, this, &TranslationPopup::copy_translation);
    settings_button = new VectorToolButton("settings", tr_text("Translation settings"), this);
    connect(settings_button, &QAbstractButton::clicked, this, [] { open_translation_settings(); });
    full_button = new VectorToolButton("expand", tr_text("Open full window"), this);
    connect(full_button, &QAbstractButton::clicked, this, &TranslationPopup::open_full);
    footer->addWidget(speak_result_button);
    footer->addWidget(copy_button);
    footer->addWidget(settings_button);
    footer->addWidget(full_button);
    root->addLayout(footer);
    // Until the engines are supplied nothing says they are missing.
    set_engines({}, {}, true);
}

ReadingEdit *TranslationPopup::make_text_view(const QString &object_name, bool editable) {
    auto *view = new ReadingEdit(this);
    view->setObjectName(object_name);
    view->setReadOnly(!editable);
    view->setTextInteractionFlags(editable ? Qt::TextEditorInteraction : Qt::TextSelectableByMouse);
    return view;
}

QString TranslationPopup::pick(QWidget *button, const QList<QPair<QString, QString>> &entries, const QString &current) {
    QMenu menu(this);
    menu.setObjectName("popupMenu");
    for (const auto &[id, name] : entries) {
        auto *action = menu.addAction(name);
        action->setData(id);
        if (id == current) {
            action->setCheckable(true);
            action->setChecked(true);
        }
    }
    set_window_rounded_corners(static_cast<quintptr>(menu.winId()), true);
    const QPointer self(this);
    const auto *action = menu.exec(button->mapToGlobal(button->rect().bottomLeft()));
    if (!self) return {};
    // The menu can swallow the event that ends the button's hover.
    button->setAttribute(Qt::WA_UnderMouse, button->rect().contains(button->mapFromGlobal(QCursor::pos())));
    button->update();
    if (!action) return {};
    const auto picked = action->data().toString();
    return picked == current ? QString() : picked;
}

void TranslationPopup::show_lang_menu() {
    QList<QPair<QString, QString>> languages;
    for (const auto &[code, name] : translation_languages()) languages.append({code, name});
    const auto new_lang = pick(lang_button, languages, target_lang_);
    if (new_lang.isEmpty()) return;
    target_lang_ = new_lang;
    lang_button->set_text(language_name(new_lang));
    lang_button->setToolTip(tr_text("Switch target language"));
    emit target_lang_changed(new_lang);
    translate_again();
}

void TranslationPopup::show_engine_menu() {
    const auto engine = pick(engine_button, engines_, engine_);
    if (engine.isEmpty()) return;
    engine_ = engine;
    for (const auto &[id, name] : std::as_const(engines_))
        if (id == engine) engine_button->set_text(name);
    emit engine_chosen(engine);
    translate_again();
}

void TranslationPopup::translate_again() {
    if (source_text_.isEmpty()) return;
    manual_debounce_->stop();
    translated_text_.clear();
    error_text_.clear();
    enter_loading();
    fit_content();
    emit manual_translate_requested(source_text_);
}

void TranslationPopup::set_target_lang(const QString &lang_code) {
    const auto name = language_name(lang_code);
    if (!name.isEmpty()) {
        target_lang_ = lang_code;
        lang_button->set_text(name);
        lang_button->setToolTip(tr_text("Switch target language"));
    }
}

void TranslationPopup::show_popup(const QString &source_text, std::optional<QPoint> position, bool activate) {
    loading_dots_->stop();
    manual_debounce_->stop();
    source_text_ = source_text.trimmed();
    translated_text_.clear();
    error_text_.clear();
    setAttribute(Qt::WA_ShowWithoutActivating, !activate);
    set_source_text(source_text_);
    // The caller starts the request right after showing the popup.
    if (!source_text_.isEmpty()) enter_loading();
    else hide_result();
    fit_content();
    place_near(position.value_or(QCursor::pos()));
    // Selection translation shows the popup without focus, so focus loss alone cannot tell
    // that the user went back to work: a press anywhere outside it can.
    const bool pinned = !get_tool_settings_manager()->get_translation_popup_auto_close();
    show_pin(pinned);
    watch_outside_clicks(!pinned);
    show_animated();
    if (activate) {
        activateWindow();
        QTimer::singleShot(0, this, &TranslationPopup::focus_source_input);
    }
}

void TranslationPopup::set_source_text(const QString &text) {
    suppress_auto_ = true;
    source_edit->setPlainText(text);
    suppress_auto_ = false;
}

void TranslationPopup::enter_loading() {
    result_edit->show();
    copy_button->show();
    copy_button->setEnabled(false);
    result_edit->setProperty("error", false);
    result_edit->setProperty("loading", true);
    result_edit->setPlainText(tr_text("Translating..."));
    refresh_result_style();
    loading_dots_->start();
    result_speech_->stop();
    refresh_speech();
}

void TranslationPopup::hide_result() {
    loading_dots_->stop();
    result_edit->clear();
    result_edit->setProperty("error", false);
    result_edit->setProperty("loading", false);
    refresh_result_style();
    result_edit->hide();
    copy_button->hide();
    result_speech_->stop();
    refresh_speech();
}

void TranslationPopup::focus_source_input() {
    if (!isVisible()) return;
    source_edit->setFocus();
}

void TranslationPopup::show_result(const QString &translated_text, const QString &detected_lang) {
    loading_dots_->stop();
    result_speech_->stop();
    translated_text_ = translated_text;
    result_lang_ = target_lang_;
    if (!detected_lang.isEmpty()) {
        detected_lang_ = detected_lang;
        detected_for_text_ = source_edit->toPlainText();
    }
    error_text_ = translated_text.isEmpty() ? tr_text("No translation result") : QString();
    result_edit->setProperty("error", false);
    result_edit->setProperty("loading", false);
    result_edit->setPlainText(translated_text.isEmpty() ? tr_text("No translation result") : translated_text);
    result_edit->show();
    copy_button->show();
    copy_button->setEnabled(!translated_text.isEmpty());
    refresh_result_style();
    refresh_speech();
    fit_content();
}

void TranslationPopup::show_error(const QString &message) {
    loading_dots_->stop();
    result_speech_->stop();
    translated_text_.clear();
    error_text_ = message;
    result_edit->setProperty("error", true);
    result_edit->setProperty("loading", false);
    result_edit->setPlainText(message);
    result_edit->show();
    copy_button->show();
    copy_button->setEnabled(false);
    refresh_result_style();
    refresh_speech();
    fit_content();
}

quint64 TranslationPopup::source_speech_token() const { return source_speech_->token(); }

quint64 TranslationPopup::result_speech_token() const { return result_speech_->token(); }

QString TranslationPopup::source_text_lang() const {
    const auto text = source_edit->toPlainText();
    if (!detected_lang_.isEmpty() && text == detected_for_text_) return detected_lang_;
    return guess_text_language(text);
}

QString TranslationPopup::speakable_result() const {
    if (result_edit->isHidden() || result_edit->property("error").toBool() || loading_dots_->is_running()) return {};
    return translated_text_.trimmed();
}

void TranslationPopup::refresh_speech() {
    speak_result_button->setVisible(!result_edit->isHidden());
    source_speech_->refresh();
    result_speech_->refresh();
}

void TranslationPopup::set_engines(const QList<TranslationEngine> &engines, const QString &current, bool ready) {
    backend_ready_ = ready;
    engine_ = current;
    engines_.clear();
    QString name;
    for (const auto &engine : engines) {
        engines_.append({engine.id, engine.name});
        if (engine.id == current) name = engine.name;
    }
    engine_button->set_max_text_width(ready ? dialog_scaled(ENGINE_NAME_WIDTH) : QWIDGETSIZE_MAX);
    engine_button->set_text(ready ? name : tr_text("Engine not configured"));
    engine_button->set_accent(ready);
    engine_button->set_choice(ready && engines_.size() > 1);
}

void TranslationPopup::set_theme(const QString &theme_name) {
    palette_ = theme_name == "light" ? &dashboard_light() : &dashboard_dark();
    for (auto *button : {speak_source_button, speak_result_button, copy_button, settings_button, full_button}) button->apply_palette(*palette_);
    engine_button->apply_palette(*palette_);
    lang_button->apply_palette(*palette_);
    pin_button->apply_palette(*palette_);
    setStyleSheet(fill_dashboard_sheet(R"(
            QPushButton#popupClose {
                color: @text_2; background: transparent; border: none;
                border-radius: @control_radiuspx; font: @s19px @font;
            }
            QPushButton#popupClose:hover { color: @on_accent; background: @danger_fill; }
            QTextEdit#popupSource, QTextEdit#popupResult {
                color: @text; background: transparent; border: none; padding: 0;
                selection-color: @on_accent; selection-background-color: @accent_fill;
            }
            QTextEdit#popupSource { font: @s14px @font; }
            QTextEdit#popupResult { font: @s16px @font; }
            QTextEdit#popupResult[error="true"] { color: @danger; font: @s14px @font; }
            QTextEdit#popupResult[loading="true"] { color: @text_2; }
            QScrollBar:vertical { background: transparent; width: @s5px; margin: @s2px 0; }
            QTextEdit#popupSource QScrollBar:vertical { margin-top: @s26px; }
            QScrollBar::handle:vertical { background: @handle; border-radius: @s2px; min-height: @s20px; }
            QScrollBar::handle:vertical:hover { background: @text_3; }
            QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
            QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
            QMenu#popupMenu { background: @popup; border: @strokepx solid @line; padding: @s5px; }
            QMenu#popupMenu::item {
                color: @text; background: transparent; padding: @s6px @s14px;
                border-radius: @s4px; font: @s13px @font;
            }
            QMenu#popupMenu::item:selected { background: @hover; }
            QMenu#popupMenu::item:checked { color: @accent; font-weight: 600; }
            )",
                                       *palette_));
    auto edit_palette = source_edit->palette();
    edit_palette.setColor(QPalette::PlaceholderText, QColor(palette_->text_3));
    source_edit->setPalette(edit_palette);
    update();
}

void TranslationPopup::on_source_changed() {
    if (suppress_auto_) return;
    source_text_ = source_edit->toPlainText().trimmed();
    translated_text_.clear();
    error_text_.clear();
    emit manual_input_changed();
    manual_debounce_->stop();
    if (source_text_.isEmpty()) {
        hide_result();
        fit_content();
        return;
    }
    if (!backend_ready_) {
        show_error(tr_text("API key not configured"));
        return;
    }
    manual_debounce_->start();
    fit_content();
}

void TranslationPopup::request_manual_translation() {
    const auto text = source_edit->toPlainText().trimmed();
    if (text.isEmpty()) return;
    source_text_ = text;
    translated_text_.clear();
    error_text_.clear();
    enter_loading();
    fit_content();
    emit manual_translate_requested(text);
}

void TranslationPopup::refresh_result_style() {
    result_edit->style()->unpolish(result_edit);
    result_edit->style()->polish(result_edit);
}

void TranslationPopup::fit_text_view(ReadingEdit *view, int width, int maximum) {
    const int lowest = view->line_height() * (view == source_edit ? SOURCE_MIN_LINES : 1);
    view->setFixedHeight(std::clamp(view->text_height(width), lowest, std::max(lowest, maximum)));
}

void TranslationPopup::fit_content() {
    const int text_width = width() - 2 * dialog_scaled(SIDE_MARGIN);
    source_edit->set_first_line_gap(source_tools_->sizeHint().width() - dialog_scaled(SIDE_MARGIN));
    fit_text_view(source_edit, text_width, dialog_scaled(SOURCE_MAX_HEIGHT));
    // The band's own layout would report its new height only with a later event.
    source_band_->layout()->activate();
    // show_popup sizes the window before showing it, when isVisible() is always
    // false, so only the widget's own hidden flag counts.
    if (!result_edit->isHidden()) fit_text_view(result_edit, text_width, dialog_scaled(RESULT_MAX_HEIGHT));
    layout()->activate();
    setFixedHeight(std::min(sizeHint().height(), dialog_scaled(MAX_HEIGHT)));
}

void TranslationPopup::place_near(const QPoint &position) {
    auto *screen = QApplication::screenAt(position);
    if (!screen) screen = QApplication::primaryScreen();
    if (!screen) {
        move(position);
        return;
    }
    const auto area = screen->availableGeometry();
    int x = position.x() + dialog_scaled(14);
    int y = position.y() + dialog_scaled(22);
    if (x + width() > area.right() - dialog_scaled(8)) x = area.right() - width() - dialog_scaled(8);
    if (y + height() > area.bottom() - dialog_scaled(8)) y = position.y() - height() - dialog_scaled(16);
    x = std::max(area.left() + dialog_scaled(8), x);
    y = std::max(area.top() + dialog_scaled(8), y);
    move(x, y);
}

void TranslationPopup::show_animated() {
    setWindowOpacity(0.0);
    show();
    raise();
    fade_->stop();
    fade_->setDuration(std::max(1, motion::duration(motion::MID_MS)));
    fade_->setStartValue(0.0);
    fade_->setEndValue(1.0);
    fade_->start();
}

void TranslationPopup::copy_translation() {
    if (translated_text_.isEmpty()) return;
    QApplication::clipboard()->setText(translated_text_);
    copy_button->set_icon("check");
    QTimer::singleShot(900, copy_button, [button = copy_button] { button->set_icon("copy"); });
}

void TranslationPopup::open_full() {
    manual_debounce_->stop();
    // Always read the box: the user may have edited the text since it loaded.
    source_text_ = source_edit->toPlainText().trimmed();
    const bool detected = !translated_text_.isEmpty() && source_edit->toPlainText() == detected_for_text_;
    emit open_full_requested(source_text_, translated_text_, error_text_, detected ? detected_lang_ : QString());
}

void TranslationPopup::hide_popup() {
    manual_debounce_->stop();
    loading_dots_->stop();
    hide();
}

void TranslationPopup::on_toggle_pin(bool pinned) {
    get_tool_settings_manager()->set_translation_popup_auto_close(!pinned);
    show_pin(pinned);
    watch_outside_clicks(!pinned);
}

void TranslationPopup::show_pin(bool pinned) {
    pin_button->setChecked(pinned);
    const auto text = pinned ? tr_text("Stays open when you click outside") : tr_text("Closes when you click outside");
    pin_button->setToolTip(text);
    pin_button->setAccessibleName(text);
}

void TranslationPopup::watch_outside_clicks(bool on) {
    if (on == watching_) return;
    auto *source = hub_ ? hub_ : on ? input_hub() : existing_input_hub();
    watching_ = on;
    if (!source) return;
    if (!on) {
        disconnect(press_connection_);
        source->native->unwatch_mouse(WATCHER);
        return;
    }
    // Queued: the events come from the hub's event thread.
    press_connection_ = connect(source, &InputHub::mouse_button, this, [this](const QString &watcher, const QString &, bool pressed, int x, int y) {
        if (watcher == WATCHER && pressed) on_global_press(QPoint(x, y));
    }, Qt::QueuedConnection);
    source->native->watch_mouse(WATCHER);
}

void TranslationPopup::on_global_press(const QPoint &global) {
    if (!watching_ || !isVisible()) return;
    // Its menus are windows of their own.
    for (auto *window : QApplication::topLevelWidgets()) {
        if (!window->isVisible() || !window->frameGeometry().contains(global)) continue;
        for (QWidget *widget = window; widget; widget = widget->parentWidget())
            if (widget == this) return;
    }
    hide_popup();
}

void TranslationPopup::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

    const int stroke_width = std::max(1, dialog_scaled(1));
    const double inset = stroke_width / 2.0;
    QPainterPath outline;
    outline.addRoundedRect(QRectF(rect()).adjusted(inset, inset, -inset, -inset), WINDOW_CORNER_RADIUS, WINDOW_CORNER_RADIUS);
    painter.fillPath(outline, QColor(palette_->window));
    const auto line = css_color(palette_->line);
    const int band_bottom = source_band_->geometry().bottom() + 1;
    painter.save();
    painter.setClipRect(0, 0, width(), band_bottom);
    painter.fillPath(outline, QColor(palette_->band));
    painter.fillRect(QRect(0, band_bottom - stroke_width, width(), stroke_width), line);
    painter.restore();
    painter.setPen(QPen(line, stroke_width));
    painter.drawPath(outline);
}

void TranslationPopup::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
        hide_popup();
        return;
    }
    QWidget::keyPressEvent(event);
}

void TranslationPopup::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        drag_offset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TranslationPopup::mouseMoveEvent(QMouseEvent *event) {
    if (drag_offset_ && (event->buttons() & Qt::LeftButton)) {
        move(event->globalPosition().toPoint() - *drag_offset_);
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void TranslationPopup::mouseReleaseEvent(QMouseEvent *event) {
    drag_offset_.reset();
    QWidget::mouseReleaseEvent(event);
}

void TranslationPopup::hideEvent(QHideEvent *event) {
    source_speech_->stop();
    result_speech_->stop();
    watch_outside_clicks(false);
    QWidget::hideEvent(event);
}

void TranslationPopup::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    // Opening its own menu moves activation into the menu without leaving the popup.
    if (event->type() == QEvent::ActivationChange && watching_ && isVisible() && !isActiveWindow() && !QApplication::activePopupWidget()) hide_popup();
}
}
