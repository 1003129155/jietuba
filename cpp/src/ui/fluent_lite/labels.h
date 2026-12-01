#pragma once
#include <QLabel>
#include <array>

namespace jietuba {
class BodyLabel : public QLabel {
    Q_OBJECT
public:
    explicit BodyLabel(const QString &text = {}, QWidget *parent = nullptr);
    explicit BodyLabel(QWidget *parent) : BodyLabel(QString(), parent) {}
    Q_INVOKABLE void _apply_theme();
};

class CaptionLabel : public QLabel {
    Q_OBJECT
public:
    explicit CaptionLabel(const QString &text = {}, QWidget *parent = nullptr);
    explicit CaptionLabel(QWidget *parent) : CaptionLabel(QString(), parent) {}
    Q_INVOKABLE void _apply_theme();
    // Qt breaks the text into lines again at every query, and one layout pass asks several times.
    int heightForWidth(int width) const override;
protected:
    void changeEvent(QEvent *event) override;
private:
    struct Measured {
        QString text;
        int width = -1;
        int height = 0;
        bool wraps = false;
    };
    mutable std::array<Measured, 2> measured_;
    mutable size_t next_ = 0;
};
}
