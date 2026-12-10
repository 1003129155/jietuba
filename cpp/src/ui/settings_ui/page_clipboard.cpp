#include "clipboard/core/manager.h"
#include "clipboard/ui/theme/themes.h"
#include "clipboard/ui/windows/clipboard_window.h"
#include "core/logger.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/special_paste.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/cards.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/settings_ui/components.h"
#include "ui/settings_ui/dialog.h"
#include "ui/settings_ui/pages.h"
#include "ui/settings_ui/special_paste_dialog.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMenu>
#include <QPointer>
#include <QProgressDialog>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QWidgetAction>
#include <memory>

namespace jietuba {
namespace {
using clipboard::ClipboardManager;

// Labels shared with the clipboard window's menu, so both places name them alike.
QString window_tr(const char *text, int n = -1) { return QCoreApplication::translate("ClipboardWindow", text, nullptr, n); }

QString format_size(qint64 value) {
    if (value < 1024) return QString("%1 B").arg(value);
    if (value < 1024LL * 1024) return QString::number(value / 1024.0, 'f', 1) + " KB";
    if (value < 1024LL * 1024 * 1024) return QString::number(value / (1024.0 * 1024), 'f', 1) + " MB";
    return QString::number(value / (1024.0 * 1024 * 1024), 'f', 2) + " GB";
}

QString absolute_path(const QString &path) { return QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(path).absoluteFilePath())); }

QString path_join(const QString &first, const QString &second) { return QDir::toNativeSeparators(QDir(first).filePath(second)); }

QString parent_dir(const QString &path) { return QDir::toNativeSeparators(QFileInfo(path).path()); }

// Clipboard storage size: the database with its WAL files plus the image folder.
QString calc_clipboard_storage_size() {
    auto &cm = ClipboardManager::instance();
    if (!cm.is_available()) return {};
    qint64 total = 0;
    const QString db_path = cm.get_db_path().value_or(QString());
    if (!db_path.isEmpty()) {
        for (const char *suffix : {"", "-wal", "-shm"}) {
            const QFileInfo info(db_path + suffix);
            if (info.isFile()) total += info.size();
        }
    }
    const QString img_dir = cm.get_images_dir().value_or(QString());
    if (!img_dir.isEmpty() && QFileInfo(img_dir).isDir()) {
        for (const QFileInfo &info : QDir(img_dir).entryInfoList(QDir::Files | QDir::Hidden | QDir::System)) total += info.size();
    }
    return format_size(total);
}

// The open database's path; while it is unavailable, the path it fails to open.
QString clipboard_db_path() {
    auto &cm = ClipboardManager::instance();
    return cm.get_db_path().value_or(cm.configured_db_path());
}

QString get_clipboard_db_path(SettingsDialog *dialog) {
    if (ClipboardManager::instance().is_available()) {
        const QString path = clipboard_db_path();
        return path.isEmpty() ? dialog->tr_text("Unknown") : path;
    }
    return QString("%1 (%2)").arg(clipboard_db_path(), dialog->tr_text("Clipboard module not available"));
}

void manage_special_paste(SettingsDialog *dialog) {
    GuardedDialog<SpecialPasteDialog> editor(dialog->clipboard_special_paste_entries.value_or(special_paste::load(dialog->config_manager)), dialog);
    if (exec_dialog(editor.get()) == QDialog::Accepted) {
        dialog->clipboard_special_paste_entries = editor->entries();
        dialog->schedule_save();
    }
}

void set_storage_path_label(SettingsDialog *dialog, const QString &path) {
    if (auto *card = dialog->attr<SettingCard>("_clipboard_storage_card")) card->setContent(path);
}

// The storage mode belongs to the open database, so the switch follows it after the data location changes.
void sync_single_file_toggle(SettingsDialog *dialog) {
    auto *card = dialog->attr<SwitchSettingCard>("_clipboard_single_file_toggle");
    if (!card) return;
    const QSignalBlocker block(card);
    auto &cm = ClipboardManager::instance();
    card->setChecked(cm.single_file());
    card->setEnabled(cm.is_available());
}

void set_clipboard_single_file(SettingsDialog *dialog, bool on) {
    if (ClipboardManager::instance().set_single_file(on)) return;
    sync_single_file_toggle(dialog);
    show_warning_dialog(dialog, dialog->tr_text("Error"),
                        dialog->tr_text("Cannot switch the storage mode: the clipboard database is open in another program. Close it and try again."));
}

bool target_has_clipboard_data(const QString &target_dir) {
    const QString db_path = path_join(target_dir, "clipboard.db");
    for (const char *suffix : {"", "-wal", "-shm"})
        if (QFileInfo::exists(db_path + suffix)) return true;
    const QString images_dir = path_join(target_dir, "images");
    if (!QFileInfo(images_dir).isDir()) return false;
    return !QDir(images_dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty();
}

// Moving storage releases the backend; anything done in an open clipboard window would
// silently fail meanwhile. close() also unregisters its keys and closes its open menus.
void close_open_clipboard_windows() {
    for (QWidget *widget : QApplication::topLevelWidgets())
        if (auto *window = qobject_cast<clipboard::ClipboardWindow *>(widget); window && window->isVisible()) window->close();
}

void refresh_open_clipboard_windows() {
    for (QWidget *widget : QApplication::topLevelWidgets())
        if (auto *window = qobject_cast<clipboard::ClipboardWindow *>(widget)) window->request_data_refresh("Clipboard storage");
}

bool remove_path_if_exists(const QString &path) {
    const QFileInfo info(path);
    if (info.isDir() && !info.isSymLink()) return QDir(path).removeRecursively();
    if (info.exists() || info.isSymLink()) return QFile::remove(path);
    return true;
}

struct MoveTexts {
    QString finalizing, complete, no_files, moving;
};

// Copies the database and images into a staging folder under the target, swaps them in
// (restoring what was there on failure) and removes the source. Runs on a worker thread;
// progress(percent, text) is called from it.
class ClipboardStorageMover {
public:
    ClipboardStorageMover(const QString &source_db_path, const QString &target_dir, MoveTexts texts)
        : source_db_path_(absolute_path(source_db_path)), target_dir_(absolute_path(target_dir)), texts_(std::move(texts)) {}

    std::function<void(int, const QString &)> progress;
    // (new database path, cleanup error) on success; the message on failure.
    std::function<void(const QString &, const QString &)> completed;
    std::function<void(const QString &)> failed;

    void run() {
        const QString staging_dir = path_join(target_dir_, ".clipboard_migration_tmp");
        const QString target_db_path = path_join(target_dir_, "clipboard.db");
        try {
            const auto payload = collect_payload();
            qint64 total_bytes = 0;
            for (const auto &entry : payload) total_bytes += entry.size;
            qint64 copied = 0;
            if (QFileInfo::exists(staging_dir)) QDir(staging_dir).removeRecursively();
            if (!QDir().mkpath(staging_dir)) throw std::runtime_error(("Cannot create " + staging_dir).toStdString());
            for (const auto &entry : payload) copied += copy_file(entry.source, path_join(staging_dir, entry.relative_target), total_bytes, copied, entry.size);

            progress(99, texts_.finalizing);
            replace_target_from_staging(staging_dir);
            QString cleanup_error;
            try {
                remove_source_payload();
            } catch (const std::exception &e) {
                cleanup_error = QString::fromUtf8(e.what());
            }
            progress(100, texts_.complete);
            completed(target_db_path, cleanup_error);
        } catch (const std::exception &e) {
            if (QFileInfo::exists(staging_dir)) QDir(staging_dir).removeRecursively();
            failed(QString::fromUtf8(e.what()));
        }
    }

private:
    struct Entry {
        QString source;
        QString relative_target;
        qint64 size;
    };

    QList<Entry> collect_payload() const {
        QList<Entry> payload;
        for (const char *suffix : {"", "-wal", "-shm"}) {
            const QFileInfo info(source_db_path_ + suffix);
            if (info.isFile()) payload.append({info.filePath(), QString("clipboard.db") + suffix, info.size()});
        }
        const QString images_dir = path_join(parent_dir(source_db_path_), "images");
        if (QFileInfo(images_dir).isDir()) {
            QDirIterator it(images_dir, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QFileInfo info(it.next());
                const QString rel = QDir::toNativeSeparators(QDir(images_dir).relativeFilePath(info.filePath()));
                payload.append({QDir::toNativeSeparators(info.filePath()), path_join("images", rel), info.size()});
            }
        }
        if (payload.isEmpty()) throw std::runtime_error(texts_.no_files.toStdString());
        return payload;
    }

    qint64 copy_file(const QString &source, const QString &destination, qint64 total_bytes, qint64 copied_before, qint64 file_size) {
        QDir().mkpath(parent_dir(destination));
        QFile src(source), dst(destination);
        if (!src.open(QIODevice::ReadOnly)) throw std::runtime_error((src.errorString() + ": " + source).toStdString());
        if (!dst.open(QIODevice::WriteOnly | QIODevice::Truncate)) throw std::runtime_error((dst.errorString() + ": " + destination).toStdString());
        qint64 copied_file = 0;
        while (true) {
            const QByteArray chunk = src.read(1024 * 1024);
            if (chunk.isEmpty()) break;
            if (dst.write(chunk) != chunk.size()) throw std::runtime_error((dst.errorString() + ": " + destination).toStdString());
            copied_file += chunk.size();
            const qint64 done = copied_before + copied_file;
            const int percent = total_bytes ? static_cast<int>(done * 98 / total_bytes) : 98;
            progress(std::max(0, std::min(percent, 98)), QString(texts_.moving).replace("{done}", format_size(done)).replace("{total}", format_size(total_bytes)));
        }
        dst.close();
        // shutil.copystat: keep the times
        QFile stamped(destination);
        if (stamped.open(QIODevice::ReadWrite)) {
            const QFileInfo info(source);
            stamped.setFileTime(info.lastModified(), QFileDevice::FileModificationTime);
            stamped.setFileTime(info.lastRead(), QFileDevice::FileAccessTime);
        }
        return file_size;
    }

    void replace_target_from_staging(const QString &staging_dir) {
        QDir().mkpath(target_dir_);
        const QString backup_dir = path_join(target_dir_, ".clipboard_migration_backup");
        const QStringList target_names{"clipboard.db", "clipboard.db-wal", "clipboard.db-shm", "images"};
        const QStringList staging_names = QDir(staging_dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        if (QFileInfo::exists(backup_dir)) QDir(backup_dir).removeRecursively();
        QDir().mkpath(backup_dir);
        auto cleanup = [&] {
            QDir(staging_dir).removeRecursively();
            QDir(backup_dir).removeRecursively();
        };
        try {
            for (const auto &name : target_names) {
                const QString path = path_join(target_dir_, name);
                if (QFileInfo::exists(path) && !QDir().rename(path, path_join(backup_dir, name)))
                    throw std::runtime_error(("Cannot move " + path).toStdString());
            }
            try {
                for (const auto &name : staging_names)
                    if (!QDir().rename(path_join(staging_dir, name), path_join(target_dir_, name)))
                        throw std::runtime_error(("Cannot move " + path_join(staging_dir, name)).toStdString());
            } catch (...) {
                for (const auto &name : staging_names) remove_path_if_exists(path_join(target_dir_, name));
                for (const auto &name : QDir(backup_dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
                    QDir().rename(path_join(backup_dir, name), path_join(target_dir_, name));
                throw;
            }
        } catch (...) {
            cleanup();
            throw;
        }
        cleanup();
    }

    void remove_source_payload() {
        const QString source_dir = parent_dir(source_db_path_);
        if (target_dir_.compare(absolute_path(source_dir), Qt::CaseInsensitive) == 0) return;
        for (const char *suffix : {"", "-wal", "-shm"}) {
            const QString path = source_db_path_ + suffix;
            if (QFileInfo::exists(path) && !QFile::remove(path)) throw std::runtime_error(("Cannot remove " + path).toStdString());
        }
        const QString images_dir = path_join(source_dir, "images");
        if (QFileInfo(images_dir).isDir() && !QDir(images_dir).removeRecursively()) throw std::runtime_error(("Cannot remove " + images_dir).toStdString());
    }

    QString source_db_path_;
    QString target_dir_;
    MoveTexts texts_;
};

// The storage is reopened even when the window that asked is gone, so the clipboard is never left released.
void on_clipboard_move_completed(QWidget *parent, QProgressDialog *progress, const QString &new_db_path, const QString &cleanup_error,
                                 const std::function<void(const QString &)> &on_changed) {
    if (progress) {
        progress->setValue(100);
        progress->close();
        progress->deleteLater();
    }
    get_tool_settings_manager()->set_clipboard_db_path(new_db_path);
    const bool reopened = ClipboardManager::instance().reset_storage(new_db_path);
    if (reopened) refresh_open_clipboard_windows();
    if (!parent) return;
    if (reopened) {
        on_changed(new_db_path);
        if (!cleanup_error.isEmpty())
            show_warning_dialog(parent, settings_tr("Success"),
                                settings_tr("Clipboard data location changed successfully, but the old files are still in use and could not be deleted. You "
                                            "can remove them after restarting the app.\n{error}")
                                    .replace("{error}", cleanup_error));
    } else {
        show_warning_dialog(parent, settings_tr("Error"), settings_tr("Clipboard data moved, but reopening the database failed. Please restart the app."));
    }
}

void on_clipboard_move_failed(QWidget *parent, QProgressDialog *progress, const QString &old_db_path, const QString &message) {
    if (progress) {
        progress->close();
        progress->deleteLater();
    }
    ClipboardManager::instance().reset_storage(old_db_path);
    if (parent) show_warning_dialog(parent, settings_tr("Error"), message);
}

// Opens the database already in the target folder (a new one when it holds none); nothing is copied or deleted
// on either side. An empty current_db_path means no database was open, so there is nothing to restore.
void switch_clipboard_data_location(QWidget *parent, const QString &current_db_path, const QString &target_dir,
                                    const std::function<void(const QString &)> &on_changed) {
    auto &cm = ClipboardManager::instance();
    const QString new_db_path = path_join(absolute_path(target_dir), "clipboard.db");
    if (!cm.reset_storage(new_db_path)) {
        if (current_db_path.isEmpty()) {
            show_warning_dialog(parent, settings_tr("Error"), settings_tr("Cannot open the clipboard data in the selected folder."));
            return;
        }
        cm.reset_storage(current_db_path);
        show_warning_dialog(parent, settings_tr("Error"), settings_tr("Cannot open the clipboard data in the selected folder. The current data is still in use."));
        return;
    }
    get_tool_settings_manager()->set_clipboard_db_path(new_db_path);
    refresh_open_clipboard_windows();
    on_changed(new_db_path);
}
}

QThread *change_clipboard_data_location(QWidget *parent, std::function<void(const QString &)> on_changed) {
    auto &cm = ClipboardManager::instance();
    if (!cm.is_available()) {
        // The database failed to open: there is no data to move, so the chosen folder is simply opened.
        const QString target_dir = get_existing_directory(parent, settings_tr("Choose Clipboard Data Folder"), parent_dir(cm.configured_db_path()));
        if (!target_dir.isEmpty()) switch_clipboard_data_location(parent, {}, target_dir, on_changed);
        return nullptr;
    }
    const QString current_db_path = cm.get_db_path().value_or(QString());
    if (current_db_path.isEmpty()) {
        show_warning_dialog(parent, settings_tr("Error"), settings_tr("Current clipboard database path is unavailable."));
        return nullptr;
    }
    const QString current_dir = parent_dir(current_db_path);
    const QString target_dir = get_existing_directory(parent, settings_tr("Choose Clipboard Data Folder"), current_dir);
    if (target_dir.isEmpty()) return nullptr;

    const QString current_dir_norm = absolute_path(current_dir);
    const QString target_dir_norm = absolute_path(target_dir);
    if (current_dir_norm.compare(target_dir_norm, Qt::CaseInsensitive) == 0) {
        show_info_dialog(parent, settings_tr("Info"), settings_tr("The selected folder is already the current location."));
        return nullptr;
    }
    const QString images_dir = path_join(current_dir, "images");
    if (QFileInfo(images_dir).isDir()) {
        const QString images_dir_norm = absolute_path(images_dir);
        // The target is the images folder or inside it.
        if (target_dir_norm.compare(images_dir_norm, Qt::CaseInsensitive) == 0 || target_dir_norm.startsWith(images_dir_norm + "\\", Qt::CaseInsensitive)) {
            show_warning_dialog(parent, settings_tr("Error"), settings_tr("Please choose a folder outside the current clipboard images folder."));
            return nullptr;
        }
    }
    if (target_has_clipboard_data(target_dir)) {
        const QVariant choice = show_custom_confirm_dialog(
            parent, settings_tr("Existing Clipboard Data"),
            settings_tr("The selected folder already contains clipboard data.\n"
                        "Use That Data: switch to it and leave the current data where it is.\n"
                        "Replace: move the current data there; the data already in that folder will be deleted."),
            {{"use", settings_tr("Use That Data"), QDialogButtonBox::AcceptRole},
             {"replace", settings_tr("Replace"), QDialogButtonBox::DestructiveRole},
             {"cancel", settings_tr("Cancel"), QDialogButtonBox::RejectRole}});
        if (choice.toString() == "use") switch_clipboard_data_location(parent, current_db_path, target_dir, on_changed);
        if (choice.toString() != "replace") return nullptr;
    }

    close_open_clipboard_windows();
    if (!cm.release_storage()) {
        show_warning_dialog(parent, settings_tr("Error"), settings_tr("Failed to close the current clipboard database."));
        return nullptr;
    }

    auto *progress = new QProgressDialog(settings_tr("Preparing migration..."), "", 0, 100, parent);
    progress->setWindowTitle(settings_tr("Moving Clipboard Data"));
    progress->setCancelButton(nullptr);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->show();

    auto mover = std::make_shared<ClipboardStorageMover>(
        current_db_path, target_dir,
        MoveTexts{settings_tr("Finalizing migration..."), settings_tr("Migration complete."), settings_tr("No clipboard data files were found to move."),
                  settings_tr("Moving clipboard data... {done} / {total}")});
    QPointer<QProgressDialog> progress_guard(progress);
    QPointer<QWidget> parent_guard(parent);
    // The worker's calls are queued to the application object and run on the GUI thread.
    mover->progress = [progress_guard](int value, const QString &text) {
        QMetaObject::invokeMethod(qApp, [progress_guard, value, text] {
            if (!progress_guard) return;
            progress_guard->setValue(value);
            progress_guard->setLabelText(text);
        }, Qt::QueuedConnection);
    };
    mover->completed = [parent_guard, progress_guard, on_changed](const QString &new_path, const QString &cleanup_error) {
        QMetaObject::invokeMethod(qApp, [parent_guard, progress_guard, new_path, cleanup_error, on_changed] {
            on_clipboard_move_completed(parent_guard, progress_guard, new_path, cleanup_error, on_changed);
        }, Qt::QueuedConnection);
    };
    mover->failed = [parent_guard, progress_guard, current_db_path](const QString &message) {
        QMetaObject::invokeMethod(qApp, [parent_guard, progress_guard, current_db_path, message] {
            on_clipboard_move_failed(parent_guard, progress_guard, current_db_path, message);
        }, Qt::QueuedConnection);
    };
    // Not parented to the window: destroying a running thread with it would abort the process.
    QThread *worker = QThread::create([mover] { mover->run(); });
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    return worker;
}

namespace {
void open_clipboard_data_folder(SettingsDialog *dialog, const QString &path) {
    const QString folder = QFileInfo(path).isFile() ? parent_dir(path) : path;
    if (QFileInfo::exists(folder)) {
        // Opened from the event loop rather than inside the button's mouse release.
        const QString normalized = QDir::toNativeSeparators(QDir::cleanPath(folder));
        QTimer::singleShot(0, dialog, [normalized] { QDesktopServices::openUrl(QUrl::fromLocalFile(normalized)); });
    } else {
        show_warning_dialog(dialog, dialog->tr_text("Warning"), dialog->tr_text("Folder does not exist"));
    }
}

void clear_clipboard_history(SettingsDialog *dialog) {
    const auto [confirmed, delete_all] = show_confirm_checkbox_dialog(
        dialog, dialog->tr_text("Confirm Clear"), dialog->tr_text("Are you sure you want to clear all clipboard history?\nThis action cannot be undone."),
        dialog->tr_text("Also delete pinned and grouped content"));
    if (!confirmed) return;
    auto &cm = ClipboardManager::instance();
    const bool cleared = cm.is_available() && (delete_all ? cm.clear_history() : cm.clear_unpinned_ungrouped());
    if (cleared) {
        show_info_dialog(dialog, dialog->tr_text("Success"), dialog->tr_text("Clipboard history cleared successfully"));
        dialog->refresh_clipboard_size(800);
    } else {
        show_warning_dialog(dialog, dialog->tr_text("Error"), dialog->tr_text("Failed to clear clipboard history"));
    }
}

// Theme, font size and opacity of the clipboard window.
void build_appearance_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *config = dialog->config_manager;

    auto *theme_card = new SettingCard(FluentIcon::Brush, dialog->tr_text("Theme"), {}, grp);
    auto *theme_btn = new ColorSwatchButton(theme_card);
    dialog->set_attr("_clip_theme_btn", theme_btn);
    dialog->clip_theme_name = config->get_clipboard_theme();
    apply_clip_theme_btn_style(theme_btn, *dialog->clip_theme_name);
    QObject::connect(theme_btn, &QPushButton::clicked, dialog, [dialog, theme_btn] {
        auto *menu = new QMenu(dialog);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->setStyleSheet(theme_menu_style() + QString(" QMenu { padding: %1px; }").arg(dialog_scaled(4)));
        auto buttons = std::make_shared<std::vector<std::pair<QString, ColorSwatchButton *>>>();
        auto update_btns = [buttons](const QString &selected) {
            for (const auto &[name, btn] : *buttons) {
                // The check is drawn on the swatch's own background, so its shade follows the swatch, not the UI theme.
                // An SVG rather than ✓, which is not in the UI fonts and falls back differently on each Windows version.
                btn->setIcon(name == selected ? tinted_icon(FluentIcon::Check, name == "dark" ? "#FFFFFF" : "#333333") : QIcon());
                btn->setSelected(name == selected);
            }
        };
        for (const auto &[tname, swatch] : clipboard::PRESET_THEME_SWATCHES()) {
            auto *action = new QWidgetAction(menu);
            auto *btn = new ColorSwatchButton(menu);
            btn->setFixedWidth(theme_btn->width());
            btn->setBaseIconSize(14);
            apply_clip_theme_btn_style(btn, tname);
            QObject::connect(btn, &QPushButton::clicked, menu, [dialog, theme_btn, menu, update_btns, name = tname] {
                dialog->clip_theme_name = name;
                apply_clip_theme_btn_style(theme_btn, name);
                update_btns(name);
                menu->close();
                // The theme is held on the dialog; no control signal schedules the save.
                dialog->schedule_save();
            });
            action->setDefaultWidget(btn);
            menu->addAction(action);
            buttons->emplace_back(tname, btn);
        }
        // Built on click, outside the page build's configure_dialog_controls pass.
        configure_dialog_controls(*menu);
        update_btns(dialog->clip_theme_name.value_or(QString()));
        menu->popup(theme_btn->mapToGlobal(theme_btn->rect().bottomLeft()));
    });
    theme_card->addControl(theme_btn);
    grp->addSettingCard(theme_card);

    std::vector<std::pair<QString, QVariant>> font_sizes;
    for (const QVariant &size : config->get_clipboard_font_size_options().toList()) font_sizes.emplace_back(QString("%1px").arg(size.toLongLong()), size);
    add_combo_card(dialog, grp, FluentIcon::FontSize, "Font Size", nullptr, "_clip_font_combo", font_sizes, config->get_clipboard_font_size());

    std::vector<std::pair<QString, QVariant>> opacities;
    for (const QVariant &percent : config->get_clipboard_window_opacity_options().toList())
        opacities.emplace_back(percent.toLongLong() == 0 ? dialog->tr_text("Opaque") : QString("%1%").arg(percent.toLongLong()), percent);
    add_combo_card(dialog, grp, FluentIcon::Transparent, "Opacity", nullptr, "_clip_opacity_combo", opacities, config->get_clipboard_window_opacity());
}

// The preset separators and Custom, whose text is typed into the field beside it with \n and \t escapes.
void build_separator_card(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *card = new SettingCard(FluentIcon::Alignment, dialog->tr_text("Separator"), dialog->tr_text("Placed between the items pasted together"), grp);
    auto *edit = new LineEdit(card);
    edit->setPlaceholderText(window_tr("Custom, \\n for a new line"));
    edit->setMinimumWidth(dialog_scaled(150));
    auto *combo = new ComboBox(card->controlContainer);
    const std::vector<std::pair<const char *, QString>> presets{
        {"New Line", "\n"}, {"Blank Line", "\n\n"}, {"Space", " "}, {"Tab", "\t"}, {"Comma", ", "}, {"No Separator", ""},
    };
    for (const auto &[label, value] : presets) combo->addItem(window_tr(label), value);
    combo->addItem(dialog->tr_text("Custom"));
    dialog->set_attr("clipboard_separator_combo", combo);
    dialog->set_attr("clipboard_separator_edit", edit);
    QObject::connect(combo, &QComboBox::currentIndexChanged, edit, [combo, edit] { edit->setVisible(!combo->currentData().isValid()); });
    QObject::connect(combo, &QComboBox::activated, edit, [combo, edit] {
        if (!combo->currentData().isValid()) edit->setFocus();
    });
    card->addControl(edit);
    card->addControl(combo);
    select_clipboard_separator(dialog, dialog->config_manager->get_clipboard_multi_paste_separator());
    grp->addSettingCard(card);
}
}

const std::set<QString> CLIPBOARD_BEHAVIOR_KEYS = {
    "clipboard_open_position", "clipboard_group_bar_position", "clipboard_preserve_search", "clipboard_show_metadata",
    "clipboard_display_lines", "clipboard_image_size", "clipboard_hide_grouped_in_history", "clipboard_group_add_position", "clipboard_auto_paste",
    "clipboard_close_after_paste", "clipboard_close_on_click_outside", "clipboard_move_to_top_on_paste", "clipboard_paste_with_html", "clipboard_multi_paste_order",
    "clipboard_multi_paste_keep_merged", "clipboard_record_private",
};

QString escape_separator(const QString &text) {
    QString escaped = text;
    escaped.replace("\\", "\\\\").replace("\n", "\\n").replace("\t", "\\t");
    return escaped;
}

QString unescape_separator(const QString &text) {
    QString out;
    qsizetype index = 0;
    while (index < text.size()) {
        const QString pair = text.mid(index, 2);
        if (pair == "\\n" || pair == "\\t" || pair == "\\\\") {
            out += pair == "\\n" ? "\n" : pair == "\\t" ? "\t" : "\\";
            index += 2;
        } else {
            out += text[index];
            index += 1;
        }
    }
    return out;
}

QString clipboard_separator_value(const SettingsDialog *dialog) {
    auto *combo = dialog->attr<QComboBox>("clipboard_separator_combo");
    auto *edit = dialog->attr<QLineEdit>("clipboard_separator_edit");
    if (!combo || !edit) return dialog->config_manager->get_clipboard_multi_paste_separator();
    return combo->currentData().isValid() ? combo->currentData().toString() : unescape_separator(edit->text());
}

void select_clipboard_separator(SettingsDialog *dialog, const QString &separator) {
    auto *combo = dialog->attr<QComboBox>("clipboard_separator_combo");
    auto *edit = dialog->attr<QLineEdit>("clipboard_separator_edit");
    if (!combo || !edit) return;
    const int preset = combo->findData(separator);
    edit->setText(preset >= 0 ? QString() : escape_separator(separator));
    combo->setCurrentIndex(preset >= 0 ? preset : combo->count() - 1);
    edit->setVisible(preset < 0);
}

void apply_clip_theme_btn_style(QWidget *btn, const QString &name) {
    auto *swatch_btn = qobject_cast<ColorSwatchButton *>(btn);
    if (!swatch_btn) return;
    for (const auto &[theme_name, swatch] : clipboard::PRESET_THEME_SWATCHES()) {
        if (theme_name != name) continue;
        const auto &[accent, bg] = swatch;
        swatch_btn->setFill(QString("qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 %1, stop:0.5 %1, stop:0.5 %2, stop:1 %2)").arg(bg, accent));
        return;
    }
}

PageBuild create_clipboard_page(SettingsDialog *dialog) {
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));

    // ════ Basic settings ════
    auto *grp_basic = new SettingsCardGroup(dialog->tr_text("General"), view, "clipboard");
    auto *enabled_card = new SwitchSettingCard(FluentIcon::Paste, dialog->tr_text("Enable Clipboard Manager"), dialog->tr_text("Monitor and manage clipboard history"), grp_basic);
    enabled_card->setChecked(dialog->config_manager->get_clipboard_enabled());
    dialog->set_attr("clipboard_enabled_toggle", enabled_card);
    grp_basic->addSettingCard(enabled_card);
    add_switch_card(dialog, grp_basic, FluentIcon::Hide, "Record Content Marked Private",
                    "Copies from private browser windows and password managers are skipped by default. When on, they are recorded too, "
                    "passwords included, in plain text.",
                    "clipboard_record_private");

    auto *position_card = new SettingCard(FluentIcon::Layout, dialog->tr_text("Window Position"), dialog->tr_text("Where the clipboard window appears when it opens"), grp_basic);
    auto *position_combo = new ComboBox(position_card->controlContainer);
    position_combo->addItem(dialog->tr_text("Follow Mouse"), QString("cursor"));
    position_combo->addItem(dialog->tr_text("Last Position"), QString("previous"));
    const int position_index = position_combo->findData(dialog->config_manager->get_clipboard_open_position());
    position_combo->setCurrentIndex(std::max(0, position_index));
    dialog->behavior_controls.emplace_back("clipboard_open_position", position_combo);
    position_card->addControl(position_combo);
    grp_basic->addSettingCard(position_card);

    auto *bar_card = new SettingCard(FluentIcon::Layout, dialog->tr_text("Group Bar Position"), dialog->tr_text("Where the group bar sits in the clipboard window"), grp_basic);
    choice_combo(dialog, bar_card, "clipboard_group_bar_position",
                 {{dialog->tr_text("Right"), QString("right")}, {dialog->tr_text("Left"), QString("left")}, {dialog->tr_text("Top"), QString("top")}});
    grp_basic->addSettingCard(bar_card);
    add_switch_card(dialog, grp_basic, FluentIcon::Search, "Preserve Search on Reopen", "Keep the search text when the clipboard window opens again",
                    "clipboard_preserve_search");
    layout->addWidget(grp_basic);
    co_await next_piece;

    // ════ Data ════
    auto *grp_data = new SettingsCardGroup(dialog->tr_text("History"), view, "clipboard");
    auto *storage_card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Data Storage Location"), get_clipboard_db_path(dialog), grp_data);
    dialog->set_attr("_clipboard_storage_card", storage_card);
    auto *change_folder_btn = new PushButton(dialog->tr_text("Change"), storage_card->controlContainer);
    QObject::connect(change_folder_btn, &QPushButton::clicked, dialog, [dialog] {
        QPointer<SettingsDialog> guard(dialog);
        dialog->clipboard_move_thread = change_clipboard_data_location(dialog, [guard](const QString &new_db_path) {
            if (!guard) return;
            set_storage_path_label(guard, new_db_path);
            sync_single_file_toggle(guard);
            guard->refresh_clipboard_size();
        });
    });
    auto *open_folder_btn = new PushButton(dialog->tr_text("Open"), storage_card->controlContainer);
    QObject::connect(open_folder_btn, &QPushButton::clicked, dialog, [dialog] { open_clipboard_data_folder(dialog, clipboard_db_path()); });
    storage_card->addControl(change_folder_btn);
    storage_card->addControl(open_folder_btn);
    grp_data->addSettingCard(storage_card);

    // Applied right away rather than with the other settings: the mode is stored in the database file.
    auto *single_file_card = new SwitchSettingCard(FluentIcon::Document, dialog->tr_text("Single-File Database"),
                                                   dialog->tr_text("Recommended when the data folder is in OneDrive or another sync folder: the "
                                                                   "database stays one complete file. Saving is slightly slower."),
                                                   grp_data);
    dialog->set_attr("_clipboard_single_file_toggle", single_file_card);
    sync_single_file_toggle(dialog);
    QObject::connect(single_file_card, &SwitchSettingCard::checkedChanged, dialog, [dialog](bool on) { set_clipboard_single_file(dialog, on); });
    grp_data->addSettingCard(single_file_card);

    auto *limit_card = new SettingCard(FluentIcon::History, dialog->tr_text("History Limit"), dialog->tr_text("Maximum number of items to keep (0 = unlimited)"), grp_data);
    auto *limit_spin = new SpinBox(limit_card->controlContainer);
    limit_spin->setRange(0, 10000);
    limit_spin->setValue(static_cast<int>(dialog->config_manager->get_clipboard_history_limit()));
    dialog->set_attr("clipboard_history_limit_spin", limit_spin);
    limit_card->addControl(limit_spin);
    grp_data->addSettingCard(limit_card);

    auto *cleanup_card = new SettingCard(FluentIcon::Delete, dialog->tr_text("Clear Clipboard History"), dialog->tr_text("Delete all clipboard history records"), grp_data);
    // The result sits left of the control column so the buttons line up with other cards.
    auto *size_label = new CaptionLabel(QString::fromUtf8("…"), cleanup_card);
    // CaptionLabel wraps and may shrink to zero width (for card descriptions); this one-line result sizes to its content.
    size_label->setWordWrap(false);
    size_label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    dialog->set_attr("_clipboard_size_label", size_label);
    // The scan runs off the UI thread; history grows while the window is hidden, so it repeats on show and activation.
    dialog->clipboard_size_refresh = dialog->add_external_refresh([] { return calc_clipboard_storage_size(); }, [size_label](const QString &size) {
        size_label->setText(size.isEmpty() ? QString::fromUtf8("—") : size);
    });
    cleanup_card->hBoxLayout->insertWidget(cleanup_card->hBoxLayout->count() - 1, size_label);
    auto *clear_btn = new PrimaryPushButton(dialog->tr_text("Clear History"), cleanup_card->controlContainer);
    QObject::connect(clear_btn, &QPushButton::clicked, dialog, [dialog] { clear_clipboard_history(dialog); });
    cleanup_card->addControl(clear_btn);
    grp_data->addSettingCard(cleanup_card);
    layout->addWidget(grp_data);
    co_await next_piece;

    // ════ Appearance ════
    auto *grp_appearance = new SettingsCardGroup(dialog->tr_text("Appearance"), view, "clipboard");
    build_appearance_section(dialog, grp_appearance);
    layout->addWidget(grp_appearance);
    co_await next_piece;

    // ════ List ════
    auto *grp_list = new SettingsCardGroup(dialog->tr_text("List Display"), view, "clipboard");
    add_switch_card(dialog, grp_list, FluentIcon::DateTime, "Show Time", "Show when each item was copied", "clipboard_show_metadata");
    auto *lines_card = new SettingCard(FluentIcon::Alignment, dialog->tr_text("Max Display Lines"), dialog->tr_text("Longer text wraps onto at most this many lines"), grp_list);
    std::vector<std::pair<QString, QVariant>> lines;
    for (int count = 1; count <= 5; ++count) lines.emplace_back(window_tr("%n line(s)", count), count);
    choice_combo(dialog, lines_card, "clipboard_display_lines", lines);
    grp_list->addSettingCard(lines_card);
    auto *image_card = new SettingCard(FluentIcon::Camera, dialog->tr_text("Image Size"), dialog->tr_text("Size of image thumbnails in the list"), grp_list);
    choice_combo(dialog, image_card, "clipboard_image_size",
                 {{dialog->tr_text("Small"), QString("small")}, {dialog->tr_text("Medium"), QString("medium")}, {dialog->tr_text("Large"), QString("large")}});
    grp_list->addSettingCard(image_card);
    add_switch_card(dialog, grp_list, FluentIcon::Hide, "Hide Grouped Items from History", "Items in a group no longer show in Clipboard History; filter groups still list them",
                    "clipboard_hide_grouped_in_history");
    auto *group_add_card = new SettingCard(FluentIcon::Sync, dialog->tr_text("Placement in Groups"),
                                           dialog->tr_text("Where an item goes when added to a group; pinned items stay on top"), grp_list);
    choice_combo(dialog, group_add_card, "clipboard_group_add_position",
                 {{dialog->tr_text("At the Top"), QString("top")}, {dialog->tr_text("At the Bottom"), QString("bottom")}});
    grp_list->addSettingCard(group_add_card);
    layout->addWidget(grp_list);
    co_await next_piece;

    // ════ Paste ════
    auto *grp_paste = new SettingsCardGroup(dialog->tr_text("Paste"), view, "clipboard");
    add_switch_card(dialog, grp_paste, FluentIcon::Paste, "Auto Paste After Selection", "Automatically send Ctrl+V after selecting an item", "clipboard_auto_paste");
    add_switch_card(dialog, grp_paste, FluentIcon::Close, "Close After Paste", "Turn off to paste several items in a row", "clipboard_close_after_paste");
    add_switch_card(dialog, grp_paste, FluentIcon::Hide, "Close When Clicking Outside", "Turn off to keep it open while you use other windows", "clipboard_close_on_click_outside");
    add_switch_card(dialog, grp_paste, FluentIcon::History, "Move to Top After Paste", "A pasted item moves to the top of the history", "clipboard_move_to_top_on_paste");
    add_switch_card(dialog, grp_paste, FluentIcon::Font, "Paste with Format", "Keep fonts, colors and links when pasting formatted text", "clipboard_paste_with_html");
    layout->addWidget(grp_paste);
    co_await next_piece;

    // ════ Multi-select paste ════
    auto *grp_multi = new SettingsCardGroup(dialog->tr_text("Multi-Select Paste"), view, "clipboard");
    build_separator_card(dialog, grp_multi);
    auto *order_card = new SettingCard(FluentIcon::Sync, dialog->tr_text("Paste Order"), dialog->tr_text("The order the selected items are pasted in"), grp_multi);
    choice_combo(dialog, order_card, "clipboard_multi_paste_order",
                 {{dialog->tr_text("First Selected First"), QString("oldest_first")}, {dialog->tr_text("Last Selected First"), QString("newest_first")}});
    grp_multi->addSettingCard(order_card);
    add_switch_card(dialog, grp_multi, FluentIcon::Save, "Record Merged Content", "Add the combined content to the history as a new item",
                    "clipboard_multi_paste_keep_merged");
    layout->addWidget(grp_multi);
    co_await next_piece;

    auto *grp_special_paste = new SettingsCardGroup(dialog->tr_text("Special Paste"), view, "clipboard");
    auto *special_paste_card = new SettingCard(FluentIcon::Paste, dialog->tr_text("Special Paste Menu"),
                                               dialog->tr_text("Choose which paste options appear and arrange their order."), grp_special_paste);
    dialog->clipboard_special_paste_entries = special_paste::load(dialog->config_manager);
    auto *manage_btn = new PushButton(dialog->tr_text("Manage"), special_paste_card->controlContainer);
    dialog->set_attr("special_paste_manage_btn", manage_btn);
    QObject::connect(manage_btn, &QPushButton::clicked, dialog, [dialog] { manage_special_paste(dialog); });
    special_paste_card->addControl(manage_btn);
    grp_special_paste->addSettingCard(special_paste_card);
    layout->addWidget(grp_special_paste);
    co_await next_piece;

    layout->addWidget(page_hint(view, dialog->tr_text("💡 Hint: Set clipboard hotkey in Shortcuts settings.")));

    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}

QString clipboard_storage_size_text() { return calc_clipboard_storage_size(); }
}
