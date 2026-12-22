#include "collage/collage_card.h"
#include "collage/collage_action_bar.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QVBoxLayout>

namespace jietuba {
namespace {
constexpr int CARD_WIDTH = 440;
constexpr int CARD_MARGIN = 24;

// 卡片背景：不透明，跟弹出层同色。
class CardBackdrop : public QWidget {
public:
    using QWidget::QWidget;
protected:
    void paintEvent(QPaintEvent *) override {
        const auto &t = ui_tokens(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(css_color(t.card_border), 1.0));
        painter.setBrush(css_color(t.popup_background));
        const int radius = dialog_scaled(8);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    }
};
}

CollageCard *CollageCard::show_in(QWidget *window, const QString &title, const QString &message, const QList<ButtonSpec> &buttons,
                                  const QString &remember_text, int cancel_index, QWidget *content) {
    auto *card = new CollageCard(window, title, message, buttons, remember_text, cancel_index, content);
    card->show();
    card->raise();
    card->setFocus();
    return card;
}

CollageCard::CollageCard(QWidget *window, const QString &title, const QString &message, const QList<ButtonSpec> &buttons,
                         const QString &remember_text, int cancel_index, QWidget *content)
    : QWidget(window), specs_(buttons), cancel_index_(cancel_index) {
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_DeleteOnClose, true);
    window->installEventFilter(this);
    card_ = new CardBackdrop(this);
    auto *layout = new QVBoxLayout(card_);
    layout->setContentsMargins(dialog_scaled(24), dialog_scaled(22), dialog_scaled(24), dialog_scaled(20));
    layout->setSpacing(dialog_scaled(10));

    auto *title_label = new QLabel(title, card_);
    QFont title_font = title_label->font();
    title_font.setPixelSize(dialog_scaled(18));
    title_font.setBold(true);
    title_label->setFont(title_font);
    title_label->setWordWrap(true);
    layout->addWidget(title_label);

    auto *message_label = new BodyLabel(message, card_);
    message_label->setWordWrap(true);
    layout->addWidget(message_label);
    message_label->setVisible(!message.isEmpty());
    if (content) {
        content->setParent(card_);
        layout->addWidget(content);
    }

    if (!remember_text.isEmpty()) {
        remember_ = new CheckBox(remember_text, card_);
        layout->addSpacing(dialog_scaled(4));
        layout->addWidget(remember_);
    }

    auto *row = new QHBoxLayout;
    row->setSpacing(dialog_scaled(8));
    row->addStretch();
    for (int i = 0; i < specs_.size(); ++i) {
        PushButton *button = specs_[i].primary ? new CollagePrimaryButton(specs_[i].text, card_) : new PushButton(specs_[i].text, card_);
        button->setMinimumWidth(dialog_scaled(84));
        connect(button, &QPushButton::clicked, this, [this, i] { trigger(i); });
        buttons_.append(button);
        row->addWidget(button);
    }
    layout->addSpacing(dialog_scaled(6));
    layout->addLayout(row);
    configure_dialog_controls(*this);
    fit();
}

void CollageCard::fit() {
    if (!parentWidget()) return;
    setGeometry(parentWidget()->rect());
    const int available = parentWidget()->width() - 2 * dialog_scaled(CARD_MARGIN);
    const int width = std::max(dialog_scaled(240), std::min(dialog_scaled(CARD_WIDTH), available));
    card_->setFixedWidth(width);
    card_->layout()->activate();
    card_->resize(width, std::max(card_->layout()->totalHeightForWidth(width), card_->sizeHint().height()));
    card_->move((this->width() - card_->width()) / 2, std::max(dialog_scaled(CARD_MARGIN), (this->height() - card_->height()) / 3));
}

void CollageCard::trigger(int index) {
    if (closing_ || index < 0 || index >= specs_.size()) return;
    closing_ = true;
    const bool remember = remember_ && remember_->isChecked();
    // 先收起卡片再运行动作：动作可能弹出下一张卡片或关闭整个窗口。
    hide();
    const auto action = specs_[index].action;
    deleteLater();
    if (action) action(remember);
}

void CollageCard::dismiss() {
    if (closing_) return;
    closing_ = true;
    hide();
    deleteLater();
}

void CollageCard::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    QColor scrim(Qt::black);
    scrim.setAlpha(ui_tokens(this).is_dark() ? 140 : 90);
    painter.fillRect(rect(), scrim);
}

void CollageCard::mousePressEvent(QMouseEvent *event) {
    // 点卡片外面等于取消；卡片里的点击由子控件接走。
    if (!card_->geometry().contains(event->pos())) trigger(cancel_index_);
    event->accept();
}

void CollageCard::keyPressEvent(QKeyEvent *event) {
    switch (event->key()) {
    case Qt::Key_Escape: trigger(cancel_index_); return;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        for (int i = 0; i < specs_.size(); ++i)
            if (specs_[i].primary) {
                trigger(i);
                return;
            }
        break;
    default: break;
    }
    QWidget::keyPressEvent(event);
}

bool CollageCard::eventFilter(QObject *watched, QEvent *event) {
    if (watched == parentWidget() && event->type() == QEvent::Resize) fit();
    return QWidget::eventFilter(watched, event);
}
}
