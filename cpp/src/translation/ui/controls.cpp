#include "translation/ui/controls.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "translation/speech_service.h"
#include "ui/fluent_lite/theme.h"
#include <QAbstractTextDocumentLayout>
#include <QListView>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "TranslationDialog"); }

QFont dashboard_font(int px, QFont::Weight weight) {
    QFont font;
    font.setFamilies(FONT_FAMILIES());
    font.setPixelSize(dialog_scaled(px));
    font.setWeight(weight);
    return font;
}

constexpr int CHEVRON_GAP = 7;
constexpr int CHEVRON_WIDTH = 9;
constexpr int BUTTON_PADDING = 10;

// A downward chevron CHEVRON_WIDTH wide with its left end at x.
void draw_chevron(QPainter &painter, const QColor &color, double x, double center_y) {
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, dialog_scaled_f(1.3), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    const double width = dialog_scaled_f(CHEVRON_WIDTH), half = width / 2, drop = half / 2;
    painter.drawPolyline(QPolygonF{QPointF(x, center_y - drop), QPointF(x + half, center_y + drop), QPointF(x + width, center_y - drop)});
}

void draw_hover_fill(QPainter &painter, const QAbstractButton &button, const DashboardPalette &palette, bool danger = false) {
    if (!button.isEnabled() || (!button.isDown() && !button.underMouse())) return;
    painter.setPen(Qt::NoPen);
    painter.setBrush(danger ? QColor(palette.danger_fill) : button.isDown() ? palette.pressed : palette.hover);
    painter.drawRoundedRect(QRectF(button.rect()), dialog_scaled(CONTROL_CORNER_RADIUS), dialog_scaled(CONTROL_CORNER_RADIUS));
}

// Drawn on a 24-unit square.
void draw_icon(QPainter &painter, const QString &name, const QColor &color) {
    const auto lines = [&painter](std::initializer_list<QPointF> points) { painter.drawPolyline(QPolygonF(points)); };
    if (name == "copy") {
        painter.drawRoundedRect(QRectF(8, 8, 13, 13), 2, 2);
        QPainterPath back(QPointF(4, 16));
        back.quadTo(3, 16, 3, 15);
        back.lineTo(3, 5);
        back.quadTo(3, 3, 5, 3);
        back.lineTo(15, 3);
        back.quadTo(16, 3, 16, 4);
        painter.drawPath(back);
    } else if (name == "close") {
        lines({{6.5, 6.5}, {17.5, 17.5}});
        lines({{17.5, 6.5}, {6.5, 17.5}});
    } else if (name == "check") {
        lines({{5, 12.5}, {10, 17.5}, {19.5, 7}});
    } else if (name == "speak") {
        painter.drawPolygon(QPolygonF{QPointF(11, 5), QPointF(6.5, 9), QPointF(3, 9), QPointF(3, 15), QPointF(6.5, 15), QPointF(11, 19)});
        painter.drawArc(QRectF(8.1, 8, 8, 8), -44 * 16, 88 * 16);
        painter.drawArc(QRectF(7.5, 4, 16, 16), -44 * 16, 88 * 16);
    } else if (name == "stop") {
        painter.setBrush(color);
        painter.drawRoundedRect(QRectF(7, 7, 10, 10), 1.5, 1.5);
    } else if (name == "trash") {
        lines({{4, 7}, {20, 7}});
        lines({{9.5, 7}, {9.5, 4.5}, {14.5, 4.5}, {14.5, 7}});
        lines({{6.5, 7}, {7.5, 20}, {16.5, 20}, {17.5, 7}});
        lines({{10.2, 11}, {10.2, 16.5}});
        lines({{13.8, 11}, {13.8, 16.5}});
    } else if (name == "unfold") {
        lines({{6, 9.5}, {12, 15.5}, {18, 9.5}});
    } else if (name == "fold") {
        lines({{6, 14.5}, {12, 8.5}, {18, 14.5}});
    } else if (name == "expand") {
        lines({{14, 4}, {20, 4}, {20, 10}});
        lines({{20, 4}, {13, 11}});
        lines({{10, 20}, {4, 20}, {4, 14}});
        lines({{4, 20}, {11, 13}});
    } else if (name == "stacked" || name == "beside") {
        painter.drawRoundedRect(QRectF(3.5, 4.5, 17, 15), 2.5, 2.5);
        if (name == "stacked") lines({{3.5, 12}, {20.5, 12}});
        else lines({{12, 4.5}, {12, 19.5}});
    } else if (name == "settings") {
        QPolygonF rim;
        for (int tooth = 0; tooth < 8; ++tooth)
            for (const auto &[degrees, radius] : {std::pair{-9.0, 9.8}, std::pair{9.0, 9.8}, std::pair{16.0, 7.3}, std::pair{29.0, 7.3}}) {
                const double angle = qDegreesToRadians(tooth * 45.0 + degrees);
                rim << QPointF(12 + radius * std::cos(angle), 12 + radius * std::sin(angle));
            }
        painter.drawPolygon(rim);
        painter.drawEllipse(QPointF(12, 12), 3.2, 3.2);
    }
}
}

QString fill_dashboard_sheet(QString sheet, const DashboardPalette &p) {
    const auto s = [](double value) { return QString::number(dialog_scaled(value)); };
    const auto translucent = [](const QColor &c) { return c.name(QColor::HexArgb); };
    // Longest names first so "@text_2" is not consumed by "@text".
    const std::vector<std::pair<QString, QString>> values = {
        {"@control_radius", s(CONTROL_CORNER_RADIUS)}, {"@accent_fill", p.accent_fill}, {"@accent_tint", p.accent_tint}, {"@on_accent", p.on_accent},
        {"@pressed", translucent(p.pressed)}, {"@handle", translucent(p.handle)}, {"@stroke", s(1)}, {"@window", p.window}, {"@accent", p.accent}, {"@danger_fill", p.danger_fill}, {"@danger", p.danger},
        {"@text_2", p.text_2}, {"@text_3", p.text_3}, {"@popup", p.popup}, {"@hover", translucent(p.hover)}, {"@band", p.band}, {"@line", p.line}, {"@text", p.text},
        {"@font", FONT_FAMILY},
    };
    for (const auto &[key, value] : values) sheet.replace(key, value);
    static const QRegularExpression scaled(R"(@s(\d+))");
    QString result;
    qsizetype last = 0;
    for (auto it = scaled.globalMatch(sheet); it.hasNext();) {
        const auto match = it.next();
        result += sheet.mid(last, match.capturedStart() - last) + s(match.captured(1).toInt());
        last = match.capturedEnd();
    }
    return result + sheet.mid(last);
}

VectorToolButton::VectorToolButton(const QString &icon_name, const QString &tooltip, QWidget *parent)
    : QAbstractButton(parent), icon_name_(icon_name), palette_(&dashboard_dark()) {
    set_tooltip(tooltip);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(dialog_scaled(32), dialog_scaled(30));
}

void VectorToolButton::set_tooltip(const QString &tooltip) {
    setToolTip(tooltip);
    setAccessibleName(tooltip);
}

void VectorToolButton::set_icon(const QString &icon_name) {
    if (icon_name != icon_name_) {
        icon_name_ = icon_name;
        update();
    }
}

void VectorToolButton::apply_palette(const DashboardPalette &palette) {
    palette_ = &palette;
    update();
}

void VectorToolButton::enterEvent(QEnterEvent *event) {
    update();
    QAbstractButton::enterEvent(event);
}

void VectorToolButton::leaveEvent(QEvent *event) {
    update();
    QAbstractButton::leaveEvent(event);
}

void VectorToolButton::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    draw_hover_fill(painter, *this, *palette_, danger_);
    QColor color(!isEnabled() ? palette_->text_3 : underMouse() ? (danger_ ? palette_->on_accent : palette_->text) : palette_->text_2);
    if (!isEnabled()) color.setAlpha(150);
    const double side = dialog_scaled_f(16);
    painter.translate((width() - side) / 2, (height() - side) / 2);
    painter.scale(side / 24, side / 24);
    painter.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    draw_icon(painter, icon_name_, color);
}

SpeechButton::SpeechButton(VectorToolButton *button, std::function<QString()> text, std::function<QString()> lang_code)
    : QObject(button), button_(button), text_(std::move(text)), lang_code_(std::move(lang_code)), token_(SpeechService::new_owner()) {
    connect(button_, &QAbstractButton::clicked, this, &SpeechButton::toggle);
}

SpeechService *SpeechButton::service() {
    if (!service_) {
        service_ = SpeechService::instance();
        connect(service_, &SpeechService::state_changed, this, &SpeechButton::refresh);
    }
    return service_;
}

bool SpeechButton::speaking() const { return service_ && service_->is_speaking(token_); }

void SpeechButton::toggle() {
    const auto text = text_();
    if (!text.isEmpty() || speaking()) service()->toggle(token_, text, lang_code_());
}

void SpeechButton::stop() {
    if (service_) service_->stop(token_);
}

void SpeechButton::refresh() {
    if (speaking()) {
        button_->setEnabled(true);
        button_->set_icon("stop");
        button_->set_tooltip(tr_text("Stop Reading"));
        return;
    }
    button_->set_icon("speak");
    if (text_().isEmpty()) {
        button_->setEnabled(false);
        button_->set_tooltip(tr_text("Read Aloud"));
    } else if (service()->can_speak(lang_code_())) {
        button_->setEnabled(true);
        button_->set_tooltip(tr_text("Read Aloud"));
    } else {
        button_->setEnabled(false);
        button_->set_tooltip(tr_text(ON_MAC ? "No voice installed for this language. Add one in System Settings > Accessibility."
                                            : "No voice installed for this language. Add one in Windows Settings > Time & language > Speech."));
    }
}

void DashboardPinButton::apply_palette(const DashboardPalette &palette) {
    palette_ = &palette;
    update();
}

std::pair<QColor, QColor> DashboardPinButton::colors() const {
    if (isChecked())
        return {QColor(palette_->on_accent), QColor(isDown() ? palette_->accent_fill_pressed : underMouse() ? palette_->accent_fill_hover : palette_->accent_fill)};
    if (isDown()) return {QColor(palette_->text), palette_->pressed};
    if (underMouse()) return {QColor(palette_->text), palette_->hover};
    return {QColor(palette_->text_2), QColor(Qt::transparent)};
}

MenuButton::MenuButton(int font_px, bool accent, QWidget *parent) : QAbstractButton(parent), accent_(accent) {
    setFont(dashboard_font(font_px, accent ? QFont::DemiBold : QFont::Normal));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setFixedHeight(dialog_scaled(30));
}

void MenuButton::set_text(const QString &text) {
    setText(text);
    setAccessibleName(text);
    if (max_text_width_ != QWIDGETSIZE_MAX) setToolTip(fontMetrics().horizontalAdvance(text) > max_text_width_ ? text : QString());
    updateGeometry();
    update();
}

void MenuButton::set_choice(bool choice) {
    choice_ = choice;
    setEnabled(choice);
    updateGeometry();
    update();
}

void MenuButton::set_accent(bool accent) {
    accent_ = accent;
    update();
}

void MenuButton::set_max_text_width(int width) {
    max_text_width_ = width;
    setToolTip({});
    set_text(text());
}

void MenuButton::apply_palette(const DashboardPalette &palette) {
    palette_ = &palette;
    update();
}

QSize MenuButton::sizeHint() const {
    const int text_width = std::min(fontMetrics().horizontalAdvance(text()), max_text_width_);
    return {text_width + 2 * dialog_scaled(BUTTON_PADDING) + (choice_ ? dialog_scaled(CHEVRON_GAP + CHEVRON_WIDTH) : 0), dialog_scaled(30)};
}

void MenuButton::enterEvent(QEnterEvent *event) {
    update();
    QAbstractButton::enterEvent(event);
}

void MenuButton::leaveEvent(QEvent *event) {
    update();
    QAbstractButton::leaveEvent(event);
}

void MenuButton::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    draw_hover_fill(painter, *this, *palette_);
    const QColor color(accent_ ? palette_->accent : choice_ && underMouse() ? palette_->text : palette_->text_2);
    painter.setPen(color);
    const int left = dialog_scaled(BUTTON_PADDING);
    const int room = width() - 2 * left - (choice_ ? dialog_scaled(CHEVRON_GAP + CHEVRON_WIDTH) : 0);
    const auto shown = fontMetrics().elidedText(text(), Qt::ElideRight, room);
    painter.drawText(QRect(left, 0, room, height()), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, shown);
    if (choice_) draw_chevron(painter, color, left + fontMetrics().horizontalAdvance(shown) + dialog_scaled(CHEVRON_GAP), height() / 2.0);
}

LanguageCombo::LanguageCombo(QWidget *parent) : QComboBox(parent) {
    setObjectName("languageCombo");
    setFont(dashboard_font(14, QFont::DemiBold));
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    setFixedHeight(dialog_scaled(32));
    setMaxVisibleItems(12);
    // The box's own list draws its entries in the font of the box.
    setView(new QListView(this));
    connect(this, &QComboBox::currentTextChanged, this, [this] { updateGeometry(); });
}

void LanguageCombo::apply_palette(const DashboardPalette &palette) {
    palette_ = &palette;
    update();
}

QSize LanguageCombo::sizeHint() const {
    return {fontMetrics().horizontalAdvance(currentText()) + 2 * dialog_scaled(BUTTON_PADDING) + dialog_scaled(CHEVRON_GAP + CHEVRON_WIDTH), dialog_scaled(32)};
}

void LanguageCombo::showPopup() {
    // The list is a window of its own, so it can be wider than the box.
    view()->ensurePolished();
    int longest = 0;
    for (int row = 0; row < count(); ++row) longest = std::max(longest, view()->fontMetrics().horizontalAdvance(itemText(row)));
    view()->setMinimumWidth(std::max(width(), longest + dialog_scaled(56)));
    set_window_rounded_corners(static_cast<quintptr>(view()->window()->winId()), true);
    QComboBox::showPopup();
}

void LanguageCombo::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (isEnabled() && underMouse()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(palette_->hover);
        painter.drawRoundedRect(QRectF(rect()), dialog_scaled(CONTROL_CORNER_RADIUS), dialog_scaled(CONTROL_CORNER_RADIUS));
    }
    const QColor color(palette_->text);
    painter.setPen(color);
    painter.setFont(font());
    const int left = dialog_scaled(BUTTON_PADDING);
    const int room = width() - 2 * left - dialog_scaled(CHEVRON_GAP + CHEVRON_WIDTH);
    const auto shown = fontMetrics().elidedText(currentText(), Qt::ElideRight, room);
    painter.drawText(QRect(left, 0, room, height()), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, shown);
    draw_chevron(painter, color, left + fontMetrics().horizontalAdvance(shown) + dialog_scaled(CHEVRON_GAP), height() / 2.0);
}

namespace {
constexpr double LINE_SPACING_PERCENT = 132;
constexpr int PARAGRAPH_GAP = 6;
}

namespace {
// Plain text laid out with a shorter first line, which neither block nor frame formats can ask for without
// putting characters of their own into the document.
class FirstLineGapLayout : public QAbstractTextDocumentLayout {
public:
    FirstLineGapLayout(QTextDocument *document, int gap) : QAbstractTextDocumentLayout(document), gap_(gap) {}

    void draw(QPainter *painter, const PaintContext &context) override {
        painter->setPen(context.palette.color(QPalette::Text));
        for (auto block = document()->begin(); block.isValid(); block = block.next()) {
            if (context.clip.isValid() && !blockBoundingRect(block).intersects(context.clip)) continue;
            QList<QTextLayout::FormatRange> selections;
            for (const auto &selection : context.selections) {
                const int start = selection.cursor.selectionStart() - block.position(), end = selection.cursor.selectionEnd() - block.position();
                if (start < block.length() && end > std::max(0, start)) selections.append({start, end - start, selection.format});
            }
            const auto *layout = block.layout();
            layout->draw(painter, {}, selections, context.clip);
            // Below -1 the position counts inside the text an input method is composing.
            if (context.cursorPosition < -1 && !layout->preeditAreaText().isEmpty())
                layout->drawCursor(painter, {}, layout->preeditAreaPosition() - (context.cursorPosition + 2));
            else if (block.contains(context.cursorPosition))
                layout->drawCursor(painter, {}, context.cursorPosition - block.position());
        }
    }

    int hitTest(const QPointF &point, Qt::HitTestAccuracy accuracy) const override {
        auto block = document()->begin();
        while (block.next().isValid() && point.y() >= block.next().layout()->position().y()) block = block.next();
        const auto *layout = block.layout();
        if (!layout->lineCount()) return accuracy == Qt::ExactHit ? -1 : block.position();
        const QPointF local = point - layout->position();
        int index = 0;
        while (index + 1 < layout->lineCount() && local.y() >= layout->lineAt(index + 1).y()) ++index;
        const auto line = layout->lineAt(index);
        if (accuracy == Qt::ExactHit && !line.naturalTextRect().contains(local)) return -1;
        return block.position() + line.xToCursor(local.x());
    }

    int pageCount() const override { return 1; }
    QSizeF documentSize() const override { return size_; }
    QRectF frameBoundingRect(QTextFrame *) const override { return {QPointF(), size_}; }
    QRectF blockBoundingRect(const QTextBlock &block) const override {
        if (!block.isValid()) return {};
        const double top = block.layout()->position().y();
        return {0, top, size_.width(), (block.next().isValid() ? block.next().layout()->position().y() : size_.height()) - top};
    }

protected:
    void documentChanged(int, int, int) override {
        const double width = document()->textWidth();
        double bottom = 0;
        for (auto block = document()->begin(); block.isValid(); block = block.next()) {
            const auto format = block.blockFormat();
            const double spacing = format.lineHeightType() == QTextBlockFormat::ProportionalHeight ? format.lineHeight() / 100 : 1;
            auto option = document()->defaultTextOption();
            option.setTextDirection(block.textDirection());
            auto *layout = block.layout();
            layout->setTextOption(option);
            layout->beginLayout();
            double height = 0;
            for (auto line = layout->createLine(); line.isValid(); line = layout->createLine()) {
                const bool first = block == document()->begin() && line.lineNumber() == 0;
                line.setLeadingIncluded(true);
                line.setLineWidth(std::max(1.0, width - (first ? gap_ : 0)));
                line.setPosition({0, height});
                height += line.height() * spacing;
            }
            layout->endLayout();
            layout->setPosition({0, bottom});
            bottom += height + (block.next().isValid() ? format.bottomMargin() : 0);
        }
        const QSizeF size(width, bottom);
        if (size != size_) {
            size_ = size;
            emit documentSizeChanged(size_);
        }
        emit update();
    }

private:
    int gap_;
    QSizeF size_;
};
}

ReadingEdit::ReadingEdit(QWidget *parent) : TextEdit(parent) {
    setAcceptRichText(false);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    document()->setDocumentMargin(0);
    connect(document(), &QTextDocument::contentsChanged, this, &ReadingEdit::space_lines);
    space_lines();
}

void ReadingEdit::space_lines() {
    probe_.reset();
    if (grows_) updateGeometry();
    // Typing keeps the block format; replacing or clearing the whole text drops it.
    auto *doc = document();
    if (doc->firstBlock().blockFormat().lineHeightType() == QTextBlockFormat::ProportionalHeight) return;
    // Spacing is no edit: neither textChanged nor the undo history hears of it.
    const QSignalBlocker blocker(this);
    const bool undo = doc->isUndoRedoEnabled();
    doc->setUndoRedoEnabled(false);
    QTextBlockFormat format;
    format.setLineHeight(LINE_SPACING_PERCENT, QTextBlockFormat::ProportionalHeight);
    format.setBottomMargin(dialog_scaled(PARAGRAPH_GAP));
    QTextCursor cursor(doc);
    cursor.select(QTextCursor::Document);
    cursor.mergeBlockFormat(format);
    doc->setUndoRedoEnabled(undo);
}

int ReadingEdit::text_height(int width) const {
    // The font comes from the style sheet.
    ensurePolished();
    if (!probe_) {
        probe_.reset(document()->clone());
        if (first_line_gap_) probe_->setDocumentLayout(new FirstLineGapLayout(probe_.get(), first_line_gap_));
    }
    probe_->setTextWidth(std::max(1, width));
    return static_cast<int>(std::ceil(probe_->size().height()));
}

int ReadingEdit::line_height() const {
    ensurePolished();
    return static_cast<int>(std::ceil(fontMetrics().height() * LINE_SPACING_PERCENT / 100));
}

void ReadingEdit::set_right_space(int space) {
    right_space_ = space;
    connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, &ReadingEdit::lay_out_right_space, Qt::UniqueConnection);
    lay_out_right_space();
}

void ReadingEdit::lay_out_right_space() {
    const bool scrolls = verticalScrollBar()->maximum() > verticalScrollBar()->minimum();
    const QMargins margins(0, 0, std::max(0, right_space_ - (scrolls ? verticalScrollBar()->sizeHint().width() : 0)), 0);
    if (viewportMargins() != margins) setViewportMargins(margins);
}

void ReadingEdit::set_first_line_gap(int gap) {
    if (first_line_gap_ == gap) return;
    first_line_gap_ = gap;
    probe_.reset();
    document()->setDocumentLayout(new FirstLineGapLayout(document(), gap));
}

void ReadingEdit::grow_with_text() {
    grows_ = true;
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QSizePolicy policy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
}

QSize ReadingEdit::sizeHint() const { return grows_ ? QSize(width(), text_height(width())) : TextEdit::sizeHint(); }

QSize ReadingEdit::minimumSizeHint() const { return grows_ ? QSize(0, line_height()) : QSize(0, 0); }

void ReadingEdit::changeEvent(QEvent *event) {
    TextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
        probe_.reset();
        if (grows_) updateGeometry();
    }
}
}
