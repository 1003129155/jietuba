#include "translation/translation_dialog.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "translation/languages.h"
#include "translation/setup_prompt.h"
#include "translation/speech_service.h"
#include "ui/fluent_lite/theme.h"
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QCursor>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLocale>
#include <QPainter>
#include <QScreen>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "TranslationDialog"); }

constexpr int SOURCE_TOOLS_HEIGHT = 58;
constexpr int BAND_HEIGHT = 46;
// Right of the translate button, in either of its places.
constexpr int ACTION_RIGHT_MARGIN = 18;
// Between the original's scroll bar and the edge of the pane.
constexpr int SCROLL_BAR_MARGIN = 5;
// Beside the translation the first line is level with the engine's name.
constexpr int SOURCE_TOP = 6;
constexpr int SOURCE_TOP_BESIDE = 12;
// Above the translation the original grows with its text from three lines to this share of the height they divide.
constexpr int SOURCE_MIN_LINES = 3;
constexpr double SOURCE_MAX_SHARE = 0.45;
}

DashboardTitleBar::DashboardTitleBar(QWidget *parent) : FluentTitleBar(parent) {
    iconLabel->hide();
    titleLabel->hide();
    pin_button = new DashboardPinButton(this);
    configure_dialog_control(*pin_button);
    pin_button->set_compact(true);
    pin_button->setObjectName("pinButton");
    layout_button = new VectorToolButton("beside", {}, this);
    layout_button->setObjectName("layoutButton");
    hBoxLayout->insertWidget(0, pin_button);
    hBoxLayout->insertSpacing(1, dialog_scaled(4));
    hBoxLayout->insertWidget(2, layout_button);
    settings_button = new VectorToolButton("settings", {}, this);
    settings_button->setObjectName("settingsButton");
    const int caption = hBoxLayout->indexOf(minBtn);
    hBoxLayout->insertWidget(caption, settings_button);
    hBoxLayout->insertSpacing(caption + 1, dialog_scaled(6));
    // The base constructor applied the theme's caption colours and metrics.
    apply_caption_colors();
    apply_layout_metrics();
    update_translations();
}

void DashboardTitleBar::update_translations() {
    pin_button->setAccessibleName(tr_text("Toggle always on top"));
    layout_button->set_tooltip(beside_ ? tr_text("Switch to stacked layout") : tr_text("Switch to side-by-side layout"));
    settings_button->set_tooltip(tr_text("Translation settings"));
    // Caption symbols are universally understood; keep their names for
    // accessibility without redundant hover bubbles.
    const std::pair<QAbstractButton *, QString> buttons[] = {{minBtn, tr_text("Minimize")}, {maxBtn, tr_text("Maximize")}, {closeBtn, tr_text("Close")}};
    for (const auto &[button, name] : buttons) {
        button->setToolTip({});
        button->setAccessibleName(name);
    }
}

void DashboardTitleBar::show_layout(bool beside) {
    beside_ = beside;
    layout_button->set_icon(beside ? "stacked" : "beside");
    // A narrow column has no use for the whole screen.
    maxBtn->setVisible(beside);
    setDoubleClickEnabled(beside);
    update_translations();
}

void DashboardTitleBar::apply_palette(const DashboardPalette &palette) {
    palette_ = &palette;
    pin_button->apply_palette(palette);
    layout_button->apply_palette(palette);
    settings_button->apply_palette(palette);
    apply_caption_colors();
}

void DashboardTitleBar::apply_layout_metrics() {
    setFixedHeight(widget_scaled(this, HEIGHT));
    for (auto *button : {minBtn, maxBtn, closeBtn}) button->setFixedSize(widget_scaled(this, 46), widget_scaled(this, HEIGHT));
    hBoxLayout->setContentsMargins(widget_scaled(this, 14), 0, 0, 0);
}

void DashboardTitleBar::apply_caption_colors() {
    for (auto *button : {minBtn, maxBtn, closeBtn}) {
        button->setNormalColor(QColor(palette_->text_2));
        button->setHoverColor(QColor(palette_->text));
        button->setPressedColor(QColor(palette_->text));
        button->setNormalBackgroundColor(Qt::transparent);
        button->setHoverBackgroundColor(palette_->hover);
        button->setPressedBackgroundColor(palette_->pressed);
    }
    closeBtn->setHoverColor(QColor(palette_->on_accent));
    closeBtn->setHoverBackgroundColor(QColor(palette_->danger_fill));
}

void SourceEdit::keyPressEvent(QKeyEvent *event) {
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && (event->modifiers() & Qt::ControlModifier)) {
        emit translate_shortcut();
        return;
    }
    ReadingEdit::keyPressEvent(event);
}

TranslationDialog::TranslationDialog(const QString &original_text, const QString &translated_text, QWidget *parent, std::optional<QPoint> position,
                                     const QString &source_lang, const QString &target_lang)
    : FramelessWindow(parent), original_text(original_text), translated_text(translated_text), source_lang(source_lang.isEmpty() ? "auto" : source_lang) {
    auto *config = get_tool_settings_manager();
    const auto saved_target_lang = config->get_saved_translation_target_lang();
    this->target_lang = !saved_target_lang.isEmpty() ? saved_target_lang : !target_lang.isEmpty() ? target_lang : QString("ZH");
    is_on_top_ = config->get_translation_on_top();
    beside_ = config->get_translation_window_beside();

    setObjectName("dashboardWindow");
    setWindowTitle("jietuba");
    setAttribute(Qt::WA_DeleteOnClose, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAutoFillBackground(false);

    dashboard_title_bar = new DashboardTitleBar(this);
    configure_dialog_control(*dashboard_title_bar);
    setTitleBar(dashboard_title_bar);
    dashboard_title_bar->pin_button->setChecked(is_on_top_);
    connect(dashboard_title_bar->pin_button, &QAbstractButton::clicked, this, &TranslationDialog::on_toggle_pin);
    connect(dashboard_title_bar->layout_button, &QAbstractButton::clicked, this, [this] { set_beside(!beside_); });
    connect(dashboard_title_bar->settings_button, &QAbstractButton::clicked, this, [] { open_translation_settings(); });
    update_pin_tooltip();

    build_ui();
    // TranslationManager supplies the engines.
    set_engines({{QString(), tr_text("Engine not configured")}}, {});
    if (!translated_text.isEmpty()) current_->set_result(translated_text, get_target_lang());
    arrange();
    set_theme("dark");
    setMinimumSize(minimum_size(beside_));

    connect(I18nManager::instance().language_signals(), &I18nSignals::language_changed, this, [this](const QString &) { retranslate_ui(); });
    retranslate_ui();

    place_initial_window(position);

    log_debug("Translation dashboard created", "Translation");
}

QSize TranslationDialog::minimum_size(bool beside) {
    const auto size = beside ? MINIMUM_SIZE_BESIDE : MINIMUM_SIZE;
    return {dialog_scaled(size.width()), dialog_scaled(size.height())};
}

QSize TranslationDialog::opening_size(bool beside, const QRect &available) {
    auto *config = get_tool_settings_manager();
    const auto kept = parse_size(beside ? config->get_translation_window_size_beside() : config->get_translation_window_size());
    const auto size = kept.value_or(beside ? DEFAULT_SIZE_BESIDE : DEFAULT_SIZE);
    return QSize(dialog_scaled(size.width()), dialog_scaled(size.height())).boundedTo(available.size()).expandedTo(minimum_size(beside));
}

std::pair<int, int> TranslationDialog::initial_size_for_available_geometry(const QRect &available_geometry) {
    const auto size = opening_size(get_tool_settings_manager()->get_translation_window_beside(), available_geometry);
    return {size.width(), size.height()};
}

void TranslationDialog::remember_size() const {
    if (isMaximized() || isFullScreen()) return;
    auto *config = get_tool_settings_manager();
    const auto size = format_size(unscaled_dialog_size(this->size()));
    if (beside_) config->set_translation_window_size_beside(size);
    else config->set_translation_window_size(size);
}

bool TranslationDialog::nativeEvent(const QByteArray &event_type, void *message, qintptr *result) {
#ifdef Q_OS_WIN
    const auto *msg = event_type == "windows_generic_MSG" ? static_cast<MSG *>(message) : nullptr;
    if (msg && internalWinId() && msg->hwnd == reinterpret_cast<HWND>(internalWinId())) {
        // WM_SIZING comes only from dragging an edge, so changing the layout or snapping does not count.
        if (msg->message == WM_SIZING) resized_by_edge_ = true;
        else if (msg->message == WM_EXITSIZEMOVE && std::exchange(resized_by_edge_, false)) remember_size();
    }
#endif
    return FramelessWindow::nativeEvent(event_type, message, result);
}

namespace {
QPoint kept_within(const QPoint &corner, const QSize &size, const QRect &available) {
    const int max_x = std::max(available.left(), available.left() + available.width() - size.width());
    const int max_y = std::max(available.top(), available.top() + available.height() - size.height());
    return {std::min(std::max(corner.x(), available.left()), max_x), std::min(std::max(corner.y(), available.top()), max_y)};
}
}

void TranslationDialog::place_initial_window(std::optional<QPoint> position) {
    // Places a new window on the requested screen, or centred on the cursor's screen.
    const auto reference = position.value_or(QCursor::pos());
    auto *screen = QApplication::screenAt(reference);
    if (!screen) screen = QApplication::primaryScreen();
    if (!screen) {
        if (position) move(*position);
        return;
    }
    const auto available = screen->availableGeometry();
    const auto size = opening_size(beside_, available);
    resize(size);
    const QPoint centred(available.left() + python_floordiv(available.width() - size.width(), 2),
                         available.top() + python_floordiv(available.height() - size.height(), 2));
    move(kept_within(position.value_or(centred), size, available));
}

void TranslationDialog::set_beside(bool beside) {
    if (beside == beside_) return;
    // pos() still names the maximised corner right after showNormal(); normalGeometry() leaves the resize border out.
    const auto corner = isMaximized() ? normalGeometry().topLeft() - (geometry().topLeft() - pos()) : pos();
    if (isMaximized()) showNormal();
    beside_ = beside;
    get_tool_settings_manager()->set_translation_window_beside(beside);
    // One step to the new size: the old layout's minimum would hold a narrower window open, the new one's widen it early.
    setMinimumSize(0, 0);
    arrange();
    auto *on = screen() ? screen() : QApplication::primaryScreen();
    const auto available = on ? on->availableGeometry() : QRect(pos(), size());
    const auto size = opening_size(beside, available);
    setGeometry(QRect(kept_within(corner, size, available), size));
    setMinimumSize(minimum_size(beside));
    engine_list->show_section(current_);
}

void TranslationDialog::build_ui() {
    body_ = new QGridLayout(this);
    body_->setContentsMargins(0, dashboard_title_bar->height(), 0, 0);
    body_->setSpacing(0);
    build_source_pane();
    build_language_band();
    divider_ = new QFrame(this);
    divider_->setObjectName("paneDivider");
    divider_->setFixedWidth(std::max(1, dialog_scaled(1)));
    engine_list = new EngineList(this);

    update_count();
    source_speech_->refresh();
}

void TranslationDialog::build_language_band() {
    band_ = new QFrame(this);
    band_->setObjectName("languageBand");
    band_->setFixedHeight(dialog_scaled(BAND_HEIGHT));
    // Its content must not set a width for the window: that would hold it wide while the layout changes.
    band_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    source_language = new LanguageCombo;
    source_language->addItem(tr_text("Auto Detect"), "auto");
    target_language = new LanguageCombo;
    for (auto *combo : {source_language, target_language})
        for (const auto &[code, name] : translation_languages()) combo->addItem(name, code);
    set_combo_data(source_language, source_lang, "auto");
    set_combo_data(target_language, target_lang, "ZH");
    connect(target_language, &QComboBox::currentIndexChanged, this, &TranslationDialog::on_target_lang_changed);
    // A language picked while translating asks again; the result in the old one is dropped.
    connect(target_language, &QComboBox::activated, this, [this] {
        if (waits_for_result() && source_edit->isEnabled() && (!asked_ || get_target_lang() != asked_->target)) request_translation();
    });
    connect(source_language, &QComboBox::currentIndexChanged, source_speech_, &SpeechButton::refresh);
    connect(source_language, &QComboBox::currentIndexChanged, this, [this] { source_detected_ = false; });
    connect(source_language, &QComboBox::activated, this, [this] { source_detected_ = false; });

    // An SVG rather than ⇄, which is not in the UI fonts and falls back differently on each Windows version.
    swap_button = new QPushButton;
    swap_button->setIconSize(QSize(dialog_scaled(18), dialog_scaled(18)));
    swap_button->setObjectName("swapButton");
    swap_button->setCursor(Qt::PointingHandCursor);
    swap_button->setFixedSize(dialog_scaled(40), dialog_scaled(32));
    connect(swap_button, &QPushButton::clicked, this, &TranslationDialog::swap_languages);

    // The swap mark keeps to the middle whatever the languages are called.
    const auto half = [](LanguageCombo *combo, Qt::Alignment side) {
        auto *holder = new QWidget;
        holder->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto *row = new QHBoxLayout(holder);
        row->setContentsMargins(0, 0, 0, 0);
        row->addWidget(combo, 0, side | Qt::AlignVCenter);
        return holder;
    };
    band_left_ = new QWidget;
    band_right_ = new QWidget;
    auto *right = new QHBoxLayout(band_right_);
    right->setContentsMargins(0, 0, dialog_scaled(ACTION_RIGHT_MARGIN), 0);
    right->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *row = new QHBoxLayout(band_);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(dialog_scaled(2));
    row->addWidget(band_left_);
    row->addWidget(half(source_language, Qt::AlignRight), 1);
    row->addWidget(swap_button);
    row->addWidget(half(target_language, Qt::AlignLeft), 1);
    row->addWidget(band_right_);
}

void TranslationDialog::build_source_pane() {
    source_pane = new QWidget(this);
    auto *pane = new QVBoxLayout(source_pane);
    pane->setContentsMargins(0, 0, 0, 0);
    pane->setSpacing(0);

    source_edit = new SourceEdit;
    source_edit->setObjectName("sourceEdit");
    source_edit->setPlainText(original_text);
    connect(source_edit, &SourceEdit::translate_shortcut, this, &TranslationDialog::request_translation);
    connect(source_edit, &QTextEdit::textChanged, this, [this] {
        update_count();
        fit_source();
        // A detected language holds only for the text it was detected in.
        if (source_detected_ && source_edit->toPlainText() != detected_for_text_) set_combo_data(source_language, "auto", "auto");
    });
    source_edit->set_right_space(dialog_scaled(TEXT_SIDE_MARGIN - SCROLL_BAR_MARGIN));
    source_text_ = new QHBoxLayout;
    source_text_->addWidget(source_edit);
    pane->addLayout(source_text_, 1);

    copy_source_button = tool_button("copy", {});
    connect(copy_source_button, &QAbstractButton::clicked, this, &TranslationDialog::copy_source);
    clear_source_button = tool_button("trash", {});
    connect(clear_source_button, &QAbstractButton::clicked, source_edit, &QTextEdit::clear);
    speak_source_button = tool_button("speak", {});
    source_speech_ = new SpeechButton(speak_source_button, [this] { return source_edit->toPlainText().trimmed(); }, [this] { return source_text_lang(); });
    // Editing the text being read stops it; the button's state follows the text.
    connect(source_edit, &QTextEdit::textChanged, source_speech_, [this] {
        source_speech_->stop();
        source_speech_->refresh();
    });
    character_count = new QLabel;
    character_count->setObjectName("characterCount");
    character_count->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    translate_button = new PrimaryPushButton;
    configure_dialog_control(*translate_button);
    translate_button->setCursor(Qt::PointingHandCursor);
    label_translate_button(false);
    connect(translate_button, &QAbstractButton::clicked, this, &TranslationDialog::request_translation);
    button_below_ = new QWidget;
    auto *below = new QHBoxLayout(button_below_);
    below->setContentsMargins(dialog_scaled(12), 0, 0, 0);
    below->addWidget(translate_button);

    auto *tools_holder = new QWidget;
    tools_holder->setFixedHeight(dialog_scaled(SOURCE_TOOLS_HEIGHT));
    auto *tools = new QHBoxLayout(tools_holder);
    tools->setContentsMargins(dialog_scaled(14), dialog_scaled(4), dialog_scaled(ACTION_RIGHT_MARGIN), dialog_scaled(4));
    tools->setSpacing(0);
    tools->addWidget(speak_source_button);
    tools->addWidget(copy_source_button);
    tools->addWidget(clear_source_button);
    tools->addStretch(1);
    tools->addWidget(character_count);
    tools->addWidget(button_below_);
    pane->addWidget(tools_holder);
}

void TranslationDialog::arrange() {
    for (QWidget *part : std::initializer_list<QWidget *>{source_pane, band_, divider_, engine_list}) body_->removeWidget(part);
    if (beside_) {
        body_->addWidget(band_, 0, 0, 1, 3);
        body_->addWidget(source_pane, 1, 0);
        body_->addWidget(divider_, 1, 1);
        body_->addWidget(engine_list, 1, 2);
    } else {
        body_->addWidget(source_pane, 0, 0, 1, 3);
        body_->addWidget(band_, 1, 0, 1, 3);
        body_->addWidget(engine_list, 2, 0, 1, 3);
    }
    body_->setRowStretch(0, 0);
    body_->setRowStretch(1, beside_ ? 1 : 0);
    body_->setRowStretch(2, beside_ ? 0 : 1);
    body_->setColumnStretch(0, 1);
    body_->setColumnStretch(2, 1);
    source_pane->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    engine_list->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    divider_->setVisible(beside_);
    auto *place = beside_ ? band_right_ : button_below_;
    if (translate_button->parentWidget() != place) {
        translate_button->parentWidget()->layout()->removeWidget(translate_button);
        translate_button->setParent(place);
        place->layout()->addWidget(translate_button);
        translate_button->show();
    }
    button_below_->setVisible(!beside_);
    band_left_->setVisible(beside_);
    band_right_->setVisible(beside_);
    fit_band_sides();
    source_text_->setContentsMargins(dialog_scaled(TEXT_SIDE_MARGIN), dialog_scaled(beside_ ? SOURCE_TOP_BESIDE : SOURCE_TOP), dialog_scaled(SCROLL_BAR_MARGIN), 0);
    dashboard_title_bar->show_layout(beside_);
    fit_source();
}

void TranslationDialog::fit_band_sides() {
    // The same room on both sides keeps the swap mark over the divider.
    const int side = translate_button->width() + dialog_scaled(ACTION_RIGHT_MARGIN);
    band_left_->setFixedWidth(side);
    band_right_->setFixedWidth(side);
}

void TranslationDialog::fit_source() {
    if (beside_) {
        source_edit->setMinimumHeight(0);
        source_edit->setMaximumHeight(QWIDGETSIZE_MAX);
        return;
    }
    const int shared = height() - dashboard_title_bar->height() - dialog_scaled(SOURCE_TOP + SOURCE_TOOLS_HEIGHT + BAND_HEIGHT);
    const int lowest = SOURCE_MIN_LINES * source_edit->line_height();
    const int highest = std::max(lowest, static_cast<int>(shared * SOURCE_MAX_SHARE));
    const int text_width = width() - 2 * dialog_scaled(TEXT_SIDE_MARGIN);
    source_edit->setFixedHeight(std::clamp(source_edit->text_height(text_width), lowest, highest));
}

VectorToolButton *TranslationDialog::tool_button(const QString &icon_name, const QString &tooltip) {
    auto *button = new VectorToolButton(icon_name, tooltip);
    tool_buttons_.push_back(button);
    return button;
}

void TranslationDialog::set_combo_data(QComboBox *combo, const QString &value, const QString &fallback) {
    int index = combo->findData(value);
    if (index < 0) index = combo->findData(fallback);
    if (index >= 0) combo->setCurrentIndex(index);
}

EngineSection *TranslationDialog::section_of(const QString &engine_id) const {
    const auto found = std::find_if(sections_.cbegin(), sections_.cend(), [&](const EngineSection *section) { return section->engine_id() == engine_id; });
    return found == sections_.cend() ? nullptr : *found;
}

EngineSection *TranslationDialog::add_section(const TranslationEngine &engine) {
    auto *section = new EngineSection(engine.id);
    section->apply_palette(*palette_);
    connect(section->header, &QAbstractButton::clicked, this, [this, section] { on_section_clicked(section); });
    return section;
}

void TranslationDialog::set_engines(const QList<TranslationEngine> &engines, const QString &current) {
    if (engines.isEmpty()) return;
    std::vector<EngineSection *> listed;
    for (const auto &engine : engines) {
        auto *section = section_of(engine.id);
        if (!section) section = add_section(engine);
        section->set_name(engine.name);
        section->set_foldable(engines.size() > 1);
        listed.push_back(section);
    }
    const auto kept = [&listed](EngineSection *section) { return std::find(listed.cbegin(), listed.cend(), section) != listed.cend(); };
    std::vector<EngineSection *> dropped;
    std::copy_if(sections_.cbegin(), sections_.cend(), std::back_inserter(dropped), [&kept](EngineSection *section) { return !kept(section); });
    sections_ = listed;
    engine_list->set_sections(sections_);

    if (!kept(current_) || current_->state() == EngineSection::State::EMPTY) {
        auto *section = section_of(current);
        if (!section) section = sections_.front();
        for (auto *other : sections_)
            if (other != section && other->state() == EngineSection::State::EMPTY) other->set_open(false);
        section->set_open(true);
        make_current(section);
    }
    if (sections_.size() == 1) current_->set_open(true);
    if (busy_ && !kept(busy_)) {
        busy_ = nullptr;
        set_busy(false);
    }
    for (auto *section : dropped) {
        section->speech->stop();
        section->hide();
        section->deleteLater();
    }
    engine_list->refresh();
}

void TranslationDialog::make_current(EngineSection *section) {
    current_ = section;
    target_edit = section->view;
    copy_target_button = section->copy_button;
    speak_target_button = section->speak_button;
}

void TranslationDialog::on_section_clicked(EngineSection *section) {
    using State = EngineSection::State;
    if (sections_.size() < 2) return;
    if (section->is_open()) {
        section->set_open(false);
        // Folding the engine just tried goes back to the one unfolded before it.
        EngineSection *before = nullptr;
        for (auto *other : sections_)
            if (other->is_open() && (!before || other->opened_at() > before->opened_at())) before = other;
        if (section == current_ && before) {
            make_current(before);
            emit engine_chosen(before->engine_id());
        }
        engine_list->refresh();
        return;
    }
    for (auto *other : sections_)
        if (other->state() == State::EMPTY) other->set_open(false);
    section->set_open(true);
    make_current(section);
    emit engine_chosen(section->engine_id());
    engine_list->refresh();
    engine_list->show_section(section);
    // A result already there is shown as it is; an error is worth another try.
    if (section->state() == State::RESULT || section->state() == State::LOADING) return;
    if (!source_edit->isEnabled() || source_edit->toPlainText().trimmed().isEmpty()) return;
    if (!shows_the_asked_text()) {
        request_translation();
        return;
    }
    section->set_loading(asked_->target);
    emit engine_requested(section->engine_id(), asked_->text, asked_->source, asked_->target);
}

bool TranslationDialog::waits_for_result() const {
    return std::any_of(sections_.cbegin(), sections_.cend(), [](const EngineSection *section) { return section->state() == EngineSection::State::LOADING; });
}

bool TranslationDialog::shows_the_asked_text() const {
    return asked_ && source_edit->toPlainText().trimmed() == asked_->text && get_target_lang() == asked_->target &&
           (get_source_lang() == asked_->source || get_source_lang() == asked_->detected);
}

void TranslationDialog::swap_languages() {
    auto source_code = source_language->currentData().toString();
    const auto target_code = target_language->currentData().toString();
    if (source_code == "auto") source_code = detected_source_lang_;
    if (source_code.isEmpty()) return;

    const int source_index = source_language->findData(target_code);
    const int target_index = target_language->findData(source_code);
    if (source_index < 0 || target_index < 0) return;

    source_language->setCurrentIndex(source_index);
    target_language->setCurrentIndex(target_index);

    // No translation to move up then, so the original stays where it is.
    if (current_->state() == EngineSection::State::LOADING) {
        if (source_edit->isEnabled()) request_translation();
        return;
    }
    if (current_->state() != EngineSection::State::RESULT) return;

    const auto source_text = source_edit->toPlainText();
    const auto target_text = target_edit->toPlainText();
    if (target_text.isEmpty()) return;
    source_edit->setPlainText(target_text);
    // The other engines' results were for the text that moved away.
    for (auto *section : sections_) {
        if (section == current_) continue;
        section->clear();
        section->set_open(false);
    }
    current_->set_result(source_text, source_code);
    current_->set_open(true);
    engine_list->refresh();
    asked_ = Request{target_text.trimmed(), target_code, source_code, {}};
}

void TranslationDialog::request_translation() {
    const auto text = source_edit->toPlainText().trimmed();
    if (text.isEmpty()) {
        source_edit->setFocus();
        return;
    }
    set_loading();
    emit translate_requested(text, get_source_lang(), get_target_lang());
}

void TranslationDialog::update_count() {
    const auto count = source_edit->toPlainText().toUcs4().size();
    QLocale c_locale(QLocale::C);
    c_locale.setNumberOptions(QLocale::DefaultNumberOptions);
    const auto count_text = tr_text("%1 characters").replace("%1", c_locale.toString(static_cast<qlonglong>(count)));
    character_count->setText(count ? count_text : QString());
}

void TranslationDialog::retranslate_ui() {
    dashboard_title_bar->update_translations();
    update_pin_tooltip();
    swap_button->setToolTip(tr_text("Swap languages"));
    source_edit->setPlaceholderText(tr_text("Enter or paste text..."));
    copy_source_button->set_tooltip(tr_text("Copy Original"));
    clear_source_button->set_tooltip(tr_text("Clear Original"));
    source_speech_->refresh();
    source_language->setItemText(0, tr_text("Auto Detect"));
    source_language->updateGeometry();
    label_translate_button(busy_ != nullptr);
    fit_band_sides();
    update_count();
    for (auto *section : sections_) section->retranslate();
}

void TranslationDialog::label_translate_button(bool busy) {
    const auto idle = tr_text("Translate"), working = tr_text("Translating...");
    translate_button->setText(busy ? working : idle);
    translate_button->setToolTip(tr_text("Translate text") + " (Ctrl+Enter)");
    translate_button->setAccessibleName(tr_text("Translate text"));
    const auto metrics = translate_button->fontMetrics();
    const int text_width = std::max(metrics.horizontalAdvance(idle), metrics.horizontalAdvance(working));
    translate_button->setFixedWidth(text_width + 2 * translate_button->horizontal_padding() + dialog_scaled(2));
}

void TranslationDialog::on_target_lang_changed(int) {
    const auto lang = get_target_lang();
    if (!lang.isEmpty()) {
        get_tool_settings_manager()->set_translation_target_lang(lang);
        target_lang = lang;
        log_debug("Target language saved: " + lang, "Translation");
    }
}

void TranslationDialog::on_toggle_pin(bool checked) {
    is_on_top_ = checked;
    get_tool_settings_manager()->set_translation_on_top(checked);
    update_pin_tooltip();
    set_window_topmost(static_cast<quintptr>(winId()), checked);
    log_debug(QString("Always on top: %1").arg(checked ? "True" : "False"), "Translation");
}

void TranslationDialog::showEvent(QShowEvent *event) {
    FramelessWindow::showEvent(event);
    // Topmost only changes the z-order, without WindowStaysOnTopHint (see
    // set_window_topmost); apply the current state on show.
    set_window_topmost(static_cast<quintptr>(winId()), is_on_top_);
}

void TranslationDialog::resizeEvent(QResizeEvent *event) {
    fit_source();
    FramelessWindow::resizeEvent(event);
}

void TranslationDialog::update_pin_tooltip() {
    dashboard_title_bar->pin_button->setToolTip(is_on_top_ ? tr_text("Always on top: ON") : tr_text("Always on top: OFF"));
}

void TranslationDialog::copy_source() {
    const auto text = source_edit->toPlainText();
    if (!text.isEmpty()) {
        QApplication::clipboard()->setText(text);
        log_info("Copied original text", "Translation");
    }
}

QString TranslationDialog::source_text_lang() const {
    const auto selected = get_source_lang();
    if (selected != "auto") return selected;
    const auto text = source_edit->toPlainText();
    if (!detected_source_lang_.isEmpty() && text == detected_for_text_) return detected_source_lang_;
    return guess_text_language(text);
}

void TranslationDialog::closeEvent(QCloseEvent *event) {
    source_speech_->stop();
    for (auto *section : sections_) section->speech->stop();
    FramelessWindow::closeEvent(event);
}

void TranslationDialog::set_translation_result(const QString &text, const QString &detected_lang, const QString &engine_id) {
    auto *section = engine_id.isEmpty() ? current_ : section_of(engine_id);
    if (!section) return;
    section->set_result(text, section->state() == EngineSection::State::LOADING ? section->text_lang() : get_target_lang());
    if (section == current_) translated_text = text;
    // A further engine only fills in a source language still open.
    const bool leading = engine_id.isEmpty() || section == busy_;
    const bool same_text = !asked_ || source_edit->toPlainText().trimmed() == asked_->text;
    if (!detected_lang.isEmpty() && same_text && (leading || get_source_lang() == "auto")) {
        detected_source_lang_ = detected_lang;
        detected_for_text_ = source_edit->toPlainText();
        const auto shown = get_source_lang();
        set_combo_data(source_language, detected_lang, "auto");
        if (get_source_lang() != shown) source_detected_ = true;
        if (asked_) asked_->detected = get_source_lang();
    }
    if (leading) {
        busy_ = nullptr;
        set_busy(false);
    }
    source_speech_->refresh();
}

void TranslationDialog::set_translation_error(const QString &error_msg, const QString &engine_id) {
    auto *section = engine_id.isEmpty() ? current_ : section_of(engine_id);
    if (!section) return;
    section->set_error(error_msg);
    if (!busy_ || section == busy_) {
        busy_ = nullptr;
        set_busy(false);
    }
}

void TranslationDialog::set_loading(const QString &engine_id) {
    if (auto *section = section_of(engine_id); section && !engine_id.isEmpty()) make_current(section);
    for (auto *section : sections_) {
        if (section == current_) continue;
        section->clear();
        section->set_open(false);
    }
    current_->set_open(true);
    current_->set_loading(get_target_lang());
    asked_ = Request{source_edit->toPlainText().trimmed(), get_source_lang(), get_target_lang(), {}};
    busy_ = current_;
    set_busy(true);
    engine_list->refresh();
    engine_list->show_section(current_);
}

void TranslationDialog::clear_results() {
    for (auto *section : sections_) {
        section->clear();
        section->set_open(section == current_);
    }
    asked_.reset();
    busy_ = nullptr;
    set_busy(false);
    engine_list->refresh();
}

void TranslationDialog::set_busy(bool busy) {
    translate_button->setDisabled(busy);
    label_translate_button(busy);
}

void TranslationDialog::set_recognizing(bool recognizing) {
    source_edit->setEnabled(!recognizing);
    translate_button->setEnabled(!recognizing);
}

void TranslationDialog::on_translation_finished(bool success, const QString &text, const QString &error, const QString &detected_lang, const QString &engine_id) {
    if (!engine_id.isEmpty()) {
        const auto *section = section_of(engine_id);
        if (!section || section->state() != EngineSection::State::LOADING) return;
    }
    if (success) set_translation_result(text, detected_lang, engine_id);
    else set_translation_error(error, engine_id);
}

QString TranslationDialog::get_source_lang() const { return source_language->currentData().toString(); }
QString TranslationDialog::get_target_lang() const { return target_language->currentData().toString(); }

void TranslationDialog::set_target_lang(const QString &lang) {
    // Saving here would replace "Auto (System)" in the settings with the language it resolved to.
    const QSignalBlocker blocker(target_language);
    set_combo_data(target_language, lang, get_target_lang());
    target_language->updateGeometry();
    target_lang = get_target_lang();
}

void TranslationDialog::update_content(const QString &text, const QString &new_target_lang, const QString &new_source_lang) {
    original_text = text;
    source_edit->setPlainText(text);
    if (!new_source_lang.isEmpty()) {
        source_lang = new_source_lang;
        set_combo_data(source_language, new_source_lang, "auto");
    }
    if (!new_target_lang.isEmpty()) set_combo_data(target_language, new_target_lang, get_target_lang());
}

void TranslationDialog::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(palette_->window));
    const double radius = isMaximized() ? 0.0 : WINDOW_CORNER_RADIUS;
    painter.drawRoundedRect(QRectF(rect()), radius, radius);
}

void TranslationDialog::set_theme(const QString &theme_name) {
    palette_ = theme_name == "light" ? &dashboard_light() : &dashboard_dark();
    setStyleSheet(style_sheet(*palette_));
    swap_button->setIcon(tinted_icon(ResourceManager::get_icon_path("swap.svg"), palette_->accent));
    dashboard_title_bar->apply_palette(*palette_);
    for (auto *button : tool_buttons_) button->apply_palette(*palette_);
    for (auto *combo : {source_language, target_language}) combo->apply_palette(*palette_);
    auto edit_palette = source_edit->palette();
    edit_palette.setColor(QPalette::PlaceholderText, QColor(palette_->text_3));
    source_edit->setPalette(edit_palette);
    for (auto *section : sections_) section->apply_palette(*palette_);
    fit_source();
    update();
}

QString TranslationDialog::style_sheet(const DashboardPalette &p) {
    const QString sheet = R"(
        QFrame#languageBand { background: @band; border: none; border-top: @strokepx solid @line; border-bottom: @strokepx solid @line; }
        QFrame#paneDivider { background: @line; border: none; }
        QScrollArea#engineList, QWidget#engineListContent { background: transparent; border: none; }
        QComboBox#languageCombo QAbstractItemView {
            color: @text; background: @popup; font: @s14px @font; font-weight: 400;
            border: @strokepx solid @line; padding: @s5px; outline: none;
        }
        QComboBox#languageCombo QAbstractItemView::item { min-height: @s30px; padding: 0 @s12px; border-radius: @s4px; }
        QComboBox#languageCombo QAbstractItemView::item:selected { color: @accent; background: @accent_tint; }
        QPushButton#swapButton { background: transparent; border: none; border-radius: @control_radiuspx; }
        QPushButton#swapButton:hover { background: @hover; }
        QPushButton#swapButton:pressed { background: @pressed; }
        QTextEdit#sourceEdit, QTextEdit#targetEdit {
            color: @text; background: transparent; border: none; padding: 0;
            selection-color: @on_accent; selection-background-color: @accent_fill;
        }
        QTextEdit#sourceEdit { font: @s15px @font; }
        QTextEdit#targetEdit { font: @s16px @font; }
        QTextEdit#targetEdit[error="true"] { color: @danger; font: @s14px @font; }
        QTextEdit#targetEdit[loading="true"] { color: @text_2; }
        QLabel#characterCount { color: @text_3; font: @s12px @font; background: transparent; }
        QScrollBar:vertical { background: transparent; width: @s7px; margin: @s2px; }
        QScrollBar::handle:vertical { background: @handle; min-height: @s28px; border-radius: @s3px; }
        QScrollBar::handle:vertical:hover { background: @text_3; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
        )";
    return fill_dashboard_sheet(sheet, p);
}

TranslationLoadingDialog::TranslationLoadingDialog(const QString &original_text, QWidget *parent, std::optional<QPoint> position, const QString &source_lang,
                                                   const QString &target_lang)
    : TranslationDialog(original_text, {}, parent, position, source_lang, target_lang) {
    if (!original_text.trimmed().isEmpty()) set_loading();
}
}
