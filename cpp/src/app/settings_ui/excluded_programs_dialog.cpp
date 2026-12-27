#include "app/settings_ui/excluded_programs_dialog.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/theme.h"
#include <QFileInfo>
#include <QHBoxLayout>
#include <QPointer>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace jietuba {
namespace {
QString text(const char *s) { return i18n_tr(s, "ExcludedProgramsDialog"); }
}

QString ExcludedProgramsDialog::program_name(const QString &typed) {
    QString name = typed.trimmed();
    name = name.mid(std::max(name.lastIndexOf('\\'), name.lastIndexOf('/')) + 1).trimmed();
#ifndef Q_OS_MACOS
    if (!name.isEmpty() && QFileInfo(name).suffix().isEmpty()) name += ".exe";
#endif
    return name;
}

ExcludedProgramsDialog::ExcludedProgramsDialog(const QStringList &programs, QWidget *parent) : FluentDialog(parent) {
    setObjectName("excluded_programs_dialog");
    setWindowTitle(text("Excluded Programs"));
    auto *scroll = new QScrollArea(body());
    scroll->setObjectName("excluded_programs_scroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidgetResizable(true);
    scroll->setStyleSheet("QScrollArea { background: transparent; border: none; } QScrollArea > QWidget > QWidget { background: transparent; }" +
                          scrollbar_qss(this));
    auto *rows = new QWidget(scroll);
    rows_layout_ = new QVBoxLayout(rows);
    rows_layout_->setContentsMargins(0, 0, 0, 0);
    rows_layout_->setSpacing(dialog_scaled(4));
    empty_ = new CaptionLabel(text("No programs yet."), rows);
    empty_->setObjectName("excluded_programs_empty");
    empty_->setAlignment(Qt::AlignCenter);
    rows_layout_->addWidget(empty_, 1);
    rows_layout_->addStretch(0);
    scroll->setWidget(rows);
    bodyLayout()->addWidget(scroll, 1);

    // Typing a name, or picking the program file.
    auto *entry = new QWidget(body());
    auto *entry_layout = new QHBoxLayout(entry);
    entry_layout->setContentsMargins(0, dialog_scaled(8), 0, 0);
    entry_layout->setSpacing(dialog_scaled(8));
    edit_ = new LineEdit(entry);
    edit_->setObjectName("excluded_program_edit");
    QString example = text("Program file name, such as app.exe");
#ifdef Q_OS_MACOS
    example.replace("app.exe", "Safari");
#endif
    edit_->setPlaceholderText(example);
    edit_->setAccessibleName(example);
    entry_layout->addWidget(edit_, 1);
    auto *browse = new PushButton(text("Browse..."), entry);
    browse->setObjectName("excluded_program_browse");
    browse->setAutoDefault(false);
    entry_layout->addWidget(browse);
    add_ = new PushButton(text("Add"), entry);
    add_->setObjectName("excluded_program_add");
    // Enter adds the typed program rather than closing the dialog.
    add_->setDefault(true);
    entry_layout->addWidget(add_);
    bodyLayout()->addWidget(entry);
    connect(edit_, &QLineEdit::textChanged, this, [this] { refresh(); });
    connect(add_, &QPushButton::clicked, this, [this] { add_typed(); });
    connect(browse, &QPushButton::clicked, this, [this] {
#ifdef Q_OS_MACOS
        const auto [path, filter] = get_open_file_name(this, text("Choose a Program"), "/Applications", text("Programs (*.exe)").replace("*.exe", "*.app"));
        if (path.isEmpty()) return;
        // Programs are told apart by the name of their executable, not of the bundle.
        const QString executable = path.endsWith(".app") ? QSettings(path + "/Contents/Info.plist", QSettings::NativeFormat).value("CFBundleExecutable").toString() : QString();
        edit_->setText(executable.isEmpty() ? QFileInfo(path).fileName() : executable);
#else
        const auto [path, filter] = get_open_file_name(this, text("Choose a Program"), {}, text("Programs (*.exe)"));
        if (path.isEmpty()) return;
        edit_->setText(QFileInfo(path).fileName());
#endif
        add_typed();
    });

    auto *ok = new PrimaryPushButton(text("OK"), this);
    ok->setObjectName("excluded_programs_ok");
    ok->setAutoDefault(false);
    connect(ok, &QPushButton::clicked, this, &QDialog::accept);
    auto *cancel = new PushButton(text("Cancel"), this);
    cancel->setAutoDefault(false);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    setFooterButtons({}, {ok, cancel});

    for (const auto &program : programs)
        if (!program.trimmed().isEmpty() && !programs_.contains(program.trimmed(), Qt::CaseInsensitive)) add_row(program.trimmed());
    finish_controls();
    // A fixed size: adding or removing a program scrolls the list instead of resizing the window.
    const auto available = screen()->availableGeometry().size() - QSize(dialog_scaled(40), dialog_scaled(60));
    setMinimumWidth(std::min(dialog_scaled(400), available.width()));
    resize(std::min(dialog_scaled(480), available.width()), std::min(dialog_scaled(440), available.height()));
    refresh();
}

void ExcludedProgramsDialog::add_row(const QString &program) {
    programs_.append(program);
    auto *card = new DialogCard(program, rows_layout_->parentWidget());
    card->setObjectName("excluded_program_row");
    auto *remove = new PushButton(text("Remove"), card);
    remove->setObjectName("excluded_program_remove");
    remove->setAutoDefault(false);
    remove->setAccessibleName(text("Remove") + " " + program);
    card->addControl(remove);
    // Before the empty note and the closing stretch.
    rows_layout_->insertWidget(rows_layout_->count() - 2, card);
    connect(remove, &QPushButton::clicked, this, [this, card, program] {
        programs_.removeAll(program);
        card->hide();
        card->deleteLater();
        refresh();
    });
    refresh();
}

void ExcludedProgramsDialog::add_typed() {
    const QString program = program_name(edit_->text());
    if (program.isEmpty() || programs_.contains(program, Qt::CaseInsensitive)) return;
    add_row(program);
    configure_dialog_controls(*rows_layout_->parentWidget());
    edit_->clear();
    auto *scroll = findChild<QScrollArea *>("excluded_programs_scroll");
    QPointer<QWidget> row = rows_layout_->itemAt(rows_layout_->count() - 3)->widget();
    QTimer::singleShot(0, scroll, [scroll, row] {
        if (row) scroll->ensureWidgetVisible(row);
    });
}

void ExcludedProgramsDialog::refresh() {
    empty_->setVisible(programs_.isEmpty());
    const QString typed = program_name(edit_->text());
    add_->setEnabled(!typed.isEmpty() && !programs_.contains(typed, Qt::CaseInsensitive));
}
}
