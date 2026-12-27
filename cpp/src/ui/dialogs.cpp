#include "ui/dialogs.h"
#include "core/i18n.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/qt_utils.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>

namespace jietuba {
namespace {
QString dialog_tr(const char *text) { return i18n_tr(text, "StandardDialog"); }

std::pair<QString, QString> run_file_dialog(QFileDialog *raw_dialog) {
    // The parent may close while the dialog is open and take the dialog with it.
    QPointer<QFileDialog> dialog(raw_dialog);
    come_forward_for(*dialog);
    const int accepted = exec_dialog(dialog);
    if (!accepted || !dialog) {
        delete dialog.data();
        return {};
    }
    const auto files = dialog->selectedFiles();
    std::pair<QString, QString> result{files.isEmpty() ? QString() : files.front(), dialog->selectedNameFilter()};
    delete dialog.data();
    return result;
}

void prepare_dialog_owner(QDialog *dialog, QWidget *owner = nullptr) {
    QWidget *parent = dialog->parentWidget();
    if (parent) owner = parent;
    // Qt skips tool windows when inferring the transient parent.
    if (owner && (!parent || owner->window()->windowType() == Qt::Tool)) {
        if (auto *owner_handle = owner->window()->windowHandle()) {
            // Create the dialog handle without making its sibling widgets native.
            dialog->createWinId();
            dialog->windowHandle()->setTransientParent(owner_handle);
            // Assigning the owner after creation leaves the dialog in its original z-order band on Windows.
            if (owner_handle->flags().testFlag(Qt::WindowStaysOnTopHint)) set_window_topmost(static_cast<quintptr>(dialog->internalWinId()), true);
        }
    }
}
}

int exec_dialog(QDialog *dialog, QWidget *owner) {
    if (dialog->windowModality() == Qt::NonModal) dialog->setWindowModality(Qt::WindowModal);
    prepare_dialog_owner(dialog, owner);
    return dialog->exec();
}

void open_dialog(QDialog *dialog) {
    // Set first: open() setting it on macOS gives the dialog a system frame.
    if (dialog->windowModality() == Qt::NonModal) dialog->setWindowModality(Qt::WindowModal);
    prepare_dialog_owner(dialog);
    dialog->open();
}

std::pair<QString, QString> get_open_file_name(QWidget *parent, const QString &caption, const QString &directory, const QString &name_filter) {
    auto *dialog = new QFileDialog(parent, caption, directory, name_filter);
    dialog->setFileMode(QFileDialog::ExistingFile);
    return run_file_dialog(dialog);
}

std::pair<QString, QString> get_save_file_name(QWidget *parent, const QString &caption, const QString &directory, const QString &name_filter) {
    auto *dialog = new QFileDialog(parent, caption, directory, name_filter);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    return run_file_dialog(dialog);
}

bool confirm_replace_file(QWidget *parent, const QString &path) {
    const QFileInfo target(path);
    if (!target.exists()) return true;
    return show_confirm_dialog(parent, i18n_tr("Replace File", "SaveImageDialog"), i18n_tr("%1 already exists.\nReplace it?", "SaveImageDialog").arg(target.fileName()));
}

QString get_existing_directory(QWidget *parent, const QString &caption, const QString &directory) {
    auto *dialog = new QFileDialog(parent, caption, directory);
    dialog->setFileMode(QFileDialog::Directory);
    dialog->setOption(QFileDialog::ShowDirsOnly);
    // macOS ends a folder with a slash.
    return QDir::cleanPath(run_file_dialog(dialog).first);
}

StandardDialog::StandardDialog(QWidget *parent, const QString &title, const QString &message) : FrostedFramelessDialog(parent) {
    setWindowTitle(title);
    setObjectName("standardDialog");
    setResizeEnabled(false);
    scale_dialog_font(*this);
    if (windowIcon().isNull()) setWindowIcon(ResourceManager::get_icon_by_name(QString::fromUtf8("托盘.svg")));
    // Only the close button: the title is shown large in the content.
    auto *bar = new FluentTitleBar(this);
    setTitleBar(bar);
    for (QWidget *hidden : {static_cast<QWidget *>(bar->minBtn), static_cast<QWidget *>(bar->maxBtn), static_cast<QWidget *>(bar->iconLabel),
                            static_cast<QWidget *>(bar->titleLabel)})
        hidden->hide();
    bar->setDoubleClickEnabled(false);
    configure_dialog_control(*bar);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    content_ = new QWidget(this);
    content_->setObjectName("standard_dialog_content");
    content_layout_ = new QVBoxLayout(content_);
    content_layout_->setContentsMargins(dialog_scaled(24), dialog_scaled(22), dialog_scaled(24), dialog_scaled(24));
    content_layout_->setSpacing(dialog_scaled(10));
    title_label = new QLabel(title, content_);
    title_label->setObjectName("standard_dialog_title");
    title_label->setTextFormat(Qt::PlainText);
    title_label->setWordWrap(true);
    // Clear of the close button in the corner.
    title_label->setContentsMargins(0, 0, std::max(0, bar->closeBtn->width() - dialog_scaled(24)), 0);
    title_label->setVisible(!title.isEmpty());
    connect(this, &QWidget::windowTitleChanged, title_label, [this](const QString &text) {
        title_label->setText(text);
        title_label->setVisible(!text.isEmpty());
    });
    label = new QLabel(message, content_);
    label->setWordWrap(true);
    content_layout_->addWidget(title_label);
    content_layout_->addWidget(label);
    root->addWidget(content_, 1);
    button_box = new DialogButtonRow(this);
    root->addWidget(button_box);
    const auto apply_theme = [this] {
        const auto &t = ui_tokens(this);
        set_own_style(title_label, QString("color: %1; font: 600 %2px %3; background: transparent;").arg(t.fg).arg(dialog_scaled(20)).arg(FONT_FAMILY));
        set_own_style(label, QString("color: %1; font: %2px %3; background: transparent;").arg(t.fg).arg(dialog_scaled(14)).arg(FONT_FAMILY));
        update();
    };
    apply_theme();
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, apply_theme);
}

QSize StandardDialog::sizeHint() const {
    const int width = std::max(dialog_scaled(440), layout()->minimumSize().width());
    const int height = layout()->hasHeightForWidth() ? layout()->totalHeightForWidth(width) : layout()->sizeHint().height();
    return {width, height};
}

void StandardDialog::paintEvent(QPaintEvent *) { paint_dialog_frame(this, frosted_corner_radius_, content_->geometry(), ui_tokens(this).card); }

QDialog *track_modeless_dialog(QDialog *dialog) {
    // Qt ownership (parent or WA_DeleteOnClose) already keeps the dialog alive.
    return dialog;
}

QVariant show_custom_confirm_dialog(QWidget *parent, const QString &title, const QString &message, const std::vector<DialogButton> &buttons_config) {
    GuardedDialog<StandardDialog> guarded(parent, title, message);
    auto *dialog = guarded.get();
    QVariant rejected;
    for (const auto &cfg : buttons_config)
        if (cfg.role == QDialogButtonBox::RejectRole || cfg.role == QDialogButtonBox::NoRole) {
            rejected = cfg.id;
            break;
        }
    dialog->result_action = rejected;
    for (const auto &cfg : buttons_config) {
        auto *button = dialog->button_box->addButton(cfg.text, cfg.role);
        const auto id = cfg.id;
        QObject::connect(button, &QPushButton::clicked, dialog, [dialog, id] { dialog->result_action = id; });
        if (cfg.role == QDialogButtonBox::RejectRole || cfg.role == QDialogButtonBox::NoRole)
            QObject::connect(button, &QPushButton::clicked, dialog, &QDialog::reject);
        else
            // Accept, yes, destructive and action roles all close the dialog.
            QObject::connect(button, &QPushButton::clicked, dialog, &QDialog::accept);
    }
    exec_dialog(dialog);
    return guarded ? guarded->result_action : rejected;
}

namespace {
// A small dialog in one surface: the message, the answers to pick from if there are several, and a single row with the
// box to tick at the left and Cancel and OK at the right. More answers never change that row.
class QuestionDialog : public StandardDialog {
public:
    QuestionDialog(QWidget *parent, const QString &title, const QString &message, const std::vector<DialogChoice> &choices, const QString &remember_text)
        : StandardDialog(parent, title, message), remember_box(new CheckBox(remember_text, this)) {
        const int side = dialog_scaled(20);
        content_layout()->setContentsMargins(side, dialog_scaled(18), side, 0);
        content_layout()->setSpacing(dialog_scaled(10));
        button_box->layout()->setContentsMargins(side, dialog_scaled(24), side, dialog_scaled(18));
        if (!choices.empty()) {
            choice_box = new ComboBox(this);
            choice_box->setObjectName("question_choices");
            for (const auto &choice : choices) choice_box->addItem(choice.text, choice.id);
            content_layout()->addSpacing(dialog_scaled(2));
            content_layout()->addWidget(choice_box);
        }
        remember_box->setObjectName("remember_answer");
        button_box->setLeading(remember_box);
        auto *ok = button_box->addButton(dialog_tr("OK"), QDialogButtonBox::YesRole);
        connect(ok, &QPushButton::clicked, this, &QDialog::accept);
        connect(button_box->addButton(dialog_tr("Cancel"), QDialogButtonBox::NoRole), &QPushButton::clicked, this, &QDialog::reject);
        configure_dialog_controls(*this);
        const auto apply_theme = [this] {
            const auto &t = ui_tokens(this);
            set_own_style(title_label, QString("color: %1; font: 600 %2px %3; background: transparent;").arg(t.fg).arg(dialog_scaled(16)).arg(FONT_FAMILY));
            set_own_style(label, QString("color: %1; font: %2px %3; background: transparent;").arg(t.fg_muted).arg(dialog_scaled(13)).arg(FONT_FAMILY));
        };
        apply_theme();
        connect(get_ui_theme(), &UIThemeManager::theme_changed, this, apply_theme);
        // The arrow keys change the answer and Enter gives it.
        if (choice_box) choice_box->setFocus();
        else ok->setFocus();
    }
    QSize sizeHint() const override {
        const int width = std::max(dialog_scaled(400), layout()->minimumSize().width());
        return {width, layout()->totalHeightForWidth(width)};
    }
    CheckBox *remember_box;
    ComboBox *choice_box = nullptr;
protected:
    void paintEvent(QPaintEvent *) override { paint_dialog_frame(this, frosted_corner_radius_, rect(), ui_tokens(this).card); }
};

// The names are stored, so they stay as they are.
QString stored_name(RememberedQuestion question) {
    switch (question) {
    case RememberedQuestion::SMALL_PIN: return "small_pin";
    case RememberedQuestion::MANY_PINS: return "many_pins";
    case RememberedQuestion::MANY_FILES: return "many_files";
    case RememberedQuestion::DELETE_CLIPBOARD_ITEM: return "delete_clipboard_item";
    case RememberedQuestion::DROP_INTO_FOLDER: return "drop_into_folder";
    case RememberedQuestion::DISCARD_RECORDING: return "discard_recording";
    }
    return {};
}

// The answer to a question without choices.
const QString YES = "yes";

QString ask_unless_remembered(QWidget *parent, RememberedQuestion question, const QString &title, const QString &message,
                              const std::vector<DialogChoice> &choices, const QString &remember_text) {
    auto *config = get_tool_settings_manager();
    const QString prefix = stored_name(question) + "=";
    for (const auto &entry : config->get_remembered_answers()) {
        if (!entry.startsWith(prefix)) continue;
        const QString answer = entry.mid(prefix.size());
        if (choices.empty() ? answer == YES : std::any_of(choices.begin(), choices.end(), [&answer](const auto &choice) { return choice.id == answer; }))
            return answer;
    }
    GuardedDialog<QuestionDialog> dialog(parent, title, message, choices, remember_text);
    // After a drop the program dragged from is still in front and would get the Enter and Esc meant for the question.
    QTimer::singleShot(0, dialog.get(), [asked = dialog.get()] { bring_forward(asked); });
    if (exec_dialog(dialog.get()) != QDialog::Accepted || !dialog) return {};
    const QString answer = dialog->choice_box ? dialog->choice_box->currentData().toString() : YES;
    if (dialog->remember_box->isChecked()) {
        // Read again: another window may have kept an answer while this one was asking.
        auto entries = config->get_remembered_answers();
        entries.removeIf([&prefix](const QString &entry) { return entry.startsWith(prefix); });
        config->set_remembered_answers(entries << prefix + answer);
    }
    return answer;
}
}

bool confirm_unless_remembered(QWidget *parent, RememberedQuestion question, const QString &title, const QString &message) {
    return !ask_unless_remembered(parent, question, title, message, {}, dialog_tr("Don't ask again")).isEmpty();
}

QString choose_unless_remembered(QWidget *parent, RememberedQuestion question, const QString &title, const QString &message,
                                 const std::vector<DialogChoice> &choices) {
    return ask_unless_remembered(parent, question, title, message, choices, dialog_tr("Remember my choice"));
}

bool has_remembered_answers() { return !get_tool_settings_manager()->get_remembered_answers().isEmpty(); }

void forget_remembered_answers() { get_tool_settings_manager()->set_remembered_answers({}); }

bool show_confirm_dialog(QWidget *parent, const QString &title, const QString &message) {
    const std::vector<DialogButton> config = {
        {true, dialog_tr("Yes"), QDialogButtonBox::YesRole},
        {false, dialog_tr("No"), QDialogButtonBox::NoRole},
    };
    const auto result = show_custom_confirm_dialog(parent, title, message, config);
    return result.metaType().id() == QMetaType::Bool && result.toBool();
}

std::pair<bool, bool> show_confirm_checkbox_dialog(QWidget *parent, const QString &title, const QString &message, const QString &checkbox_text, bool checkbox_checked) {
    GuardedDialog<StandardDialog> guarded(parent, title, message);
    auto *dialog = guarded.get();
    auto *checkbox = new CheckBox(checkbox_text, dialog);
    checkbox->setChecked(checkbox_checked);
    configure_dialog_control(*checkbox);
    dialog->content_layout()->addWidget(checkbox);
    auto *yes_button = dialog->button_box->addButton(dialog_tr("Yes"), QDialogButtonBox::YesRole);
    auto *no_button = dialog->button_box->addButton(dialog_tr("No"), QDialogButtonBox::NoRole);
    QObject::connect(yes_button, &QPushButton::clicked, dialog, &QDialog::accept);
    QObject::connect(no_button, &QPushButton::clicked, dialog, &QDialog::reject);
    const bool confirmed = exec_dialog(dialog) == QDialog::Accepted;
    if (!guarded) return {false, checkbox_checked};
    return {confirmed, checkbox->isChecked()};
}

void show_info_dialog(QWidget *parent, const QString &title, const QString &message) {
    show_custom_confirm_dialog(parent, title, message, {{"ok", dialog_tr("OK"), QDialogButtonBox::AcceptRole}});
}

void show_warning_dialog(QWidget *parent, const QString &title, const QString &message) {
    show_custom_confirm_dialog(parent, title, message, {{"ok", dialog_tr("OK"), QDialogButtonBox::AcceptRole}});
}

namespace {
QScrollArea *make_scroll(QDialog *dialog) {
    auto *scroll = new QScrollArea(dialog);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QScrollArea::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setStyleSheet("QScrollArea { border: none; background: transparent; } QScrollArea > QWidget > QWidget { background: transparent; }" +
                          scrollbar_qss(dialog));
    return scroll;
}

// Long text below the title, readable and selectable.
QLabel *body_text(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    set_own_style(label, QString("color: %1; font: %2px %3; background: transparent;").arg(ui_tokens(parent).fg).arg(dialog_scaled(14)).arg(FONT_FAMILY));
    return label;
}
}

void show_text_dialog(QWidget *parent, const QString &title, const QString &content) {
    GuardedDialog<StandardDialog> guarded(parent, title, "");
    auto *dialog = guarded.get();
    dialog->resize(dialog_scaled(620), dialog_scaled(430));
    dialog->setResizeEnabled(true);
    dialog->label->hide();
    auto *scroll = make_scroll(dialog);
    auto *content_widget = new QWidget(scroll);
    auto *content_layout = new QVBoxLayout(content_widget);
    content_layout->setContentsMargins(0, 0, 0, 0);
    content_layout->addWidget(body_text(content, content_widget));
    content_layout->addStretch(1);
    scroll->setWidget(content_widget);
    dialog->content_layout()->addWidget(scroll, 1);
    auto *ok_button = dialog->button_box->addButton(dialog_tr("OK"), QDialogButtonBox::AcceptRole);
    QObject::connect(ok_button, &QPushButton::clicked, dialog, &QDialog::accept);
    exec_dialog(dialog);
}

void show_update_dialog(QWidget *parent, const QString &title, const QString &content, const QString &download_caption,
                        const QString &download_url, const QString &download_button_text) {
    GuardedDialog<StandardDialog> guarded(parent, title, "");
    auto *dialog = guarded.get();
    dialog->resize(dialog_scaled(660), dialog_scaled(480));
    dialog->setResizeEnabled(true);
    dialog->label->hide();
    auto *scroll = make_scroll(dialog);
    auto *content_widget = new QWidget(scroll);
    auto *content_layout = new QVBoxLayout(content_widget);
    content_layout->setContentsMargins(0, 0, 0, 0);
    content_layout->setSpacing(dialog_scaled(8));
    auto *content_label = body_text(content, content_widget);
    content_label->setTextFormat(Qt::PlainText);
    content_layout->addWidget(content_label);
    auto *download_label = new QLabel(download_caption, content_widget);
    set_own_style(download_label, QString("color: %1; font: 600 %2px %3; background: transparent;").arg(ui_tokens(dialog).fg).arg(dialog_scaled(14)).arg(FONT_FAMILY));
    content_layout->addWidget(download_label);
    const auto escaped_url = download_url.toHtmlEscaped().replace('\'', "&#x27;");
    auto *link_label = new QLabel(QString("<a href=\"%1\">%1</a>").arg(escaped_url), content_widget);
    link_label->setTextInteractionFlags(Qt::TextBrowserInteraction);
    link_label->setOpenExternalLinks(true);
    link_label->setWordWrap(true);
    content_layout->addWidget(link_label);
    content_layout->addStretch(1);
    scroll->setWidget(content_widget);
    dialog->content_layout()->addWidget(scroll, 1);
    auto *download_button = dialog->button_box->addButton(download_button_text, QDialogButtonBox::AcceptRole);
    QObject::connect(download_button, &QPushButton::clicked, dialog, [download_url] { QDesktopServices::openUrl(QUrl(download_url)); });
    QObject::connect(download_button, &QPushButton::clicked, dialog, &QDialog::accept);
    auto *ok_button = dialog->button_box->addButton(dialog_tr("OK"), QDialogButtonBox::RejectRole);
    QObject::connect(ok_button, &QPushButton::clicked, dialog, &QDialog::accept);
    exec_dialog(dialog);
}

QDialog *show_modeless_warning_dialog(QWidget *parent, const QString &title, const QString &message, bool single_line,
                                      const QString &action_text, std::function<void()> action) {
    auto *dialog = new StandardDialog(parent, title, message);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setAttribute(Qt::WA_ShowWithoutActivating, true);
    if (!action_text.isEmpty()) {
        auto *action_button = dialog->button_box->addButton(action_text, QDialogButtonBox::AcceptRole);
        QObject::connect(action_button, &QPushButton::clicked, dialog, [dialog, action = std::move(action)] {
            dialog->accept();
            QTimer::singleShot(0, [action] {
                if (action) action();
            });
        });
    }
    auto *ok_button = action_text.isEmpty() ? dialog->button_box->addButton(dialog_tr("OK"), QDialogButtonBox::AcceptRole)
                                            : dialog->button_box->addButton(dialog_tr("Cancel"), QDialogButtonBox::RejectRole);
    QObject::connect(ok_button, &QPushButton::clicked, dialog, &QDialog::accept);
    if (single_line) {
        // Paths stay on one line; beyond the screen width they scroll and can still be copied.
        dialog->label->hide();
        auto *path_field = new LineEdit(dialog, false);
        path_field->setText(message);
        path_field->setReadOnly(true);
        path_field->setFrame(false);
        path_field->setFocusPolicy(Qt::ClickFocus);
        set_own_style(path_field, QString("background: transparent; border: none; padding: 0; color: %1; font: %2px %3;")
                                      .arg(ui_tokens(dialog).fg).arg(dialog_scaled(14)).arg(FONT_FAMILY));
        path_field->setCursorPosition(0);
        dialog->content_layout()->addWidget(path_field);
        path_field->ensurePolished();
        int width = std::max(dialog->sizeHint().width(), path_field->fontMetrics().horizontalAdvance(message) + dialog_scaled(56));
        if (auto *screen = dialog->screen()) width = std::min(width, screen->availableGeometry().width() - dialog_scaled(40));
        dialog->resize(width, dialog->sizeHint().height());
        ok_button->setFocus();
    }
    track_modeless_dialog(dialog);
    prepare_dialog_owner(dialog);
    dialog->show();
    return dialog;
}

void show_error_dialog(QWidget *parent, const QString &title, const QString &message) {
    show_custom_confirm_dialog(parent, title, message, {{"ok", dialog_tr("OK"), QDialogButtonBox::AcceptRole}});
}
}
