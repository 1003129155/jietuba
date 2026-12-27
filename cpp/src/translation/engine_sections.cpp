#include "translation/engine_sections.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/ui_scale.h"
#include "translation/ui/controls.h"
#include "translation/ui/widgets.h"
#include "ui/fluent_lite/theme.h"
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QPainter>
#include <QPolygonF>
#include <QScrollBar>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "TranslationDialog"); }

constexpr int HEADER_RIGHT_MARGIN = 14;
// The chevron's column at the right end.
constexpr int FOLD_WIDTH = 30;
}

EngineHeader::EngineHeader(QWidget *parent)
    : QAbstractButton(parent), speak_button(new VectorToolButton("speak", tr_text("Read Aloud"), this)),
      copy_button(new VectorToolButton("copy", tr_text("Copy Translation"), this)), palette_(&dashboard_dark()), right_margin_(dialog_scaled(HEADER_RIGHT_MARGIN)) {
    setFixedHeight(dialog_scaled(EngineSection::HEADER_HEIGHT));
    QFont font;
    font.setFamilies(FONT_FAMILIES());
    font.setPixelSize(dialog_scaled(13));
    setFont(font);
    auto *row = new QHBoxLayout(this);
    row->setSpacing(0);
    row->addStretch(1);
    row->addWidget(speak_button);
    row->addWidget(copy_button);
    set_foldable(false);
    set_open(false);
}

void EngineHeader::lay_out() { layout()->setContentsMargins(0, 0, right_margin_ + (foldable_ ? dialog_scaled(FOLD_WIDTH) : 0), 0); }

void EngineHeader::set_foldable(bool foldable) {
    foldable_ = foldable;
    // Its tools stay usable while the header itself does nothing.
    setAttribute(Qt::WA_Hover, foldable);
    setFocusPolicy(foldable ? Qt::TabFocus : Qt::NoFocus);
    setCursor(foldable ? Qt::PointingHandCursor : Qt::ArrowCursor);
    lay_out();
    update();
}

void EngineHeader::set_open(bool open) {
    open_ = open;
    auto bold = font();
    bold.setWeight(open ? QFont::DemiBold : QFont::Normal);
    setFont(bold);
    speak_button->setVisible(open);
    copy_button->setVisible(open);
    update();
}

void EngineHeader::apply_palette(const DashboardPalette &palette) {
    palette_ = &palette;
    speak_button->apply_palette(palette);
    copy_button->apply_palette(palette);
    update();
}

void EngineHeader::set_right_margin(int margin) {
    right_margin_ = margin;
    lay_out();
    update();
}

QRect EngineHeader::name_rect() const {
    const int left = dialog_scaled(TEXT_SIDE_MARGIN);
    const int right = layout()->contentsMargins().right() + (open_ ? speak_button->width() + copy_button->width() + dialog_scaled(8) : 0);
    return {left, 0, width() - left - right, height()};
}

void EngineHeader::enterEvent(QEnterEvent *event) {
    update();
    QAbstractButton::enterEvent(event);
}

void EngineHeader::leaveEvent(QEvent *event) {
    update();
    QAbstractButton::leaveEvent(event);
}

void EngineHeader::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool hovered = foldable_ && underMouse();
    if (!open_ && hovered) painter.fillRect(rect(), palette_->hover);
    painter.setPen(QColor(open_ ? palette_->accent : hovered ? palette_->text : palette_->text_2));
    const auto area = name_rect();
    painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, fontMetrics().elidedText(text(), Qt::ElideRight, area.width()));
    if (!foldable_) return;
    painter.setPen(QPen(QColor(hovered ? palette_->text : palette_->text_2), dialog_scaled_f(1.3), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const QPointF center(width() - right_margin_ - dialog_scaled_f(FOLD_WIDTH) / 2, height() / 2.0);
    const double half = dialog_scaled_f(4.5), drop = dialog_scaled_f(open_ ? -2.25 : 2.25);
    painter.drawPolyline(QPolygonF{center + QPointF(-half, -drop), center + QPointF(0, drop), center + QPointF(half, -drop)});
}

EngineSection::EngineSection(const QString &engine_id, QWidget *parent)
    : QWidget(parent), header(new EngineHeader(this)), view(new ReadingEdit(this)), copy_button(header->copy_button), speak_button(header->speak_button),
      engine_id_(engine_id), palette_(&dashboard_dark()) {
    view->setObjectName("targetEdit");
    view->setReadOnly(true);
    view->setPlaceholderText(tr_text("Translation will appear here..."));
    view->grow_with_text();
    dots_ = new EllipsisAnimator(this, [this](const QString &text) { view->setPlainText(text); });
    connect(copy_button, &QAbstractButton::clicked, this, &EngineSection::copy_result);
    speech = new SpeechButton(speak_button, [this] { return speakable_text(); }, [this] { return lang_code_; });

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(header);
    body_ = new QVBoxLayout;
    body_->addWidget(view, 1);
    root->addLayout(body_, 1);
    set_scroll_bar_width(0);
    speech->refresh();
    set_open(false);
}

QString EngineSection::name() const { return header->text(); }

void EngineSection::set_name(const QString &name) {
    header->setText(name);
    header->setAccessibleName(name);
    header->update();
}

void EngineSection::set_open(bool open) {
    static int unfoldings = 0;
    if (open && !open_) opened_at_ = ++unfoldings;
    open_ = open;
    header->set_open(open);
    view->setVisible(open);
    if (!open) speech->stop();
    lay_out_body();
}

void EngineSection::set_scroll_bar_width(int width) {
    scroll_bar_width_ = width;
    header->set_right_margin(std::max(0, dialog_scaled(HEADER_RIGHT_MARGIN) - width));
    lay_out_body();
}

void EngineSection::lay_out_body() {
    const int side = dialog_scaled(TEXT_SIDE_MARGIN);
    // Folded, the section is its header alone.
    body_->setContentsMargins(side, 0, std::max(0, side - scroll_bar_width_), open_ ? dialog_scaled(14) : 0);
}

void EngineSection::set_state(State state, const QString &text) {
    speech->stop();
    state_ = state;
    if (state == State::LOADING) dots_->start();
    else dots_->stop();
    view->setProperty("error", state == State::FAILED);
    view->setProperty("loading", state == State::LOADING);
    view->style()->unpolish(view);
    view->style()->polish(view);
    view->setPlainText(text);
    copy_button->setEnabled(state == State::RESULT && !text.isEmpty());
    speech->refresh();
}

void EngineSection::clear() { set_state(State::EMPTY, {}); }

void EngineSection::set_loading(const QString &lang_code) {
    lang_code_ = lang_code;
    set_state(State::LOADING, tr_text("Translating..."));
}

void EngineSection::set_result(const QString &text, const QString &lang_code) {
    lang_code_ = lang_code;
    set_state(State::RESULT, text);
}

void EngineSection::set_error(const QString &message) {
    error_ = message;
    set_state(State::FAILED, tr_text("Translation failed:") + " " + message);
}

QString EngineSection::speakable_text() const { return state_ == State::RESULT ? view->toPlainText().trimmed() : QString(); }

void EngineSection::copy_result() {
    const auto text = view->toPlainText();
    if (state_ != State::RESULT || text.isEmpty()) return;
    QApplication::clipboard()->setText(text);
    copy_button->set_icon("check");
    QTimer::singleShot(900, copy_button, [this] { copy_button->set_icon("copy"); });
    log_info("Copied translation", "Translation");
}

void EngineSection::apply_palette(const DashboardPalette &palette) {
    palette_ = &palette;
    header->apply_palette(palette);
    auto view_palette = view->palette();
    view_palette.setColor(QPalette::PlaceholderText, QColor(palette.text_3));
    view->setPalette(view_palette);
    update();
}

void EngineSection::retranslate() {
    view->setPlaceholderText(tr_text("Translation will appear here..."));
    copy_button->set_tooltip(tr_text("Copy Translation"));
    speech->refresh();
    if (state_ == State::LOADING) view->setPlainText(tr_text("Translating..."));
    else if (state_ == State::FAILED) view->setPlainText(tr_text("Translation failed:") + " " + error_);
}

void EngineSection::set_divided(bool divided) {
    divided_ = divided;
    layout()->setContentsMargins(0, divided ? std::max(1, dialog_scaled(1)) : 0, 0, 0);
    update();
}

void EngineSection::paintEvent(QPaintEvent *) {
    if (!divided_) return;
    QPainter painter(this);
    painter.fillRect(QRect(0, 0, width(), std::max(1, dialog_scaled(1))), css_color(palette_->line));
}

EngineList::EngineList(QWidget *parent) : QScrollArea(parent) {
    setObjectName("engineList");
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setFocusPolicy(Qt::NoFocus);
    setMinimumSize(0, 0);
    auto *content = new QWidget;
    content->setObjectName("engineListContent");
    layout_ = new QVBoxLayout(content);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(0);
    layout_->addStretch(0);
    setWidget(content);
    verticalScrollBar()->installEventFilter(this);
}

void EngineList::set_sections(const std::vector<EngineSection *> &sections) {
    for (auto *section : sections_) layout_->removeWidget(section);
    sections_ = sections;
    for (auto *section : sections_) {
        layout_->insertWidget(layout_->count() - 1, section);
        section->show();
        section->set_divided(section != sections_.front());
        section->set_scroll_bar_width(verticalScrollBar()->isVisible() ? verticalScrollBar()->width() : 0);
    }
    refresh();
}

void EngineList::refresh() {
    // The item after the sections takes the spare height while nothing is unfolded.
    int taker = static_cast<int>(sections_.size());
    for (int i = 0; i < static_cast<int>(sections_.size()); ++i)
        if (sections_[i]->is_open()) taker = i;
    for (int i = 0; i < layout_->count(); ++i) layout_->setStretch(i, i == taker ? 1 : 0);
}

void EngineList::show_section(EngineSection *section) {
    // Once the new heights are laid out; the header wins over the end of a long result.
    QMetaObject::invokeMethod(section, [this, section] {
        ensureWidgetVisible(section, 0, 0);
        ensureWidgetVisible(section->header, 0, 0);
    }, Qt::QueuedConnection);
}

bool EngineList::eventFilter(QObject *watched, QEvent *event) {
    if (watched == verticalScrollBar() && (event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
        const int width = event->type() == QEvent::Show ? verticalScrollBar()->sizeHint().width() : 0;
        for (auto *section : sections_) section->set_scroll_bar_width(width);
    }
    return QScrollArea::eventFilter(watched, event);
}
}
