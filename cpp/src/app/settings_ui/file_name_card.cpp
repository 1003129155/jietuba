#include "app/settings_ui/file_name_card.h"
#include "ui/settings_components.h"
#include "app/settings_ui/dialog.h"
#include "core/qt_utils.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/text_context_menu.h"
#include "ui/fluent_lite/theme.h"
#include <QEvent>
#include <QMenu>
#include <QPainter>

namespace jietuba {
namespace {
constexpr int BUTTON_WIDTH = 28;
constexpr int BUTTON_HEIGHT = 22;
constexpr int BUTTON_INSET = 5;

// The "{ }" at the right end of the field.
class InsertButton : public QAbstractButton {
public:
    explicit InsertButton(QWidget *parent) : QAbstractButton(parent) {
        setText("{ }");
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::TabFocus);
        setFixedSize(dialog_scaled(BUTTON_WIDTH), dialog_scaled(BUTTON_HEIGHT));
        connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { update(); });
    }
protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(css_color(t.accent_soft));
        painter.drawRoundedRect(rect(), dialog_scaled(CARD_RADIUS), dialog_scaled(CARD_RADIUS));
        QFont font;
        font.setFamilies(FONT_FAMILIES());
        font.setPixelSize(dialog_scaled(12));
        font.setWeight(QFont::DemiBold);
        painter.setFont(font);
        painter.setPen(css_color(underMouse() || hasFocus() ? t.accent : t.fg_muted));
        painter.drawText(rect(), Qt::AlignCenter, text());
    }
    void enterEvent(QEnterEvent *event) override {
        QAbstractButton::enterEvent(event);
        update();
    }
    void leaveEvent(QEvent *event) override {
        QAbstractButton::leaveEvent(event);
        update();
    }
};
}

static IconSource icon_of(file_names::Kind kind) {
    switch (kind) {
    case file_names::Screenshot: return FluentIcon::Camera;
    case file_names::LongScreenshot: return icon_ref(QString::fromUtf8("长截图.svg"));
    case file_names::Pin: return FluentIcon::Pin;
    case file_names::Collage: return icon_ref("collage.svg");
    case file_names::Gif: return icon_ref("gif.svg");
    case file_names::Video: return icon_ref("clipboard_file_video.svg");
    case file_names::Recognition: return icon_ref(QString::fromUtf8("文字识别.svg"));
    case file_names::ClipboardExport: return FluentIcon::Paste;
    case file_names::OriginalSuffix: return FluentIcon::History;
    }
    return FluentIcon::Document;
}

FileNameCard::FileNameCard(file_names::Kind kind, const QString &title, QWidget *parent)
    : SettingCard(icon_of(kind), title, " ", parent), edit(new LineEdit(controlContainer)), kind_(kind) {
    contentLabel->setWordWrap(false);
    contentLabel->setTextFormat(Qt::PlainText);
    contentLabel->installEventFilter(this);
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { show_text(text_, problem_); });
    edit->setAccessibleName(title);
    edit->setPlaceholderText(file_names::defaults().at(kind));
    edit->setMinimumWidth(dialog_scaled(WIDE_CONTROL_COLUMN_MAX));
    setControlColumnMax(WIDE_CONTROL_COLUMN_MAX);
    addControl(edit);
    if (kind == file_names::OriginalSuffix) return;
    insert_button = new InsertButton(edit);
    insert_button->setAccessibleName(settings_tr("Insert Variable"));
    insert_button->setToolTip(insert_button->accessibleName());
    edit->setTextMargins(0, 0, dialog_scaled(BUTTON_WIDTH), 0);
    edit->installEventFilter(this);
    connect(insert_button, &QAbstractButton::clicked, this, &FileNameCard::show_variables);
}

QString FileNameCard::rule() const { return edit->text().isEmpty() ? edit->placeholderText() : edit->text(); }

void FileNameCard::setRule(const QString &rule) {
    if (edit->text() == rule) return;
    edit->setText(rule);
    // A rule longer than the field shows its start.
    edit->setCursorPosition(0);
}

bool FileNameCard::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::Resize) {
        if (watched == contentLabel) elide();
        else if (watched == edit) insert_button->move(edit->width() - insert_button->width() - dialog_scaled(BUTTON_INSET), (edit->height() - insert_button->height()) / 2);
    }
    return SettingCard::eventFilter(watched, event);
}

void FileNameCard::show_text(const QString &text, bool problem) {
    text_ = text;
    problem_ = problem;
    const auto &t = ui_tokens(this);
    set_own_style(contentLabel, QString("background: transparent; color: %1; font: %2px %3;").arg(problem ? t.danger : t.fg_muted).arg(dialog_scaled(12)).arg(FONT_FAMILY));
    edit->setAccessibleDescription(text);
    contentLabel->setToolTip(text);
    elide();
}

void FileNameCard::elide() { contentLabel->setText(contentLabel->fontMetrics().elidedText(text_, Qt::ElideMiddle, contentLabel->contentsRect().width())); }

void FileNameCard::show_variables() {
    // Without the cursor in the field the variable goes at the end.
    if (!edit->hasFocus()) edit->end(false);
    std::vector<std::pair<const char *, const char *>> variables{{"Date and Time", "{time}"}, {"Milliseconds", "{ms}"}};
    if (kind_ == file_names::LongScreenshot) variables.emplace_back("Scroll Direction", "{direction}");
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    for (const auto &[label, variable] : variables)
        connect(menu->addAction(settings_tr(label) + "\t" + variable), &QAction::triggered, edit, [this, variable = QString(variable)] {
            edit->insert(variable);
            edit->setFocus();
        });
    style_popup_menu(menu, ui_tokens(this));
    QFont font = menu->font();
    font.setPixelSize(dialog_scaled(14));
    menu->setFont(font);
    menu->popup(insert_button->mapToGlobal(QPoint(insert_button->width() - menu->sizeHint().width(), insert_button->height() + dialog_scaled(6))));
}
}
