#pragma once
#include <QList>
#include <QString>
#include <QWidget>
#include <functional>

namespace jietuba {
class CheckBox;
class PushButton;

// 窗口里的确认卡片：盖住整个窗口、居中一张卡，不开新窗口也不另起事件循环，窗口关闭时一起销毁。
class CollageCard : public QWidget {
    Q_OBJECT
public:
    struct ButtonSpec {
        QString text;
        bool primary = false;
        // 参数是「不再询问」是否打了勾；没有该复选框时恒为 false。
        std::function<void(bool remember)> action;
    };
    // cancel_index 是 Esc 和点卡片外面时触发的按钮。content 放在文字和按钮之间，归卡片所有，按钮动作运行时仍然有效。
    static CollageCard *show_in(QWidget *window, const QString &title, const QString &message, const QList<ButtonSpec> &buttons,
                                const QString &remember_text = {}, int cancel_index = 0, QWidget *content = nullptr);
    QList<PushButton *> buttons() const { return buttons_; }
    CheckBox *remember_check() const { return remember_; }
    QWidget *card() const { return card_; }
    // 与点按钮相同：先运行动作，再关闭卡片。
    void trigger(int index);
    // 不运行任何动作，直接收起。
    void dismiss();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    CollageCard(QWidget *window, const QString &title, const QString &message, const QList<ButtonSpec> &buttons, const QString &remember_text,
                int cancel_index, QWidget *content);
    void fit();
    QList<ButtonSpec> specs_;
    QList<PushButton *> buttons_;
    CheckBox *remember_ = nullptr;
    QWidget *card_ = nullptr;
    int cancel_index_;
    bool closing_ = false;
};
}
