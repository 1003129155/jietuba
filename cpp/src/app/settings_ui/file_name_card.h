#pragma once
#include "core/file_names.h"
#include "ui/fluent_lite/cards.h"

namespace jietuba {
class LineEdit;

// A row with one file name rule: typed in the field, where a button inserts a variable. The description shows
// the name a file would get, or what is wrong with the rule.
class FileNameCard : public SettingCard {
    Q_OBJECT
public:
    FileNameCard(file_names::Kind kind, const QString &title, QWidget *parent = nullptr);
    file_names::Kind kind() const { return kind_; }
    // What is typed, or the default rule while nothing is.
    QString rule() const;
    void setRule(const QString &rule);
    void setExample(const QString &file_name) { show_text(file_name, false); }
    void setProblem(const QString &problem) { show_text(problem, true); }
    LineEdit *edit;
    // Null for a rule that takes no variables.
    QAbstractButton *insert_button = nullptr;
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    void show_text(const QString &text, bool problem);
    // One line whatever its length, so that typing never changes the row's height.
    void elide();
    void show_variables();
    file_names::Kind kind_;
    QString text_;
    bool problem_ = false;
};
}
