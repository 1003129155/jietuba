#include "clipboard_test_support.h"
#include "clipboard/controllers/foreground_tracker.h"
#include "clipboard/core/storage_move.h"
#include "clipboard/ui/panels/setting_panel.h"
#include "clipboard/ui/theme/theme_styles.h"
#include "clipboard/ui/theme/themes.h"
#include "clipboard/ui/widgets/item_delegate.h"
#include "clipboard/ui/widgets/preview_popup.h"
#include "clipboard/ui/widgets/quick_edit_popup.h"
#include "core/native.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "settings/special_paste.h"
#include "ui/fluent_lite/cards.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/segmented.h"
#include "ui/fluent_lite/theme.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/special_paste_dialog.h"
#include <QBuffer>
#include <QDesktopServices>
#include <QFontInfo>
#include <QGuiApplication>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QStyleOptionViewItem>
#include <QTest>
#include <QToolButton>
#include <QWidgetAction>
#include <algorithm>
#include <array>
#include <cmath>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace clipboard_test;

namespace {
ClipboardItem make_item(qint64 id, const QString &type, const QString &content) {
    ClipboardItem item;
    item.id = id;
    item.content_type = type;
    item.content = content;
    item.created_at = QDateTime(QDate(2026, 10, 1), QTime(9, 30));
    return item;
}

void add_row(QListWidget &list, const ClipboardItem &item) {
    auto *row = new QListWidgetItem(&list);
    row->setData(ROLE_ITEM_ID, item.id);
    row->setData(ROLE_ITEM_DATA, QVariant::fromValue(item));
}

// One row painted at its own height onto a plain ground.
QImage paint_row_image(const ClipboardItemDelegate &delegate, QListWidget &list, int row, int width, const QColor &ground) {
    QStyleOptionViewItem option;
    option.rect = QRect(0, 0, width, 0);
    const QModelIndex index = list.model()->index(row, 0);
    option.rect.setHeight(delegate.sizeHint(option, index).height());
    QImage image(option.rect.size(), QImage::Format_ARGB32);
    image.fill(ground);
    QPainter painter(&image);
    delegate.paint(&painter, option, index);
    return image;
}

QString png_data_url(const QSize &size) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(Qt::darkGreen);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return "data:image/png;base64," + QString::fromLatin1(bytes.toBase64());
}
}

class UrlCatcher : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls << url; }
};

// The clipboard's smaller pieces: row painting, the hover preview and quick edit popups,
// the gear menu on its own, theme styles, foreground tracking and the settings page's data actions.
class ClipboardWidgetTests : public QObject {
    Q_OBJECT
    Environment env_;
    UrlCatcher urls_;

private slots:
    void initTestCase() {
        QVERIFY(env_.init(this));
        QDesktopServices::setUrlHandler("file", &urls_, "open");
    }

    void cleanupTestCase() { QDesktopServices::unsetUrlHandler("file"); }

    void init() {
        QVERIFY(env_.fresh_database());
        urls_.urls.clear();
    }

    void decodedThumbnailsAreKeptForAtMost256Images() {
        ClipboardItemDelegate::clear_thumb_cache();
        QListWidget list;
        list.resize(360, 400);
        ClipboardItemDelegate delegate(&list, get_theme_manager()->get_current_theme(), 15, false);
        for (int n = 0; n < 300; ++n) {
            auto item = make_item(n + 1, "image", "[image]");
            item.thumbnail = png_data_url(QSize(10 + n, 10));
            add_row(list, item);
        }
        const QImage first = paint_row_image(delegate, list, 0, 360, Qt::white);
        QVERIFY(!paint_row_image(delegate, list, 0, 360, Qt::white).isNull());
        // Painting the row again reuses its decoded thumbnail.
        QCOMPARE(ClipboardItemDelegate::cached_thumb_count(), 1);
        for (int row = 1; row < list.count(); ++row) paint_row_image(delegate, list, row, 360, Qt::white);
        QCOMPARE(ClipboardItemDelegate::cached_thumb_count(), 256);
        // A thumbnail dropped from the cache is decoded again and paints the same.
        QCOMPARE(paint_row_image(delegate, list, 0, 360, Qt::white), first);
        ClipboardItemDelegate::clear_thumb_cache();
    }

    void quickEditKeysSaveCancelAndPaste() {
        QWidget owner;
        QuickEditPopup popup(&owner);
        QSignalSpy finished(&popup, &QuickEditPopup::finished);
        auto item = make_item(5, "text", "body");
        item.html_content = "<b>body</b>";
        const Theme theme = get_theme_manager()->get_current_theme();
        popup.open_for(item, QPoint(200, 200), QRect(300, 100, 200, 300), theme);
        QVERIFY(popup.is_open());
        QCOMPARE(popup.editor->toPlainText(), QString("body"));
        QVERIFY(!popup.format_hint->text().isEmpty());
        QVERIFY(popup.format_hint->isVisibleTo(&popup));
        popup.editor->setPlainText("changed");
        QTest::keyClick(popup.editor, Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(finished.size(), 1);
        auto result = finished.last().first().value<QuickEditResult>();
        QCOMPARE(result.item_id, qint64(5));
        QCOMPARE(result.text.value_or(QString()), QString("changed"));
        QVERIFY(!result.paste);
        QVERIFY(result.save);
        QVERIFY(!popup.is_open());

        item.html_content.reset();
        popup.open_for(item, QPoint(200, 200), QRect(), theme);
        QVERIFY(popup.format_hint->text().isEmpty());
        QVERIFY(!popup.format_hint->isVisibleTo(&popup));
        QTest::keyClick(popup.editor, Qt::Key_Return, Qt::ControlModifier | Qt::ShiftModifier);
        result = finished.last().first().value<QuickEditResult>();
        QVERIFY(result.paste && result.save);
        // Paste alone hands over the text without saving it.
        popup.open_for(item, QPoint(200, 200), QRect(), theme);
        popup.editor->setPlainText("for one paste");
        QTest::keyClick(popup.editor, Qt::Key_Return, Qt::AltModifier);
        result = finished.last().first().value<QuickEditResult>();
        QCOMPARE(result.text.value_or(QString()), QString("for one paste"));
        QVERIFY(result.paste && !result.save);
        popup.open_for(item, QPoint(200, 200), QRect(), theme);
        popup.paste_button->click();
        result = finished.last().first().value<QuickEditResult>();
        QVERIFY(result.paste && !result.save);

        popup.open_for(item, QPoint(200, 200), QRect(), theme);
        QTest::keyClick(popup.editor, Qt::Key_Escape);
        QVERIFY(!finished.last().first().value<QuickEditResult>().text);

        popup.open_for(item, QPoint(200, 200), QRect(), theme);
        popup.save_and_paste_button->click();
        result = finished.last().first().value<QuickEditResult>();
        QVERIFY(result.paste && result.save);
        popup.open_for(item, QPoint(200, 200), QRect(), theme);
        popup.save_button->click();
        result = finished.last().first().value<QuickEditResult>();
        QVERIFY(!result.paste && result.save);
        // Focus leaving keeps the text and says so.
        popup.open_for(item, QPoint(200, 200), QRect(), theme);
        popup.close_for_focus_loss();
        result = finished.last().first().value<QuickEditResult>();
        QVERIFY(result.focus_left && result.save && !result.paste);
        // The editor shows line ends and no-break spaces as others; text left as it was is still the item's own.
        const QString content = QString("one\r\ntwo") + QChar(0xA0) + "three";
        popup.open_for(make_item(6, "text", content), QPoint(200, 200), QRect(), theme);
        QVERIFY(popup.editor->toPlainText() != content);
        popup.close_for_focus_loss();
        QCOMPARE(finished.last().first().value<QuickEditResult>().text.value_or(QString()), content);
        // Finishing twice reports once.
        const int count = finished.size();
        popup.cancel();
        QCOMPARE(finished.size(), count);
    }

    void theGearPanelFollowsThePanelScaleNotTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_ui_scale().set_percent(100);
            get_dialog_scale().set_percent(100);
        });
        QWidget parent;
        auto width_now = [&parent] {
            SettingPanelOptions options;
            options.tr = [](const char *text) { return QString::fromUtf8(text); };
            SettingPanel panel(&parent, options, THEME_LIGHT());
            panel.setAttribute(Qt::WA_DeleteOnClose, false);
            panel.adjustSize();
            return panel.width();
        };
        const int base = width_now();
        get_dialog_scale().set_percent(150);
        QCOMPARE(width_now(), base);
        get_ui_scale().set_percent(150);
        QVERIFY2(std::abs(width_now() - base * 1.5) <= base * 0.08, qPrintable(QString("%1 at 100%, %2 at 150%").arg(base).arg(width_now())));
    }

    void foregroundTrackingSkipsThisProcess() {
        QVERIFY(!is_alive(0));
        QVERIFY(!get_window_pid(0));
        QVERIFY(get_window_class(0).isEmpty());
        QCOMPARE(get_current_pid(), static_cast<quint32>(QCoreApplication::applicationPid()));
        if (const Hwnd foreground = get_foreground_hwnd()) {
            QVERIFY(is_alive(foreground));
            QVERIFY(get_window_pid(foreground));
        }
        ForegroundWindowTracker tracker;
        tracker.set_excluded([](Hwnd) { return true; });
        tracker.start();
        // Everything excluded: no target.
        QCOMPARE(tracker.target_hwnd(), Hwnd(0));
        QVERIFY(!tracker.sample());
        tracker.stop();
        tracker.set_excluded({});
        tracker.sample();
        tracker.stop();
    }

    void theSingleFileSwitchFollowsTheDatabaseAndRevertsWhenItCannotSwitch() {
        auto &cm = ClipboardManager::instance();
        QVERIFY(!cm.single_file());
        SettingsDialog dialog(env_.config, "");
        dialog.show();
        dialog.on_nav_changed(2, "clipboard");
        auto *card = dialog.attr<SwitchSettingCard>("_clipboard_single_file_toggle");
        QVERIFY(card && card->isEnabled());
        QVERIFY(!card->isChecked());

        // Another connection keeps the database in WAL: the switch goes back and says why.
        const QByteArray path = cm.get_db_path().value_or(QString()).toUtf8();
        char error[256] = {};
        JbClipboard *other = jb_clipboard_open(path.constData(), error, sizeof error);
        QVERIFY2(other, error);
        {
            ModalAnswerer ok(true);
            card->setChecked(true);
            QTRY_COMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("another program"));
        }
        jb_clipboard_free(other);
        QVERIFY(!card->isChecked());
        QVERIFY(!cm.single_file());

        card->setChecked(true);
        QVERIFY(cm.single_file());
        QVERIFY(cm.add_item("one file"));
        QVERIFY(!QFileInfo::exists(QString::fromUtf8(path) + "-wal"));
        card->setChecked(false);
        QVERIFY(!cm.single_file());
    }

    void storageMoveRollsBack_data() {
        QTest::addColumn<QString>("failure");
#ifdef Q_OS_WIN
        QTest::newRow("locked second backup") << QString("locked");
#endif
        QTest::newRow("short read") << QString("short");
        QTest::newRow("cannot activate") << QString("open");
        QTest::newRow("cannot restore") << QString("restore");
    }

    void storageMoveRollsBack() {
        QFETCH(QString, failure);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir source(dir.filePath("source")), target(dir.filePath("target"));
        QVERIFY(source.mkpath("images"));
        QVERIFY(target.mkpath("images"));
        const auto db = source.filePath("clipboard.db");
        const auto dest = target.filePath("clipboard.db");
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
        };
        const auto read = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const QByteArray payload(2 * 1024 * 1024, 'x');
        QVERIFY(write(db, payload));
        QVERIFY(write(source.filePath("images/1"), "source image"));
        QVERIFY(write(dest, "previous db"));
        QVERIFY(write(dest + "-wal", "previous wal"));
        if (failure == "restore") QVERIFY(write(dest + "-shm", "previous shm"));
        QVERIFY(write(target.filePath("images/1"), "previous image"));
#ifdef Q_OS_WIN
        HANDLE lock = INVALID_HANDLE_VALUE;
        if (failure == "locked") {
            lock = CreateFileW((dest + "-wal").toStdWString().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            QVERIFY(lock != INVALID_HANDLE_VALUE);
        }
#endif
        bool activated = false, shortened = false, blocked = false;
        const auto result = move_storage(db, target.path(), [&](const QString &path) {
            activated = read(path) == payload;
            if (failure == "restore") {
                // An unexpected entry occupies the old SHM file's location during recovery.
                blocked = !QFile::exists(target.filePath("clipboard.db-shm")) && target.mkdir("clipboard.db-shm");
            }
            return false;
        }, [&](qint64 done, qint64) {
            if (failure == "short" && !shortened && done < payload.size()) shortened = QFile::resize(db, done);
        });
#ifdef Q_OS_WIN
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
#endif
        QVERIFY(!result.committed);
        QVERIFY(!result.error.isEmpty());
        QCOMPARE(shortened, failure == "short");
        QCOMPARE(activated, failure == "open" || failure == "restore");
        QCOMPARE(read(db), shortened ? payload.left(1024 * 1024) : payload);
        QCOMPARE(read(source.filePath("images/1")), QByteArray("source image"));
        QCOMPARE(read(dest), QByteArray("previous db"));
        QCOMPARE(read(dest + "-wal"), QByteArray("previous wal"));
        QCOMPARE(read(target.filePath("images/1")), QByteArray("previous image"));
        if (failure == "restore") {
            QVERIFY(blocked);
            const auto backups = target.entryList({".clipboard_migration_backup-*"}, QDir::Dirs | QDir::Hidden);
            QCOMPARE(backups.size(), 1);
            QVERIFY(result.error.contains(backups.first()));
            QCOMPARE(read(target.filePath(backups.first() + "/clipboard.db-shm")), QByteArray("previous shm"));
        }
    }

#ifdef Q_OS_WIN
    void storageMoveKeepsWhatAReplacedLinkPointsAt() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir source(dir.filePath("source")), target(dir.filePath("target")), outside(dir.filePath("outside"));
        QVERIFY(source.mkpath(".") && target.mkpath(".") && outside.mkpath("."));
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(source.filePath("clipboard.db"), "moved db"));
        QVERIFY(write(outside.filePath("keep.png"), "elsewhere"));
        const auto link = QDir::toNativeSeparators(target.filePath("images"));
        QCOMPARE(QProcess::execute("cmd.exe", {"/c", "mklink", "/J", link, QDir::toNativeSeparators(outside.path())}), 0);

        const auto result = move_storage(source.filePath("clipboard.db"), target.path(), [](const QString &) { return true; });
        QVERIFY(result.committed);
        QCOMPARE(result.error, QString());
        QVERIFY(QFileInfo::exists(outside.filePath("keep.png")));
        QVERIFY(!QFileInfo::exists(source.filePath("clipboard.db")));
        QVERIFY(QFileInfo::exists(target.filePath("clipboard.db")));
        QVERIFY(target.entryList({".clipboard_migration_*"}, QDir::Dirs | QDir::Hidden).isEmpty());
    }
#endif

    void theSettingsPageMovesClearsAndOpensTheData() {
        const auto group = ClipboardManager::instance().create_group("Keep");
        const auto ids = add_texts({"loose", "grouped", "pinned"});
        QVERIFY(ClipboardManager::instance().move_to_group(ids[1], *group));
        QVERIFY(ClipboardManager::instance().toggle_pin(ids[2]));
        SettingsDialog dialog(env_.config, "");
        dialog.show();
        dialog.on_nav_changed(2, "clipboard");
        auto button = [&dialog](const char *text) -> QPushButton * {
            for (auto *candidate : dialog.findChildren<QPushButton *>())
                if (candidate->text() == settings_tr(text) && candidate->isVisible()) return candidate;
            return nullptr;
        };
        QVERIFY(button("Change") && button("Open") && button("Clear History"));

        // The size is measured when the page opens, without a button.
        auto *size_label = dialog.attr<QLabel>("_clipboard_size_label");
        QVERIFY(size_label);
        QVERIFY(!dialog.has_attr("_clipboard_refresh_btn"));
        QTRY_VERIFY(size_label->text().contains("B"));

        // Opening shows the data folder.
        button("Open")->click();
        QTRY_COMPARE(urls_.urls.size(), 1);
        QCOMPARE(QDir::cleanPath(urls_.urls.first().toLocalFile()), QDir::cleanPath(env_.db_folder()));

        // The same folder, and a folder inside the images folder, are refused.
        {
            FileDialogAnswerer same(env_.db_folder());
            ModalAnswerer ok(true);
            button("Change")->click();
            QVERIFY(same.answered);
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("already the current location"));
        }
        const QString images = ClipboardManager::instance().get_images_dir().value_or(QString());
        QDir().mkpath(QDir(images).filePath("inner"));
        {
            FileDialogAnswerer inside(QDir(images).filePath("inner"));
            ModalAnswerer ok(true);
            button("Change")->click();
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("outside"));
        }

        // Moving copies the database, reopens it there and removes the old files.
        const QString old_db = ClipboardManager::instance().get_db_path().value_or(QString());
        const QString target = QDir::toNativeSeparators(env_.dir.filePath("moved"));
        // A repeated run (check.ps1 -Mode Leak) would find the first run's database there and be asked to replace it.
        QVERIFY(QDir(target).removeRecursively());
        QDir().mkpath(target);
        {
            FileDialogAnswerer move(target);
            button("Change")->click();
            QVERIFY(move.answered);
        }
        const QString new_db = QDir::toNativeSeparators(QDir(target).filePath("clipboard.db"));
        QTRY_COMPARE_WITH_TIMEOUT(env_.config->get_clipboard_db_path(), new_db, 10000);
        QTRY_COMPARE(ClipboardManager::instance().get_db_path().value_or(QString()), new_db);
        // The path is committed before source cleanup. The card changes on completion.
        QTRY_COMPARE(dialog.attr<SettingCard>("_clipboard_storage_card")->contentLabel->text(), new_db);
        QVERIFY(!QFileInfo::exists(old_db));
        QCOMPARE(contents_of(ClipboardManager::instance().get_history()).size(), 3);

        // A folder holding clipboard data asks first; cancelling keeps everything.
        const QString occupied = QDir::toNativeSeparators(env_.dir.filePath("occupied"));
        QDir().mkpath(occupied);
        QFile stale(QDir(occupied).filePath("clipboard.db"));
        QVERIFY(stale.open(QIODevice::WriteOnly));
        stale.close();
        {
            FileDialogAnswerer pick(occupied);
            ModalAnswerer no(false);
            button("Change")->click();
            QCOMPARE(no.answered(), 1);
        }
        QCOMPARE(ClipboardManager::instance().get_db_path().value_or(QString()), new_db);

        // An "images" folder with no clipboard database beside it is someone else's: moving there would replace it.
        const QString pictures = env_.dir.filePath("pictures");
        QVERIFY(QDir().mkpath(QDir(pictures).filePath("images")));
        QFile photo(QDir(pictures).filePath("images/holiday.jpg"));
        QVERIFY(photo.open(QIODevice::WriteOnly));
        photo.close();
        {
            FileDialogAnswerer pick(pictures);
            ModalAnswerer ok(true);
            button("Change")->click();
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("images folder with other files"));
        }
        QVERIFY(photo.exists());
        QCOMPARE(ClipboardManager::instance().get_db_path().value_or(QString()), new_db);

        // Using the data already there switches to it and leaves both folders as they are.
        const QString other = QDir::toNativeSeparators(env_.dir.filePath("other"));
        const QString other_db = QDir::toNativeSeparators(QDir(other).filePath("clipboard.db"));
        QVERIFY(QDir(other).removeRecursively());
        QVERIFY(ClipboardManager::instance().reset_storage(other_db));
        add_texts({"elsewhere"});
        QVERIFY(ClipboardManager::instance().reset_storage(new_db));
        {
            FileDialogAnswerer pick(other);
            ModalAnswerer use(settings_tr("Use That Data"));
            button("Change")->click();
            QCOMPARE(use.answered(), 1);
        }
        QCOMPARE(ClipboardManager::instance().get_db_path().value_or(QString()), other_db);
        QCOMPARE(env_.config->get_clipboard_db_path(), other_db);
        QCOMPARE(contents_of(ClipboardManager::instance().get_history()), QStringList{"elsewhere"});
        QVERIFY(QFileInfo::exists(new_db));
        QCOMPARE(dialog.attr<SettingCard>("_clipboard_storage_card")->contentLabel->text(), other_db);

        // Data that cannot be opened keeps the current database.
        const QString broken = QDir::toNativeSeparators(env_.dir.filePath("broken"));
        QDir().mkpath(broken);
        QFile garbage(QDir(broken).filePath("clipboard.db"));
        QVERIFY(garbage.open(QIODevice::WriteOnly));
        garbage.write(QByteArray(4096, 'x'));
        garbage.close();
        {
            FileDialogAnswerer pick(broken);
            ModalAnswerer use(settings_tr("Use That Data"));
            button("Change")->click();
            QCOMPARE(use.answered(), 2);
            QVERIFY(use.texts.last().contains(settings_tr("Cannot open the clipboard data in the selected folder. The current data is still in use.")));
        }
        QCOMPARE(ClipboardManager::instance().get_db_path().value_or(QString()), other_db);
        QCOMPARE(env_.config->get_clipboard_db_path(), other_db);
        QCOMPARE(contents_of(ClipboardManager::instance().get_history()), QStringList{"elsewhere"});

        // Replacing moves the current data over the folder's own and removes it from the old place.
        const QString occupied_db = QDir::toNativeSeparators(QDir(occupied).filePath("clipboard.db"));
        {
            FileDialogAnswerer pick(occupied);
            ModalAnswerer replace(settings_tr("Replace"));
            button("Change")->click();
            QCOMPARE(replace.answered(), 1);
        }
        QTRY_COMPARE_WITH_TIMEOUT(env_.config->get_clipboard_db_path(), occupied_db, 10000);
        QTRY_COMPARE(ClipboardManager::instance().get_db_path().value_or(QString()), occupied_db);
        QCOMPARE(contents_of(ClipboardManager::instance().get_history()), QStringList{"elsewhere"});
        QTRY_COMPARE(dialog.attr<SettingCard>("_clipboard_storage_card")->contentLabel->text(), occupied_db);
        QVERIFY(!QFileInfo::exists(other_db));

        // Back to the moved data for the rest of the test.
        {
            FileDialogAnswerer pick(target);
            ModalAnswerer use(true);
            button("Change")->click();
            QCOMPARE(use.answered(), 1);
        }
        QCOMPARE(ClipboardManager::instance().get_db_path().value_or(QString()), new_db);

        // Clearing asks and keeps pinned and grouped items unless the box is ticked.
        {
            ModalAnswerer yes(true);
            button("Clear History")->click();
            QTRY_COMPARE(yes.answered(), 2);
        }
        QCOMPARE(contents_of(ClipboardManager::instance().get_history()), (QStringList{"pinned", "grouped"}));
        {
            ModalAnswerer yes(true, true);
            button("Clear History")->click();
            QTRY_COMPARE(yes.answered(), 2);
        }
        QVERIFY(ClipboardManager::instance().get_history().isEmpty());
        {
            ModalAnswerer no(false);
            button("Clear History")->click();
            QCOMPARE(no.answered(), 1);
        }
        dialog.hide();
    }

    // A database that failed to open leaves nothing to move: the page names the path that fails, Change opens the
    // chosen folder instead, and a folder that cannot be opened either leaves things as they were.
    void theSettingsPageReopensTheDataWhenTheDatabaseCouldNotOpen() {
        auto &cm = ClipboardManager::instance();
        const auto write_garbage = [this](const char *folder) {
            const QString db = QDir::toNativeSeparators(env_.dir.filePath(QString("%1/clipboard.db").arg(folder)));
            QDir().mkpath(QFileInfo(db).absolutePath());
            QFile file(db);
            if (file.open(QIODevice::WriteOnly)) file.write(QByteArray(4096, 'x'));
            return db;
        };
        const QString failing_db = write_garbage("failing");
        QCOMPARE(QFileInfo(failing_db).size(), 4096);
        env_.config->set_clipboard_db_path(failing_db);
        QVERIFY(!cm.reset_storage(failing_db));
        QVERIFY(!cm.is_available());
        QCOMPARE(cm.configured_db_path(), failing_db);

        int recovered = 0;
        const auto clear_handler = qScopeGuard([&cm] { cm.set_recovered_handler({}); });
        cm.set_recovered_handler([&recovered] { ++recovered; });
        SettingsDialog dialog(env_.config, "");
        dialog.show();
        dialog.on_nav_changed(2, "clipboard");
        auto button = [&dialog](const char *text) -> QPushButton * {
            for (auto *candidate : dialog.findChildren<QPushButton *>())
                if (candidate->text() == settings_tr(text) && candidate->isVisible()) return candidate;
            return nullptr;
        };
        auto *card = dialog.attr<SettingCard>("_clipboard_storage_card");
        QVERIFY(card && button("Change") && button("Open"));
        QCOMPARE(card->contentLabel->text(), QString("%1 (%2)").arg(failing_db, settings_tr("Clipboard module not available")));
        QVERIFY(!dialog.attr<SwitchSettingCard>("_clipboard_single_file_toggle")->isEnabled());

        button("Open")->click();
        QTRY_COMPARE(urls_.urls.size(), 1);
        QCOMPARE(QDir::cleanPath(urls_.urls.first().toLocalFile()), QDir::cleanPath(QFileInfo(failing_db).absolutePath()));

        const QString other_failing_db = write_garbage("also_failing");
        QCOMPARE(QFileInfo(other_failing_db).size(), 4096);
        {
            FileDialogAnswerer pick(QFileInfo(other_failing_db).absolutePath());
            ModalAnswerer ok(true);
            button("Change")->click();
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains(settings_tr("Cannot open the clipboard data in the selected folder.")));
            QVERIFY(!ok.texts.first().contains(settings_tr("The current data is still in use.")));
        }
        QVERIFY(!cm.is_available());
        QCOMPARE(env_.config->get_clipboard_db_path(), failing_db);
        QCOMPARE(recovered, 0);

        const QString target = QDir::toNativeSeparators(env_.dir.filePath("reopened"));
        QVERIFY(QDir(target).removeRecursively());
        QDir().mkpath(target);
        {
            FileDialogAnswerer pick(target);
            button("Change")->click();
            QVERIFY(pick.answered);
        }
        const QString new_db = QDir::toNativeSeparators(QDir(target).filePath("clipboard.db"));
        QVERIFY(cm.is_available());
        QCOMPARE(cm.get_db_path().value_or(QString()), new_db);
        QCOMPARE(env_.config->get_clipboard_db_path(), new_db);
        QCOMPARE(card->contentLabel->text(), new_db);
        QVERIFY(dialog.attr<SwitchSettingCard>("_clipboard_single_file_toggle")->isEnabled());
        QCOMPARE(recovered, 1);

        // Once: reopening a database that was available does not run it again.
        cm.set_recovered_handler([&recovered] { ++recovered; });
        QVERIFY(cm.reset_storage(new_db));
        QCOMPARE(recovered, 1);
        dialog.hide();
    }
};

QTEST_MAIN(ClipboardWidgetTests)
#include "test_clipboard_widgets.moc"
