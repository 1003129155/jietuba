#include "text_recognition/result_window.h"
#include "core/file_names.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/save_locations.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "ocr/formula_recognizer.h"
#include "ocr/ppocr_models.h"
#include "settings/tool_settings.h"
#include "text_recognition/layout.h"
#include "text_recognition/original_image_view.h"
#include "text_recognition/placement.h"
#include "text_recognition/recognizer.h"
#include "text_recognition/result_zoom.h"
#include "text_recognition/table_view.h"
#include "text_recognition/translation_view.h"
#include "translation/setup_prompt.h"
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
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSplitterHandle>
#include <QStackedWidget>
#include <QStyleOptionButton>
#include <QTextCursor>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>
#include <utility>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include "core/mac_windows.h"
#endif

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "TextRecognitionWindow"); }

// Names of the formats as programs call them, the same in every language.
QString export_format_name(result_export::Format format) {
    switch (format) {
    case result_export::Format::Pdf: return QStringLiteral("PDF");
    case result_export::Format::Docx: return QStringLiteral("Word");
    case result_export::Format::Xlsx: return QStringLiteral("Excel");
    case result_export::Format::Csv: return QStringLiteral("CSV");
    }
    return {};
}

// The CSV for the translation, beside the one for the result and never over a file that is there.
QString translation_csv_path(const QString &path, const QString &name) {
    const QFileInfo info(path);
    const QString stem = info.dir().filePath(info.completeBaseName() + "_" + name);
    QString candidate = stem + ".csv";
    for (int n = 2; QFileInfo::exists(candidate); ++n) candidate = stem + QString("_%1.csv").arg(n);
    return candidate;
}

// 也用在光标旁的提示里，文案保持一行放得下；具体原因写在日志里。
QString formula_failure_text() {
    if (ppocr_models::supported_runtime_path().isEmpty()) return tr_text("Install ONNX Runtime in Manage OCR Models.");
    return formula_recognizer().failure() == FormulaRecognizer::Failure::Model ? tr_text("Formula model failed to load.")
                                                                              : tr_text("No formula recognized.");
}

std::function<void()> &formula_model_opener() {
    static std::function<void()> opener;
    return opener;
}

const QString VIEW_TEXT = "text";
const QString VIEW_TABLE = "table";
const QString VIEW_FORMULA = "formula";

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

// Tells when its width or what stands in it has changed, once its layout has placed that.
class ToolbarRow : public QFrame {
public:
    ToolbarRow(QWidget *parent, std::function<void()> arranged) : QFrame(parent), arranged_(std::move(arranged)) {}
protected:
    bool event(QEvent *event) override {
        const bool handled = QFrame::event(event);
        if (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest) arranged_();
        return handled;
    }
private:
    std::function<void()> arranged_;
};

// A one-pixel line in a wider handle, so the divider is easy to catch without looking heavier.
class DividerHandle : public QSplitterHandle {
public:
    DividerHandle(Qt::Orientation orientation, QSplitter *parent, std::function<void()> double_clicked)
        : QSplitterHandle(orientation, parent), double_clicked_(std::move(double_clicked)) {}
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setPen(css_color(ui_tokens(this).divider));
        if (orientation() == Qt::Vertical)
            painter.drawLine(0, height() / 2, width(), height() / 2);
        else
            painter.drawLine(width() / 2, 0, width() / 2, height());
    }
    void mouseDoubleClickEvent(QMouseEvent *) override {
        if (double_clicked_) double_clicked_();
    }
private:
    std::function<void()> double_clicked_;
};

class DividerSplitter : public QSplitter {
public:
    DividerSplitter(Qt::Orientation orientation, std::function<void()> double_clicked, QWidget *parent)
        : QSplitter(orientation, parent), double_clicked_(std::move(double_clicked)) {
        setHandleWidth(std::max(5, dialog_scaled(5) | 1));
    }
protected:
    QSplitterHandle *createHandle() override { return new DividerHandle(orientation(), this, double_clicked_); }
private:
    std::function<void()> double_clicked_;
};

// Keeps two views at the same share of their scrolling while the reader scrolls one of them.
void follow_scrolling(QAbstractScrollArea *from, QAbstractScrollArea *to, bool *syncing) {
    const auto follow = [from, syncing](QScrollBar *source, QScrollBar *target) {
        QObject::connect(source, &QScrollBar::valueChanged, target, [from, source, target, syncing] {
            // Only the reader's own scrolling: a view filling in moves nothing else.
            if (*syncing || source->maximum() <= 0 || !(from->underMouse() || from->hasFocus())) return;
            *syncing = true;
            target->setValue(static_cast<int>(std::lround(double(source->value()) / source->maximum() * target->maximum())));
            *syncing = false;
        });
    };
    follow(from->verticalScrollBar(), to->verticalScrollBar());
    follow(from->horizontalScrollBar(), to->horizontalScrollBar());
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

int RecognitionCommandButton::labelled_width() const {
    const int icon_part = icon().isNull() ? 0 : widget_scaled(this, 20);
    return fontMetrics().horizontalAdvance(text()) + icon_part + widget_scaled(this, menu_ ? 31 : 16) + 2;
}

int RecognitionCommandButton::icon_width() const { return widget_scaled(this, 28); }

QSize RecognitionCommandButton::sizeHint() const { return QSize(icon_only_ ? icon_width() : labelled_width(), widget_scaled(this, 28)); }

void RecognitionCommandButton::set_icon_only(bool on) {
    if (icon_only_ == on) return;
    icon_only_ = on;
    setToolTip(on ? text() : QString());
    updateGeometry();
    update();
}

void RecognitionCommandButton::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter painter(this);
    QStyleOptionButton option;
    initStyleOption(&option);
    option.text.clear();
    option.icon = QIcon();
    style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
    const int side = widget_scaled(this, 14);
    if (icon_only_) {
        icon().paint(&painter, QRect((width() - side) / 2, (height() - side) / 2, side, side), Qt::AlignCenter, isEnabled() ? QIcon::Normal : QIcon::Disabled);
        return;
    }
    int left = widget_scaled(this, 8) + 1;
    if (!icon().isNull()) {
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

RecognitionCopyButton::RecognitionCopyButton(QWidget *parent)
    : RecognitionCommandButton(tr_text("Copy"), ResourceManager::get_icon_path("copy.svg"), false, parent), restore_timer_(new QTimer(this)) {
    restore_timer_->setSingleShot(true);
    restore_timer_->setInterval(1500);
    connect(restore_timer_, &QTimer::timeout, this, [this] {
        setText(tr_text("Copy"));
        setIcon(ResourceManager::get_icon_path("copy.svg"));
    });
}

// The same width either way, so the buttons beside it stay put.
QSize RecognitionCopyButton::sizeHint() const {
    auto hint = RecognitionCommandButton::sizeHint();
    const auto metrics = fontMetrics();
    hint.rwidth() += std::max(metrics.horizontalAdvance(tr_text("Copy")), metrics.horizontalAdvance(tr_text("Copied"))) - metrics.horizontalAdvance(text());
    return hint;
}

void RecognitionCopyButton::show_copied() {
    setText(tr_text("Copied"));
    // A path follows the text colour; the white icon variant preserves white ink.
    setIcon(fluent_icon_path(FluentIcon::Check));
    restore_timer_->start();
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
        if (state_ == state) return;
        state_ = state;
        if (state == Busy) timer_->start();
        else timer_->stop();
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

TextRecognitionWindow::TextRecognitionWindow(const QImage &image, QWidget *parent, const std::optional<QRect> &anchor, Mode mode)
    : FrostedFramelessDialog(parent), anchor_(anchor) {
    scale_dialog_font(*this);
    setAttribute(Qt::WA_DeleteOnClose, true);
    setEnterConfirms(false);
#ifdef Q_OS_MACOS
    edge_resize_watch_ = mac::watch_edge_resize([this] { return static_cast<quintptr>(internalWinId()); }, [this] { remember_size(); });
#endif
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
    // Whole even in the narrower column beside the translation.
    layout_button->setMinimumWidth(layout_button->sizeHint().width());
    layout_button->setEnabled(false);
    connect(layout_button, &QPushButton::clicked, this, &TextRecognitionWindow::show_layout_menu);

    export_button = new RecognitionCommandButton(tr_text("Export"), FluentIcon::Save, true, this);
    configure_dialog_control(*export_button);
    // Only the icon is sure of its room; the toolbar adds the label where it fits.
    export_button->setMinimumWidth(export_button->icon_width());
    export_button->setEnabled(false);
    connect(export_button, &QPushButton::clicked, this, &TextRecognitionWindow::show_export_menu);

    copy_button = new RecognitionCopyButton(this);
    configure_dialog_control(*copy_button);
    copy_button->fix_width();
    copy_button->setEnabled(false);
    connect(copy_button, &QPushButton::clicked, this, &TextRecognitionWindow::copy);

    // Takes effect at once: this window works as usual, later recognitions skip it.
    copy_directly_switch = new LabeledSwitch(tr_text("Copy directly next time"), this);
    configure_dialog_control(*copy_directly_switch);
    copy_directly_switch->setChecked(manager->get_ocr_copy_directly_enabled());
    connect(copy_directly_switch, &QAbstractButton::toggled, manager, &ToolSettingsManager::set_ocr_copy_directly_enabled);
    connect(manager, &ToolSettingsManager::ocr_copy_directly_enabled_changed, copy_directly_switch, &QAbstractButton::setChecked);

    close_after_copy_switch = new LabeledSwitch(tr_text("Close after copying"), this);
    configure_dialog_control(*close_after_copy_switch);
    close_after_copy_switch->setChecked(manager->get_ocr_close_after_copy());
    connect(close_after_copy_switch, &QAbstractButton::toggled, this, [](bool checked) { get_tool_settings_manager()->set_ocr_close_after_copy(checked); });

    auto *toolbar = new ToolbarRow(this, [this] { fit_export_label(); });
    toolbar->setObjectName("recognitionToolbar");
    auto *tools = new QHBoxLayout(toolbar);
    tools->setContentsMargins(dialog_scaled(12), dialog_scaled(5), dialog_scaled(12), dialog_scaled(5));
    tools->addWidget(layout_button);
    if (!image.isNull()) {
        // Beside the result's own controls: it opens and closes the image to the left of them.
        original_switch = new LabeledSwitch(tr_text("Original image"), toolbar);
        configure_dialog_control(*original_switch);
        original_switch->setChecked(manager->get_ocr_show_original());
        connect(original_switch, &QAbstractButton::toggled, this, [this](bool checked) {
            get_tool_settings_manager()->set_ocr_show_original(checked);
            set_original_visible(checked);
        });
        tools->addSpacing(dialog_scaled(10));
        tools->addWidget(original_switch);
        // Its label stays whole: beside the image the splitter narrows the image instead.
        original_switch->setMinimumWidth(original_switch->sizeHint().width());
    }
    // Off in every new window: a translation costs the service's quota, so it is asked for each time.
    translate_switch = new LabeledSwitch(tr_text("Translation"), toolbar);
    configure_dialog_control(*translate_switch);
    translate_switch->setMinimumWidth(translate_switch->sizeHint().width());
    connect(translate_switch, &QAbstractButton::toggled, this, [this](bool on) {
        set_translation_visible(on);
        if (on) translate_view(false);
    });
    tools->addSpacing(dialog_scaled(10));
    tools->addWidget(translate_switch);
    tools->addStretch();
    auto *actions = new QHBoxLayout;
    actions->setSpacing(dialog_scaled(2));
    actions->addWidget(export_button);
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

    translation = new RecognitionTranslationView(this);
    translation->hide();
    translation->table_view->set_headers_visible(table_view->headers_visible());
    connect(translation->table_view, &RecognizedTableView::headers_visibility_chosen, this, [this](bool visible) {
        get_tool_settings_manager()->set_ocr_table_headers(visible);
        table_view->set_headers_visible(visible);
    });
    connect(table_view, &RecognizedTableView::headers_visibility_chosen, translation->table_view, &RecognizedTableView::set_headers_visible);
    connect(translation, &RecognitionTranslationView::selection_changed, this, &TextRecognitionWindow::on_translation_selection_changed);
    connect(translation, &RecognitionTranslationView::finished, this, &TextRecognitionWindow::update_export_button);
    connect(translation, &RecognitionTranslationView::language_chosen, this, [this] { translate_view(true); });
    connect(translation->retranslate_button, &QAbstractButton::clicked, this, [this] { translate_view(true); });
    connect(translation->copy_button, &QAbstractButton::clicked, this, &TextRecognitionWindow::copy_translation);
    connect(translation, &RecognitionTranslationView::copied, this, [this] { translation_copied_ = true; });
    // Both sides read at one size.
    connect(text_zoom_, &ResultZoom::changed, translation->text_zoom, [this] { translation->text_zoom->set_percent(text_zoom_->percent()); });
    connect(translation->text_zoom, &ResultZoom::changed, text_zoom_, [this] { text_zoom_->set_percent(translation->text_zoom->percent()); });
    connect(table_view, &RecognizedTableView::zoom_changed, translation->table_view, [this] { translation->table_view->set_zoom_percent(table_view->zoom_percent()); });
    connect(translation->table_view, &RecognizedTableView::zoom_changed, table_view, [this] { table_view->set_zoom_percent(translation->table_view->zoom_percent()); });
    follow_scrolling(table_view, translation->table_view, &syncing_scroll_);
    follow_scrolling(translation->table_view, table_view, &syncing_scroll_);
    // Copy without a selection takes the side the reader was last in.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        if (!now) return;
        if (translation->isAncestorOf(now))
            translation_focused_ = true;
        else if (pages_->isAncestorOf(now))
            translation_focused_ = false;
    });

    // The toolbar heads the result's column: below, the translation sits under both; beside,
    // the translation's header lines up with it.
    auto *result_column = new QWidget(this);
    auto *result_layout = new QVBoxLayout(result_column);
    result_layout->setContentsMargins(0, 0, 0, 0);
    result_layout->setSpacing(0);
    result_layout->addWidget(toolbar);
    result_layout->addWidget(pages_, 1);
    const bool beside = manager->get_ocr_translation_beside();
    result_splitter = new DividerSplitter(beside ? Qt::Horizontal : Qt::Vertical, [this] {
        get_tool_settings_manager()->set_ocr_translation_split(50);
        apply_translation_split();
    }, this);
    result_splitter->setChildrenCollapsible(false);
    pages_->setMinimumHeight(dialog_scaled(80));
    translation->setMinimumHeight(dialog_scaled(110));
    translation->set_beside(beside);
    result_splitter->addWidget(result_column);
    result_splitter->addWidget(translation);
    result_splitter->setStretchFactor(0, 1);
    result_splitter->setStretchFactor(1, 1);
    connect(result_splitter, &QSplitter::splitterMoved, this, [this] {
        const auto sizes = result_splitter->sizes();
        if (sizes.size() == 2 && sizes[0] + sizes[1] > 0)
            get_tool_settings_manager()->set_ocr_translation_split(static_cast<int>(std::lround(100.0 * sizes[0] / (sizes[0] + sizes[1]))));
    });
    connect(translation, &RecognitionTranslationView::layout_chosen, this, &TextRecognitionWindow::set_translation_beside);

    splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setObjectName("recognitionSplitter");
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(1);
    if (!image.isNull()) {
        original_view = new OriginalImageView(image, splitter);
        connect(original_view, &OriginalImageView::text_selection_changed, this, &TextRecognitionWindow::on_image_selection_changed);
        splitter->addWidget(original_view);
    }
    splitter->addWidget(result_splitter);
    splitter->setStretchFactor(splitter->indexOf(result_splitter), 1);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(1, title_bar->height(), 1, 1);
    root->setSpacing(0);
    root->addWidget(splitter, 1);
    root->addWidget(footer_frame);
    configure_dialog_controls(*this);

    apply_theme();
    update_pin_tooltip();
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { apply_theme(); });
    place();

    if (mode == Mode::Formula && original_view) {
        view_switch->addItem(VIEW_FORMULA, tr_text("Formula"));
        view_switch->show();
        view_switch->setCurrentItem(VIEW_FORMULA);
    } else {
        start_text_recognition(image);
    }
}

void TextRecognitionWindow::start_text_recognition(const QImage &image) {
    // A cancelled recognition never reports, but finished always arrives; the
    // QPointer clears itself once the thread is deleted.
    thread_ = recognize_async(image, this, [this](const QVector<OcrTextLine> &lines, const QString &reason, const text_table::Table &table, const OcrResult &result) {
        on_recognized(lines, reason, table, result);
    });
}

TextRecognitionWindow::~TextRecognitionWindow() {
    if (pending_formula_) pending_formula_->cancel();
}

void TextRecognitionWindow::apply_text_theme() {
    const auto &t = ui_tokens(this);
    const auto sheet = [&](int top) {
        return QString("QTextEdit { background: %1; color: %2; border: none; padding: %3px %4px %5px %4px; "
                       "font: %6px %7; selection-background-color: %8; selection-color: %9; }")
                   .arg("transparent", t.fg)
                   .arg(dialog_scaled(top))
                   .arg(dialog_scaled(20))
                   .arg(dialog_scaled(18))
                   .arg(std::max(1, int(std::lround(dialog_scaled(15) * text_zoom_->factor()))))
                   .arg(FONT_FAMILY, t.accent, t.selected_text) +
               scrollbar_qss(this);
    };
    text_edit->setStyleSheet(sheet(18));
    if (formula_edit) formula_edit->setStyleSheet(text_edit->styleSheet());
    // Below the result, the translation's header already leaves room above it; beside, both
    // first lines start at one height.
    translation->text_edit->setStyleSheet(sheet(translation->beside() ? 18 : 8));
}

void TextRecognitionWindow::apply_theme() {
    apply_text_theme();
    const auto &t = ui_tokens(this);
    findChild<QFrame *>("recognitionToolbar")->setStyleSheet(QString("#recognitionToolbar { background: transparent; border-bottom: 1px solid %1; }").arg(t.divider));
    findChild<QFrame *>("recognitionFooter")->setStyleSheet(
        QString("#recognitionFooter { background: transparent; border-top: 1px solid %1; } #recognitionOptionDivider { background: %1; }").arg(t.divider));
    const QString card = QString("#tableCard { background: %1; border: 1px solid %2; border-radius: %3px; }").arg(t.card, t.card_border).arg(dialog_scaled(4));
    table_card_->setStyleSheet(card);
    translation->table_card->setStyleSheet(card);
    splitter->setStyleSheet(QString("#recognitionSplitter::handle { background: %1; }").arg(t.divider));
    table_view->apply_theme();
    translation->apply_theme();
    result_splitter->update();
}

// The caption on the window background and the body on the settings window's content layer.
void TextRecognitionWindow::paintEvent(QPaintEvent *) {
    const int caption = titleBar() ? titleBar()->height() : 0;
    paint_dialog_frame(this, frosted_corner_radius_, QRect(0, caption, width(), height() - caption), ui_tokens(this).layer);
}

void TextRecognitionWindow::place() {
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
    const bool beside = original_view && original_switch->isChecked();
    const int image_width = dialog_scaled(OriginalImageView::WIDTH);
    int width = beside ? image_width + splitter->handleWidth() + dialog_scaled(RESULT_WIDTH_BESIDE_IMAGE) : dialog_scaled(WIDTH);
    int height = dialog_scaled(HEIGHT);
    if (const auto kept = text_placement::parse_size(beside ? manager->get_ocr_result_size_with_original() : manager->get_ocr_result_size())) {
        width = dialog_scaled(kept->width());
        height = dialog_scaled(kept->height());
    }
    resize(std::min(width, available.width()), std::min(height, available.height()));
    move(text_placement::window_position(position, size(), screen, anchor_, cursor, last_center));
    if (original_view) set_original_visible(beside);
}

void TextRecognitionWindow::remember_size() const {
    if (isMaximized() || isFullScreen()) return;
    const double factor = get_dialog_scale().factor();
    const auto size = text_placement::format_size({static_cast<int>(std::lround(width() / factor)), static_cast<int>(std::lround(height() / factor))});
    auto *manager = get_tool_settings_manager();
    if (original_switch && original_switch->isChecked())
        manager->set_ocr_result_size_with_original(size);
    else
        manager->set_ocr_result_size(size);
}

bool TextRecognitionWindow::nativeEvent(const QByteArray &event_type, void *message, qintptr *result) {
#ifdef Q_OS_WIN
    const auto *msg = event_type == "windows_generic_MSG" ? static_cast<MSG *>(message) : nullptr;
    if (msg && internalWinId() && msg->hwnd == reinterpret_cast<HWND>(internalWinId())) {
        // WM_SIZING comes only from dragging an edge, so the window widening itself or snapping does not count.
        if (msg->message == WM_SIZING)
            resized_by_edge_ = true;
        else if (msg->message == WM_EXITSIZEMOVE && std::exchange(resized_by_edge_, false))
            remember_size();
    }
#endif
    return FrostedFramelessDialog::nativeEvent(event_type, message, result);
}

void TextRecognitionWindow::set_original_visible(bool visible) {
    if (!original_view) return;
    original_view->setVisible(visible);
    if (!visible) {
        original_view->clear_text_selection();
        // Its minimum width goes at once, so the table can still widen the window to fit.
        splitter->refresh();
        layout()->activate();
        return;
    }
    // Within the window's width, as the window's layout gives the splitter; the result keeps its minimum.
    layout()->activate();
    const int room = splitter->width() - splitter->handleWidth();
    const int image_width = std::min(dialog_scaled(OriginalImageView::WIDTH), room - splitter->widget(1)->minimumSizeHint().width());
    splitter->setSizes({std::max(1, image_width), std::max(1, room - image_width)});
    stay_on_screen();
    update_highlight();
}

bool TextRecognitionWindow::translation_shown() const { return !translation->isHidden(); }

void TextRecognitionWindow::set_translation_visible(bool visible) {
    if (visible && !translation->configured()) {
        {
            const QSignalBlocker blocker(translate_switch);
            translate_switch->setChecked(false);
        }
        ask_to_set_up_translation(this);
        return;
    }
    translation->setVisible(visible);
    if (!visible) {
        // 切到公式页只隐藏面板，保留在途请求；用户关闭翻译开关才取消。
        if (!translate_switch->isChecked()) translation->stop();
        translation->clear_selection();
        translation_focused_ = false;
        update_highlight();
        update_status();
        return;
    }
    trim_after_close();
    apply_translation_split();
    stay_on_screen();
}

void TextRecognitionWindow::trim_after_close() {
    if (!std::exchange(trim_on_destroy_, true)) {
        // The trim after recognition may have run already.
        connect(this, &QObject::destroyed, [] { request_trim_working_set(); });
    }
}

void TextRecognitionWindow::set_translation_beside(bool beside) {
    get_tool_settings_manager()->set_ocr_translation_beside(beside);
    translation->set_beside(beside);
    result_splitter->setOrientation(beside ? Qt::Horizontal : Qt::Vertical);
    apply_text_theme();
    apply_translation_split();
    stay_on_screen();
}

// Where both columns' controls need more room, the layout widens the window once, to the right.
void TextRecognitionWindow::stay_on_screen() {
    if (isMaximized() || isFullScreen()) return;
    layout()->activate();
    const QRect available = screen()->availableGeometry();
    QRect frame = geometry();
    if (frame.right() > available.right()) frame.moveRight(available.right());
    if (frame.left() < available.left()) frame.moveLeft(available.left());
    if (frame != geometry()) setGeometry(frame);
}

void TextRecognitionWindow::apply_translation_split() {
    if (!translation_shown()) return;
    layout()->activate();
    const int length = result_splitter->orientation() == Qt::Horizontal ? result_splitter->width() : result_splitter->height();
    const int total = length - result_splitter->handleWidth();
    const int upper = static_cast<int>(std::lround(total * std::clamp(get_tool_settings_manager()->get_ocr_translation_split(), 10, 90) / 100.0));
    result_splitter->setSizes({upper, std::max(1, total - upper)});
}

void TextRecognitionWindow::translate_view(bool again) {
    // Before a result there is nothing to send; the result starts it.
    if (!recognized_ || showing_formula() || !translation_shown()) return;
    if (again && !translation->configured()) {
        ask_to_set_up_translation(this);
        return;
    }
    const bool table = showing_table();
    translation->show_view(table);
    if (!again && (translation->translated(table) || translation->busy_with(table))) return;
    if (table)
        translation->translate_table(table_view->table());
    else
        translation->translate_text(text_edit->toPlainText());
    update_highlight();
    update_status();
}

void TextRecognitionWindow::on_translation_selection_changed() {
    if (translation->has_selection()) {
        auto cursor = text_edit->textCursor();
        if (cursor.hasSelection()) {
            cursor.clearSelection();
            text_edit->setTextCursor(cursor);
        }
        if (!table_view->selectedRanges().isEmpty()) table_view->clearSelection();
        if (original_view) original_view->clear_text_selection();
    }
    update_highlight();
    update_status();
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
    if (!original_view || !original_view->isVisible() || showing_formula()) return;
    QVector<QPolygonF> areas;
    if (translation_shown() && translation->has_selection()) {
        // A translated cell stands for its source cell; translated text for no place in the image.
        if (translation->showing_table())
            for (const auto &box : translation->table_view->selected_boxes()) areas.append(QPolygonF(box));
        original_view->set_highlight(areas);
        return;
    }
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

bool TextRecognitionWindow::showing_formula() const { return formula_edit && pages_->currentWidget() == formula_edit; }

bool TextRecognitionWindow::result_has_selection() const {
    return showing_table() ? !table_view->selectedRanges().isEmpty() : text_edit->textCursor().hasSelection();
}

void TextRecognitionWindow::on_result_selection_changed() {
    if (result_has_selection()) {
        if (original_view) original_view->clear_text_selection();
        translation->clear_selection();
    }
    update_highlight();
    update_status();
}

void TextRecognitionWindow::on_image_selection_changed() {
    if (!original_view->selected_text().isEmpty()) {
        // Both views, so switching views brings back no older selection.
        auto cursor = text_edit->textCursor();
        if (cursor.hasSelection()) {
            cursor.clearSelection();
            text_edit->setTextCursor(cursor);
        }
        table_view->clearSelection();
        translation->clear_selection();
    }
    update_status();
}

void TextRecognitionWindow::update_export_button() {
    const bool arriving = translation_shown() && translation->busy_with(showing_table());
    export_button->setEnabled(recognized_ && !showing_formula() && !arriving);
}

QVector<result_export::Section> TextRecognitionWindow::export_sections() const {
    const bool table = showing_table();
    result_export::Section result;
    if (table)
        result.table = table_view->table();
    else
        result.text = text_edit->toPlainText();
    if (!translation_shown() || translation->busy_with(table) || !translation->translated(table)) {
        result.name = tr_text("Recognition result");
        return {result};
    }
    result.name = tr_text("Original");
    result_export::Section translated;
    translated.name = tr_text("Translation");
    if (table)
        translated.table = translation->table_view->table();
    else
        translated.text = translation->text();
    return {result, translated};
}

bool TextRecognitionWindow::export_to(result_export::Format format, const QString &path) {
    const auto sections = export_sections();
    QString error;
    QStringList written{QFileInfo(path).fileName()};
    bool saved;
    if (format == result_export::Format::Csv && sections.size() > 1) {
        const QString second = translation_csv_path(path, sections[1].name);
        saved = result_export::save(path, format, {sections[0]}, &error) && result_export::save(second, format, {sections[1]}, &error);
        if (saved) written << QFileInfo(second).fileName();
    } else {
        saved = result_export::save(path, format, sections, &error);
    }
    if (saved)
        show_toast(tr_text("Exported: %1").replace("%1", written.join(", ")));
    else
        show_modeless_warning_dialog(this, tr_text("Export"), tr_text("Could not export: %1").replace("%1", error));
    return saved;
}

void TextRecognitionWindow::fit_export_label() {
    auto *row = export_button->parentWidget()->layout();
    if (!row) return;
    const int labelled = row->minimumSize().width() - export_button->minimumWidth() + export_button->labelled_width();
    const bool icon_only = export_button->parentWidget()->width() < labelled;
    if (icon_only == export_button->icon_only()) return;
    export_button->set_icon_only(icon_only);
    row->activate();
}

void TextRecognitionWindow::show_export_menu() {
    using result_export::Format;
    // An entry opens a dialog, and the window may be closed meanwhile.
    QPointer<QMenu> menu = new QMenu(this);
    const QVector<Format> formats = showing_table() ? QVector<Format>{Format::Xlsx, Format::Csv, Format::Pdf, Format::Docx}
                                                    : QVector<Format>{Format::Pdf, Format::Docx};
    for (const Format format : formats) {
        auto *action = menu->addAction(QString("%1 (%2)").arg(export_format_name(format), result_export::extension(format)));
        connect(action, &QAction::triggered, this, [this, format] { export_as(format); });
    }
    style_popup_menu(menu, ui_tokens(this));
    menu->exec(export_button->mapToGlobal(QPoint(0, export_button->height() + dialog_scaled(3))));
    if (menu) menu->deleteLater();
}

void TextRecognitionWindow::export_as(result_export::Format format) {
    const QString extension = result_export::extension(format);
    auto &config = *get_tool_settings_manager();
    const QString stem = file_names::stem(config, file_names::Recognition);
    if (const QString direct = save_locations::direct_path(config, save_locations::Recognition, stem, extension); !direct.isEmpty()) {
        export_to(format, direct);
        return;
    }
    const QString suggested = QDir(save_locations::dialog_folder(config, save_locations::Recognition)).filePath(stem + extension);
    QPointer<TextRecognitionWindow> self(this);
    QString path = get_save_file_name(this, tr_text("Export"), suggested, QString("%1 (*%2)").arg(export_format_name(format), extension)).first;
    // The window may have been closed while the dialog was open.
    if (!self || path.isEmpty()) return;
    if (!path.endsWith(extension, Qt::CaseInsensitive)) {
        path += extension;
        if (!confirm_replace_file(this, path) || !self) return;
    }
    if (export_to(format, path)) save_locations::remember_file(config, save_locations::Recognition, path);
}

void TextRecognitionWindow::update_status() {
    update_export_button();
    // Until a result arrives the status says what recognition is doing, or why it failed.
    if (showing_formula() ? formula_edit->isReadOnly() : !recognized_) return;
    const auto selected = [](const QString &text) { return tr_text("Selected %1 characters").replace("%1", QString::number(char_count(text))); };
    if (const QString image = original_view ? original_view->selected_text() : QString(); !image.isEmpty()) {
        status_label->setText(selected(image));
    } else if (translation_shown() && translation->has_selection()) {
        if (translation->showing_table()) {
            QString text = translation->table_view->selection_summary();
            if (text.isEmpty()) text = table_size_text("%1 rows × %2 columns", translation->table_view->table());
            status_label->setText(text);
        } else {
            status_label->setText(selected(translation->text_edit->textCursor().selection().toPlainText()));
        }
    } else if (showing_table()) {
        QString text = table_view->selection_summary();
        if (text.isEmpty()) text = table_size_text("%1 rows × %2 columns", table_view->table());
        status_label->setText(text);
    } else if (const auto cursor = current_editor()->textCursor(); cursor.hasSelection()) {
        status_label->setText(selected(cursor.selection().toPlainText()));
    } else {
        status_label->setText(tr_text("Recognized %1 characters").replace("%1", QString::number(char_count(current_editor()->toPlainText()))));
    }
    if (!original_view || original_view->selected_text().isEmpty()) {
        const int zoom = showing_table() ? table_view->zoom_percent() : text_zoom_->percent();
        if (zoom != 100) status_label->setText(status_label->text() + QString(" · %1%").arg(zoom));
    }
}

void TextRecognitionWindow::set_view(const QString &view, bool chosen) {
    // 公式是本窗口的手动选择，不影响下次文字/表格识别和静默复制。
    if (view == VIEW_FORMULA && chosen && original_view) {
        open_formula();
        return;
    }
    const bool table = view == VIEW_TABLE && !table_.cells.isEmpty();
    if (chosen && !table_.cells.isEmpty()) get_tool_settings_manager()->set_ocr_result_view(table ? VIEW_TABLE : VIEW_TEXT);
    {
        const QSignalBlocker blocker(view_switch);
        view_switch->setCurrentItem(table ? VIEW_TABLE : VIEW_TEXT);
    }
    const bool from_formula = showing_formula();
    pages_->setCurrentWidget(table ? static_cast<QWidget *>(table_card_) : text_edit);
    if (from_formula) {
        original_view->text_selection()->set_active(true);
        layout_button->show();
        translate_switch->show();
        copy_button->setEnabled(recognized_);
        if (!recognized_ && text_error_.isEmpty()) {
            status_icon_->set_state(RecognitionStatusIcon::Busy);
            status_label->setText(tr_text("Recognizing..."));
            if (!thread_) start_text_recognition(original_view->image());
        } else {
            status_icon_->set_state(recognized_ ? RecognitionStatusIcon::Complete : RecognitionStatusIcon::Failed);
            if (!recognized_) status_label->setText(text_error_);
        }
    }
    if (table) fit_table_width();
    translation->clear_selection();
    if (from_formula && translate_switch->isChecked()) set_translation_visible(true);
    // Switching views sends nothing: the pane shows what this view has, and its button translates it.
    if (translation_shown()) translation->show_view(table);
    update_status();
    update_highlight();
    if (table)
        table_view->setFocus();
    else
        text_edit->setFocus();
}

void TextRecognitionWindow::open_formula() {
    if (!formula_edit) {
        formula_edit = new TextEdit(pages_);
        formula_edit->setAcceptRichText(false);
        formula_edit->setReadOnly(true);
        formula_edit->setStyleSheet(text_edit->styleSheet());
        formula_edit->installEventFilter(text_zoom_);
        formula_edit->viewport()->installEventFilter(text_zoom_);
        connect(formula_edit, &QTextEdit::textChanged, this, &TextRecognitionWindow::update_status);
        connect(formula_edit, &QTextEdit::selectionChanged, this, &TextRecognitionWindow::update_status);
        pages_->addWidget(formula_edit);
        trim_after_close();
    }
    pages_->setCurrentWidget(formula_edit);
    if (translation_shown()) set_translation_visible(false);
    translate_switch->hide();
    layout_button->hide();
    original_view->clear_text_selection();
    original_view->text_selection()->set_active(false);
    original_view->set_highlight({});
    formula_edit->setFocus();
    copy_button->setEnabled(!formula_edit->isReadOnly());
    if (!formula_edit->isReadOnly()) {
        status_icon_->set_state(RecognitionStatusIcon::Complete);
        update_status();
        return;
    }
    status_icon_->set_state(RecognitionStatusIcon::Busy);
    status_label->setText(tr_text("Recognizing..."));
    if (pending_formula_) return;
    auto &worker = formula_recognizer();
    if (worker.recognize(original_view->image(), [this](const QString &latex) { on_formula_recognized(latex); })) {
        pending_formula_ = &worker;
    } else {
        status_icon_->set_state(RecognitionStatusIcon::Failed);
        status_label->setText(tr_text("Formula recognition is busy. Try again in a moment."));
    }
}

void TextRecognitionWindow::on_formula_recognized(const QString &latex) {
    pending_formula_ = nullptr;
    if (!latex.isEmpty()) {
        const QSignalBlocker blocker(formula_edit);
        formula_edit->setPlainText(latex);
        formula_edit->setReadOnly(false);
    }
    // 切回文字后允许本次推理完成，但不抢焦点、不覆盖当前页的状态。
    if (!showing_formula()) return;
    if (latex.isEmpty()) {
        status_icon_->set_state(RecognitionStatusIcon::Failed);
        status_label->setText(formula_failure_text());
        return;
    }
    status_icon_->set_state(RecognitionStatusIcon::Complete);
    copy_button->setEnabled(true);
    update_status();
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
        text_error_ = reason_text(reason);
        if (showing_formula()) return;
        status_icon_->set_state(RecognitionStatusIcon::Failed);
        status_label->setText(text_error_);
        return;
    }
    lines_ = lines;
    recognized_ = true;
    translation->invalidate();
    if (original_view) original_view->set_text(OcrTextLayout(result));
    text_edit->setReadOnly(false);
    show_result(render_lines(lines));
    // The first fill is not an edit, or one Ctrl+Z would clear the result.
    text_edit->document()->clearUndoRedoStacks();
    text_states_.clear();
    record_text_state();
    log_info(T("文字识别完成: {count} 个字符", {{"count", char_count(text_edit->toPlainText())}}), "OCR");
    layout_button->setEnabled(true);
    table_ = table;
    if (!table.cells.isEmpty()) {
        table_view->set_table(styled_table(table), false);
        if (view_switch->itemText(VIEW_TABLE).isEmpty()) view_switch->insertItem(1, VIEW_TABLE, tr_text("Table"));
        view_switch->show();
        log_info(T("文字识别发现表格: {rows} 行 {columns} 列", {{"rows", table.rows}, {"columns", table.columns}}), "OCR");
    }
    // 公式窗口中的文字识别只在用户选中「文本」时启动，完成后不自动切页。
    if (showing_formula()) return;
    status_icon_->set_state(RecognitionStatusIcon::Complete);
    copy_button->setEnabled(true);
    text_edit->setFocus();
    if (!formula_edit && !table.cells.isEmpty()) set_view(get_tool_settings_manager()->get_ocr_result_view(), false);
    translate_view(false);
}

void TextRecognitionWindow::put_translation_on_clipboard() {
    if (translation->showing_table()) {
        if (translation->table_view->selectedItems().size() > 1)
            translation->table_view->copy_selection();
        else
            copy_table(translation->table_view->table());
    } else {
        const auto cursor = translation->text_edit->textCursor();
        QApplication::clipboard()->setText(cursor.hasSelection() ? cursor.selection().toPlainText() : translation->text());
    }
    translation_copied_ = true;
}

void TextRecognitionWindow::copy_translation() {
    put_translation_on_clipboard();
    after_copy(translation->copy_button);
}

void TextRecognitionWindow::after_copy(RecognitionCopyButton *button) {
    if (close_after_copy_switch->isChecked()) {
        closing_after_copy_ = true;
        close();
        return;
    }
    button->show_copied();
}

void TextRecognitionWindow::copy() {
    translation_copied_ = false;
    if (const QString image = original_view ? original_view->selected_text() : QString(); !image.isEmpty()) {
        QApplication::clipboard()->setText(image);
    } else if (translation_shown() && (translation->has_selection() || (translation_focused_ && translation->translated(translation->showing_table())))) {
        // Focused alone counts once translated: until then the pane shows the source greyed and the result goes.
        put_translation_on_clipboard();
    } else if (showing_table()) {
        // One selected cell is mostly where a click landed; the table goes whole then.
        if (table_view->selectedItems().size() > 1)
            table_view->copy_selection();
        else
            copy_table(table_view->table());
    } else {
        const auto cursor = current_editor()->textCursor();
        QApplication::clipboard()->setText(cursor.hasSelection() ? cursor.selection().toPlainText() : current_editor()->toPlainText());
    }
    after_copy(copy_button);
}

void TextRecognitionWindow::closeEvent(QCloseEvent *event) {
    if (thread_) {
        // The result is no longer wanted; the thread finishes and is collected on its own.
        thread_->cancel();
        thread_ = nullptr;
    }
    if (pending_formula_) {
        pending_formula_->cancel();
        pending_formula_ = nullptr;
    }
    auto *manager = get_tool_settings_manager();
    const auto text = current_editor()->toPlainText();
    const bool copy_on_close = manager->get_ocr_copy_on_close() && !closing_after_copy_ && !translation_copied_;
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

TextRecognitionWindow *show_text_recognition(const QImage &image, const std::optional<QRect> &anchor, TextRecognitionWindow::Mode mode) {
    auto *window = new TextRecognitionWindow(image, nullptr, anchor, mode);
    track_modeless_dialog(window);
    window->show();
    window->raise();
    window->activateWindow();
    return window;
}

RecognitionToast *copy_text_recognition(const QImage &image) { return new RecognitionToast(image); }

void set_formula_model_opener(std::function<void()> opener) { formula_model_opener() = std::move(opener); }

bool check_formula_model(QWidget *parent, std::function<void()> leaving) {
    const bool installed = ppocr_models::formula_installed();
    if (installed && !ppocr_models::supported_runtime_path().isEmpty()) {
        if (!formula_recognizer().busy()) return true;
        show_toast(tr_text("Formula recognition is busy. Try again in a moment."));
        return false;
    }
    static QPointer<QDialog> notice;
    if (notice && notice->isVisible() && notice->parentWidget() == parent) {
        notice->raise();
        return false;
    }
    notice = show_modeless_warning_dialog(parent, i18n_tr("Warning", "ScreenshotWindow"),
        i18n_tr("Download %1 under Settings → Screenshot → Manage OCR Models.", "ScreenshotWindow").arg(installed ? "ONNX Runtime" : "Pix2Text-MFR"),
        false, i18n_tr("Go to Download", "ScreenshotWindow"), [leaving = std::move(leaving)] {
            if (leaving) leaving();
            if (formula_model_opener()) formula_model_opener()();
        });
    return false;
}

void recognize_formula_image(const QImage &image, bool copy_directly, const std::optional<QRect> &anchor) {
    if (!copy_directly) {
        show_text_recognition(image, anchor, TextRecognitionWindow::Mode::Formula);
        return;
    }
    auto &worker = formula_recognizer();
    auto *toast = new Toast(tr_text("Recognizing..."));
    // 用户在推理期间另行复制时，取消本次写入。正常完成要先断开监听再写剪贴板。
    auto *clipboard = QApplication::clipboard();
    const auto changed = QObject::connect(clipboard, &QClipboard::dataChanged, &worker, [toast = QPointer<Toast>(toast), &worker] {
        worker.cancel();
        if (toast) toast->close();
    }, Qt::SingleShotConnection);
    const bool started = worker.recognize(image, [toast = QPointer<Toast>(toast), changed, clipboard](const QString &latex) {
        QObject::disconnect(changed);
        if (!toast || !toast->isVisible()) return;
        if (latex.isEmpty()) {
            toast->finish(formula_failure_text());
            return;
        }
        clipboard->setText(latex);
        toast->finish(tr_text("Copied %1 characters").replace("%1", QString::number(char_count(latex))));
    });
    if (!started) {
        QObject::disconnect(changed);
        toast->finish(tr_text("Formula recognition is busy. Try again in a moment."));
    }
}
}
