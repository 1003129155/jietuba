#pragma once
#include "ui/fluent_lite/fluent_dialog.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPointer>
#include <QString>
#include <QVariant>
#include <functional>
#include <utility>
#include <vector>

namespace jietuba {
// Runs dialog modally, blocking only its own window so the capture overlay and
// other top-levels stay usable. exec() would otherwise default to application
// modality. owner gives a parentless dialog a window to belong to.
int exec_dialog(QDialog *dialog, QWidget *owner = nullptr);
// Opens a window-modal dialog and returns immediately.
void open_dialog(QDialog *dialog);

// Holds a dialog run with a parent. A window that closes while its dialog runs (a capture,
// a pin) deletes the dialog with its other children, so the dialog cannot live on the stack
// and is read only while it still exists.
template <class Dialog>
class GuardedDialog {
public:
    template <class... Args>
    explicit GuardedDialog(Args &&...args) : dialog_(new Dialog(std::forward<Args>(args)...)) {}
    ~GuardedDialog() { delete dialog_.data(); }
    GuardedDialog(const GuardedDialog &) = delete;
    GuardedDialog &operator=(const GuardedDialog &) = delete;
    Dialog *get() const { return dialog_.data(); }
    Dialog *operator->() const { return dialog_.data(); }
    // False once the parent has deleted the dialog.
    explicit operator bool() const { return !dialog_.isNull(); }
private:
    QPointer<Dialog> dialog_;
};

// (path, selected filter); the path is empty when cancelled.
std::pair<QString, QString> get_open_file_name(QWidget *parent, const QString &caption = {}, const QString &directory = {}, const QString &name_filter = {});
std::pair<QString, QString> get_save_file_name(QWidget *parent, const QString &caption = {}, const QString &directory = {}, const QString &name_filter = {});
// Asks before replacing the file at path when there is one: a save dialog has checked only the name as typed,
// not with an extension added afterwards.
bool confirm_replace_file(QWidget *parent, const QString &path);
QString get_existing_directory(QWidget *parent, const QString &caption = {}, const QString &directory = {});

// Replacement for QMessageBox that neither steals global focus nor stays on top
// of unrelated windows. Drawn like a WinUI content dialog: the title large at the top
// left, the message below it and the buttons sharing a footer on the window background.
class StandardDialog : public FrostedFramelessDialog {
    Q_OBJECT
public:
    StandardDialog(QWidget *parent, const QString &title, const QString &message);
    // The title, the message and whatever a caller adds below them.
    QVBoxLayout *content_layout() const { return content_layout_; }
    QSize sizeHint() const override;
    QLabel *title_label;
    QLabel *label;
    DialogButtonRow *button_box;
    QVariant result_action;
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    QWidget *content_;
    QVBoxLayout *content_layout_;
};

QDialog *track_modeless_dialog(QDialog *dialog);

struct DialogButton {
    QVariant id;
    QString text;
    QDialogButtonBox::ButtonRole role;
};
// Returns the id of the clicked button (the reject-role id when closed).
QVariant show_custom_confirm_dialog(QWidget *parent, const QString &title, const QString &message, const std::vector<DialogButton> &buttons_config);
bool show_confirm_dialog(QWidget *parent, const QString &title, const QString &message);

// The questions that can be answered for good: their dialog has a "don't ask again" box, and once it is ticked the
// answer is kept in the settings and given without asking. Only for repeated questions where a wrong
// answer costs little; any other is always asked.
enum class RememberedQuestion { SMALL_PIN, MANY_PINS, MANY_FILES, DELETE_CLIPBOARD_ITEM, DROP_INTO_FOLDER, DISCARD_RECORDING };
// False when cancelled, which is not kept: the action would then do nothing without a word.
bool confirm_unless_remembered(QWidget *parent, RememberedQuestion question, const QString &title, const QString &message);
struct DialogChoice {
    QString id;
    QString text;
};
// The id of the answer picked from a list, which starts on the first; empty when cancelled, which is not kept.
QString choose_unless_remembered(QWidget *parent, RememberedQuestion question, const QString &title, const QString &message,
                                 const std::vector<DialogChoice> &choices);
bool has_remembered_answers();
// Every question is asked again.
void forget_remembered_answers();

// (confirmed, checkbox checked)
std::pair<bool, bool> show_confirm_checkbox_dialog(QWidget *parent, const QString &title, const QString &message, const QString &checkbox_text,
                                                   bool checkbox_checked = false);
void show_info_dialog(QWidget *parent, const QString &title, const QString &message);
void show_warning_dialog(QWidget *parent, const QString &title, const QString &message);
void show_text_dialog(QWidget *parent, const QString &title, const QString &content);
void show_update_dialog(QWidget *parent, const QString &title, const QString &content, const QString &download_caption,
                        const QString &download_url, const QString &download_button_text);
// For flows such as capture that must not block; single_line shows the message
// in a scrollable read-only field (paths). action_text adds a primary button that closes the
// dialog and then runs action, outside the dialog, so it may close the owner; OK becomes Cancel.
QDialog *show_modeless_warning_dialog(QWidget *parent, const QString &title, const QString &message, bool single_line = false,
                                      const QString &action_text = {}, std::function<void()> action = {});
void show_error_dialog(QWidget *parent, const QString &title, const QString &message);
}
