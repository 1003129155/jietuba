#include "translation/setup_prompt.h"
#include "core/i18n.h"
#include "ui/dialogs.h"
#include <QPushButton>
#include <QTimer>

namespace jietuba {
namespace {
QString setup_tr(const char *text) { return i18n_tr(text, "OverlayTranslation"); }

std::function<void()> &opener() {
    static std::function<void()> instance;
    return instance;
}
}

void set_translation_settings_opener(std::function<void()> value) { opener() = std::move(value); }

void open_translation_settings() {
    if (opener()) opener()();
}

QDialog *ask_to_set_up_translation(QWidget *parent, std::function<void()> leaving) {
    auto *dialog = new StandardDialog(parent, setup_tr("Translation"), setup_tr("The translation engine is not set up yet. Set it up in Settings, then translate again."));
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    auto *open = dialog->button_box->addButton(setup_tr("Open Settings"), QDialogButtonBox::AcceptRole);
    auto *cancel = dialog->button_box->addButton(setup_tr("Cancel"), QDialogButtonBox::RejectRole);
    QObject::connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    QObject::connect(open, &QPushButton::clicked, dialog, [dialog, leaving = std::move(leaving)] {
        dialog->accept();
        // Not from inside the dialog: leaving may close the window it belongs to.
        QTimer::singleShot(0, [leaving] {
            if (leaving) leaving();
            open_translation_settings();
        });
    });
    open_dialog(dialog);
    open->setFocus();
    return dialog;
}
}
