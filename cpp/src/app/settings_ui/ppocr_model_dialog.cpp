#include "app/settings_ui/ppocr_model_dialog.h"
#include "core/background_tasks.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/theme.h"
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QPointer>
#include <QGuiApplication>
#include <QProgressBar>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <stdexcept>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "PpocrModelDialog"); }

QString megabytes(qint64 size) { return tr_text("%1 MB").replace("%1", QString::number(size / 1048576.0, 'f', 1)); }

qint64 files_size(const QJsonArray &files) {
    qint64 size = 0;
    for (const auto &file : files) size += file.toObject().value("size").toVariant().toLongLong();
    return size;
}

}

// One card: name, languages/size/state, and one action button (download or delete) on the right.
// The row being downloaded shows a progress bar, the bytes so far and the speed, and a cancel button.
class ModelRow : public DialogCard {
public:
    ModelRow(const QString &title, const QString &detail, QString action, bool downloading, QWidget *parent) : DialogCard(title, parent) {
        title_label = titleLabel;
        detail_label = addCaption(detail);
        if (downloading) {
            action = tr_text("Cancel");
            progress = new QProgressBar(this);
            progress->setTextVisible(false);
            progress->setRange(0, 0);
            progress->setFixedWidth(dialog_scaled(180));
            progress_label = new CaptionLabel(QString(), this);
            auto *column = new QVBoxLayout;
            column->setContentsMargins(0, 0, 0, 0);
            column->setSpacing(dialog_scaled(2));
            column->addWidget(progress);
            column->addWidget(progress_label);
            controlLayout->addLayout(column);
        }
        if (!action.isEmpty()) {
            button = new PushButton(action, this);
            addControl(button);
        }
    }
    void set_progress(qint64 received, qint64 total, std::optional<double> speed) {
        progress->setRange(0, 1000);
        progress->setValue(static_cast<int>(received * 1000 / total));
        QString text = megabytes(received) + " / " + megabytes(total);
        if (speed) text += " · " + tr_text("%1 MB/s").replace("%1", QString::number(*speed / 1048576.0, 'f', 1));
        progress_label->setText(text);
    }
    QLabel *title_label;
    QLabel *detail_label;
    QPushButton *button = nullptr;
    QProgressBar *progress = nullptr;
    QLabel *progress_label = nullptr;
};

QString ppocr_language_names(const QStringList &codes) {
    const QHash<QString, QString> names{{"zh", tr_text("Chinese")}, {"ja", tr_text("Japanese")}, {"en", tr_text("English")}, {"ko", tr_text("Korean")},
                                        {"latin", tr_text("Latin-script languages")}, {"cyrillic", tr_text("Cyrillic")}, {"th", tr_text("Thai")}, {"el", tr_text("Greek")}};
    QStringList shown;
    for (const auto &code : codes) shown << names.value(code, code);
    return shown.join(tr_text(", "));
}

PpocrModelDialog::PpocrModelDialog(QWidget *parent, ModelDownloads *downloads) : FluentDialog(parent), downloads_(downloads ? downloads : model_downloads()) {
    setWindowTitle(tr_text("Manage OCR Models"));

    connect(this, &PpocrModelDialog::import_done, this, &PpocrModelDialog::on_imported);

    rows_ = new QWidget(this);
    rows_layout_ = new QVBoxLayout(rows_);
    rows_layout_->setContentsMargins(0, 0, 0, 0);
    rows_layout_->setSpacing(dialog_scaled(4));
    scroll_ = new QScrollArea(body());
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setStyleSheet("QScrollArea { background: transparent; border: none; } QScrollArea > QWidget > QWidget { background: transparent; }" +
                           scrollbar_qss(this));
    scroll_->setWidget(rows_);

    status_ = new CaptionLabel(QString(), body());
    status_->setWordWrap(true);

    bodyLayout()->addWidget(scroll_, 1);
    bodyLayout()->addSpacing(dialog_scaled(8));
    bodyLayout()->addWidget(status_);
#ifdef Q_OS_MACOS
    const QString where = tr_text("Models are stored in the jietuba data folder. Formula recognition uses Pix2Text independently of the text OCR engine.");
#else
    const QString where = tr_text("Models are stored in the models folder next to the program. Formula recognition uses Pix2Text independently of the text OCR engine.");
#endif
    bodyLayout()->addWidget(dialog_hint(body(), where));

    add_btn_ = new PushButton(tr_text("Add Local Model..."), this);
    connect(add_btn_, &QPushButton::clicked, this, &PpocrModelDialog::add_local);
    auto *folder_btn = new TransparentPushButton(tr_text("Open Models Folder"), this);
    connect(folder_btn, &QPushButton::clicked, this, &PpocrModelDialog::open_folder);
    auto *close_btn = new PrimaryPushButton(tr_text("Close"), this);
    connect(close_btn, &QPushButton::clicked, this, &PpocrModelDialog::reject);
    setFooterButtons({add_btn_, folder_btn}, {close_btn});

    finish_controls();
    subscribe();
    fit_height();
}

// No scroll bar while the rows fit; the list scrolls only past the screen's available height.
void PpocrModelDialog::fit_height() {
    const QScreen *screen = this->screen() ? this->screen() : QGuiApplication::primaryScreen();
    const int limit = screen->availableGeometry().height() - dialog_scaled(80);
    const int width = dialog_scaled(600);
    resize(width, std::min(height_showing(scroll_, width), limit));
}

void PpocrModelDialog::fill() {
    QScrollBar *scroll_bar = scroll_->verticalScrollBar();
    const int position = scroll_bar->value();
    // Taking the old rows out collapses the content and sends the scroll bar to the top; the old
    // height holds until the new rows are shown.
    rows_->setMinimumHeight(rows_->height());
    while (auto *item = rows_layout_->takeAt(0)) {
        // Hidden first: deletion waits for the event loop, and until then the old row would paint over the new one.
        if (item->widget()) {
            item->widget()->hide();
            item->widget()->deleteLater();
        }
        delete item;
    }
    const bool busy = downloads_->busy() || importing_;
    download_row_ = nullptr;
    auto add_row = [this, busy](const QString &title, const QString &detail, const QString &action, bool downloading = false) {
        auto *row = new ModelRow(title, detail, action, downloading, rows_);
        row->setObjectName("ppocr_model_row");
        if (downloading) {
            connect(row->button, &QPushButton::clicked, downloads_, &ModelDownloads::cancel);
            download_row_ = row;
            if (const auto progress = downloads_->last_progress()) row->set_progress(progress->received, progress->total, progress->speed);
        } else if (row->button) {
            row->button->setEnabled(!busy);
        }
        rows_layout_->addWidget(row);
        return row;
    };
    // ONNX Runtime is loaded at run time; without it no model can run.
    if (ppocr_models::runtime_downloadable() && !ppocr_runtime_supported(ppocr_models::runtime_path())) {
        const auto runtime = ppocr_models::runtime_entry();
        if (runtime) {
            // What gets downloaded: the wheel when the DLL comes out of one.
            const auto file = runtime->value("file").toObject();
            const qint64 size = (file.contains("archive") ? file.value("archive").toObject() : file).value("size").toVariant().toLongLong();
            const bool downloading = downloads_->catalog_id() == ModelDownload::RUNTIME;
            auto *row = add_row("ONNX Runtime", QStringList{tr_text("Needed by PP-OCR and Pix2Text"), megabytes(size), downloading ? tr_text("Downloading...") : tr_text("Not downloaded")}.join(" · "),
                                downloading ? QString() : tr_text("Download"), downloading);
            if (!downloading) connect(row->button, &QPushButton::clicked, this, [this] { start_download(ModelDownload::RUNTIME); });
        } else {
            add_row("ONNX Runtime", tr_text("Missing: put %1 (version 1.24 or later) in the models folder.").arg(ppocr_models::RUNTIME_FILE), {});
        }
    }
    const QJsonArray installed = ppocr_models::installed();
    QHash<QString, QJsonObject> by_catalog;
    for (const auto &value : installed) {
        const auto model = value.toObject();
        if (model.value("catalog_id").isString()) by_catalog.insert(model.value("catalog_id").toString(), model);
    }
    // 公式模型共用下载和删除按钮，但不进入文字识别引擎列表。
    const auto catalog = ppocr_models::catalog();
    const auto formula = catalog.value("formula").toObject();
    const auto formula_id = formula.value("id").toString();
    if (ppocr_models::formula_installed()) {
        QJsonObject installed_formula = formula;
        installed_formula.insert("bundled", ppocr_models::formula_bundled());
        by_catalog.insert(formula_id, installed_formula);
    }
    auto entries = catalog.value("models").toArray();
    entries.prepend(formula);
    for (const auto &value : entries) {
        const auto entry = value.toObject();
        const QString id = entry.value("id").toString();
        QStringList languages;
        for (const auto &code : entry.value("languages").toArray()) languages << code.toString();
        QString state, action;
        const bool downloading = id == downloads_->catalog_id();
        if (downloading) {
            state = tr_text("Downloading...");
        } else if (!by_catalog.contains(id)) {
            state = tr_text("Not downloaded");
            action = tr_text("Download");
        } else if (by_catalog.value(id).value("bundled").toBool()) {
            // Shipped inside the program: nothing to delete.
            state = tr_text("Included");
        } else if (by_catalog.value(id).value("id").toString().isEmpty()) {
            state = tr_text("Included");
            action = tr_text("Delete");
        } else {
            state = tr_text("Downloaded");
            action = tr_text("Delete");
        }
        const QString name = entry.value("name").toString();
        const QString purpose = id == formula_id ? tr_text("Formula recognition") : ppocr_language_names(languages);
        auto *row = add_row(name, QStringList{purpose, megabytes(files_size(entry.value("files").toArray())), state}.join(" · "), action, downloading);
        if (!row->button || downloading) continue;
        if (!by_catalog.contains(id)) connect(row->button, &QPushButton::clicked, this, [this, id] { start_download(id); });
        else connect(row->button, &QPushButton::clicked, this, [this, model = by_catalog.value(id)] { remove_model(model); });
    }
    for (const auto &value : installed) {
        const auto model = value.toObject();
        if (model.value("catalog_id").isString()) continue;
        auto *row = add_row(model.value("name").toString(), tr_text("Added manually"), model.value("bundled").toBool() ? QString() : tr_text("Delete"));
        if (row->button) connect(row->button, &QPushButton::clicked, this, [this, model] { remove_model(model); });
    }
    rows_layout_->addStretch(1);
    configure_dialog_controls(*rows_);
    add_btn_->setEnabled(!busy);
    // New rows show from the event loop; release the height and scroll back after that.
    QTimer::singleShot(0, this, [this, scroll_bar, position] {
        rows_->setMinimumHeight(0);
        scroll_bar->setValue(position);
    });
}

QVector<PpocrModelDialog::RowInfo> PpocrModelDialog::rows() const {
    QVector<RowInfo> result;
    for (int i = 0; i < rows_layout_->count(); ++i)
        if (auto *row = dynamic_cast<ModelRow *>(rows_layout_->itemAt(i)->widget()))
            result.append({row->title_label->text(), row->detail_label->text(), row->button ? row->button->text() : QString(), row->button,
                           row->progress ? row->progress->value() : -1, row->progress_label ? row->progress_label->text() : QString()});
    return result;
}

QString PpocrModelDialog::status_text() const { return status_->text(); }

void PpocrModelDialog::show_status(const QString &text) { status_->setText(text); }

ModelDownload *PpocrModelDialog::download() const { return downloads_->download(); }

void PpocrModelDialog::set_clock_for_test(std::function<double()> clock) { downloads_->set_clock_for_test(std::move(clock)); }

void PpocrModelDialog::subscribe() {
    if (!subscribed_) {
        connect(downloads_, &ModelDownloads::changed, this, &PpocrModelDialog::sync_download);
        connect(downloads_, &ModelDownloads::progress, this, &PpocrModelDialog::on_progress);
        connect(downloads_, &ModelDownloads::models_changed, this, &PpocrModelDialog::models_changed);
        subscribed_ = true;
    }
    sync_download();
}

void PpocrModelDialog::showEvent(QShowEvent *event) {
    if (!subscribed_) subscribe();
    FluentDialog::showEvent(event);
}

void PpocrModelDialog::done(int result) {
    if (importing_) return;
    disconnect(downloads_, nullptr, this, nullptr);
    subscribed_ = false;
    QDialog::done(result);
}

void PpocrModelDialog::sync_download() {
    if (!downloads_->error().isEmpty()) status_->setText(downloads_->error());
    else if (downloads_->start_failed()) status_->setText(tr_text("Could not start the download."));
    else if (downloads_->ready()) status_->setText(tr_text("%1 is ready.").replace("%1", downloads_->name()));
    else status_->clear();
    fill();
}

void PpocrModelDialog::start_download(const QString &catalog_id) {
    const QFileInfo formula(ppocr_models::formula_dir());
    if (catalog_id == formula.fileName() && (formula.exists() || formula.isSymLink())) {
        status_->setText(tr_text("Move the existing folder before downloading: %1").arg(QDir::toNativeSeparators(formula.filePath())));
        return;
    }
    if (downloads_->start(catalog_id)) return;
#ifdef Q_OS_MACOS
    // A missing helper has already put its own message there.
    if (!downloads_->error().isEmpty()) return;
#endif
    status_->setText(tr_text("Could not start the download."));
}

void PpocrModelDialog::on_progress() {
    const auto progress = downloads_->last_progress();
    if (download_row_ && progress) download_row_->set_progress(progress->received, progress->total, progress->speed);
}

void PpocrModelDialog::add_local() {
    GuardedDialog<PpocrImportForm> form(this);
    if (exec_dialog(form.get()) != QDialog::Accepted) return;
    const QString name = form->name(), det = form->det(), rec = form->rec(), dict = form->dict();
    importing_ = true;
    status_->setText(tr_text("Checking %1...").replace("%1", name));
    fill();
    // The settings window may be gone by the time the check ends, so the worker never touches this dialog.
    const auto check = [guard = QPointer<PpocrModelDialog>(this), name, det, rec, dict] {
        QJsonObject model;
        QString error;
        try {
            model = ppocr_models::import_model(name, det, rec, dict);
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(qApp, [guard, model, error] {
            if (guard) emit guard->import_done(model, error);
        }, Qt::QueuedConnection);
    };
    try {
        background_tasks::start_thread(check, "PP-OCR model import");
    } catch (const std::runtime_error &) {
        // No new thread starts while an update is being prepared.
        check();
    }
}

void PpocrModelDialog::on_imported(const QJsonObject &model, const QString &error) {
    importing_ = false;
    fill();
    if (model.isEmpty()) {
        status_->clear();
        show_warning_dialog(this, tr_text("Could not add the model"), error);
        return;
    }
    status_->setText(tr_text("%1 is ready.").replace("%1", model.value("name").toString()));
    emit models_changed();
}

void PpocrModelDialog::remove_model(const QJsonObject &model) {
    const QString name = model.value("name").toString();
    if (!show_confirm_dialog(this, tr_text("Delete Model"), tr_text("Delete %1 and its files?").replace("%1", name))) return;
    try {
        ppocr_models::remove(model.value("id").toString());
    } catch (const std::exception &e) {
        show_warning_dialog(this, tr_text("Could not delete the model"), QString::fromUtf8(e.what()));
        return;
    }
    fill();
    status_->clear();
    emit model_removed(model.value("id").toString());
    downloads_->notify_removed();
}

void PpocrModelDialog::open_folder() {
    QDir().mkpath(ppocr_models::models_root());
    QDesktopServices::openUrl(QUrl::fromLocalFile(ppocr_models::models_root()));
}

void PpocrModelDialog::reject() {
    if (importing_) return;
    QDialog::reject();
}

PpocrImportForm::PpocrImportForm(QWidget *parent) : FluentDialog(parent) {
    setWindowTitle(tr_text("Add Local Model"));
    auto *panel = new DialogPanel(body());
    name_ = new LineEdit(panel);
    det_ = new LineEdit(panel);
    rec_ = new LineEdit(panel);
    dict_ = new LineEdit(panel);
    dict_->setPlaceholderText(tr_text("Optional: only if the recognition model has no built-in dictionary"));
    const QString onnx = tr_text("ONNX models (*.onnx)");
    auto *grid = new QGridLayout(panel);
    grid->setContentsMargins(dialog_scaled(16), dialog_scaled(14), dialog_scaled(16), dialog_scaled(14));
    grid->setHorizontalSpacing(dialog_scaled(12));
    grid->setVerticalSpacing(dialog_scaled(10));
    grid->setColumnStretch(1, 1);
    const std::tuple<QString, QLineEdit *, QString> rows[] = {
        {tr_text("Name"), name_, {}},
        {tr_text("Detection model"), det_, onnx},
        {tr_text("Recognition model"), rec_, onnx},
        {tr_text("Dictionary"), dict_, tr_text("Text files (*.txt)")},
    };
    int index = 0;
    for (const auto &[label, edit, filter] : rows) {
        grid->addWidget(new BodyLabel(label, panel), index, 0);
        grid->addWidget(edit, index, 1);
        if (!filter.isEmpty()) {
            auto *browse_btn = new PushButton(tr_text("Browse..."), panel);
            connect(browse_btn, &QPushButton::clicked, this, [this, edit = edit, filter = filter] { browse(edit, filter); });
            grid->addWidget(browse_btn, index, 2);
        }
        ++index;
    }
    bodyLayout()->addWidget(panel);
    bodyLayout()->addStretch(1);
    ok_ = new PrimaryPushButton(tr_text("Add"), this);
    ok_->setDefault(true);
    connect(ok_, &QPushButton::clicked, this, &QDialog::accept);
    auto *cancel = new PushButton(tr_text("Cancel"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    setFooterButtons({}, {ok_, cancel});
    for (auto *edit : {name_, det_, rec_}) connect(edit, &QLineEdit::textChanged, this, &PpocrImportForm::update_ok);
    finish_controls();
    update_ok();
    resize(dialog_scaled(600), sizeHint().height());
}

QString PpocrImportForm::name() const { return name_->text().trimmed(); }
QString PpocrImportForm::det() const { return det_->text().trimmed(); }
QString PpocrImportForm::rec() const { return rec_->text().trimmed(); }
QString PpocrImportForm::dict() const { return dict_->text().trimmed(); }

void PpocrImportForm::browse(QLineEdit *edit, const QString &filter) {
    const QString path = get_open_file_name(this, tr_text("Choose File"), edit->text(), filter).first;
    if (path.isEmpty()) return;
    edit->setText(path);
    if (edit == rec_ && name_->text().trimmed().isEmpty()) name_->setText(QFileInfo(path).completeBaseName());
}

void PpocrImportForm::update_ok() { ok_->setEnabled(!name().isEmpty() && !det().isEmpty() && !rec().isEmpty()); }
}
