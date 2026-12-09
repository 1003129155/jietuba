#include "text_recognition/result_window.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "text_recognition/layout.h"
#include "text_recognition/original_image_view.h"
#include "text_recognition/placement.h"
#include "text_recognition/recognizer.h"
#include "text_recognition/result_zoom.h"
#include "text_recognition/table_view.h"
#include "translation/languages.h"
#include "translation/translation_manager.h"
#include "translation/worker.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/text_context_menu.h"
#include "ui/fluent_lite/fluent_dialog.h"
#include "ui/fluent_lite/theme.h"
#include "ui/fluent_lite/titlebar.h"
#include "ui/submenu_position.h"
#include <QApplication>
#include <QHeaderView>
#include <QClipboard>
#include <QCloseEvent>
#include <QCursor>
#include <QFrame>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyleOptionButton>
#include <QTextCursor>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "TextRecognitionWindow"); }
QString tr_translation(const char *text) { return i18n_tr(text, "TranslationDialog"); }

QString toolbar_style(QWidget *window) {
    return QString("#recognitionToolbar { background: transparent; border-bottom: 1px solid %1; }").arg(ui_tokens(window).divider);
}

bool needs_translation(const QString &text) {
    // 跳过无文字的数值、金额和标点，以及常见日期、网址和邮箱。混合文字仍交给翻译服务。
    static const QRegularExpression letters(R"(\p{L})");
    static const QRegularExpression literal(
        R"(^(?:(?:https?://|www\.)\S+|[^\s@]+@[^\s@]+|\d{2,4}年\d{1,2}月(?:\d{1,2}日)?|(?:USD|CNY|RMB|EUR|JPY|GBP)\s*[-+\d.,]+)$)",
        QRegularExpression::CaseInsensitiveOption);
    return text.contains(letters) && !literal.match(text).hasMatch();
}

QString selected_or_all(TextEdit *edit) {
    const auto cursor = edit->textCursor();
    return cursor.hasSelection() ? cursor.selection().toPlainText() : edit->toPlainText();
}

text_table::Table selected_or_all(RecognizedTableView *view) {
    return view->selectionModel()->hasSelection() ? view->selected_table(true) : view->table();
}

RecognitionCommandButton *make_copy_button(QWidget *parent) {
    auto *button = new RecognitionCommandButton(tr_text("Copy"), ResourceManager::get_icon_path("copy.svg"), false, parent);
    configure_dialog_control(*button);
    const auto metrics = button->fontMetrics();
    button->setMinimumWidth(button->sizeHint().width() + std::max(0, metrics.horizontalAdvance(tr_text("Copied")) - metrics.horizontalAdvance(tr_text("Copy"))));
    button->setEnabled(false);
    auto *timer = new QTimer(button);
    timer->setSingleShot(true);
    QObject::connect(button, &QPushButton::clicked, button, [button, timer] {
        button->setText(tr_text("Copied"));
        button->setIcon(fluent_icon_path(FluentIcon::Check));
        timer->start(1500);
    });
    QObject::connect(timer, &QTimer::timeout, button, [button] {
        button->setText(tr_text("Copy"));
        button->setIcon(ResourceManager::get_icon_path("copy.svg"));
    });
    return button;
}

const QString VIEW_TEXT = "text";
const QString VIEW_TABLE = "table";

// The layout menu's choices in menu order. Labels are fetched when the menu opens,
// so a language switch shows in the next menu.
const std::vector<std::pair<QString, const char *>> &layout_labels() {
    static const std::vector<std::pair<QString, const char *>> labels = {
        {text_layout::MODE_AUTO, "Auto"}, {text_layout::MODE_SINGLE_LINE, "Remove line breaks"}, {text_layout::MODE_MULTILINE, "Keep every line"}};
    return labels;
}
const std::vector<std::pair<QString, const char *>> &punctuation_labels() {
    static const std::vector<std::pair<QString, const char *>> labels = {
        {text_layout::PUNCT_KEEP, "As recognized"}, {text_layout::PUNCT_HALFWIDTH, "Half-width"}, {text_layout::PUNCT_FULLWIDTH, "Full-width"}};
    return labels;
}

// Failure reason key to a sentence, fetched each time so a language switch applies.
QString reason_text(const QString &reason) {
    if (reason == recognition_reason::UNAVAILABLE) return tr_text("This build does not include the text recognition engine.");
    if (reason == recognition_reason::NO_TEXT) return tr_text("No text found in the selection.");
    if (reason == recognition_reason::NO_MODEL) return tr_text("No PP-OCR model is installed. Download one in Settings > Screenshot > Text Recognition.");
    if (reason == recognition_reason::NO_RUNTIME) return tr_text("ONNX Runtime, which PP-OCR needs, is not installed. Download it in Settings > Screenshot > Text Recognition.");
    if (reason == recognition_reason::MODEL_BROKEN)
        return tr_text("The PP-OCR model could not be loaded. Download it again or choose another one in Settings > Screenshot > Text Recognition.");
    return tr_text("Text recognition failed.");
}

// The lines laid out by the current settings, trimmed, with where each unit came from.
text_layout::Rendered render_lines_with_sources(const QVector<OcrTextLine> &lines) {
    auto *manager = get_tool_settings_manager();
    auto rendered = text_layout::render_with_sources(lines, manager->get_ocr_layout_mode(), manager->get_ocr_remove_spaces(), manager->get_ocr_punctuation());
    qsizetype first = 0, last = rendered.text.size();
    while (first < last && rendered.text[first].isSpace()) ++first;
    while (last > first && rendered.text[last - 1].isSpace()) --last;
    return {rendered.text.mid(first, last - first), rendered.sources.mid(first, last - first)};
}

QString render_lines(const QVector<OcrTextLine> &lines) { return render_lines_with_sources(lines).text; }

int char_count(const QString &text) { return static_cast<int>(text.toUcs4().size()); }

// The cells with the space and punctuation options applied, as the text gets them.
text_table::Table styled_table(const text_table::Table &table) {
    auto *manager = get_tool_settings_manager();
    const bool remove_spaces = manager->get_ocr_remove_spaces();
    const auto punctuation = manager->get_ocr_punctuation();
    return text_table::map_text(table, [&](const QString &text) {
        if (text.isEmpty()) return text;
        return text_layout::render({OcrTextLine{text, 0, 1, 0, 1}}, text_layout::MODE_MULTILINE, remove_spaces, punctuation).trimmed();
    });
}

QString table_size_text(const char *format, const text_table::Table &table) {
    return tr_text(format).replace("%1", QString::number(table.rows)).replace("%2", QString::number(table.columns));
}
}

RecognitionCommandButton::RecognitionCommandButton(const QString &text, const IconSource &icon, bool menu, QWidget *parent)
    : TransparentPushButton(text, parent, icon), menu_(menu) {
    setBaseIconSize(14);
    setAutoDefault(false);
    setCursor(Qt::PointingHandCursor);
    _apply_theme();
}

QString RecognitionCommandButton::style_sheet() const {
    const auto &t = ui_tokens(this);
    auto s = [this](double n) { return widget_scaled(this, n); };
    return QString("QPushButton { min-height: %1px; padding: %2px %3px %2px %4px; color: %5; background: transparent; "
                   "border: 1px solid transparent; border-radius: %6px; font: %7px %8; outline: none; }"
                   "QPushButton:hover { background: %9; } QPushButton:pressed { background: %10; }"
                   "QPushButton:focus { border-color: %11; } QPushButton:disabled { color: %12; }")
        .arg(s(20)).arg(s(3)).arg(s(menu_ ? 23 : 8)).arg(s(8)).arg(t.fg).arg(s(4)).arg(s(12))
        .arg(FONT_FAMILY, t.item_hover, t.divider, t.accent, t.fg_disabled);
}

QSize RecognitionCommandButton::sizeHint() const {
    const int icon_width = icon().isNull() ? 0 : widget_scaled(this, 20);
    return QSize(fontMetrics().horizontalAdvance(text()) + icon_width + widget_scaled(this, menu_ ? 31 : 16) + 2,
                 widget_scaled(this, 28));
}

void RecognitionCommandButton::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter painter(this);
    QStyleOptionButton option;
    initStyleOption(&option);
    option.text.clear();
    option.icon = QIcon();
    style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
    int left = widget_scaled(this, 8) + 1;
    if (!icon().isNull()) {
        const int side = widget_scaled(this, 14);
        icon().paint(&painter, QRect(left, (height() - side) / 2, side, side), Qt::AlignCenter, isEnabled() ? QIcon::Normal : QIcon::Disabled);
        left += side + widget_scaled(this, 6);
    }
    const auto &t = ui_tokens(this);
    painter.setPen(css_color(isEnabled() ? t.fg : t.fg_disabled));
    painter.drawText(QRect(left, 0, width() - left - widget_scaled(this, menu_ ? 23 : 8), height()), Qt::AlignLeft | Qt::AlignVCenter, text());
    if (!menu_) return;
    const double arm = widget_scaled(this, 3);
    const double x = width() - widget_scaled(this, 11);
    const double y = height() / 2.0;
    painter.setRenderHint(QPainter::Antialiasing);
    QPen pen(css_color(isEnabled() ? ui_tokens(this).fg_muted : ui_tokens(this).fg_disabled), std::max(1.0, widget_scaled(this, 1) * 1.1));
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    const QPointF points[] = {QPointF(x - arm, y - arm / 2.0), QPointF(x, y + arm / 2.0), QPointF(x + arm, y - arm / 2.0)};
    painter.drawPolyline(points, 3);
}

class RecognitionStatusIcon : public QWidget {
public:
    enum State { Busy, Complete, Failed };
    explicit RecognitionStatusIcon(QWidget *parent) : QWidget(parent), timer_(new QTimer(this)) {
        setFixedSize(dialog_scaled(14), dialog_scaled(14));
        connect(timer_, &QTimer::timeout, this, [this] { angle_ = (angle_ + 30) % 360; update(); });
        timer_->start(80);
    }
    void set_state(State state) {
        state_ = state;
        timer_->stop();
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(width() / 14.0, height() / 14.0);
        QPen pen(css_color(state_ == Complete ? t.success : state_ == Failed ? t.danger : t.accent), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        if (state_ == Busy) {
            painter.drawArc(QRectF(2, 2, 10, 10), -angle_ * 16, 260 * 16);
        } else if (state_ == Complete) {
            const QPointF tick[] = {{2.5, 7}, {5.5, 10}, {11.5, 3.5}};
            painter.drawPolyline(tick, 3);
        } else {
            painter.drawEllipse(QRectF(1.5, 1.5, 11, 11));
            painter.drawLine(QPointF(7, 4), QPointF(7, 7.5));
            painter.drawPoint(QPointF(7, 10));
        }
    }
private:
    State state_ = Busy;
    QTimer *timer_;
    int angle_ = 0;
};

TextRecognitionWindow::TextRecognitionWindow(const QImage &image, QWidget *parent, const std::optional<QRect> &anchor)
    : FrostedFramelessDialog(parent), anchor_(anchor) {
    scale_dialog_font(*this);
    setAttribute(Qt::WA_DeleteOnClose, true);
    auto *title_bar = new FluentTitleBar(this);
    configure_dialog_control(*title_bar);
    setTitleBar(title_bar);
    setWindowTitle(tr_text("Text recognition"));

    auto *manager = get_tool_settings_manager();
    pin_button = new TitleBarPinButton(title_bar);
    configure_dialog_control(*pin_button);
    pin_button->setChecked(manager->get_ocr_result_on_top());
    connect(pin_button, &QAbstractButton::clicked, this, &TextRecognitionWindow::on_toggle_pin);
    title_bar->hBoxLayout->insertWidget(title_bar->hBoxLayout->indexOf(title_bar->minBtn), pin_button);

    view_switch = new SegmentedWidget(title_bar);
    // With its track drawn, so it does not read as part of the title.
    view_switch->setFloating(true);
    view_switch->setCompact(true);
    view_switch->addItem(VIEW_TEXT, tr_text("Text"));
    view_switch->addItem(VIEW_TABLE, tr_text("Table"));
    view_switch->setCurrentItem(VIEW_TEXT);
    configure_dialog_control(*view_switch);
    view_switch->hide();
    connect(view_switch, &SegmentedWidget::currentItemChanged, this, [this](const QString &view) { set_view(view, true); });
    const int after_title = title_bar->hBoxLayout->indexOf(title_bar->titleLabel) + 1;
    // Equal space on either side keeps the switch centred on the content, regardless of title length.
    const int caption_width = pin_button->width() + title_bar->minBtn->width() + title_bar->maxBtn->width() + title_bar->closeBtn->width();
    const int title_width = title_bar->hBoxLayout->contentsMargins().left() + title_bar->iconLabel->width() + title_bar->titleLabel->sizeHint().width();
    title_bar->hBoxLayout->insertSpacing(after_title, std::max(0, caption_width - title_width));
    title_bar->hBoxLayout->insertWidget(after_title + 2, view_switch, 0, Qt::AlignVCenter);
    title_bar->hBoxLayout->insertStretch(after_title + 3, 1);

    status_label = new CaptionLabel(tr_text("Recognizing..."), this);
    configure_dialog_control(*status_label);
    status_icon_ = new RecognitionStatusIcon(this);
    text_edit = new TextEdit(this);
    text_zoom_ = new ResultZoom(text_edit);
    connect(text_zoom_, &ResultZoom::changed, this, [this] {
        apply_text_theme();
        update_status();
    });
    text_edit->setAcceptRichText(false);
    // Not editable while recognizing.
    text_edit->setReadOnly(true);

    // The table sits in a card drawn like the text box; the view itself is frameless.
    table_card_ = new QFrame(this);
    table_card_->setObjectName("tableCard");
    table_view = new RecognizedTableView(table_card_);
    auto *card_layout = new QVBoxLayout(table_card_);
    // The grid runs up to the card's border, which closes its edges.
    card_layout->setContentsMargins(0, 0, 0, 0);
    card_layout->addWidget(table_view);
    table_view->set_headers_visible(get_tool_settings_manager()->get_ocr_table_headers());
    connect(table_view, &RecognizedTableView::headers_visibility_chosen, this,
            [](bool visible) { get_tool_settings_manager()->set_ocr_table_headers(visible); });
    connect(table_view, &RecognizedTableView::table_changed, this, &TextRecognitionWindow::update_status);
    connect(table_view, &RecognizedTableView::zoom_changed, this, &TextRecognitionWindow::update_status);
    connect(table_view, &QTableWidget::itemSelectionChanged, this, &TextRecognitionWindow::on_result_selection_changed);
    connect(text_edit, &QTextEdit::selectionChanged, this, &TextRecognitionWindow::on_result_selection_changed);
    connect(text_edit->document(), &QTextDocument::contentsChange, this, &TextRecognitionWindow::on_text_changed);
    connect(text_edit->document(), &QTextDocument::contentsChanged, this, &TextRecognitionWindow::record_text_state);
    pages_ = new QStackedWidget(this);
    pages_->addWidget(text_edit);
    pages_->addWidget(table_card_);

    layout_button = new RecognitionCommandButton(tr_text("Layout"), FluentIcon::Font, true, this);
    configure_dialog_control(*layout_button);
    layout_button->setEnabled(false);
    connect(layout_button, &QPushButton::clicked, this, &TextRecognitionWindow::show_layout_menu);

    translate_button = new RecognitionCommandButton(tr_translation("Translate"), FluentIcon::Language, false, this);
    configure_dialog_control(*translate_button);
    const auto metrics = translate_button->fontMetrics();
    translate_button->setMinimumWidth(translate_button->sizeHint().width() +
        std::max(0, metrics.horizontalAdvance(tr_text("Hide translation")) - metrics.horizontalAdvance(translate_button->text())));
    translate_button->setEnabled(false);
    connect(translate_button, &QPushButton::clicked, this, &TextRecognitionWindow::toggle_translation);

    copy_button = make_copy_button(this);
    connect(copy_button, &QPushButton::clicked, this, [this] { copy(false); });

    // Takes effect at once: this window works as usual, later recognitions skip it;
    // turned off again on the settings' shortcut behaviour page.
    copy_directly_switch = new LabeledSwitch(tr_text("Copy directly next time"), this);
    configure_dialog_control(*copy_directly_switch);
    copy_directly_switch->setChecked(manager->get_ocr_copy_directly_enabled());
    connect(copy_directly_switch, &QAbstractButton::toggled, this, [](bool checked) { get_tool_settings_manager()->set_ocr_copy_directly_enabled(checked); });

    close_after_copy_switch = new LabeledSwitch(tr_text("Close after copying"), this);
    configure_dialog_control(*close_after_copy_switch);
    close_after_copy_switch->setChecked(manager->get_ocr_close_after_copy());
    connect(close_after_copy_switch, &QAbstractButton::toggled, this, [](bool checked) { get_tool_settings_manager()->set_ocr_close_after_copy(checked); });

    auto *toolbar = new QFrame(this);
    toolbar->setObjectName("recognitionToolbar");
    auto *tools = new QHBoxLayout(toolbar);
    tools->setContentsMargins(dialog_scaled(12), dialog_scaled(5), dialog_scaled(12), dialog_scaled(5));
    auto *options = new QHBoxLayout;
    options->addWidget(layout_button);
    if (!image.isNull()) {
        // Beside the result's own controls: it opens and closes the image to the left of them.
        original_switch = new LabeledSwitch(tr_text("Original image"), toolbar);
        configure_dialog_control(*original_switch);
        original_switch->setChecked(manager->get_ocr_show_original());
        connect(original_switch, &QAbstractButton::toggled, this, [this](bool checked) {
            get_tool_settings_manager()->set_ocr_show_original(checked);
            set_original_visible(checked);
        });
        options->addSpacing(dialog_scaled(10));
        options->addWidget(original_switch);
        // Its label stays whole: beside the image the splitter narrows the image instead.
        original_switch->setMinimumWidth(original_switch->sizeHint().width());
    }
    options->addStretch();
    tools->addLayout(options);
    auto *actions = new QHBoxLayout;
    actions->addStretch();
    actions->addWidget(translate_button);
    actions->addWidget(copy_button);
    tools->addLayout(actions);

    auto *footer_frame = new QFrame(this);
    footer_frame->setObjectName("recognitionFooter");
    auto *footer = new QHBoxLayout(footer_frame);
    footer->setContentsMargins(dialog_scaled(16), dialog_scaled(6), dialog_scaled(12), dialog_scaled(6));
    footer->setSpacing(dialog_scaled(6));
    footer->addWidget(status_icon_);
    footer->addWidget(status_label, 1);
    footer->addSpacing(dialog_scaled(10));
    footer->addWidget(copy_directly_switch);
    auto *separator = new QFrame(footer_frame);
    separator->setObjectName("recognitionOptionDivider");
    separator->setFixedSize(1, dialog_scaled(14));
    footer->addWidget(separator);
    footer->addWidget(close_after_copy_switch);

    auto *result_side = new QWidget(this);
    auto *result_layout = new QVBoxLayout(result_side);
    result_layout->setContentsMargins(0, 0, 0, 0);
    result_layout->setSpacing(0);
    result_layout->addWidget(toolbar);
    result_layout->addWidget(pages_, 1);
    splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setObjectName("recognitionSplitter");
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(1);
    if (!image.isNull()) {
        original_view = new OriginalImageView(image, splitter);
        connect(original_view, &OriginalImageView::text_selection_changed, this, &TextRecognitionWindow::on_image_selection_changed);
        splitter->addWidget(original_view);
    }
    splitter->addWidget(result_side);
    splitter->setStretchFactor(splitter->indexOf(result_side), 1);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(1, title_bar->height(), 1, 1);
    root->setSpacing(0);
    root->addWidget(splitter, 1);
    root->addWidget(footer_frame);
    configure_dialog_controls(*this);

    apply_theme();
    update_pin_tooltip();
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { apply_theme(); });
    place(tools);

    // A cancelled recognition never reports, but finished always arrives; the
    // QPointer clears itself once the thread is deleted.
    thread_ = recognize_async(image, this, [this](const QVector<OcrTextLine> &lines, const QString &reason, const text_table::Table &table, const OcrResult &result) {
        on_recognized(lines, reason, table, result);
    });
}

void TextRecognitionWindow::apply_text_theme() {
    const auto &t = ui_tokens(this);
    text_edit->setStyleSheet(QString("QTextEdit { background: %1; color: %2; border: none; padding: %3px %4px; "
                                     "font: %5px %6; selection-background-color: %7; selection-color: %8; }")
                                 .arg("transparent", t.fg)
                                 .arg(dialog_scaled(18))
                                 .arg(dialog_scaled(20))
                                 .arg(std::max(1, int(std::lround(dialog_scaled(15) * text_zoom_->factor()))))
                                 .arg(FONT_FAMILY, t.accent, t.selected_text) +
                             scrollbar_qss(this));
    if (translation_edit) translation_edit->setStyleSheet(text_edit->styleSheet());
}

void TextRecognitionWindow::apply_theme() {
    apply_text_theme();
    const auto &t = ui_tokens(this);
    for (auto *toolbar : findChildren<QFrame *>("recognitionToolbar")) toolbar->setStyleSheet(toolbar_style(this));
    findChild<QFrame *>("recognitionFooter")->setStyleSheet(
        QString("#recognitionFooter { background: transparent; border-top: 1px solid %1; } #recognitionOptionDivider { background: %1; }").arg(t.divider));
    table_card_->setStyleSheet(QString("#tableCard { background: %1; border: 1px solid %2; border-radius: %3px; }").arg(t.card, t.card_border).arg(dialog_scaled(4)));
    splitter->setStyleSheet(QString("#recognitionSplitter::handle { background: %1; }").arg(t.divider));
    table_view->apply_theme();
    if (translation_table) translation_table->apply_theme();
}

// The caption on the window background and the body on the settings window's content layer.
void TextRecognitionWindow::paintEvent(QPaintEvent *) {
    const int caption = titleBar() ? titleBar()->height() : 0;
    paint_dialog_frame(this, frosted_corner_radius_, QRect(0, caption, width(), height() - caption), ui_tokens(this).layer);
}

void TextRecognitionWindow::place(QBoxLayout *tools) {
    auto *manager = get_tool_settings_manager();
    const auto position = manager->get_ocr_result_position();
    const auto last_center = manager->get_ocr_result_last_center();
    const auto cursor = QCursor::pos();
    std::vector<text_placement::ScreenArea> screens;
    for (auto *screen : QApplication::screens()) screens.push_back({screen->geometry(), screen->availableGeometry()});
    auto *primary_screen = QApplication::primaryScreen();
    const text_placement::ScreenArea primary{primary_screen->geometry(), primary_screen->availableGeometry()};
    const auto screen = text_placement::pick_screen(position, anchor_, cursor, last_center, screens, primary);
    const auto &available = screen.available;
    // 长标签或高缩放下分两行，避免按钮把原图和识别窗口撑出屏幕。
    layout()->activate();
    if (original_view && minimumSizeHint().width() > std::min(dialog_scaled(WIDTH), available.width())) {
        tools->setDirection(QBoxLayout::TopToBottom);
        tools->activate();
        splitter->refresh();
        layout()->activate();
    }
    const bool beside = original_view && original_switch->isChecked();
    const int image_width = dialog_scaled(OriginalImageView::WIDTH);
    const int width = beside ? image_width + splitter->handleWidth() + dialog_scaled(RESULT_WIDTH_BESIDE_IMAGE) : dialog_scaled(WIDTH);
    resize(std::min(width, available.width()), std::min(dialog_scaled(HEIGHT), available.height()));
    move(text_placement::window_position(position, size(), screen, anchor_, cursor, last_center));
    if (original_view) set_original_visible(beside);
}

void TextRecognitionWindow::set_original_visible(bool visible) {
    if (!original_view) return;
    original_view->setVisible(visible);
    if (!visible) {
        original_view->clear_text_selection();
        // 收起原图后立即释放它占用的最小宽度，表格仍可按内容调整窗口。
        splitter->refresh();
        layout()->activate();
        return;
    }
    // Within the window's width, as the window's layout gives the splitter.
    layout()->activate();
    const int room = splitter->width() - splitter->handleWidth();
    const int image_width = std::min(dialog_scaled(OriginalImageView::WIDTH), room - splitter->widget(1)->minimumSizeHint().width());
    splitter->setSizes({std::max(1, image_width), std::max(1, room - image_width)});
    update_highlight();
}

void TextRecognitionWindow::showEvent(QShowEvent *event) {
    FrostedFramelessDialog::showEvent(event);
    // Only the z-order changes, without WindowStaysOnTopHint (see set_window_topmost),
    // so Qt does not maintain it: apply the current state on show.
    set_window_topmost(static_cast<quintptr>(winId()), pin_button->isChecked());
}

void TextRecognitionWindow::on_toggle_pin(bool checked) {
    get_tool_settings_manager()->set_ocr_result_on_top(checked);
    update_pin_tooltip();
    set_window_topmost(static_cast<quintptr>(winId()), checked);
}

void TextRecognitionWindow::update_pin_tooltip() { pin_button->setToolTip(pin_button->isChecked() ? tr_text("Always on top: ON") : tr_text("Always on top: OFF")); }

void TextRecognitionWindow::show_layout_menu() {
    auto *menu = build_layout_menu();
    menu->exec(layout_button->mapToGlobal(QPoint(0, layout_button->height() + dialog_scaled(3))));
    menu->deleteLater();
}

QMenu *TextRecognitionWindow::build_layout_menu() {
    auto *manager = get_tool_settings_manager();
    auto *menu = new QMenu(this);

    const auto mode = manager->get_ocr_layout_mode();
    for (const auto &[value, label] : layout_labels()) {
        auto *action = menu->addAction(tr_text(label));
        action->setCheckable(true);
        action->setChecked(value == mode);
        // Line breaks do not apply to cells.
        action->setEnabled(!showing_table());
        const auto chosen = value;
        connect(action, &QAction::triggered, this, [this, chosen] { set_layout_mode(chosen); });
    }

    menu->addSeparator();
    auto *remove_spaces = menu->addAction(tr_text("Remove spaces"));
    remove_spaces->setCheckable(true);
    remove_spaces->setChecked(manager->get_ocr_remove_spaces());
    connect(remove_spaces, &QAction::triggered, this, &TextRecognitionWindow::set_remove_spaces);

    auto *copy_on_close = menu->addAction(tr_text("Copy text when closing"));
    copy_on_close->setCheckable(true);
    copy_on_close->setChecked(manager->get_ocr_copy_on_close());
    connect(copy_on_close, &QAction::triggered, this, [](bool checked) { get_tool_settings_manager()->set_ocr_copy_on_close(checked); });

    menu->addSeparator();
    auto *punctuation_menu = menu->addMenu(tr_text("Punctuation"));
    const auto current = manager->get_ocr_punctuation();
    for (const auto &[value, label] : punctuation_labels()) {
        auto *action = punctuation_menu->addAction(tr_text(label));
        action->setCheckable(true);
        action->setChecked(value == current);
        const auto chosen = value;
        connect(action, &QAction::triggered, this, [this, chosen] { set_punctuation(chosen); });
    }

    const auto &tokens = ui_tokens(this);
    style_popup_menu(menu, tokens);
    style_popup_menu(punctuation_menu, tokens);
    avoid_submenu_overlap(menu);
    return menu;
}

void TextRecognitionWindow::set_layout_mode(const QString &mode) {
    get_tool_settings_manager()->set_ocr_layout_mode(mode);
    relayout();
}

void TextRecognitionWindow::set_remove_spaces(bool enabled) {
    get_tool_settings_manager()->set_ocr_remove_spaces(enabled);
    relayout();
}

void TextRecognitionWindow::set_punctuation(const QString &punctuation) {
    get_tool_settings_manager()->set_ocr_punctuation(punctuation);
    relayout();
}

void TextRecognitionWindow::relayout() {
    show_result(render_lines(lines_));
    if (!table_.cells.isEmpty()) table_view->set_table(styled_table(table_), true);
}

void TextRecognitionWindow::show_result(const QString &text) {
    filling_text_ = true;
    auto cursor = text_edit->textCursor();
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(text);
    cursor.endEditBlock();
    filling_text_ = false;
    text_sources_ = render_lines_with_sources(lines_).sources;
    if (text_sources_.size() != text.size()) text_sources_ = QVector<OcrCharSource>(text.size());
    record_text_state();
    update_status();
    update_highlight();
}

void TextRecognitionWindow::on_text_changed(int position, int removed, int added) {
    if (filling_text_) return;
    position = std::clamp(position, 0, static_cast<int>(text_sources_.size()));
    text_sources_.remove(position, std::min(removed, static_cast<int>(text_sources_.size()) - position));
    text_sources_.insert(position, added, OcrCharSource{});
    // The document reports its final paragraph mark too; the count follows the text.
    text_sources_.resize(text_edit->document()->characterCount() - 1);
}

void TextRecognitionWindow::record_text_state() {
    if (filling_text_) return;
    // Plenty of undo history; past it, older states simply lose their shading.
    constexpr size_t KEPT_STATES = 200;
    const int step = text_edit->document()->availableUndoSteps();
    const QString text = text_edit->toPlainText();
    const auto known = text_states_.find(step);
    if (known != text_states_.end() && known->second.text == text) {
        text_sources_ = known->second.sources;
        update_highlight();
        return;
    }
    text_states_[step] = {text, text_sources_};
    while (text_states_.size() > KEPT_STATES) text_states_.erase(text_states_.begin());
}

void TextRecognitionWindow::update_highlight() {
    if (!original_view || !original_view->isVisible()) return;
    QVector<QPolygonF> areas;
    if (showing_table()) {
        for (const auto &box : table_view->selected_boxes()) areas.append(QPolygonF(box));
        original_view->set_highlight(areas);
        return;
    }
    const auto &layout = original_view->text_selection()->layout();
    std::map<int, int> line_of_item;
    for (int i = 0; i < static_cast<int>(layout.lines().size()); ++i) line_of_item[layout.lines()[i].source] = i;
    const auto cursor = text_edit->textCursor();
    const int end = std::min(cursor.selectionEnd(), static_cast<int>(text_sources_.size()));
    // Consecutive characters of one line make one run.
    int run_line = -1, run_first = 0, run_last = 0;
    auto flush = [&] {
        if (run_line >= 0) areas.append(layout.run_outline(run_line, run_first, run_last));
        run_line = -1;
    };
    for (int i = cursor.selectionStart(); i < end; ++i) {
        const auto source = text_sources_[i];
        const auto line = line_of_item.find(source.item);
        if (source.item < 0 || line == line_of_item.end()) continue;
        if (line->second == run_line && source.index == run_last) {
            run_last = source.index + 1;
        } else if (!(line->second == run_line && source.index >= run_first && source.index < run_last)) {
            flush();
            run_line = line->second;
            run_first = source.index;
            run_last = source.index + 1;
        }
    }
    flush();
    areas.removeIf([](const QPolygonF &area) { return area.isEmpty(); });
    original_view->set_highlight(areas);
}

bool TextRecognitionWindow::showing_table() const { return pages_->currentWidget() == table_card_; }

bool TextRecognitionWindow::result_has_selection() const {
    return showing_table() ? !table_view->selectedRanges().isEmpty() : text_edit->textCursor().hasSelection();
}

void TextRecognitionWindow::on_result_selection_changed() {
    if (translation_worker_) clear_translation();
    if (original_view && result_has_selection()) original_view->clear_text_selection();
    update_highlight();
    update_status();
}

void TextRecognitionWindow::on_image_selection_changed() {
    if (translation_worker_) clear_translation();
    if (!original_view->selected_text().isEmpty()) {
        // Both views, so switching views brings back no older selection.
        auto cursor = text_edit->textCursor();
        if (cursor.hasSelection()) {
            cursor.clearSelection();
            text_edit->setTextCursor(cursor);
        }
        table_view->clearSelection();
    }
    update_status();
}

void TextRecognitionWindow::update_status() {
    // Until a result arrives the status says what recognition is doing, or why it failed.
    if (!recognized_) return;
    const auto selected = [](const QString &text) { return tr_text("Selected %1 characters").replace("%1", QString::number(char_count(text))); };
    if (const QString image = original_view ? original_view->selected_text() : QString(); !image.isEmpty()) {
        status_label->setText(selected(image));
    } else if (showing_table()) {
        QString text = table_view->selection_summary();
        if (text.isEmpty()) text = table_size_text("%1 rows × %2 columns", table_view->table());
        status_label->setText(text);
    } else if (const auto cursor = text_edit->textCursor(); cursor.hasSelection()) {
        status_label->setText(selected(cursor.selection().toPlainText()));
    } else {
        status_label->setText(tr_text("Recognized %1 characters").replace("%1", QString::number(char_count(text_edit->toPlainText()))));
    }
    if (!original_view || original_view->selected_text().isEmpty()) {
        const int zoom = showing_table() ? table_view->zoom_percent() : text_zoom_->percent();
        if (zoom != 100) status_label->setText(status_label->text() + QString(" · %1%").arg(zoom));
    }
}

void TextRecognitionWindow::set_view(const QString &view, bool chosen) {
    clear_translation();
    const bool table = view == VIEW_TABLE && !table_.cells.isEmpty();
    if (chosen) get_tool_settings_manager()->set_ocr_result_view(table ? VIEW_TABLE : VIEW_TEXT);
    {
        const QSignalBlocker blocker(view_switch);
        view_switch->setCurrentItem(table ? VIEW_TABLE : VIEW_TEXT);
    }
    pages_->setCurrentWidget(table ? static_cast<QWidget *>(table_card_) : text_edit);
    if (table) fit_table_width();
    update_status();
    update_highlight();
    if (table)
        table_view->setFocus();
    else
        text_edit->setFocus();
}

void TextRecognitionWindow::fit_table_width() {
    if (table_fitted_) return;
    table_fitted_ = true;
    const int margins = width() - pages_->width();
    const int row_numbers = table_view->headers_visible() ? table_view->verticalHeader()->sizeHint().width() : 0;
    const int needed = table_view->content_width() + row_numbers + table_view->verticalScrollBar()->sizeHint().width() + dialog_scaled(4) + margins;
    const QRect available = screen()->availableGeometry();
    const int target = std::min(needed, static_cast<int>(available.width() * 0.8));
    if (target <= width()) return;
    // Grows to the right, moving left where the screen ends.
    QRect frame = geometry();
    frame.setWidth(target);
    if (frame.right() > available.right()) frame.moveRight(available.right());
    if (frame.left() < available.left()) frame.moveLeft(available.left());
    setGeometry(frame);
}

void TextRecognitionWindow::on_recognized(const QVector<OcrTextLine> &lines, const QString &reason, const text_table::Table &table,
                                          const OcrResult &result) {
    if (!reason.isEmpty()) {
        status_icon_->set_state(RecognitionStatusIcon::Failed);
        status_label->setText(reason_text(reason));
        return;
    }
    lines_ = lines;
    recognized_ = true;
    if (original_view) original_view->set_text(OcrTextLayout(result));
    status_icon_->set_state(RecognitionStatusIcon::Complete);
    text_edit->setReadOnly(false);
    show_result(render_lines(lines));
    // The first fill is not an edit, or one Ctrl+Z would clear the result.
    text_edit->document()->clearUndoRedoStacks();
    text_states_.clear();
    record_text_state();
    log_info(T("文字识别完成: {count} 个字符", {{"count", char_count(text_edit->toPlainText())}}), "OCR");
    copy_button->setEnabled(true);
    translate_button->setEnabled(true);
    layout_button->setEnabled(true);
    text_edit->setFocus();
    table_ = table;
    if (!table.cells.isEmpty()) {
        table_view->set_table(styled_table(table), false);
        view_switch->show();
        log_info(T("文字识别发现表格: {rows} 行 {columns} 列", {{"rows", table.rows}, {"columns", table.columns}}), "OCR");
        set_view(get_tool_settings_manager()->get_ocr_result_view(), false);
    }
}

void TextRecognitionWindow::create_translation_panel() {
    // 打开翻译时，识别结束后的工作集收缩可能已经执行。窗口销毁后再请求一次，交给现有空闲定时器合并。
    connect(this, &QObject::destroyed, [] { request_trim_working_set(); });

    // 首次翻译才创建面板。保留原图和识别结果之间的分隔条，窄屏时译文可以放在下方。
    translation_splitter_ = new QSplitter(Qt::Horizontal);
    translation_splitter_->setChildrenCollapsible(false);
    translation_splitter_->setHandleWidth(1);
    delete layout()->replaceWidget(splitter, translation_splitter_);
    translation_splitter_->addWidget(splitter);
    splitter->show();

    auto *panel = new QWidget;
    auto *column = new QVBoxLayout(panel);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    auto *toolbar = new QFrame(panel);
    toolbar->setObjectName("recognitionToolbar");
    auto *tools = new QHBoxLayout(toolbar);
    tools->setContentsMargins(dialog_scaled(12), dialog_scaled(3), dialog_scaled(12), dialog_scaled(3));
    target_language_ = new ComboBox(panel);
    target_language_->setObjectName("recognitionTargetLanguage");
    target_language_->setAccessibleName(i18n_tr("Target language", "TranslationPanel"));
    for (const auto &[code, name] : translation_languages()) target_language_->addItem(name, code);
    target_language_->setCurrentIndex(std::max(0, target_language_->findData(get_tool_settings_manager()->get_translation_target_lang())));
    retry_translation_ = new RecognitionCommandButton(tr_text("Translate again"), FluentIcon::Sync, false, panel);
    retry_translation_->setObjectName("recognitionRetranslate");
    copy_translation_ = make_copy_button(panel);
    copy_translation_->setObjectName("recognitionCopyTranslation");
    copy_translation_->setToolTip(tr_translation("Copy Translation"));
    tools->addWidget(target_language_);
    tools->addWidget(retry_translation_);
    tools->addStretch();
    tools->addWidget(copy_translation_);
    column->addWidget(toolbar);
    translation_notice_ = new CaptionLabel({}, panel);
    translation_notice_->hide();
    column->addWidget(translation_notice_);
    translation_edit = new TextEdit(panel);
    translation_edit->setReadOnly(true);
    column->addWidget(translation_edit, 1);
    configure_dialog_controls(*panel);
    translation_splitter_->addWidget(panel);
    // 仅初始化新控件，避免重新测量原表的所有单元格。
    toolbar->setStyleSheet(toolbar_style(this));
    toolbar->setMinimumWidth(tools->sizeHint().width());
    translation_edit->setStyleSheet(text_edit->styleSheet());

    connect(target_language_, &QComboBox::currentIndexChanged, this, &TextRecognitionWindow::translate_result);
    connect(retry_translation_, &QPushButton::clicked, this, &TextRecognitionWindow::translate_result);
    connect(copy_translation_, &QPushButton::clicked, this, [this] { copy(true); });
    // 编辑只使旧结果失效，避免每次按键都向翻译服务发送文本。
    const auto edited = [this] {
        skip_copy_on_close_ = false;
        if (translation_worker_ || copy_translation_->isEnabled()) clear_translation();
    };
    connect(text_edit, &QTextEdit::textChanged, this, edited);
    connect(table_view, &RecognizedTableView::table_changed, this, edited);
}

void TextRecognitionWindow::toggle_translation() {
    if (translation_splitter_ && !translation_splitter_->widget(1)->isHidden()) {
        clear_translation();
        translation_splitter_->widget(1)->hide();
        translate_button->setText(tr_translation("Translate"));
        if (!isMaximized() && geometry() == expanded_geometry_) setGeometry(before_translation_);
        return;
    }
    before_translation_ = geometry();
    if (!translation_splitter_) create_translation_panel();
    auto *panel = translation_splitter_->widget(1);
    translate_button->setText(tr_text("Hide translation"));
    const QRect available = screen()->availableGeometry();
    const int extra = std::max(dialog_scaled(380), panel->minimumSizeHint().width());
    const int width_limit = isMaximized() ? width() : available.width();
    const bool beside = splitter->minimumSizeHint().width() + extra + 3 <= width_limit;
    translation_splitter_->setOrientation(beside ? Qt::Horizontal : Qt::Vertical);
    panel->show();
    translation_splitter_->show();
    if (beside && !isMaximized()) {
        QRect frame = before_translation_;
        frame.setWidth(std::min(width_limit, frame.width() + extra));
        if (frame.right() > available.right()) frame.moveRight(available.right());
        setGeometry(frame);
    }
    translation_splitter_->setSizes(beside ? QList<int>{std::max(1, width() - extra), extra} : QList<int>{height(), height()});
    expanded_geometry_ = geometry();
    translate_result();
}

void TextRecognitionWindow::clear_translation() {
    if (!translation_edit) return;
    if (translation_worker_) translation_worker_->abort();
    translation_worker_ = nullptr;
    if (translation_table) {
        translation_table->hide();
        translation_table->deleteLater();
        translation_table = nullptr;
    }
    translation_notice_->hide();
    translation_edit->show();
    translation_edit->clear();
    translation_edit->setPlaceholderText(tr_translation("Translation will appear here..."));
    copy_translation_->setEnabled(false);
    retry_translation_->setEnabled(true);
}

void TextRecognitionWindow::show_translated_table(const text_table::Table &table, int failed, const QString &error) {
    auto *panel = translation_edit->parentWidget();
    translation_edit->hide();
    translation_table = new RecognizedTableView(panel);
    panel->layout()->addWidget(translation_table);
    translation_table->set_headers_visible(table_view->headers_visible());
    translation_table->set_table(table, false);
    if (failed) {
        translation_notice_->setText(tr_text("%1 cells could not be translated and kept their original text.").arg(failed));
        translation_notice_->setToolTip(error);
        translation_notice_->show();
    }
    copy_translation_->setEnabled(true);
}

void TextRecognitionWindow::translate_result() {
    clear_translation();
    QString text = original_view ? original_view->selected_text() : QString();
    text_table::Table table;
    QStringList texts;
    QVector<int> indices;
    if (text.isEmpty() && showing_table()) {
        // 保留原表的行列和合并信息，按单元格索引回填，不依赖服务保留换行或制表符。
        table = selected_or_all(table_view);
        for (int i = 0; i < table.cells.size(); ++i) {
            const auto value = table.cells.at(i).text.trimmed();
            if (!needs_translation(value)) continue;
            indices.append(i);
            texts.append(value);
        }
        if (texts.isEmpty()) return show_translated_table(table, 0, {});
    } else if (text.isEmpty()) {
        text = selected_or_all(text_edit);
    }
    if (texts.isEmpty() && text.trimmed().isEmpty()) {
        translation_edit->setPlaceholderText(tr_translation("Please enter text to translate"));
        return;
    }
    const auto params = get_tool_settings_manager()->get_translation_request_params();
    const TranslationRequest request(text, target_language_->currentData().toString(), std::nullopt, params.value("preserve_formatting").toBool(), 10,
                                     {{"split_sentences", params.value("split_sentences")}});
    auto *manager = TranslationManager::instance();
    auto *worker = new TranslationWorker(translation_service ? *translation_service : manager->service(), request);
    translation_worker_ = worker;
    retry_translation_->setEnabled(false);
    translation_edit->setPlaceholderText(tr_translation("Translating..."));
    if (!texts.isEmpty()) {
        worker->set_paragraphs(texts);
        connect(worker, &TranslationWorker::paragraphs_finished, this, [this, worker, table, indices](const QStringList &translations, const QString &error) mutable {
            if (translation_worker_ != worker) return;
            translation_worker_ = nullptr;
            retry_translation_->setEnabled(true);
            int failed = 0;
            for (int i = 0; i < indices.size(); ++i) {
                const auto translated = translations.value(i);
                if (translated.trimmed().isEmpty()) {
                    ++failed;
                    continue;
                }
                auto &cell = table.cells[indices[i]];
                cell.text = translated;
                cell.boxes.clear();
            }
            show_translated_table(table, failed, error);
        });
    }
    connect(worker, &TranslationWorker::finished_signal, this, [this, worker](const TranslationResult &result) {
        // 取消请求时，旧回复可能已进入界面线程的事件队列。
        if (translation_worker_ != worker) return;
        translation_worker_ = nullptr;
        retry_translation_->setEnabled(true);
        if (result.success && !result.translated_text.isEmpty()) {
            translation_edit->setPlainText(result.translated_text);
            copy_translation_->setEnabled(true);
        } else if (result.error_code == TranslationErrorCode::NOT_CONFIGURED) {
            translation_edit->setPlaceholderText(
                i18n_tr("The translation engine is not set up yet. Set it up in Settings, then translate again.", "OverlayTranslation"));
        } else {
            translation_edit->setPlaceholderText(result.error_message.isEmpty() ? tr_translation("Translation failed") : result.error_message);
        }
    });
    // 关闭窗口只取消请求，不在界面线程等待网络。
    connect(this, &QObject::destroyed, worker, &TranslationWorker::abort);
    manager->start_worker(worker);
}

void TextRecognitionWindow::copy(bool translation) {
    if (translation) {
        if (translation_table)
            copy_table(selected_or_all(translation_table));
        else
            QApplication::clipboard()->setText(selected_or_all(translation_edit));
    } else if (const QString image = original_view ? original_view->selected_text() : QString(); !image.isEmpty()) {
        QApplication::clipboard()->setText(image);
    } else if (showing_table()) {
        // One selected cell is mostly where a click landed; the table goes whole then.
        if (table_view->selectedItems().size() > 1)
            table_view->copy_selection();
        else
            copy_table(table_view->table());
    } else {
        QApplication::clipboard()->setText(selected_or_all(text_edit));
    }
    // 手动复制译文后，关闭窗口时不要用原文覆盖。再次编辑原文会恢复原有行为。
    skip_copy_on_close_ = translation || close_after_copy_switch->isChecked();
    if (close_after_copy_switch->isChecked()) close();
}

void TextRecognitionWindow::closeEvent(QCloseEvent *event) {
    clear_translation();
    if (thread_) {
        // The result is no longer wanted; the thread finishes and is collected on its own.
        thread_->cancel();
        thread_ = nullptr;
    }
    auto *manager = get_tool_settings_manager();
    const auto text = text_edit->toPlainText();
    const bool copy_on_close = manager->get_ocr_copy_on_close() && !skip_copy_on_close_;
    if (copy_on_close && showing_table())
        copy_table(table_view->table());
    else if (copy_on_close && !text.isEmpty())
        QApplication::clipboard()->setText(text);
    if (manager->get_ocr_result_position() == "last_position") {
        const auto center = geometry().center();
        manager->set_ocr_result_last_center(center.x(), center.y());
    }
    FrostedFramelessDialog::closeEvent(event);
}

RecognitionToast::RecognitionToast(const QImage &image) : Toast(tr_text("Recognizing...")) {
    recognize_async(image, this, [this](const QVector<OcrTextLine> &lines, const QString &reason, const text_table::Table &table, const OcrResult &) {
        on_recognized(lines, reason, table);
    });
}

void RecognitionToast::on_recognized(const QVector<OcrTextLine> &lines, const QString &reason, const text_table::Table &table) {
    if (!reason.isEmpty()) {
        finish(reason_text(reason));
        return;
    }
    if (!table.cells.isEmpty() && get_tool_settings_manager()->get_ocr_result_view() == VIEW_TABLE) {
        copy_table(styled_table(table));
        log_info(T("文字识别完成并直接复制表格: {rows} 行 {columns} 列", {{"rows", table.rows}, {"columns", table.columns}}), "OCR");
        finish(table_size_text("Copied table (%1 rows × %2 columns)", table));
        return;
    }
    const auto text = render_lines(lines);
    QApplication::clipboard()->setText(text);
    log_info(T("文字识别完成并直接复制: {count} 个字符", {{"count", char_count(text)}}), "OCR");
    finish(tr_text("Copied %1 characters").replace("%1", QString::number(char_count(text))));
}

TextRecognitionWindow *show_text_recognition(const QImage &image, const std::optional<QRect> &anchor) {
    auto *window = new TextRecognitionWindow(image, nullptr, anchor);
    track_modeless_dialog(window);
    window->show();
    window->raise();
    window->activateWindow();
    return window;
}

RecognitionToast *copy_text_recognition(const QImage &image) { return new RecognitionToast(image); }
}
