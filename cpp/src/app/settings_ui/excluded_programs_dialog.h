#pragma once
#include "ui/fluent_lite/fluent_dialog.h"
#include <QStringList>

class QLabel;
class QLineEdit;
class QPushButton;
class QVBoxLayout;
namespace jietuba {
// The programs control detection selects only by window: one row each with a remove button, and a
// field that adds a program by file name. The dialog only edits; the caller saves the list.
class ExcludedProgramsDialog : public FluentDialog {
    Q_OBJECT
public:
    explicit ExcludedProgramsDialog(const QStringList &programs, QWidget *parent = nullptr);
    QStringList programs() const { return programs_; }
    // The file name a typed name or path stands for: the part after the last separator, with .exe
    // added when it has no extension. Empty when nothing is left.
    static QString program_name(const QString &text);
private:
    void add_row(const QString &program);
    void add_typed();
    void refresh();
    QStringList programs_;
    QVBoxLayout *rows_layout_;
    QLabel *empty_;
    QLineEdit *edit_;
    QPushButton *add_;
};
}
