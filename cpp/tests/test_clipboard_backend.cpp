#include "clipboard_test_support.h"
#include "save_dialog_answerer.h"
#include "clipboard/controllers/clipboard_controller.h"
#include "collage/collage_card.h"
#include "collage/collage_window.h"
#include "clipboard/ui/dialogs/manage_dialog.h"
#include "clipboard/ui/windows/pin_window.h"
#include "clipboard/ui/widgets/item_drag.h"
#include "core/clipboard_utils.h"
#include "core/native.h"
#include "core/constants.h"
#include "core/save.h"
#include "core/ui_scale.h"
#include "clipboard/ui/widgets/reorder_list.h"
#include "pin/pin_manager.h"
#include "pin/pin_text_content.h"
#include "pin/pin_window.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/segmented.h"
#include <QBuffer>
#include <QClipboard>
#include <QFile>
#include <QImageReader>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QMutex>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstring>
#ifdef Q_OS_WIN
#include <windows.h>
#include <imm.h>
#include <shellapi.h>
#include <shlobj.h>
#else
#include "mac_test_pasteboard.h"
// The codes set_key_sender_for_test reports; "ctrl" is the Command key outside Windows.
constexpr unsigned char VK_CONTROL = 0x11;
#endif
#include <atomic>
#include <cstdlib>
#include <memory>

using namespace clipboard_test;

namespace {
QImage solid(const QSize &size, const QColor &color) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    return image;
}

std::optional<ClipboardItem> find_item(const QString &content_type, const std::function<bool(const ClipboardItem &)> &match = {}) {
    for (const auto &item : ClipboardManager::instance().get_history(0, 100))
        if (item.content_type == content_type && (!match || match(item))) return item;
    return std::nullopt;
}

#ifdef Q_OS_WIN
// Read through Win32: under the offscreen platform QClipboard is a private one, not the system's.
QSize system_clipboard_image_size() {
    QSize size;
    if (!OpenClipboard(nullptr)) return size;
    if (HANDLE data = GetClipboardData(CF_DIB)) {
        if (const auto *header = static_cast<const BITMAPINFOHEADER *>(GlobalLock(data))) {
            size = QSize(header->biWidth, std::abs(header->biHeight));
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return size;
}
#else
QSize system_clipboard_image_size() { return mac_test::pasteboard_image_size(); }
#endif

// Writes text with the color picker's marker format, as the picker does through Qt.
// Text plus one more format holding size bytes of data.
#ifdef Q_OS_WIN
bool write_text_with_format(const QString &text, const char *format, const void *data, size_t size) {
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();
    const std::wstring wide = text.toStdWString();
    const auto put = [](UINT format, const void *data, size_t size) {
        HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, size);
        std::memcpy(GlobalLock(handle), data, size);
        GlobalUnlock(handle);
        SetClipboardData(format, handle);
    };
    put(CF_UNICODETEXT, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
    put(RegisterClipboardFormatA(format), data, size);
    CloseClipboard();
    return true;
}
#else
bool write_text_with_format(const QString &text, const char *format, const void *data, size_t size) {
    return mac_test::write_text_with_type(text, format, QByteArray(static_cast<const char *>(data), static_cast<qsizetype>(size)));
}
#endif

bool write_marked_color(const QString &text) { return write_text_with_format(text, jb_clipboard_color_marker_format(), "1", 1); }

// The formats Windows defines for keeping a copy out of clipboard history, as private browser windows
// (CanIncludeInClipboardHistory = 0) and password managers write them.
bool write_history_marked_text(const QString &text, const char *format, quint32 value = 0) {
    return write_text_with_format(text, format, &value, sizeof value);
}

#ifdef Q_OS_WIN
QStringList system_clipboard_files() {
    QStringList files;
    if (!OpenClipboard(nullptr)) return files;
    if (HANDLE data = GetClipboardData(CF_HDROP)) {
        auto *drop = static_cast<HDROP>(GlobalLock(data));
        const UINT count = drop ? DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) : 0;
        for (UINT index = 0; index < count; ++index) {
            wchar_t path[MAX_PATH] = {};
            DragQueryFileW(drop, index, path, MAX_PATH);
            files << QString::fromWCharArray(path);
        }
        if (drop) GlobalUnlock(data);
    }
    CloseClipboard();
    return files;
}
#else
QStringList system_clipboard_files() { return mac_test::pasteboard_files(); }
#endif

ClipboardItem stored_image_item(qint64 id, const QString &image_id, const QString &thumbnail = {}) {
    ClipboardItem item;
    item.id = id;
    item.content = "[image]";
    item.content_type = "image";
    item.image_id = image_id;
    if (!thumbnail.isEmpty()) item.thumbnail = thumbnail;
    return item;
}

ClipboardItem file_item(qint64 id, const QStringList &paths) {
    ClipboardItem item;
    item.id = id;
    item.content_type = "file";
    item.content = QString::fromUtf8(QJsonDocument(QJsonObject{{"files", QJsonArray::fromStringList(paths)}}).toJson(QJsonDocument::Compact));
    return item;
}

ClipboardItem text_item(qint64 id, const QString &text) {
    ClipboardItem item;
    item.id = id;
    item.content = text;
    item.content_type = "text";
    return item;
}

QString png_data_url(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return "data:image/png;base64," + QString::fromLatin1(bytes.toBase64());
}

// Holds every picture load of the preview in flight until released.
struct LoadGate {
    QSemaphore semaphore;
    std::atomic<int> entered{0};
    std::atomic<QThread *> thread{nullptr};
};
}

// SQLite is linked into the native library.
extern "C" {
int sqlite3_open(const char *filename, void **connection);
int sqlite3_exec(void *connection, const char *statement, int (*callback)(void *, int, char **, char **), void *user, char **error);
int sqlite3_close(void *connection);
}

// The backend over a real database, and the watcher reading the real system clipboard:
// copied text, images and files are recorded, images keep their pixels for pins, previews,
// stitching and the manage window. Writes the system clipboard; needs no visible desktop.
class ClipboardBackendTests : public QObject {
    Q_OBJECT
    Environment env_;
    QMutex lock_;
    QList<ClipboardItem> received_;

    ClipboardManager &manager() { return ClipboardManager::instance(); }

    void start_watching() {
        manager().start_monitoring([this](const ClipboardItem &item) {
            QMutexLocker locker(&lock_);
            received_ << item;
        });
        // The watcher thread registers its listener shortly after starting; earlier changes are not seen.
        QTest::qWait(500);
    }

    int received_count() {
        QMutexLocker locker(&lock_);
        return static_cast<int>(received_.size());
    }

    // Copies an image and waits until the watcher records it.
    std::optional<ClipboardItem> record_image(const QImage &image) {
        const QString content = QString("[%1x%2]").arg(image.width()).arg(image.height());
        copy_image_to_clipboard(image);
        wait_for_clipboard_writes(5.0);
        std::optional<ClipboardItem> found;
        const bool recorded = QTest::qWaitFor([&] {
            found = find_item("image", [&content](const ClipboardItem &item) { return item.content == content && item.image_id; });
            return found.has_value();
        }, 10000);
        return recorded ? found : std::nullopt;
    }

    // Runs a statement on the history's database through a connection of its own.
    bool run_sql(const char *statement) {
        void *connection = nullptr;
        const bool ok = sqlite3_open(QDir(env_.db_folder()).filePath("clipboard.db").toUtf8().constData(), &connection) == 0 &&
                        sqlite3_exec(connection, statement, nullptr, nullptr, nullptr) == 0;
        sqlite3_close(connection);
        return ok;
    }

private slots:
    void initTestCase() { QVERIFY(env_.init(this)); }

    void init() {
        QVERIFY(env_.fresh_database());
        env_.config->set_clipboard_enabled(true);
        QMutexLocker locker(&lock_);
        received_.clear();
    }

    void cleanup() {
        manager().clear_callback();
        manager().stop_monitoring();
        PinManager::instance()->close_all();
        if (auto *dialog = get_existing_manage_dialog()) {
            dialog->hide();
            destroy_manage_dialog();
        }
        QTest::qWait(80);
    }

    void storageIsReleasedAndReopened() {
        const QString path = manager().get_db_path().value_or(QString());
        QVERIFY(QFileInfo(path).isFile());
        QVERIFY(QFileInfo(manager().get_images_dir().value_or(QString())).isDir());
        // The backend's own default, shared with the Python version; the test sandbox moves %APPDATA%.
#ifdef Q_OS_WIN
        const QString default_file = "pyclipboard/clipboard.db";
#else
        // No older version there: the history sits with the settings.
        const QString default_file = "Jietuba/clipboard.db";
#endif
        QCOMPARE(ClipboardManager::default_db_path(), QDir::toNativeSeparators(QDir(qEnvironmentVariable("APPDATA")).filePath(default_file)));
        QVERIFY(ClipboardManager::default_db_path().startsWith(QDir::toNativeSeparators(test_sandbox_dir())));
        QCOMPARE(ClipboardManager::max_stitched_pixels(), quint64(60'000'000));
        QVERIFY(add_texts({"kept"}).first() > 0);
        QVERIFY(manager().release_storage());
        QVERIFY(!manager().is_available());
        QVERIFY(manager().get_history().isEmpty());
        QVERIFY(!manager().get_db_path());
        QVERIFY(manager().reset_storage(path));
        QCOMPARE(contents_of(manager().get_history()), QStringList{"kept"});
    }

    // A copy the history cannot take leaves nothing behind and is reported, once rather than at every copy.
    void copiesTheHistoryCannotTakeAreReported() {
        QList<SaveFailure> reported;
        set_save_failure_handler([&reported](SaveFailure failure) { reported << failure; });
        const auto restore = qScopeGuard([] { set_save_failure_handler({}); });
        const auto images = [this] { return QDir(*manager().get_images_dir()).entryList(QDir::Files).size(); };
        start_watching();
        QVERIFY(run_sql("CREATE TRIGGER refuse BEFORE INSERT ON clipboard BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END"));
        copy_image_to_clipboard(solid(QSize(13, 7), Qt::darkGreen));
        QTRY_COMPARE_WITH_TIMEOUT(reported, QList<SaveFailure>{SaveFailure::HistoryDiskFull}, 10000);
        copy_image_to_clipboard(solid(QSize(14, 7), Qt::darkGreen));
        QTest::qWait(1500);
        QCOMPARE(reported.size(), 1);
        QVERIFY(manager().get_history().isEmpty());
        QCOMPARE(images(), 0);
        QVERIFY(run_sql("DROP TRIGGER refuse"));
        QVERIFY(record_image(solid(QSize(15, 7), Qt::darkGreen)));
        QCOMPARE(images(), 1);
        QCOMPARE(reported.size(), 1);
    }

    // A save folder that cannot be created (an unplugged drive) still puts the capture on
    // the clipboard, only without its file path, and both parts of the delivery finish.
    void anUnwritableSaveFolderStillCopies() {
#ifdef Q_OS_WIN
        QVERIFY(OpenClipboard(nullptr));
        EmptyClipboard();
        CloseClipboard();
#else
        mac_test::clear_pasteboard();
#endif
        QFile blocker(env_.dir.filePath("blocker"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        SaveKwargs kwargs;
        kwargs.directory = QDir::toNativeSeparators(env_.dir.filePath("blocker/shots"));
        const auto delivery = deliver_image_async(solid(QSize(12, 9), Qt::darkGreen), true, std::make_shared<SaveService>(*env_.config), kwargs, true);
        QVERIFY(delivery);
        QVERIFY(delivery->join(10.0));
        QVERIFY(wait_for_clipboard_writes(5.0));
        QTRY_COMPARE(system_clipboard_image_size(), QSize(12, 9));
#ifdef Q_OS_WIN
        QVERIFY(!IsClipboardFormatAvailable(CF_HDROP));
#else
        QVERIFY(mac_test::pasteboard_files().isEmpty());
#endif
    }

    // The picture and its saved file go out together; the file is whole by the time the delivery is done.
    void aSavedCaptureCarriesItsFile() {
        SaveKwargs kwargs;
        kwargs.directory = env_.dir.filePath("with file");
        const auto service = std::make_shared<SaveService>(*env_.config);
        for (const bool with_file : {true, false}) {
            const auto delivery = deliver_image_async(solid(QSize(with_file ? 14 : 15, 9), Qt::darkCyan), true, service, kwargs, with_file);
            QVERIFY(delivery && delivery->join(10.0));
            QTRY_COMPARE(system_clipboard_image_size(), QSize(with_file ? 14 : 15, 9));
            const QStringList files = system_clipboard_files();
            QCOMPARE(files.size(), with_file ? 1 : 0);
            if (!with_file) continue;
            QCOMPARE(QFileInfo(files.first()).canonicalPath(), QFileInfo(kwargs.directory).canonicalFilePath());
            QCOMPARE(QImage(files.first()).size(), QSize(14, 9));
        }
    }

    void theFileReferenceIsAWindowsPath() {
#ifndef Q_OS_WIN
        QSKIP("DROPFILES is the Windows file clipboard format");
#else
        // Save paths come from Qt with forward slashes, which some paste targets refuse in a file name.
        const QByteArray bytes = build_hdrop("C:/shots/2026/a b.png");
        const auto *header = reinterpret_cast<const DROPFILES *>(bytes.constData());
        QCOMPARE(header->pFiles, DWORD(sizeof(DROPFILES)));
        QVERIFY(header->fWide);
        QCOMPARE(QString::fromUtf16(reinterpret_cast<const char16_t *>(bytes.constData() + header->pFiles)), QString("C:\\shots\\2026\\a b.png"));
        QVERIFY(bytes.endsWith(QByteArray(4, '\0')));
#endif
    }

    // The bitmap's rows run bottom-up after its 124-byte header, each pixel blue, green, red, alpha.
    void theBitmapRowsRunBottomUp() {
#ifndef Q_OS_WIN
        QSKIP("CF_DIBV5 is a Windows clipboard format");
#else
        QImage image(2, 3, QImage::Format_ARGB32_Premultiplied);
        image.setPixel(0, 0, qRgba(10, 20, 30, 255));
        image.setPixel(1, 0, qRgba(40, 50, 60, 255));
        image.setPixel(0, 1, qRgba(70, 80, 90, 255));
        image.setPixel(1, 1, qRgba(100, 110, 120, 255));
        image.setPixel(0, 2, qRgba(130, 140, 150, 255));
        image.setPixel(1, 2, qRgba(160, 170, 180, 255));
        const QByteArray bytes = build_dibv5(image);
        QCOMPARE(bytes.size(), 124 + 2 * 3 * 4);
        const auto *header = reinterpret_cast<const BITMAPV5HEADER *>(bytes.constData());
        QCOMPARE(header->bV5Width, LONG(2));
        QCOMPARE(header->bV5Height, LONG(3));
        const QByteArray expected("\x96\x8c\x82\xff\xb4\xaa\xa0\xff"
                                  "\x5a\x50\x46\xff\x78\x6e\x64\xff"
                                  "\x1e\x14\x0a\xff\x3c\x32\x28\xff", 24);
        QCOMPARE(bytes.mid(124), expected);
#endif
    }

    void groupsAndOrderingThroughTheBackend() {
        const auto a = manager().create_group("A"), b = manager().create_group("B");
        QVERIFY(a && b);
        QVERIFY(manager().update_group(*a, "A2", QString("#ff0000"), QString::fromUtf8("⭐"), static_cast<int>(GroupType::FILE)));
        const auto updated = manager().get_groups().first();
        QCOMPARE(updated.name, QString("A2"));
        QCOMPARE(updated.color.value_or(QString()), QString("#ff0000"));
        QCOMPARE(updated.group_type, static_cast<int>(GroupType::FILE));
        QVERIFY(manager().move_group_between(*a, *b, std::nullopt));
        QCOMPARE(manager().get_groups().last().id, *a);
        // A file group refuses text.
        const auto text = add_texts({"text"}).first();
        QVERIFY(!manager().move_to_group(text, *a));
        const auto file = manager().add_item(file_payload({"C:\\x.txt"}), "file");
        QVERIFY(manager().move_to_group(*file, *a));
        // Items outside groups, ordering inside one.
        QCOMPARE(ids_of(manager().get_by_group(std::nullopt)), QList<qint64>{text});
        const auto more = add_texts({"m1", "m2"});
        for (qint64 id : more) QVERIFY(manager().move_to_group(id, *b));
        QVERIFY(manager().move_item_between(more[1], std::nullopt, more[0]));
        QCOMPARE(ids_of(manager().get_by_group(*b)), (QList<qint64>{more[1], more[0]}));
        QCOMPARE(contents_of(manager().search("m2")), QStringList{"m2"});
        QCOMPARE(manager().get_total_count(), qint64(4));
        // Clearing keeps grouped items when asked; deleting a group takes its items.
        QVERIFY(manager().clear_history(true));
        QVERIFY(!manager().get_item(text));
        QVERIFY(manager().get_item(more[0]));
        // Deleting a group returns its items to the history.
        QVERIFY(manager().delete_group(*b));
        QVERIFY(manager().get_item(more[0]));
        QVERIFY(ids_of(manager().get_by_group(std::nullopt)).contains(more[0]));
        QVERIFY(manager().delete_item(*file));
        QVERIFY(!manager().get_item(*file));
        QVERIFY(!manager().get_image_data("no-such-image"));
    }

    void groupTypesDecideWhatAGroupTakesAndBecomes() {
        // A filter group stores nothing; its view is the history its rule selects.
        const int filter_type = static_cast<int>(GroupType::FILTER);
        QVERIFY(!manager().create_group("No rule", std::nullopt, std::nullopt, filter_type));
        QVERIFY(!manager().create_group("Empty rule", std::nullopt, std::nullopt, filter_type, FilterRule{}));
        QVERIFY(!manager().create_group("Unknown kind", std::nullopt, std::nullopt, filter_type, FilterRule::of_kind("email")));
        const auto images = manager().create_group("Images", std::nullopt, std::nullopt, filter_type, FilterRule::of_kind("image"));
        QVERIFY(images);
        const auto filter = manager().get_groups().first();
        QVERIFY(filter.is_filter());
        QCOMPARE(filter.filter_rule, std::optional(FilterRule::of_kind("image")));
        const auto text = add_texts({"text"}).first();
        const auto file = manager().add_item(file_payload({"C:\\a.txt"}), "file");
        QVERIFY(file);
        QVERIFY(!manager().move_to_group(text, *images));
        QVERIFY(!manager().move_to_group(*file, *images));
        QVERIFY(manager().get_by_group(*images).isEmpty());
        QCOMPARE(ids_of(manager().get_history(0, 50, std::nullopt, *filter.filter_rule)), QList<qint64>{});
        QCOMPARE(ids_of(manager().get_history(0, 50, std::nullopt, FilterRule::of_kind("text"))), QList<qint64>{text});

        // A group with content cannot become a filter group; emptied, it can; a filter group changes type freely.
        const auto plain = manager().create_group("Plain");
        QVERIFY(plain);
        QVERIFY(manager().move_to_group(text, *plain));
        QVERIFY(!manager().update_group(*plain, "Plain", std::nullopt, std::nullopt, filter_type, FilterRule::of_kind("text")));
        QCOMPARE(manager().get_groups().last().group_type, static_cast<int>(GroupType::NORMAL));
        // Quick launch with text inside is allowed: its clicks paste what they cannot open.
        QVERIFY(manager().update_group(*plain, "Plain", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE)));
        QVERIFY(manager().move_to_group(text, std::nullopt));
        const std::pair<GroupType, std::optional<FilterRule>> changes[] = {
            {GroupType::FILTER, FilterRule::of_kind("text")}, {GroupType::FILTER, FilterRule{std::nullopt, QString("chrome.exe")}}, {GroupType::NORMAL, std::nullopt},
            {GroupType::FILTER, FilterRule::of_kind(SUB_KIND_URL)}, {GroupType::HIDDEN, std::nullopt}, {GroupType::FILE, std::nullopt}};
        for (const auto &[type, rule] : changes) {
            QVERIFY(manager().update_group(*plain, "Plain", std::nullopt, std::nullopt, static_cast<int>(type), rule));
            QCOMPARE(manager().get_groups().last().filter_rule, rule);
        }
        QVERIFY(!manager().create_group("Bad", std::nullopt, std::nullopt, 99));
    }

    void pathTextPastesAsTheFilesThatExist() {
        const QString first = QDir::toNativeSeparators(env_.dir.filePath("one.txt"));
        const QString second = QDir::toNativeSeparators(env_.dir.filePath("two.txt"));
        for (const auto &path : {first, second}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        const auto ids = add_texts({"\"" + first + "\"\r\n" + QDir::toNativeSeparators(env_.dir.filePath("gone.txt")) + "\r\n" + second,
                                    QDir::toNativeSeparators(env_.dir.filePath("gone.txt")), "plain"});
        QVERIFY(manager().paste_as_files(ids[0]));
        QCOMPARE(system_clipboard_files(), (QStringList{first, second}));
        QCOMPARE(manager().get_item(ids[0])->paste_count, 1);
        QVERIFY(!manager().paste_as_files(ids[1]));
        QVERIFY(!manager().paste_as_files(ids[2]));
        QCOMPARE(item_paths(*manager().get_item(ids[1])), QStringList{QDir::toNativeSeparators(env_.dir.filePath("gone.txt"))});
        QVERIFY(item_paths(*manager().get_item(ids[2])).isEmpty());
    }

    void textSubKindsNarrowTheHistory() {
        const auto ids = add_texts({"https://example.com", "#1a2b3c", "\"C:\\a.txt\"", "#123", "plain"});
        QStringList kinds;
        for (qint64 id : ids) kinds << manager().get_item(id)->sub_kind;
        QCOMPARE(kinds, (QStringList{SUB_KIND_URL, SUB_KIND_COLOR, SUB_KIND_PATH, QString(), QString()}));
        QCOMPARE(ids_of(manager().get_history(0, 50, std::nullopt, FilterRule::of_kind(SUB_KIND_URL))), QList<qint64>{ids[0]});
        QCOMPARE(ids_of(manager().get_history(0, 50, std::nullopt, FilterRule::of_kind(SUB_KIND_COLOR))), QList<qint64>{ids[1]});
        QCOMPARE(ids_of(manager().get_history(0, 50, std::nullopt, FilterRule::of_kind("text"))).size(), 5);
        // Editing the text decides again.
        QVERIFY(manager().update_item(ids[4], "www.example.com"));
        QCOMPARE(manager().get_item(ids[4])->sub_kind, SUB_KIND_URL);
        // Items added here carry no source app.
        QVERIFY(manager().source_apps().isEmpty());
        QVERIFY(manager().get_history(0, 50, std::nullopt, FilterRule{std::nullopt, OWN_SOURCE_APP}).isEmpty());
        // Quick launch takes paths and links, but not colors.
        const auto launch = manager().create_group("Launch", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        QVERIFY(launch);
        QVERIFY(manager().move_to_group(ids[2], *launch));
        QVERIFY(manager().move_to_group(ids[0], *launch));
        QVERIFY(!manager().move_to_group(ids[1], *launch));
    }

    void theHistoryLimitTrimsOldItems() {
        add_texts({"1", "2", "3", "4", "5"});
        env_.config->set_clipboard_history_limit(2);
        manager().apply_settings();
        QVERIFY(manager().get_total_count() <= 2);
        QCOMPARE(manager().get_history().first().content, QString("5"));
        env_.config->set_clipboard_history_limit(1000);
        manager().apply_settings();
    }

    void theWatcherSkipsCopiesMarkedPrivateUnlessTheSettingAllowsThem() {
        const auto restore = qScopeGuard([this] {
            env_.config->set_clipboard_record_private(false);
            manager().apply_settings();
        });
        const auto recorded = [](const QString &text) {
            return find_item("text", [&text](const ClipboardItem &item) { return item.content == text; }).has_value();
        };
        // A plain copy after the marked one, past the watcher's settle time so the marked one is read
        // first; once the plain one is recorded, the marked one has been handled.
        const auto then_copy_plain = [&](bool copied, const QString &plain) {
            QTest::qWait(600);
            return copied && ClipboardManager::set_clipboard_text(plain) && QTest::qWaitFor([&] { return recorded(plain); }, 10000);
        };
#ifdef Q_OS_WIN
        const char *private_formats[] = {"CanIncludeInClipboardHistory", "ExcludeClipboardContentFromMonitorProcessing", "Clipboard Viewer Ignore"};
#else
        const char *private_formats[] = {"org.nspasteboard.ConcealedType", "org.nspasteboard.TransientType", "org.nspasteboard.AutoGeneratedType"};
#endif
        QVERIFY(!env_.config->get_clipboard_record_private());
        start_watching();
        for (const char *format : private_formats) {
            const QString text = QString("private: %1").arg(format);
            QVERIFY2(then_copy_plain(write_history_marked_text(text, format), QString("after %1").arg(format)), format);
            QVERIFY2(!recorded(text), format);
        }
        // CanIncludeInClipboardHistory = 1 allows history.
        QVERIFY(then_copy_plain(write_history_marked_text("history allowed", "CanIncludeInClipboardHistory", 1), "after allowed"));
        QVERIFY(recorded("history allowed"));

        env_.config->set_clipboard_record_private(true);
        manager().apply_settings();
        for (const char *format : private_formats) {
            const QString text = QString("private: %1").arg(format);
            QVERIFY(write_history_marked_text(text, format));
            QTRY_VERIFY2_WITH_TIMEOUT(recorded(text), format, 10000);
        }
    }

    void theWatcherRecordsCopiedTextImagesAndFiles() {
        start_watching();
        QVERIFY(manager().is_monitoring());
        // Starting again while running changes nothing.
        start_watching();
        QString error;
        QVERIFY2(ClipboardManager::set_clipboard_text("copied by the test", &error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(find_item("text", [](const ClipboardItem &item) { return item.content == "copied by the test"; }), 10000);
        QTRY_VERIFY(received_count() >= 1);

        const auto image = record_image(solid(QSize(40, 30), Qt::red));
        QVERIFY(image);
        QCOMPARE(image->display_text(), QString("40x30"));
        // Our writes own the clipboard, so the history knows they came from this program; on macOS only a bundled one
        // can name itself.
#ifdef Q_OS_WIN
        QVERIFY2(image->source_app && image->source_app->startsWith("jietuba", Qt::CaseInsensitive), qPrintable(image->source_app.value_or("none")));
#endif
        // The same from the background thread that delivers captures.
        const auto delivery = deliver_image_async(solid(QSize(24, 12), Qt::yellow), true);
        QVERIFY(delivery && delivery->join(10.0));
        std::optional<ClipboardItem> delivered;
        QVERIFY(QTest::qWaitFor([&] { return (delivered = find_item("image", [](const ClipboardItem &item) { return item.content == "[24x12]"; })).has_value(); }, 10000));
#ifdef Q_OS_WIN
        QVERIFY2(delivered->source_app && delivered->source_app->startsWith("jietuba", Qt::CaseInsensitive), qPrintable(delivered->source_app.value_or("none")));
        QCOMPARE(ids_of(manager().get_history(0, 50, std::nullopt, FilterRule{QString("image"), OWN_SOURCE_APP})).size(), 2);
#endif

        // Text with the color picker's marker is a color whatever it says.
        QVERIFY(write_marked_color("255, 0, 0"));
        std::optional<ClipboardItem> picked;
        QVERIFY(QTest::qWaitFor([&] { return (picked = find_item("text", [](const ClipboardItem &item) { return item.content == "255, 0, 0"; })).has_value(); }, 10000));
        QCOMPARE(picked->sub_kind, SUB_KIND_COLOR);
        QCOMPARE(picked->color, std::optional(QColor(255, 0, 0)));
        const auto data = manager().get_image_data(*image->image_id);
        QVERIFY(data && !data->isEmpty());
        QCOMPARE(QImage::fromData(*data).size(), QSize(40, 30));

        // An image copied with a file reference is recorded as the image: image data comes before file paths.
        const QString path = QDir::toNativeSeparators(env_.dir.filePath("shot.png"));
        QVERIFY(solid(QSize(8, 8), Qt::blue).save(path));
        copy_image_to_clipboard(solid(QSize(8, 8), Qt::blue), path);
        wait_for_clipboard_writes(5.0);
        QTRY_VERIFY_WITH_TIMEOUT(find_item("image", [](const ClipboardItem &item) { return item.content == "[8x8]"; }), 10000);
        QVERIFY(!find_item("file"));

        // No update while images are being written; afterwards it may proceed.
        QTRY_COMPARE(manager().pending_writes(), size_t(0));
        QVERIFY(manager().pause_for_update());
        manager().resume_after_update();

        // Releasing the storage stops watching; reopening resumes it.
        const QString db = manager().get_db_path().value_or(QString());
        QVERIFY(manager().release_storage());
        // A failed migration must still resume the watcher when rolling back.
        QVERIFY(!manager().reset_storage(env_.dir.path()));
        QVERIFY(manager().reset_storage(db));
        QVERIFY(manager().is_monitoring());

        // Stopping before the watcher thread listens still returns.
        manager().stop_monitoring();
        QVERIFY(!manager().is_monitoring());
        const int before = received_count();
        QVERIFY(ClipboardManager::set_clipboard_text("after stopping", &error));
        QTest::qWait(500);
        QCOMPARE(received_count(), before);
        QVERIFY(!find_item("text", [](const ClipboardItem &item) { return item.content == "after stopping"; }));

        // Moving the data pauses writes first; the release ends the pause.
        start_watching();
        QVERIFY(manager().pause_for_update());
        QVERIFY(manager().release_storage());
        QVERIFY(manager().reset_storage(db));
        QTest::qWait(500);
        QVERIFY2(ClipboardManager::set_clipboard_text("after moving", &error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(find_item("text", [](const ClipboardItem &item) { return item.content == "after moving"; }), 10000);
    }

#ifdef Q_OS_WIN
    // Stopping returns soon at any point, whether the watcher thread is still starting or recording.
    void quickRestartsDoNotHang() {
        QElapsedTimer timer;
        for (int round = 0; round < 40; ++round) {
            manager().start_monitoring();
            QVERIFY(manager().is_monitoring());
            if (round % 2) QVERIFY(ClipboardManager::set_clipboard_text(QString("round %1").arg(round)));
            if (round % 4 == 3) QTest::qSleep(round * 4);
            timer.start();
            manager().stop_monitoring();
            QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));
            QVERIFY(!manager().is_monitoring());
        }
        // Once left running, the last start records as usual.
        start_watching();
        QVERIFY(ClipboardManager::set_clipboard_text("after restarts"));
        QTRY_VERIFY_WITH_TIMEOUT(find_item("text", [](const ClipboardItem &item) { return item.content == "after restarts"; }), 10000);
    }
#endif

    void ownPastesAreNotRecordedUnlessKept() {
        const auto ids = add_texts({"left", "right"});
        start_watching();
        ClipboardController controller(manager());
        controller.load_history();
        env_.config->set_clipboard_multi_paste_separator(" + ");
        env_.config->set_clipboard_multi_paste_keep_merged(false);
        QVERIFY(controller.paste_items({ids[0], ids[1]}));
        QTest::qWait(500);
        QVERIFY(!find_item("text", [](const ClipboardItem &item) { return item.content == "left + right"; }));
        env_.config->set_clipboard_multi_paste_keep_merged(true);
        QVERIFY(controller.paste_items({ids[0], ids[1]}));
        QTRY_VERIFY_WITH_TIMEOUT(find_item("text", [](const ClipboardItem &item) { return item.content == "left + right"; }), 10000);
        env_.config->set_clipboard_multi_paste_keep_merged(false);
        env_.config->set_clipboard_multi_paste_separator("\n");
    }

    void unrecordedTextIsSkippedEvenWhenPrivateContentIsRecorded() {
        const auto restore = qScopeGuard([this] {
            env_.config->set_clipboard_record_private(false);
            manager().apply_settings();
        });
        env_.config->set_clipboard_record_private(true);
        manager().apply_settings();
        start_watching();
        ClipboardController controller(manager());
        const auto recorded = [](const QString &text) {
            return find_item("text", [&text](const ClipboardItem &item) { return item.content == text; }).has_value();
        };
        QVERIFY(controller.paste_text_unrecorded("not kept"));
        QTest::qWait(600);
        QVERIFY(ClipboardManager::set_clipboard_text("kept"));
        QTRY_VERIFY_WITH_TIMEOUT(recorded("kept"), 10000);
        QVERIFY(!recorded("not kept"));
    }

    void anImageWhoseFileIsMissingIsRebuiltFromTheDatabase() {
        start_watching();
        const auto item = record_image(solid(QSize(40, 30), Qt::red));
        QVERIFY(item && item->image_id);
        const QString images_dir = manager().get_images_dir().value_or(QString());
        const QString file = QDir(images_dir).filePath(*item->image_id + ".png");
        QVERIFY(QFile::remove(file));

        const auto data = manager().get_image_data(*item->image_id);
        QVERIFY(data);
        const QImage rebuilt = QImage::fromData(*data);
        QCOMPARE(rebuilt.size(), QSize(40, 30));
        QCOMPARE(rebuilt.pixelColor(5, 5), QColor(Qt::red));
        QVERIFY(create_pin_from_clipboard_item(item->id, &manager(), nullptr));

        QVERIFY(ItemDragMimeData::can_drag(*item, images_dir));
        QTemporaryDir temp;
        {
            ItemDragMimeData mime({*item}, images_dir, temp.path());
            QCOMPARE(qvariant_cast<QImage>(mime.imageData()).size(), QSize(40, 30));
            const auto paths = mime.file_paths();
            QCOMPARE(paths.size(), 1);
            QCOMPARE(QImage(paths.front()).size(), QSize(40, 30));
        }
        // Rebuilt on demand only; the library folder is left as it is.
        QVERIFY(!QFileInfo::exists(file));
    }

    // Only the in-process clipboard of the offscreen platform: nothing here is recorded.
    void thePinHotkeyTakesWhatTheSettingsAllow() {
        const auto restore = qScopeGuard([this] {
            env_.config->set_pin_clipboard_image(true);
            env_.config->set_pin_clipboard_text(true);
            env_.config->set_pin_text_formatting(true);
            env_.config->set_pin_point_out_repeats(true);
        });
        // The same cells pinned again under other settings.
        env_.config->set_pin_point_out_repeats(false);
        const auto pins = [] { return PinManager::instance()->get_all_pins(); };
        const auto put = [](const QString &text, const QString &html, const QImage &image) {
            auto *mime = new QMimeData;
            if (!text.isEmpty()) mime->setText(text);
            if (!html.isEmpty()) mime->setHtml(html);
            if (!image.isNull()) mime->setImageData(image);
            QApplication::clipboard()->setMimeData(mime);
        };
        const QString table = "<table><tr><td><b>a</b></td><td>b</td></tr></table>";
        // Copied cells: the picture of them unless the settings take text only.
        put("a\tb", table, solid(QSize(41, 37), Qt::yellow));
        QVERIFY(pin_latest_clipboard_image());
        QCOMPARE(pins().last()->orig_size(), QSize(41, 37));
        env_.config->set_pin_clipboard_image(false);
        QVERIFY(pin_latest_clipboard_image());
        // Text pins open once a worker has laid the text out.
        QTRY_COMPARE(pins().size(), 2);
        QVERIFY(pins().last()->text_only());
        QVERIFY(pins().last()->text_content()->formatted());
        QVERIFY(pins().last()->text_content()->document()->find("a").currentTable());
        env_.config->set_pin_text_formatting(false);
        QVERIFY(pin_latest_clipboard_image());
        QTRY_COMPARE(pins().size(), 3);
        QVERIFY(!pins().last()->text_content()->formatted());
        QCOMPARE(pins().last()->text_content()->text(), QString("a\tb"));
        // Kept for the pin's menu to switch to.
        QVERIFY(pins().last()->text_content()->has_formatting());
        // Text only finds no text in a lone picture.
        put({}, {}, solid(QSize(39, 36), Qt::cyan));
        QVERIFY(!pin_latest_clipboard_image());
        QCOMPARE(pins().size(), 3);
        // Images only leaves text alone; with no image in history nothing is pinned.
        env_.config->set_pin_clipboard_image(true);
        env_.config->set_pin_clipboard_text(false);
        env_.config->set_pin_text_formatting(true);
        put("words", "<p><b>words</b></p>", {});
        QVERIFY(!pin_latest_clipboard_image());
        QCOMPARE(pins().size(), 3);
        // Neither: the hotkey pins nothing, an image included.
        env_.config->set_pin_clipboard_image(false);
        put({}, {}, solid(QSize(39, 36), Qt::cyan));
        QVERIFY(!pin_latest_clipboard_image());
        QCOMPARE(pins().size(), 3);
        // Both, text with formatting.
        env_.config->set_pin_clipboard_image(true);
        env_.config->set_pin_clipboard_text(true);
        put("words", "<p><b>words</b></p>", {});
        QVERIFY(pin_latest_clipboard_image());
        QTRY_COMPARE(pins().size(), 4);
        QVERIFY(pins().last()->text_content()->formatted());
        QCOMPARE(pins().last()->text_content()->text(), QString("words"));
        // A history item without formatting pins plain.
        const auto id = manager().add_item("words", "text");
        QVERIFY(id);
        QVERIFY(create_pin_from_clipboard_item(*id, &manager(), nullptr));
        QTRY_COMPARE(pins().size(), 5);
        QVERIFY(!pins().last()->text_content()->formatted());
    }

    void recordedImagesPinPreviewAndStitch() {
        start_watching();
        const auto first = record_image(solid(QSize(40, 30), Qt::red));
        const auto second = record_image(solid(QSize(32, 50), Qt::green));
        QVERIFY(first && second);

        const auto last_pin = [] { return PinManager::instance()->get_all_pins().last(); };
        // Text on the clipboard pins as text.
        QApplication::clipboard()->setText("not an image");
        QVERIFY(pin_latest_clipboard_image(QPoint(200, 200)));
        QTRY_COMPARE(PinManager::instance()->count(), 1);
        QVERIFY(last_pin()->text_only());
        QCOMPARE(last_pin()->text_content()->text(), QString("not an image"));
        // So does a text item from history.
        QVERIFY(create_pin_from_clipboard_item(add_texts({"from history"}).first(), &manager(), nullptr));
        QTRY_COMPARE(PinManager::instance()->count(), 2);
        QVERIFY(last_pin()->text_only());
        QCOMPARE(last_pin()->text_content()->text(), QString("from history"));
        // Without either on the clipboard the latest history image pins.
        QApplication::clipboard()->clear();
        QVERIFY(pin_latest_clipboard_image(QPoint(200, 200)));
        QCOMPARE(last_pin()->orig_size(), QSize(32, 50));
        // The system clipboard's image comes first, also over text with it, as copied spreadsheet cells carry.
        auto *cells = new QMimeData;
        cells->setText("a\tb");
        cells->setImageData(solid(QSize(41, 37), Qt::yellow));
        QApplication::clipboard()->setMimeData(cells);
        QVERIFY(pin_latest_clipboard_image());
        QVERIFY(!last_pin()->text_only());
        QCOMPARE(last_pin()->orig_size(), QSize(41, 37));
        // With history off only the system clipboard counts.
        env_.config->set_clipboard_enabled(false);
        QApplication::clipboard()->clear();
        QVERIFY(!pin_latest_clipboard_image());
        // A capture copied together with its file path is still an image.
        auto *capture = new QMimeData;
        capture->setImageData(solid(QSize(39, 36), Qt::cyan));
        capture->setUrls({QUrl::fromLocalFile(env_.dir.filePath("capture.png"))});
        QApplication::clipboard()->setMimeData(capture);
        QVERIFY(pin_latest_clipboard_image());
        QCOMPARE(PinManager::instance()->get_all_pins().last()->orig_size(), QSize(39, 36));
        env_.config->set_clipboard_enabled(true);
        QVERIFY(create_pin_from_clipboard_item(first->id, &manager(), nullptr));
        QCOMPARE(PinManager::instance()->count(), 6);
        QVERIFY(!create_pin_from_clipboard_item(999999, &manager(), nullptr));

        // The preview shows the stored image.
        auto *preview = PreviewPopup::instance();
        preview->set_manager(&manager());
        preview->set_display_enabled(true);
        preview->show_preview(*first, QPoint(100, 100), 0);
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(preview->image_label->isVisible());
        preview->set_display_enabled(false);

        // Two images stitch into one clipboard image in the background.
        ClipboardController controller(manager());
        controller.auto_paste_enabled = true;
        controller.load_history();
        QVERIFY(controller.paste_items({first->id, second->id}));
        QTRY_VERIFY_WITH_TIMEOUT(!env_.pastes.isEmpty(), 10000);
        QVERIFY(controller.paste_items({first->id, second->id}, {}, false, false, "horizontal"));
        QTRY_VERIFY_WITH_TIMEOUT(env_.pastes.size() >= 2, 10000);
    }

    void imagesPastedWithTextsStayBetweenThem() {
        start_watching();
        const auto image = record_image(solid(QSize(36, 24), Qt::blue));
        QVERIFY(image);
        const auto texts = add_texts({"https://example.com/a", "after"});
        const QList<qint64> ids{texts[0], image->id, texts[1]};
        ClipboardController controller(manager());
        controller.auto_paste_enabled = true;
        controller.load_history();
        const auto restore = qScopeGuard([this] { env_.config->set_clipboard_multi_paste_keep_merged(false); });
        env_.config->set_clipboard_multi_paste_keep_merged(true);
        const auto merged_item = [this] { return find_item("text", [](const ClipboardItem &item) { return item.content == (ON_MAC ? "https://example.com/a\nafter" : "https://example.com/a\r\nafter"); }); };

        // Plain text leaves the image out, and is written before the call returns.
        QVERIFY(controller.paste_items(ids, {}, false, true));
        QTRY_VERIFY_WITH_TIMEOUT(merged_item(), 10000);
        QVERIFY(merged_item()->html_content.value_or(QString()).isEmpty());
        QVERIFY(manager().delete_item(merged_item()->id));
        QTRY_COMPARE(env_.pastes.size(), 1);

        int closed = 0;
        QVERIFY(controller.paste_items(ids, [&closed] { ++closed; }));
        QCOMPARE(closed, 1);
        QTRY_COMPARE_WITH_TIMEOUT(env_.pastes.size(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(merged_item(), 10000);
        const QString html = merged_item()->html_content.value_or(QString());
        const auto before = html.indexOf("https://example.com/a"), picture = html.indexOf("<img src=\"file:///"), after = html.indexOf("after");
        QVERIFY2(before >= 0 && picture > before && after > picture, qPrintable(html));
        QVERIFY2(html.contains(*image->image_id + ".png"), qPrintable(html));

        // Formatted text, the same text without its formatting and an image each press the keys.
        const qint64 formatted = merged_item()->id;
        controller.load_history();
        QVERIFY(controller.paste_item(formatted));
        controller.paste_with_html = false;
        QVERIFY(controller.paste_item(formatted));
        controller.paste_with_html = true;
        QVERIFY(controller.paste_item(image->id));
        QTRY_COMPARE(env_.pastes.size(), 5);
        QVERIFY(manager().delete_item(formatted));

        // Without its library file the picture travels inside the HTML.
        QVERIFY(QFile::remove(QDir(manager().get_images_dir().value_or(QString())).filePath(*image->image_id + ".png")));
        QVERIFY(controller.paste_items(ids));
        QTRY_VERIFY_WITH_TIMEOUT(merged_item(), 10000);
        QVERIFY(merged_item()->html_content.value_or(QString()).contains("<img src=\"data:image/png;base64,"));
        QTRY_COMPARE(env_.pastes.size(), 6);
    }

    void theKeysWaitForTheTargetThenComeApart() {
#ifndef Q_OS_WIN
        QSKIP("the key sender for tests is the Windows one");
#endif
        struct Event {
            unsigned char vk;
            bool up;
            qint64 at;
        };
        QList<Event> events;
        QElapsedTimer since;
        set_key_sender_for_test([&](unsigned char vk, bool up) { events.append({vk, up, since.elapsed()}); });
        const auto restore = qScopeGuard([] { set_key_sender_for_test({}); });
        since.start();
        press_paste_keys();
        QTRY_COMPARE(events.size(), 4);
        // Too early, the target is still taking the focus and other programs still hold the clipboard just written.
        QVERIFY2(events[0].at >= 145, qPrintable(QString::number(events[0].at)));
        const QList<std::pair<unsigned char, bool>> order{{VK_CONTROL, false}, {'V', false}, {'V', true}, {VK_CONTROL, true}};
        for (qsizetype i = 0; i < events.size(); ++i) {
            QCOMPARE(std::make_pair(events[i].vk, events[i].up), order[i]);
            if (i > 0) QVERIFY2(events[i].at - events[i - 1].at >= 9, qPrintable(QString::number(events[i].at - events[i - 1].at)));
        }
    }

    void endingACompositionKeepsTheInputMethodsState() {
#ifndef Q_OS_WIN
        QSKIP("uses the Windows input method context");
#else
        const HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_OVERLAPPEDWINDOW, 0, 0, 200, 80, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        QVERIFY(edit);
        const auto destroy = qScopeGuard([edit] { DestroyWindow(edit); });
        const HIMC context = ImmGetContext(edit);
        const auto release = qScopeGuard([edit, context] { if (context) ImmReleaseContext(edit, context); });
        if (!context) QSKIP("no input method context on this system");
        for (const BOOL open : {TRUE, FALSE}) {
            ImmSetOpenStatus(context, open);
            const BOOL before = ImmGetOpenStatus(context);
            end_composition(reinterpret_cast<Hwnd>(edit));
            QCOMPARE(ImmGetOpenStatus(context), before);
        }
#endif
    }

    void imagesStayOutOfOtherMixedPastes() {
        start_watching();
        const auto image = record_image(solid(QSize(34, 22), Qt::darkGreen));
        QVERIFY(image);
        const QString path = env_.dir.filePath("mixed.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        const auto file_id = manager().add_item(QString::fromUtf8(QJsonDocument(QJsonObject{{"files", QJsonArray{path}}}).toJson(QJsonDocument::Compact)), "file");
        const auto text = add_texts({"with a file"}).first();
        QVERIFY(file_id);
        ClipboardController controller(manager());
        controller.auto_paste_enabled = true;
        controller.load_history();
        const auto restore = qScopeGuard([this] { env_.config->set_clipboard_multi_paste_keep_merged(false); });
        env_.config->set_clipboard_multi_paste_keep_merged(true);
        const auto times_pasted = [this](qint64 id) { return manager().get_item(id)->paste_count; };

        // With a file, or without formatting, the image is left out and everything is written before the call returns:
        // the window is told to close only once that worked.
        for (const auto &[ids, with_html] : {std::pair{QList<qint64>{*file_id, image->id}, true}, {QList<qint64>{text, image->id, *file_id}, true}, {QList<qint64>{text, image->id}, false}}) {
            controller.paste_with_html = with_html;
            const qint64 before = times_pasted(ids.first());
            qint64 count_on_close = -1;
            QVERIFY(controller.paste_items(ids, [&] { count_on_close = times_pasted(ids.first()); }));
            QCOMPARE(count_on_close, before + 1);
            QCOMPARE(times_pasted(image->id), qint64(0));
            QTest::qWait(700);
        }
        for (const auto &item : manager().get_history()) QVERIFY2(!item.html_content.value_or(QString()).contains("<img"), qPrintable(item.content));
    }

    void theManageWindowAddsAndEditsRealImages() {
        start_watching();
        const auto group = manager().create_group("Pictures");
        auto *dialog = get_manage_dialog(&manager());
        dialog->show_and_activate();
        dialog->content_kind_switch->setCurrentItem("image");
        dialog->set_pending_image(solid(QSize(44, 33), Qt::magenta));
        dialog->title_input->setText("magenta");
        QSignalSpy added(dialog, &ManageDialog::content_added);
        dialog->save_btn->click();
        QTRY_VERIFY_WITH_TIMEOUT(!manager().get_by_group(*group).isEmpty(), 10000);
        const auto item = manager().get_by_group(*group).first();
        QCOMPARE(item.content, QString("[44x33]"));
        QCOMPARE(item.title.value_or(QString()), QString("magenta"));
        QVERIFY(!added.isEmpty());

        // Its editor knows the real size and rewrites a damaged content from it.
        QVERIFY(manager().update_item(item.id, "[1x1]", item.title));
        dialog->open_item_editor(item.id, *group);
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(item.id)->content, QString("[44x33]"));
        QVERIFY(!dialog->grab().isNull());
        dialog->copy_image_item();
        dialog->pin_image_item();
        QCOMPARE(PinManager::instance()->count(), 1);
        const QString saved = QDir::toNativeSeparators(env_.dir.filePath("saved_image"));
        env_.config->set_app_setting("save_dialog_style", "classic");
        {
            FileDialogAnswerer answer(saved);
            dialog->save_image_item_as();
            QVERIFY(answer.answered);
        }
        QVERIFY(QFileInfo::exists(saved + ".png"));
        env_.config->set_app_setting("save_dialog_style", "modern");
        {
            SaveDialogAnswerer answer(env_.dir.filePath("window_image.bmp"));
            dialog->save_image_item_as();
            QVERIFY(answer.answered);
        }
        QCOMPARE(QImage(env_.dir.filePath("window_image.bmp")).size(), QSize(44, 33));

        // The same image added again is already saved: moving it asks first. Records are told
        // apart by their creation second, so the second copy comes a second later.
        QTest::qWait(1100);
        const auto other = manager().create_group("Other");
        dialog->refresh_after_external_change();
        dialog->group_list->setCurrentRow(dialog->group_list->row_of_id(*other));
        dialog->content_kind_switch->setCurrentItem("image");
        dialog->set_pending_image(solid(QSize(44, 33), Qt::magenta));
        {
            ModalAnswerer yes(true);
            dialog->save_btn->click();
            QTRY_VERIFY_WITH_TIMEOUT(yes.answered() == 1, 10000);
            QVERIFY(yes.texts.first().contains("Pictures"));
        }
        QTRY_COMPARE(manager().get_by_group(*other).size(), 1);
        QVERIFY(manager().get_by_group(*group).isEmpty());

        // Without the watcher nothing is recorded: the window says so after a while.
        manager().stop_monitoring();
        dialog->set_pending_image(solid(QSize(9, 9), Qt::cyan));
        {
            ModalAnswerer ok(true);
            dialog->save_btn->click();
            QTRY_VERIFY_WITH_TIMEOUT(ok.answered() == 1, 10000);
            QVERIFY(ok.texts.first().contains("not recorded"));
        }
    }

    // History images go into the collage at their stored size; a selection goes in the order it was
    // picked, reversed when the multi-paste order says newest first. Writes the system clipboard.
    void historyImagesGoToTheCollageInTheOrderTheyWerePicked() {
        start_watching();
        const auto red = record_image(solid(QSize(40, 30), Qt::red));
        const auto blue = record_image(solid(QSize(20, 50), Qt::blue));
        QVERIFY(red && blue);
        ClipboardWindow window;
        window.show();
        QApplication::processEvents();
        const auto close_collage = [] {
            if (auto *collage = CollageWindow::existing()) {
                collage->close();
                if (auto *card = collage->card()) card->trigger(1);
            }
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        };
        const auto guard = qScopeGuard([&] {
            close_collage();
            env_.config->set_clipboard_multi_paste_order("oldest_first");
        });
        const auto sizes = [] {
            QList<QSize> result;
            if (auto *collage = CollageWindow::existing())
                for (const auto &image : collage->document()->state().images) result << image.pixels.size();
            return result;
        };
        const auto row_point = [&window](qint64 id) {
            for (int row = 0; row < window.list_widget->count(); ++row)
                if (window.list_widget->item(row)->data(Qt::UserRole).toLongLong() == id) return window.list_widget->visualItemRect(window.list_widget->item(row)).center();
            return QPoint();
        };
        const auto add_marked = [&](qint64 first, qint64 second) {
            window.toggle_item_mark(first);
            window.toggle_item_mark(second);
            MenuPicker picker("Add to Collage");
            emit window.list_widget->customContextMenuRequested(row_point(first));
            QVERIFY(picker.picked);
            QVERIFY(!window.selection_manager->has_marks());
        };
        // One row: the picture as it was copied, not a thumbnail.
        {
            MenuPicker picker("Add to Collage");
            emit window.list_widget->customContextMenuRequested(row_point(red->id));
            QVERIFY(picker.picked);
        }
        QTRY_COMPARE(sizes(), (QList<QSize>{QSize(40, 30)}));
        QCOMPARE(CollageWindow::existing()->document()->state().images[0].pixels.pixelColor(5, 5), QColor(Qt::red));
        close_collage();
        QVERIFY(!CollageWindow::existing());
        // Picked blue first, then red: the first picked comes first.
        env_.config->set_clipboard_multi_paste_order("oldest_first");
        add_marked(blue->id, red->id);
        QTRY_COMPARE(sizes(), (QList<QSize>{QSize(20, 50), QSize(40, 30)}));
        close_collage();
        env_.config->set_clipboard_multi_paste_order("newest_first");
        add_marked(blue->id, red->id);
        QTRY_COMPARE(sizes(), (QList<QSize>{QSize(40, 30), QSize(20, 50)}));
    }

private:
    // The hover preview of pictures: loaded on worker threads, and shown only when the delay is up
    // and the picture is ready. Pictures are put into the images folder by hand, so no clipboard is written.
    PreviewPopup *preview_popup() {
        auto *preview = PreviewPopup::instance();
        preview->set_manager(&manager());
        preview->set_display_enabled(true);
        return preview;
    }

    bool store_image(const QString &image_id, const QImage &image) {
        return image.save(QDir(manager().get_images_dir().value_or(QString())).filePath(image_id + ".png"), "PNG");
    }

    // Hovers the item the way the list does, once the previous preview is gone.
    void hover(PreviewPopup *preview, const ClipboardItem &item, int delay_ms = 0) {
        preview->hide_preview();
        preview->show_preview(item, QPoint(100, 100), delay_ms);
    }

    // Blocks the picture loads at the point just before they read.
    static std::shared_ptr<LoadGate> hold_loads() {
        auto gate = std::make_shared<LoadGate>();
        set_preview_image_test_hooks({{}, [gate] {
            gate->thread = QThread::currentThread();
            ++gate->entered;
            gate->semaphore.acquire();
        }});
        return gate;
    }

    // The expected sizes below are for a preview at 100%.
    static void verify_default_scale() { QCOMPARE(scaled(100), 100); }

private slots:
    void aHoveredPictureLoadsInTheBackgroundAndShowsOnceReady() {
        verify_default_scale();
        QVERIFY(store_image("wide", solid(QSize(800, 400), Qt::red)));
        auto gate = hold_loads();
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] {
            gate->semaphore.release(100);
            set_preview_image_test_hooks({});
            preview->set_display_enabled(false);
        });

        preview->show_preview(stored_image_item(1, "wide"), QPoint(100, 100), 0);
        // Nothing is shown while the load is held; the interface keeps running.
        QTRY_COMPARE(gate->entered.load(), 1);
        QTest::qWait(50);
        QVERIFY(!preview->isVisible());
        gate->semaphore.release();
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(gate->thread.load() != QThread::currentThread());
        QVERIFY(preview->image_label->isVisible());
        QVERIFY(!preview->content_widget->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(400, 200));
    }

    void aReadyPictureStillWaitsForTheDelay() {
        verify_default_scale();
        QVERIFY(store_image("delayed", solid(QSize(60, 40), Qt::red)));
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] { preview->set_display_enabled(false); });
        const int reads = preview_image_reads_for_test();

        preview->show_preview(stored_image_item(1, "delayed"), QPoint(100, 100), 400);
        QTRY_COMPARE(preview_image_reads_for_test(), reads + 1);
        QTest::qWait(100);
        QVERIFY(!preview->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(preview->isVisible(), 3000);
    }

    void aPictureForAnItemTheMouseLeftIsNeverShown() {
        verify_default_scale();
        QVERIFY(store_image("left-first", solid(QSize(50, 50), Qt::red)));
        QVERIFY(store_image("left-second", solid(QSize(70, 70), Qt::green)));
        auto gate = hold_loads();
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] {
            gate->semaphore.release(100);
            set_preview_image_test_hooks({});
            preview->set_display_enabled(false);
        });
        const int reads = preview_image_reads_for_test();

        // The mouse moves on to a text item while the picture is still loading.
        preview->show_preview(stored_image_item(1, "left-first"), QPoint(100, 100), 0);
        QTRY_COMPARE(gate->entered.load(), 1);
        preview->show_preview(text_item(2, "the second item"), QPoint(100, 100), 0);
        QVERIFY(preview->isVisible());
        gate->semaphore.release();
        QTest::qWait(150);
        QVERIFY(!preview->image_label->isVisible());
        QCOMPARE(preview->content_widget->toPlainText(), QString("the second item"));
        QCOMPARE(preview_image_reads_for_test(), reads);

        // The mouse leaves the list: a picture that arrives afterwards is not shown either.
        preview->show_preview(stored_image_item(3, "left-second"), QPoint(100, 100), 0);
        QTRY_COMPARE(gate->entered.load(), 2);
        preview->hide_preview();
        gate->semaphore.release();
        QTest::qWait(150);
        QVERIFY(!preview->isVisible());
        QCOMPARE(preview_image_reads_for_test(), reads);
    }

    void aLargerPreviewSizeEnlargesEveryPicture() {
        verify_default_scale();
        const QSize screen = QGuiApplication::primaryScreen()->size();
        if (preview_image_zoom("large", screen) != 2) QSKIP("needs a screen with room for the large size");
        const QSize bound = preview_image_bound(screen);
        QVERIFY(store_image("size-big", solid(QSize(2000, 1000), Qt::red)));
        QVERIFY(store_image("size-small", solid(QSize(60, 40), Qt::red)));
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] {
            preview->set_image_size("small");
            preview->set_display_enabled(false);
        });
        QSize last;
        for (const char *size : {"small", "medium", "large"}) {
            preview->set_image_size(size);
            const double zoom = preview_image_zoom(size, screen);
            hover(preview, stored_image_item(1, "size-big"));
            QTRY_VERIFY(preview->isVisible());
            QCOMPARE(preview->image_label->size(), QSize(2000, 1000).scaled(bound, Qt::KeepAspectRatio) * zoom);
            hover(preview, stored_image_item(2, "size-small"));
            QTRY_VERIFY(preview->isVisible());
            QCOMPARE(preview->image_label->size(), QSize(60, 40) * zoom);
            QVERIFY(preview->image_label->width() > last.width());
            last = preview->image_label->size();
            // The thumbnail standing in for a missing picture as well.
            hover(preview, stored_image_item(3, "size-missing", png_data_url(solid(QSize(30, 30), Qt::blue))));
            QTRY_VERIFY(preview->isVisible());
            QCOMPARE(preview->image_label->size(), QSize(30, 30).scaled(bound, Qt::KeepAspectRatio) * zoom);
        }
    }

    void onlyTheNewestWaitingPictureIsLoaded() {
        verify_default_scale();
        for (const int size : {100, 110, 120, 130}) QVERIFY(store_image(QString("queue-%1").arg(size), solid(QSize(size, size), Qt::red)));
        auto gate = hold_loads();
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] {
            gate->semaphore.release(100);
            set_preview_image_test_hooks({});
            preview->set_display_enabled(false);
        });
        const int reads = preview_image_reads_for_test();

        // Two loads run, held (a load still queued when the next hover comes is already overtaken and never starts);
        // of the next two only the later waits for a free worker.
        qint64 id = 0;
        for (const int size : {100, 110}) {
            preview->show_preview(stored_image_item(++id, QString("queue-%1").arg(size)), QPoint(100, 100), 0);
            QTRY_COMPARE(gate->entered.load(), static_cast<int>(id));
        }
        for (const int size : {120, 130}) preview->show_preview(stored_image_item(++id, QString("queue-%1").arg(size)), QPoint(100, 100), 0);
        QTest::qWait(50);
        QCOMPARE(gate->entered.load(), 2);
        gate->semaphore.release(100);
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(130, 130));
        QCOMPARE(gate->entered.load(), 3);
        QCOMPARE(preview_image_reads_for_test(), reads + 1);
    }

    void aSecondHoverOfTheSameItemUsesTheCache() {
        verify_default_scale();
        QVERIFY(store_image("cached", solid(QSize(80, 60), Qt::red)));
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] { preview->set_display_enabled(false); });
        const int reads = preview_image_reads_for_test();
        const auto item = stored_image_item(1, "cached");

        hover(preview, item);
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview_image_reads_for_test(), reads + 1);
        hover(preview, item);
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(80, 60));
        QCOMPARE(preview_image_reads_for_test(), reads + 1);
        // The cached pictures are cut to the size of the preview, which follows the scale.
        preview->apply_scale();
        hover(preview, item);
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview_image_reads_for_test(), reads + 2);
        // They are dropped when the window closes.
        preview->set_display_enabled(false);
        preview->set_display_enabled(true);
        hover(preview, item);
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview_image_reads_for_test(), reads + 3);
    }

    void theCacheKeepsTheTwentyPicturesShownLast() {
        verify_default_scale();
        for (int index = 0; index <= 20; ++index) QVERIFY(store_image(QString("lru-%1").arg(index), solid(QSize(8, 8), Qt::red)));
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] { preview->set_display_enabled(false); });
        const int reads = preview_image_reads_for_test();
        const auto show = [&](int index) {
            hover(preview, stored_image_item(index + 1, QString("lru-%1").arg(index)));
            QTRY_VERIFY(preview->isVisible());
        };

        for (int index = 0; index < 20; ++index) show(index);
        QCOMPARE(preview_image_reads_for_test(), reads + 20);
        show(0);
        QCOMPARE(preview_image_reads_for_test(), reads + 20);
        // The twenty-first pushes out the one shown longest ago: the second, since the first was just shown again.
        show(20);
        QCOMPARE(preview_image_reads_for_test(), reads + 21);
        show(0);
        QCOMPARE(preview_image_reads_for_test(), reads + 21);
        show(1);
        QCOMPARE(preview_image_reads_for_test(), reads + 22);
    }

    void aPictureThatCannotBeLoadedFallsBackToItsThumbnail() {
        verify_default_scale();
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] { preview->set_display_enabled(false); });

        // The stored picture is gone: the thumbnail, enlarged to the usual size.
        hover(preview, stored_image_item(1, "not-in-the-folder", png_data_url(solid(QSize(64, 32), Qt::blue))));
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(preview->image_label->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(400, 200));
        // Without a thumbnail either, the item's text.
        auto bare = stored_image_item(2, "also-not-there");
        bare.content = "[PNG+CF_DIB 7.9 MB]";
        hover(preview, bare);
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(!preview->image_label->isVisible());
        QVERIFY(preview->content_widget->isVisible());
        QCOMPARE(preview->content_widget->toPlainText(), QString("[PNG+CF_DIB 7.9 MB]"));
    }

    void aSingleImageFileIsPreviewedFromItsContent() {
        verify_default_scale();
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] { preview->set_display_enabled(false); });
        const int reads = preview_image_reads_for_test();

        // The format comes from the bytes, not from the name; a big picture is cut to fit, a small one stays as it is.
        const QString big = env_.dir.filePath("holiday.dat");
        QVERIFY(solid(QSize(300, 600), Qt::green).save(big, "PNG"));
        hover(preview, file_item(1, {big}));
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(preview->image_label->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(150, 300));
        const QString icon_file = env_.dir.filePath("icon.txt");
        QVERIFY(solid(QSize(40, 30), Qt::green).save(icon_file, "PNG"));
        hover(preview, file_item(2, {icon_file}));
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(40, 30));
        QCOMPARE(preview_image_reads_for_test(), reads + 2);

        // The cache follows the file: unchanged it is not read again, changed it is.
        hover(preview, file_item(1, {big}));
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview_image_reads_for_test(), reads + 2);
        QVERIFY(solid(QSize(100, 50), Qt::green).save(big, "PNG"));
        hover(preview, file_item(1, {big}));
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(100, 50));
        QCOMPARE(preview_image_reads_for_test(), reads + 3);

        // A file that is not a picture, whatever its name says, stays a text preview; so do several files and a missing one.
        const QString fake = env_.dir.filePath("notes.png");
        QFile notes(fake);
        QVERIFY(notes.open(QIODevice::WriteOnly));
        notes.write("not a picture");
        notes.close();
        for (const auto &paths : {QStringList{fake}, QStringList{big, icon_file}, QStringList{env_.dir.filePath("missing.png")}}) {
            hover(preview, file_item(3, paths));
            QTRY_VERIFY(preview->isVisible());
            QVERIFY(!preview->image_label->isVisible());
            QVERIFY(preview->content_widget->isVisible());
            QVERIFY(preview->content_widget->toPlainText().contains(QFileInfo(paths.first()).fileName()));
        }
    }

    // A photo's orientation is applied, and the size limit is met after the turn.
    void aTurnedPhotoIsShownUpright() {
        verify_default_scale();
        QByteArray jpeg;
        QBuffer buffer(&jpeg);
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(solid(QSize(1200, 400), Qt::gray).save(&buffer, "JPEG"));
        // An EXIF block behind the start-of-image marker: orientation 6, a quarter turn clockwise.
        jpeg.insert(2, QByteArray::fromHex("ffe10022" "457869660000" "4d4d002a00000008" "0001" "011200030000000100060000" "00000000"));
        const QString photo = env_.dir.filePath("photo.jpg");
        QFile file(photo);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(jpeg);
        file.close();
        QImageReader check(photo);
        QVERIFY(check.transformation() & QImageIOHandler::TransformationRotate90);
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] { preview->set_display_enabled(false); });

        hover(preview, file_item(1, {photo}));
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(100, 300));
    }

    void remoteAndCloudOnlyFilesAreNotRead() {
        verify_default_scale();
        const QString remote = env_.dir.filePath("remote.png"), cloud = env_.dir.filePath("cloud.png"), local = env_.dir.filePath("local.png");
        for (const auto &path : {remote, cloud, local}) QVERIFY(solid(QSize(90, 90), Qt::red).save(path, "PNG"));
        QVERIFY(store_image("cloud-stored", solid(QSize(90, 90), Qt::red)));
        QVERIFY(store_image("remote-stored", solid(QSize(90, 90), Qt::red)));
        set_preview_image_test_hooks({[](const QString &path) {
            const auto name = QFileInfo(path).fileName();
            return name.startsWith("remote") ? FileHazard::Remote : name.startsWith("cloud") ? FileHazard::CloudOnly : FileHazard::None;
        }, {}});
        auto *preview = preview_popup();
        const auto cleanup_guard = qScopeGuard([&] {
            set_preview_image_test_hooks({});
            preview->set_display_enabled(false);
        });
        const int reads = preview_image_reads_for_test();

        // A file on a network drive or in the cloud shows as its name and path.
        for (const auto &path : {remote, cloud}) {
            hover(preview, file_item(1, {path}));
            QTRY_VERIFY(preview->isVisible());
            QVERIFY(!preview->image_label->isVisible());
            QVERIFY(preview->content_widget->toPlainText().contains(QFileInfo(path).fileName()));
        }
        QCOMPARE(preview_image_reads_for_test(), reads);
        hover(preview, file_item(1, {local}));
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(preview->image_label->isVisible());
        QCOMPARE(preview_image_reads_for_test(), reads + 1);

        // A stored picture whose file is a cloud placeholder gives way to its thumbnail; a remote folder is still read.
        hover(preview, stored_image_item(2, "cloud-stored", png_data_url(solid(QSize(30, 30), Qt::blue))));
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(300, 300));
        QCOMPARE(preview_image_reads_for_test(), reads + 1);
        hover(preview, stored_image_item(3, "remote-stored", png_data_url(solid(QSize(30, 30), Qt::blue))));
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->image_label->size(), QSize(90, 90));
        QCOMPARE(preview_image_reads_for_test(), reads + 2);

        // The real check, with nothing injected, turns away a server name without asking the network.
        set_preview_image_test_hooks({});
        hover(preview, file_item(4, {R"(\\no-such-server.invalid\share\picture.png)"}));
        QTRY_VERIFY_WITH_TIMEOUT(preview->isVisible(), 1000);
        QVERIFY(!preview->image_label->isVisible());
        QCOMPARE(preview_image_reads_for_test(), reads + 2);
    }

    void theFileCheckRecognisesServersAndOfflineFiles() {
#ifdef Q_OS_MACOS
        const QString path = env_.dir.filePath("hazard.png");
        QVERIFY(solid(QSize(4, 4), Qt::red).save(path, "PNG"));
        QCOMPARE(file_hazard(path), FileHazard::None);
        QCOMPARE(file_hazard(env_.dir.filePath("missing.png")), FileHazard::None);
        // The automounter's folder is on every Mac and not local.
        QCOMPARE(file_hazard("/System/Volumes/Data/home/a.png"), FileHazard::Remote);
        QCOMPARE(file_hazard("/System/Volumes/Data/homes/a.png"), FileHazard::None);
#elif !defined(Q_OS_WIN)
        QSKIP("no such files here");
#else
        QCOMPARE(file_hazard(R"(\\server\share\a.png)"), FileHazard::Remote);
        QCOMPARE(file_hazard("//server/share/a.png"), FileHazard::Remote);
        QCOMPARE(file_hazard(R"(\\?\UNC\server\share\a.png)"), FileHazard::Remote);
        QCOMPARE(file_hazard(R"(\\.\pipe\name)"), FileHazard::Remote);

        const QString path = env_.dir.filePath("hazard.png");
        QVERIFY(solid(QSize(4, 4), Qt::red).save(path, "PNG"));
        const std::wstring wide = QDir::toNativeSeparators(path).toStdWString();
        QCOMPARE(file_hazard(path), FileHazard::None);
        QCOMPARE(file_hazard(R"(\\?\)" + QDir::toNativeSeparators(path)), FileHazard::None);
        QCOMPARE(file_hazard(env_.dir.filePath("missing.png")), FileHazard::None);
        const auto restore = qScopeGuard([&] { SetFileAttributesW(wide.c_str(), FILE_ATTRIBUTE_NORMAL); });
        QVERIFY(SetFileAttributesW(wide.c_str(), FILE_ATTRIBUTE_OFFLINE));
        QCOMPARE(file_hazard(path), FileHazard::CloudOnly);
#endif
    }
};

QTEST_MAIN(ClipboardBackendTests)
#include "test_clipboard_backend.moc"
