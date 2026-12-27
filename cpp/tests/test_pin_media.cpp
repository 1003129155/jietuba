#include "ui/fluent_lite/fluent_dialog.h"
#include "clipboard/ui/windows/pin_window.h"
#include "clipboard/core/manager.h"
#include "pin/pin_animation.h"
#include "canvas/items/background_item.h"
#include "canvas/scene.h"
#include "pin/pin_canvas.h"
#include "pin/pin_canvas_view.h"
#include "pin/pin_file_card.h"
#include "pin/pin_file_selection.h"
#include "core/constants.h"
#include "core/folder_drop.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "pin/pin_manager.h"
#include "pin/pin_ocr_manager.h"
#include "pin/pin_selection.h"
#include "pin/pin_text_selection.h"
#include "pin/pin_text_content.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/toast.h"
#include "ui/wait_bar.h"
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDrag>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QGraphicsRectItem>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <QScopeGuard>
#include <QUrl>
#include <functional>
#include <optional>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>
#endif

using namespace jietuba;

namespace {
#ifdef Q_OS_WIN
// The data Explorer drags its files with.
Microsoft::WRL::ComPtr<IDataObject> shell_data(const QStringList &paths) {
    std::vector<PIDLIST_ABSOLUTE> items;
    for (const auto &path : paths) {
        PIDLIST_ABSOLUTE item = nullptr;
        if (SUCCEEDED(SHParseDisplayName(reinterpret_cast<PCWSTR>(QDir::toNativeSeparators(path).utf16()), nullptr, &item, 0, nullptr))) items.push_back(item);
    }
    Microsoft::WRL::ComPtr<IShellItemArray> array;
    Microsoft::WRL::ComPtr<IDataObject> data;
    if (SUCCEEDED(SHCreateShellItemArrayFromIDLists(static_cast<UINT>(items.size()), const_cast<PCIDLIST_ABSOLUTE_ARRAY>(items.data()), &array)))
        array->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
    for (auto *item : items) CoTaskMemFree(item);
    return data;
}
#endif

const QColor PALETTE[] = {Qt::red, Qt::green, Qt::blue, Qt::white};

// A GIF of solid frames in a four-colour palette. Each frame is LZW-coded as literals with a
// clear code every two pixels, so the code size never grows past three bits.
QByteArray make_gif(const QSize &size, const QList<int> &colors, const QList<int> &delays_cs, std::optional<int> loops) {
    QByteArray gif("GIF89a");
    const auto u16 = [&gif](int value) {
        gif.append(static_cast<char>(value & 0xff));
        gif.append(static_cast<char>((value >> 8) & 0xff));
    };
    u16(size.width());
    u16(size.height());
    // Global table of 2^(1+1) colours.
    gif.append(static_cast<char>(0x91));
    gif.append('\0');
    gif.append('\0');
    for (const auto &color : PALETTE) {
        gif.append(static_cast<char>(color.red()));
        gif.append(static_cast<char>(color.green()));
        gif.append(static_cast<char>(color.blue()));
    }
    if (loops) {
        gif.append("\x21\xff\x0bNETSCAPE2.0\x03\x01", 16);
        u16(*loops);
        gif.append('\0');
    }
    for (int f = 0; f < colors.size(); ++f) {
        gif.append("\x21\xf9\x04\x04", 4);
        u16(delays_cs.value(f));
        gif.append("\0\0", 2);
        gif.append('\x2c');
        u16(0);
        u16(0);
        u16(size.width());
        u16(size.height());
        gif.append('\0');
        // Minimum code size 2: clear is 4, end is 5.
        gif.append('\x02');
        QList<int> codes;
        const int pixels = size.width() * size.height();
        for (int p = 0; p < pixels; ++p) {
            if (p % 2 == 0) codes.append(4);
            codes.append(colors[f]);
        }
        codes.append(5);
        QByteArray data;
        quint32 bits = 0;
        int count = 0;
        for (const int code : codes) {
            bits |= static_cast<quint32>(code) << count;
            count += 3;
            while (count >= 8) {
                data.append(static_cast<char>(bits & 0xff));
                bits >>= 8;
                count -= 8;
            }
        }
        if (count > 0) data.append(static_cast<char>(bits & 0xff));
        for (int i = 0; i < data.size(); i += 255) {
            const auto block = data.mid(i, 255);
            gif.append(static_cast<char>(block.size()));
            gif.append(block);
        }
        gif.append('\0');
    }
    gif.append('\x3b');
    return gif;
}

struct Decoded {
    int index;
    QColor color;
    int delay;
};

// Opens the pin's context menu at global_pos and lists it (separators as "-", disabled entries
// in brackets); inspect runs while it is open; then the entry starting with trigger runs.
QStringList run_menu(PinWindow *pin, const QPoint &global_pos, const QString &trigger = {}, const std::function<void()> &inspect = {}) {
    QStringList entries;
    QTimer reader;
    reader.setSingleShot(true);
    QObject::connect(&reader, &QTimer::timeout, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        if (inspect) inspect();
        QAction *chosen = nullptr;
        for (auto *action : menu->actions()) {
            entries << (action->isSeparator() ? QString("-") : action->isEnabled() ? action->text() : "[" + action->text() + "]");
            // An exact match, the shortcut shown after it aside, wins over one that only starts the same.
            const auto exact = [&trigger](const QString &text) { return text == trigger || text.startsWith(trigger + " ("); };
            if (!trigger.isEmpty() && !action->isSeparator() && action->text().startsWith(trigger) && !(chosen && exact(chosen->text()))) chosen = action;
        }
        menu->close();
        if (chosen) chosen->trigger();
    });
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, [] {
        if (auto *popup = QApplication::activePopupWidget()) popup->close();
    });
    reader.start(0);
    guard.start(3000);
    pin->show_context_menu(global_pos);
    return entries;
}

// Left-button events on the view's viewport, through the pin's event filter as real input goes.
void send_left(PinWindow *pin, QEvent::Type type, const QPoint &local, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers) {
    auto *viewport = pin->view->viewport();
    QMouseEvent event(type, QPointF(local), QPointF(viewport->mapToGlobal(local)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, modifiers);
    QApplication::sendEvent(viewport, &event);
}

// A click that stays where it was pressed.
void click_at(PinWindow *pin, const QPoint &local, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    send_left(pin, QEvent::MouseButtonPress, local, Qt::LeftButton, modifiers);
    send_left(pin, QEvent::MouseButtonRelease, local, Qt::NoButton, modifiers);
}

// As Windows delivers it: the second press arrives as a double click.
void double_click_at(PinWindow *pin, const QPoint &local, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    click_at(pin, local, modifiers);
    send_left(pin, QEvent::MouseButtonDblClick, local, Qt::LeftButton, modifiers);
    send_left(pin, QEvent::MouseButtonRelease, local, Qt::NoButton, modifiers);
}

// Presses at start with the modifiers held and moves 30 pixels right. The offscreen platform
// ends a drag at once; the drag object stays until deferred deletes run.
QDrag *drag_from(PinWindow *pin, const QPoint &start, Qt::KeyboardModifiers modifiers) {
    send_left(pin, QEvent::MouseButtonPress, start, Qt::LeftButton, modifiers);
    send_left(pin, QEvent::MouseMove, start + QPoint(30, 0), Qt::LeftButton, modifiers);
    send_left(pin, QEvent::MouseButtonRelease, start + QPoint(30, 0), Qt::NoButton, modifiers);
    const auto drags = pin->findChildren<QDrag *>();
    return drags.isEmpty() ? nullptr : drags.front();
}

QPoint viewport_global(PinWindow *pin, const QPoint &local) { return pin->view->viewport()->mapToGlobal(local); }

// The most opaque pixel of a drag preview, 0-255.
int max_alpha(const QPixmap &pixmap) {
    const QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
    int alpha = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) alpha = std::max(alpha, qAlpha(image.pixel(x, y)));
    return alpha;
}

QByteArray read_all(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
}

class PinMediaTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;

    QString picture(const QString &name, const QSize &size, const QColor &color) {
        QImage image(size, QImage::Format_RGB32);
        image.fill(color);
        const auto path = dir_.filePath(name);
        return image.save(path) ? path : QString();
    }

    // Only the in-process clipboard of the offscreen platform.
    static void copy_files(const QStringList &files) {
        QList<QUrl> urls;
        for (const auto &file : files) urls.append(QUrl::fromLocalFile(file));
        auto *mime = new QMimeData;
        mime->setUrls(urls);
        QApplication::clipboard()->setMimeData(mime);
    }

    static QList<PinWindow *> pins() { return PinManager::instance()->get_all_pins(); }

    QString write(const QString &name, const QByteArray &data) {
        const auto path = dir_.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) return {};
        return path;
    }

    QString three_frames(std::optional<int> loops = 0) { return write("three.gif", make_gif(QSize(6, 4), {0, 1, 2}, {5, 12, 7}, loops)); }

    QStringList opened_;
    // Answers the question about small pins, which most pictures here are; accepting pins them as
    // before.
    QTimer small_pin_answerer_;
    bool small_pin_answer_ = true;
    int small_pin_asked_ = 0;

    // Answers the next question about a drop with the choice of that text.
    void answer_drop(const char *choice, bool remember, QString *question, std::function<void()> check = {}) {
        QTimer::singleShot(0, this, [=] {
            auto *dialog = qobject_cast<StandardDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto close = qScopeGuard([dialog] { dialog->reject(); });
            *question = dialog->label->text();
            if (check) check();
            dialog->findChild<QCheckBox *>("remember_answer")->setChecked(remember);
            auto *choices = dialog->findChild<QComboBox *>("question_choices");
            choices->setCurrentText(i18n_tr(choice, "PinWindow"));
            QCOMPARE(choices->currentText(), i18n_tr(choice, "PinWindow"));
            close.dismiss();
            dialog->accept();
        });
    }

public slots:
    // Stands in for the shell while a test opens files.
    void record_opened(const QUrl &url) { opened_.append(url.toLocalFile()); }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        // A throwaway settings file, never the registry; the singleton binds once per process.
        if (!settings_) settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
        QCOMPARE(&config_->settings(), settings_);
        connect(&small_pin_answerer_, &QTimer::timeout, this, [this] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog->windowTitle() != i18n_tr("Pin Too Small", "PinWindow")) return;
            ++small_pin_asked_;
            if (!small_pin_answer_) return dialog->reject();
            // Closing is a no; only the yes button answers yes.
            auto *box = dialog->findChild<jietuba::DialogButtonRow *>();
            for (auto *button : box->buttons())
                if (box->buttonRole(button) == QDialogButtonBox::YesRole) button->click();
        });
        small_pin_answerer_.start(5);
    }

    void init() {
        small_pin_answer_ = true;
        small_pin_asked_ = 0;
        settings_->clear();
        config_->set_ocr_enabled(false);
        // History would stand in for an empty clipboard.
        config_->set_clipboard_enabled(false);
    }

    void cleanup() {
        PinManager::instance()->close_all();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::clipboard()->clear();
    }

    // ---- load_animation ----

    void anAnimationLoadsItsFirstFrameDelayAndCount() {
        auto source = load_animation(three_frames());
        QVERIFY(source);
        QCOMPARE(source->first_frame.size(), QSize(6, 4));
        QCOMPARE(source->first_frame.pixelColor(3, 2), QColor(Qt::red));
        QCOMPARE(source->first_delay, 50);
        QCOMPARE(source->frame_count, 3);
        QCOMPARE(source->format, QByteArray("gif"));
        // Played from a copy under the same name: the original can go.
        const QString copy = source->path();
        QVERIFY(copy != source->file_path);
        QCOMPARE(QFileInfo(copy).fileName(), QString("three.gif"));
        QVERIFY(QFile::remove(source->file_path));
        QVERIFY(QFile::exists(copy));
        // The copy goes with the last source holding it.
        auto kept = *source;
        source.reset();
        QVERIFY(QFile::exists(copy));
        kept = AnimationSource();
        QVERIFY(!QFile::exists(copy));
    }

    // ---- AnimationDecodeThread ----

    void theDecoderStaysAFewFramesAhead() {
        const auto source = load_animation(write("five.gif", make_gif(QSize(4, 4), {0, 1, 2, 3, 0}, {5, 5, 5, 5, 5}, 0)));
        QVERIFY(source);
        AnimationDecodeThread thread(*source, 0, 1, nullptr);
        QList<int> indices;
        connect(&thread, &AnimationDecodeThread::frame_decoded, &thread, [&](int, int index, const QImage &, int) { indices.append(index); });
        thread.start();
        QTRY_COMPARE(indices.size(), PinAnimation::BUFFERED_FRAMES);
        QTest::qWait(100);
        QCOMPARE(indices.size(), PinAnimation::BUFFERED_FRAMES);
        // One frame shown frees room for one more.
        thread.release_frame();
        QTRY_COMPARE(indices.size(), PinAnimation::BUFFERED_FRAMES + 1);
        QTest::qWait(50);
        QCOMPARE(indices.size(), PinAnimation::BUFFERED_FRAMES + 1);
        // Stopping does not wait for a free slot.
        QElapsedTimer clock;
        clock.start();
        thread.stop();
        QVERIFY(clock.elapsed() < 1000);
        QVERIFY(thread.isFinished());
    }

    // ---- PinAnimation ----

    void stoppingDuringSeekDiscardsQueuedFrames() {
        auto source = load_animation(three_frames(std::nullopt));
        QVERIFY(source);
        int shown = 0;
        PinAnimation player(*source, [&](const QImage &) { ++shown; }, nullptr);
        player.step(-1);
        QVERIFY(player.seeking());
        // A single play from the last frame ends without waiting for a free slot.
        // Join it without delivering any queued frames to the player.
        auto *decoder = player.findChild<AnimationDecodeThread *>();
        QVERIFY(decoder && decoder->wait(5000));
        player.stop();
        QVERIFY(!player.seeking());
        QCoreApplication::sendPostedEvents(&player, QEvent::MetaCall);
        QCOMPARE(shown, 0);
        QCOMPARE(player.frame_index(), 0);
        player.step(-1);
        QTRY_COMPARE(player.frame_index(), 2);
        QCOMPARE(shown, 1);
    }

    // ---- The pin hotkey ----

    void copiedFilesPinEachPictureAndTheRestAsOneCard() {
        const auto still = picture("still.png", QSize(30, 20), Qt::red);
        const auto moving = three_frames();
        const auto notes = write("notes.txt", "notes");
        const auto folder = dir_.filePath("folder");
        QVERIFY(QDir().mkpath(folder));
        copy_files({notes, still, folder, moving});
        QVERIFY(clipboard::pin_latest_clipboard_image(QPoint(400, 300)));
        // Drawn and decoded off the UI thread: the hotkey returns before any pin opens.
        QCOMPARE(pins().size(), 0);
        QTRY_COMPARE(pins().size(), 3);
        const auto all = pins();
        QVERIFY(all[0]->file_card());
        QCOMPARE(all[0]->file_card()->files(), QStringList({notes, folder}));
        QCOMPARE(all[0]->orig_size(), all[0]->file_card()->size());
        // The pictures in the order copied, each a step down and right of the one before.
        QCOMPARE(all[1]->orig_size(), QSize(30, 20));
        QVERIFY(!all[1]->animation() && !all[1]->file_card());
        QVERIFY(all[2]->animation());
        QCOMPARE(all[2]->orig_size(), QSize(6, 4));
        QCOMPARE(all[2]->geometry().center() - all[1]->geometry().center(), QPoint(24, 24));
    }

    void smallPicturesAskOnceForTheWholeBatch() {
        const auto big = picture("big.png", QSize(40, 30), Qt::red);
        QStringList files;
        for (const auto color : {Qt::blue, Qt::cyan, Qt::magenta}) files.append(picture(QString("small%1.png").arg(int(color)), QSize(40, 29), color));
        files.insert(1, big);
        small_pin_answer_ = false;
        // Declined, the one picture large enough still pins.
        copy_files(files);
        QVERIFY(clipboard::pin_latest_clipboard_image(QPoint(400, 300)));
        QTRY_COMPARE(pins().size(), 1);
        QTest::qWait(200);
        QCOMPARE(pins().size(), 1);
        QCOMPARE(pins()[0]->orig_size(), QSize(40, 30));
        QCOMPARE(small_pin_asked_, 1);
        // Accepted, every one does; the large one is pinned already.
        small_pin_asked_ = 0;
        small_pin_answer_ = true;
        QVERIFY(clipboard::pin_latest_clipboard_image(QPoint(400, 300)));
        QTRY_COMPARE(pins().size(), 4);
        QCOMPARE(small_pin_asked_, 1);
    }

    void aRepeatShakesThePinShowingItInstead() {
        QImage image(40, 30, QImage::Format_RGB32);
        image.fill(Qt::green);
        // Pinned by a capture counts too.
        auto *picture = PinManager::instance()->create_pin(image, QPoint(100, 100), config_);
        // The same pixels in another format are the same picture.
        QVERIFY(clipboard::create_pin_from_image(image.convertToFormat(QImage::Format_ARGB32)));
        QCOMPARE(pins().size(), 1);
        QVERIFY(picture->shaking());
        QImage other = image;
        other.setPixel(5, 5, qRgb(0, 0, 0));
        QVERIFY(clipboard::create_pin_from_image(other));
        QCOMPARE(pins().size(), 2);
        // A text whatever its formatting.
        QVERIFY(clipboard::create_pin_from_text("same words", {}));
        QTRY_COMPARE(pins().size(), 3);
        auto *text = pins()[2];
        QVERIFY(clipboard::create_pin_from_text("same words", "<b>same words</b>"));
        QVERIFY(text->shaking());
        // The same files, and the same animation.
        copy_files({write("notes.txt", "notes")});
        QVERIFY(clipboard::pin_latest_clipboard_image(QPoint(400, 300)));
        QTRY_COMPARE(pins().size(), 4);
        auto *card = pins()[3];
        QVERIFY(clipboard::pin_latest_clipboard_image(QPoint(400, 300)));
        QTRY_VERIFY(card->shaking());
        copy_files({three_frames()});
        QVERIFY(clipboard::pin_latest_clipboard_image(QPoint(400, 300)));
        QTRY_COMPARE(pins().size(), 5);
        auto *animation = pins()[4];
        QVERIFY(clipboard::pin_latest_clipboard_image(QPoint(400, 300)));
        QTRY_VERIFY(animation->shaking());
        QTest::qWait(100);
        QCOMPARE(pins().size(), 5);
    }

    void aCopiedPhotoStandsAsTaken() {
        // A 4x2 JPEG whose orientation tag says it is turned a quarter: it pins 2x4.
        QImage wide(4, 2, QImage::Format_RGB32);
        wide.fill(Qt::blue);
        const auto path = dir_.filePath("photo.jpg");
        QImageWriter writer(path);
        writer.setTransformation(QImageIOHandler::TransformationRotate90);
        QVERIFY(writer.write(wide));
        copy_files({path});
        QVERIFY(clipboard::pin_latest_clipboard_image());
        QTRY_COMPARE(pins().size(), 1);
        QCOMPARE(pins().last()->orig_size(), QSize(2, 4));
    }

    void aBitmapWinsOverTheFileBesideIt() {
        // A capture copied with the path it is still being saved to: that file may not be complete yet.
        const auto saving = write("capture.png", QByteArray());
        QImage capture(9, 6, QImage::Format_RGB32);
        capture.fill(Qt::green);
        auto *mime = new QMimeData;
        mime->setImageData(capture);
        mime->setUrls({QUrl::fromLocalFile(saving)});
        QApplication::clipboard()->setMimeData(mime);
        QVERIFY(clipboard::pin_latest_clipboard_image());
        QCOMPARE(pins().size(), 1);
        QCOMPARE(pins()[0]->orig_size(), QSize(9, 6));
    }

    // ---- Animation and file pins ----

    void historyItemsPinInOrderWithTheirFilesAsCopied() {
        auto &manager = clipboard::ClipboardManager::instance();
        const QString database = QDir::toNativeSeparators(dir_.filePath("history/clipboard.db"));
        config_->set_clipboard_db_path(database);
        QVERIFY(manager.reset_storage(database));
        const auto images = manager.get_images_dir();
        QVERIFY(images && QDir().mkpath(*images));
        QImage stored(QSize(7, 5), QImage::Format_RGB32);
        stored.fill(Qt::red);
        QVERIFY(stored.save(QDir(*images).filePath("stored_one.png")));
        clipboard::ClipboardItem image, blank, files, text;
        image.content_type = "image";
        image.image_id = "stored_one";
        blank.content_type = text.content_type = "text";
        blank.content = "  ";
        text.content = "some words";
        const auto notes = write("notes.txt", "notes");
        const auto still = picture("still.png", QSize(3, 2), Qt::blue);
        files.content_type = "file";
        files.content = QString::fromUtf8(QJsonDocument(QJsonObject{{"files", QJsonArray{notes, still}}}).toJson());
        QVERIFY(clipboard::create_pins_from_clipboard_items({image, blank, files, text}, nullptr, QPoint(400, 300)));
        // The other files on a card first, then the stored image, the picture file and the text in their order.
        QTRY_COMPARE(pins().size(), 4);
        QVERIFY(pins()[0]->file_card());
        QCOMPARE(pins()[0]->file_card()->files(), QStringList{notes});
        QCOMPARE(pins()[1]->orig_size(), QSize(7, 5));
        QCOMPARE(pins()[1]->canvas->scene->background->pixmap().toImage().pixelColor(1, 1), QColor(Qt::red));
        QCOMPARE(pins()[2]->orig_size(), QSize(3, 2));
        QVERIFY(pins()[3]->text_only());
        QCOMPARE(pins()[3]->text_content()->text(), QString("some words"));
        QTest::qWait(100);
        QCOMPARE(pins().size(), 4);
        QVERIFY(!clipboard::create_pins_from_clipboard_items({blank}, nullptr));
    }

    // ---- Explorer's menu entry ----

    void explorerFilesPinPicturesAndTextFilesInOrderAndSkipTheRest() {
        const auto still = picture("explorer.png", QSize(30, 20), Qt::red);
        const auto notes = write("explorer_notes.txt", "some notes");
        const auto page = write("explorer_page.html", "<p>Hello <b>bold</b> world</p>");
        const auto other = write("explorer_data.bin", "x");
        QVERIFY(clipboard::pin_explorer_files({other, dir_.filePath("gone.png"), still, notes, dir_.filePath("gone.txt"), page}, QPoint(400, 300)));
        // Decoded and laid out off the UI thread: no pin has opened yet.
        QCOMPARE(pins().size(), 0);
        QTRY_COMPARE(pins().size(), 3);
        // Neither the unsupported file nor the missing ones: a pin each for the picture and the two texts, in order, no card.
        QCOMPARE(pins()[0]->orig_size(), QSize(30, 20));
        QVERIFY(!pins()[0]->file_card());
        QVERIFY(pins()[1]->text_only());
        QCOMPARE(pins()[1]->text_content()->text(), QString("some notes"));
        QVERIFY(pins()[2]->text_only());
        QVERIFY(pins()[2]->text_content()->text().contains("Hello bold world"));
        // An html file keeps its formatting, a plain one has none.
        QVERIFY(!pins()[2]->text_content()->html().isEmpty());
        QVERIFY(pins()[1]->text_content()->html().isEmpty());
        // Stepping down and right from the cursor.
        QVERIFY(pins()[1]->geometry().center().x() > pins()[0]->geometry().center().x());
        QVERIFY(pins()[2]->geometry().center().y() > pins()[1]->geometry().center().y());
        QTest::qWait(100);
        QCOMPARE(pins().size(), 3);
    }

    void aLongTextFileIsCutAndSaysSo() {
        const auto text = write("explorer_long.txt", QByteArray("0123456789 0123456789 0123456789"));
        QVERIFY(clipboard::pin_explorer_files({text}, QPoint(400, 300), 11));
        QTRY_COMPARE(pins().size(), 1);
        const QString shown = pins()[0]->text_content()->text();
        QVERIFY(shown.startsWith("0123456789 "));
        QVERIFY(!shown.contains("0123456789 0123"));
        QVERIFY(shown.endsWith(i18n_tr("[Only the first 64 KB of the file is shown]", "PinWindow")));
    }

    void explorerFilesWithNothingToPinSayThatInAToast() {
        const QString expected = i18n_tr("None of the selected files could be pinned", "PinWindow");
        // Offscreen fonts measure wide, so the tail of a toast may be elided; what shows must still start the sentence.
        const auto toast_says_it = [&expected] {
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *toast = qobject_cast<Toast *>(widget)) {
                    QString shown = toast->label->text();
                    shown.remove(QChar(0x2026));
                    if (shown.size() > 8 && expected.startsWith(shown)) return true;
                }
            return false;
        };
        const auto close_toasts = [] {
            for (auto *widget : QApplication::topLevelWidgets())
                if (qobject_cast<Toast *>(widget)) widget->close();
        };
        const auto other = write("explorer_none.bin", "x");
        close_toasts();
        QVERIFY(!clipboard::pin_explorer_files({other, dir_.filePath("never_there.png")}, QPoint(400, 300)));
        QVERIFY(toast_says_it());
        QCOMPARE(pins().size(), 0);
        // A picture that does not decode says the same, not the clipboard's wording.
        close_toasts();
        QVERIFY(clipboard::pin_explorer_files({write("explorer_fake.png", "not a picture")}, QPoint(400, 300)));
        QTRY_VERIFY(toast_says_it());
        QCOMPARE(pins().size(), 0);
    }

    void pathTextPinsAsTheFilesItNamesWhileTheyExist() {
        auto &manager = clipboard::ClipboardManager::instance();
        const QString database = QDir::toNativeSeparators(dir_.filePath("path_history/clipboard.db"));
        config_->set_clipboard_db_path(database);
        QVERIFY(manager.reset_storage(database));
        // A folder path as the address bar copies it pins as the folder copied itself would.
        const QString folder = QDir::toNativeSeparators(dir_.filePath("模型开发"));
        QVERIFY(QDir().mkpath(folder));
        const auto folder_id = manager.add_item(folder, "text");
        QVERIFY(folder_id);
        QCOMPARE(manager.get_item(*folder_id)->sub_kind, clipboard::SUB_KIND_PATH);
        QVERIFY(clipboard::create_pin_from_clipboard_item(*folder_id, &manager, nullptr));
        // Pins open from low-priority workers, which a fully loaded runner starves for seconds.
        QTRY_COMPARE_WITH_TIMEOUT(pins().size(), 1, 15000);
        QVERIFY(pins()[0]->file_card());
        QCOMPARE(pins()[0]->file_card()->files(), QStringList{folder});
        // A path that no longer exists pins its text.
        const QString gone = QDir::toNativeSeparators(dir_.filePath("gone.txt"));
        const auto gone_id = manager.add_item(gone, "text");
        QVERIFY(gone_id);
        QVERIFY(clipboard::create_pin_from_clipboard_item(*gone_id, &manager, nullptr));
        QTRY_COMPARE_WITH_TIMEOUT(pins().size(), 2, 15000);
        QVERIFY(pins()[1]->text_only());
        QCOMPARE(pins()[1]->text_content()->text(), gone);
        PinManager::instance()->close_all();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        // Selected together: a quoted picture path pins the picture itself.
        clipboard::ClipboardItem named;
        named.content_type = "text";
        named.sub_kind = clipboard::SUB_KIND_PATH;
        named.content = "\"" + QDir::toNativeSeparators(picture("named.png", QSize(4, 3), Qt::blue)) + "\"";
        QVERIFY(clipboard::create_pins_from_clipboard_items({*manager.get_item(*folder_id), named, *manager.get_item(*gone_id)}, nullptr, QPoint(400, 300)));
        QTRY_COMPARE_WITH_TIMEOUT(pins().size(), 3, 15000);
        QVERIFY(pins()[0]->file_card());
        QCOMPARE(pins()[1]->orig_size(), QSize(4, 3));
        QVERIFY(pins()[2]->text_only());
    }

    void anAnimationPinPlaysWithoutTheImageTools() {
        auto source = load_animation(three_frames());
        QVERIFY(source);
        auto *pin = PinManager::instance()->create_animation_pin(std::move(*source), QPoint(100, 100), config_);
        QVERIFY(pin->animation());
        QCOMPARE(pin->base_pixmap().toImage().pixelColor(0, 0), PALETTE[0]);
        QTRY_COMPARE_WITH_TIMEOUT(pin->base_pixmap().toImage().pixelColor(0, 0), PALETTE[1], 5000);
        // What it shows is the frame it is on.
        pin->animation()->set_paused(true);
        QCOMPARE(pin->get_current_image().pixelColor(1, 1), pin->animation()->current_frame().pixelColor(1, 1));
        // No drawing over frames that change, no text to read.
        QVERIFY(!pin->annotatable());
        QVERIFY(!pin->recognizable());
        pin->toggle_toolbar();
        QVERIFY(!pin->toolbar);
        pin->pin_as_text();
        QCOMPARE(pins().size(), 1);
    }

    void copyingAnAnimationGivesItsFileAndBytes() {
        const auto original = three_frames();
        QFile file(original);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        file.close();
        auto source = load_animation(original);
        QVERIFY(source);
        auto *pin = PinManager::instance()->create_animation_pin(std::move(*source), QPoint(100, 100), config_);
        // Gone from where it was: the pin's own copy, under the same name, goes on the clipboard.
        QVERIFY(QFile::remove(original));
        pin->copy_to_clipboard();
        const auto *mime = QApplication::clipboard()->mimeData();
        QCOMPARE(mime->data("image/gif"), bytes);
        const auto copied = mime->urls().value(0).toLocalFile();
        QCOMPARE(QFileInfo(copied).fileName(), QString("three.gif"));
        QFile copy(copied);
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), bytes);
        copy.close();
        // Closing the pin removes its own copy; what was put on the clipboard stays to be pasted.
        const QString own = pin->animation()->source().path();
        QVERIFY(own != copied);
        pin->close_window();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!QFile::exists(own));
        QVERIFY(QFile::exists(copied));
    }

    // Quick save puts the animation itself, every frame, into the save folder; the pin stays.
    void quickSavingAnAnimationKeepsItsFile() {
        const auto original = three_frames();
        QFile file(original);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        file.close();
        const QDir folder(dir_.filePath("quick-saves"));
        config_->set_screenshot_save_path(folder.path());
        auto source = load_animation(original);
        QVERIFY(source);
        auto *pin = PinManager::instance()->create_animation_pin(std::move(*source), QPoint(100, 100), config_);
        pin->quick_save_image();
        const auto saved = folder.entryList(QDir::Files);
        QCOMPARE(saved.size(), 1);
        QCOMPARE(QFileInfo(saved.first()).suffix(), QString("gif"));
        QFile copy(folder.filePath(saved.first()));
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), bytes);
        QVERIFY(!pin->is_closed() && pin->isVisible());
        // Into Quick Save's own folder when it has one; an animation keeps its format.
        const auto restore = qScopeGuard([this] {
            config_->set_quick_save_mode("auto");
            config_->set_quick_save_path(QString());
        });
        const QDir own(dir_.filePath("own-quick-saves"));
        config_->set_quick_save_mode("custom");
        config_->set_quick_save_path(own.path());
        pin->quick_save_image();
        QCOMPARE(own.entryList({"*.gif"}, QDir::Files).size(), 1);
        QCOMPARE(folder.entryList(QDir::Files).size(), 1);
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<Toast *>(widget)) widget->close();
    }

    // An animation that cannot be written warns; only a written one moves the folder the dialog starts in.
    void savingAnAnimationWarnsWhenTheWriteFails() {
        QTemporaryDir out;
        QFile blocker(out.filePath("not-a-folder"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        const QString kept = QDir::toNativeSeparators(dir_.path());
        config_->set_screenshot_save_path(kept);
        config_->set_save_dialog_last_dir(kept);
        auto source = load_animation(three_frames());
        QVERIFY(source);
        auto *pin = PinManager::instance()->create_animation_pin(std::move(*source), QPoint(100, 100), config_);
        QString name;
        QStringList warning;
        QTimer poll;
        connect(&poll, &QTimer::timeout, this, [&] {
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!modal || !modal->isVisible()) return;
            if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
                dialog->setDirectory(out.path());
                dialog->findChild<QLineEdit *>("fileNameEdit")->setText(name);
            } else {
                for (auto *label : modal->findChildren<QLabel *>()) warning.append(label->text());
            }
            modal->accept();
        });
        poll.start(20);

        name = "not-a-folder/three.gif";
        pin->save_image();
        QVERIFY2(warning.contains("Save Failed") && warning.filter(name).size() == 1, qPrintable(warning.join(" | ")));
        QCOMPARE(config_->get_save_dialog_last_dir(), kept);

        warning.clear();
        name = "three.gif";
        pin->save_image();
        QVERIFY2(warning.isEmpty(), qPrintable(warning.join(" | ")));
        QVERIFY(QFileInfo::exists(out.filePath("three.gif")));
        QCOMPARE(QDir(config_->get_save_dialog_last_dir()), QDir(out.path()));
    }

    void filesOnACardAreSelectedAndOpenedAsInAFolder() {
        QStringList files;
        for (const char *name : {"a.txt", "b.txt", "c.txt", "d.txt"}) files.append(write(name, name));
        const QString a = files[0], b = files[1], c = files[2], d = files[3];
        // Three columns, two rows: the last two cells are empty.
        const PinFileCard card(files, QSize(3 * PinFileCard::CELL_WIDTH, 2 * PinFileCard::CELL_HEIGHT));
        auto *pin = PinManager::instance()->create_file_pin(card, QPoint(100, 100), config_);
        auto *selection = pin->file_selection();
        const auto at = [pin, &card](int index) { return pin->view->mapFromScene(QRectF(card.cell_rect(index)).center()); };
        const QImage clean = pin->get_current_image();
        // A plain click selects nothing; Ctrl adds and drops; Shift takes the run from the last one Ctrl+clicked.
        click_at(pin, at(1));
        QVERIFY(selection->selected_files().isEmpty());
        click_at(pin, at(1), Qt::ControlModifier);
        QCOMPARE(selection->selected_files(), QStringList{b});
        click_at(pin, at(3), Qt::ControlModifier);
        QCOMPARE(selection->selected_files(), (QStringList{b, d}));
        click_at(pin, at(1), Qt::ControlModifier);
        QCOMPARE(selection->selected_files(), QStringList{d});
        // The run starts at the file Ctrl+clicked last, and replaces what was selected.
        click_at(pin, at(0), Qt::ShiftModifier);
        QCOMPARE(selection->selected_files(), (QStringList{a, b}));
        click_at(pin, at(3), Qt::ShiftModifier | Qt::ControlModifier);
        QCOMPARE(selection->selected_files(), (QStringList{a, b, c, d}));
        // A plain click on a file clears the selection.
        click_at(pin, at(2));
        QVERIFY(selection->selected_files().isEmpty());
        click_at(pin, at(2), Qt::ControlModifier);
        click_at(pin, at(0), Qt::ShiftModifier);
        QCOMPARE(selection->selected_files(), (QStringList{a, b, c}));
        // The highlight stays out of what is copied and saved.
        QCOMPARE(pin->get_current_image(), clean);
        // Moving the pin keeps the selection.
        const QPoint before = pin->pos();
        QVERIFY(!drag_from(pin, at(3), Qt::NoModifier));
        QCOMPARE(pin->pos(), before + QPoint(30, 0));
        QCOMPARE(selection->selected_files(), (QStringList{a, b, c}));
        // The copy keys take the selection.
        pin->copy_to_clipboard();
        QCOMPARE(QApplication::clipboard()->mimeData()->urls(), QList<QUrl>({QUrl::fromLocalFile(a), QUrl::fromLocalFile(b), QUrl::fromLocalFile(c)}));
        pin->copy_all_text();
        QCOMPARE(QApplication::clipboard()->text(), QDir::toNativeSeparators(QStringList({a, b, c}).join('\n')));
        // Enter opens them, a double click the file under the pointer.
        QDesktopServices::setUrlHandler("file", this, "record_opened");
        opened_.clear();
        QTest::keyClick(pin->view, Qt::Key_Return);
        QCOMPARE(opened_, (QStringList{a, b, c}));
        opened_.clear();
        double_click_at(pin, at(3));
        QCOMPARE(opened_, QStringList{d});
        QCOMPARE(pin->pos(), before + QPoint(30, 0));
        // A plain click off the cards clears too; a locked pin still selects.
        click_at(pin, at(5));
        QVERIFY(selection->selected_files().isEmpty());
        pin->set_locked(true);
        click_at(pin, at(0), Qt::ControlModifier);
        QCOMPARE(selection->selected_files(), QStringList{a});
        pin->set_locked(false);
        // Ctrl+A selects every file; while drawing the selection is hidden and has no effect.
        QTest::keyClick(pin->view, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(selection->selected_files(), files);
        QVERIFY(pin->canvas->activate_tool("pen"));
        QVERIFY(selection->selected_files().isEmpty());
        opened_.clear();
        QTest::keyClick(pin->view, Qt::Key_Return);
        QVERIFY(opened_.isEmpty());
        pin->canvas->deactivate_tool();
        QCOMPARE(selection->selected_files(), files);
        QDesktopServices::unsetUrlHandler("file");
    }

    void filesTheCardOnlyCountsCanBeSelectedTooAndManyAskBeforeOpening() {
        QStringList files;
        for (int i = 0; i < 20; ++i) files.append(write(QString("f%1.txt").arg(i), "x"));
        // One row of two cells: the first file and the count of all twenty.
        const PinFileCard card(files, QSize(2 * PinFileCard::CELL_WIDTH, PinFileCard::CELL_HEIGHT));
        QCOMPARE(card.shown(), 1);
        auto *pin = PinManager::instance()->create_file_pin(card, QPoint(100, 100), config_);
        auto *selection = pin->file_selection();
        // The count cell is no file.
        click_at(pin, pin->view->mapFromScene(QRectF(card.cell_rect(1)).center()));
        QVERIFY(selection->selected_files().isEmpty());
        QTest::keyClick(pin->view, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(selection->selected_files(), files);
        QCOMPARE(selection->selected_bounds(), QRectF(QRect(QPoint(0, 0), card.size())));
        QDesktopServices::setUrlHandler("file", this, "record_opened");
        opened_.clear();
        bool asked = false;
        QTimer::singleShot(0, this, [&asked] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                asked = true;
                dialog->reject();
            }
        });
        QTest::keyClick(pin->view, Qt::Key_Return);
        QDesktopServices::unsetUrlHandler("file");
        QVERIFY(asked);
        QVERIFY(opened_.isEmpty());
    }

    // The question about a drop keeps every word in every language, long names included, without growing wider.
    void theDropQuestionFitsEveryLanguage() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        auto &scale = get_dialog_scale();
        const int percent_before = scale.percent();
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([&scale, percent_before, language] {
            scale.set_percent(percent_before);
            I18nManager::load_language(language);
        });
        const QString long_name = QString("quarterly-report-final-").repeated(8) + ".xlsx";
        QStringList problems;
        for (const int percent : {100, 150, 200})
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"})
                for (const auto &files : {QStringList{"C:/a.txt"}, QStringList{"C:/" + long_name}, QStringList{"C:/a.txt", "C:/b.txt"}}) {
                    scale.set_percent(percent);
                    QVERIFY(I18nManager::load_language(code));
                    const QString where = QString("%1 at %2%, %3").arg(code).arg(percent).arg(files.size() > 1 ? "two files" : files[0].left(8));
                    QTimer::singleShot(0, this, [&problems, where, percent] {
                        auto *dialog = qobject_cast<StandardDialog *>(QApplication::activeModalWidget());
                        QVERIFY(dialog);
                        const auto close = qScopeGuard([dialog] { dialog->reject(); });
                        if (dialog->width() != dialog_scaled(400)) problems << where + QString(": the dialog is %1 wide").arg(dialog->width() * 100 / percent);
                        for (auto *label : {dialog->title_label, dialog->label})
                            if (label->height() < label->heightForWidth(label->width())) problems << where + ": cut text: " + label->text();
                        for (auto *button : dialog->findChildren<QAbstractButton *>())
                            if (!button->text().isEmpty() && button->width() < button->sizeHint().width()) problems << where + ": cut button: " + button->text();
                    });
                    QCOMPARE(PinFileCard::choose_drop("D:/" + long_name.left(60), files, nullptr), FolderDrop::Action::NONE);
                }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void aFolderOnACardTakesWhatIsDroppedOnItAsInExplorer() {
#ifndef Q_OS_WIN
        QSKIP("drops go through the shell's drag and drop objects");
#else
        const HRESULT ole = OleInitialize(nullptr);
        const auto uninitialize = qScopeGuard([ole] {
            if (SUCCEEDED(ole)) OleUninitialize();
        });
        const QString notes = write("notes.txt", "n"), moved = write("moved.txt", "m");
        const QString box = dir_.filePath("box");
        QVERIFY(QDir().mkpath(box));
        const PinFileCard card({notes, box}, QSize(3 * PinFileCard::CELL_WIDTH, PinFileCard::CELL_HEIGHT));
        auto *pin = PinManager::instance()->create_file_pin(card, QPoint(100, 100), config_);
        const auto global = [pin, &card](int index) { return pin->view->viewport()->mapToGlobal(pin->view->mapFromScene(QRectF(card.cell_rect(index)).center())); };
        // The folder takes drops; the file, the empty cell and the margin do not.
        QCOMPARE(pin->drop_folder_at(global(1)), box);
        QVERIFY(pin->drop_folder_at(global(0)).isEmpty());
        QVERIFY(pin->drop_folder_at(global(2)).isEmpty());
        QVERIFY(pin->drop_folder_at(pin->mapToGlobal(QPoint(-5, -5))).isEmpty());
        // Nor while drawing.
        QVERIFY(pin->canvas->activate_tool("pen"));
        QVERIFY(pin->drop_folder_at(global(1)).isEmpty());
        pin->canvas->deactivate_tool();
        QCOMPARE(pin->drop_folder_at(global(1)), box);
        // A file dragged from Explorer outlines the folder it is over, outside the pin's image, and moves in.
        const QImage clean = pin->get_current_image();
        const QImage plain = pin->view->viewport()->grab().toImage();
        auto *target = pin->folder_drop()->target();
        auto data = shell_data({moved});
        QVERIFY(data);
        const POINTL over{global(1).x(), global(1).y()};
        DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
        QCOMPARE(target->DragEnter(data.Get(), MK_LBUTTON, over, &effect), S_OK);
        QCOMPARE(effect, DWORD(DROPEFFECT_MOVE));
        QCOMPARE(pin->file_selection()->drop_target(), 1);
        QVERIFY(pin->view->viewport()->grab().toImage() != plain);
        QCOMPARE(pin->get_current_image(), clean);
        // Dropped, it is asked about, with the folder still outlined.
        QString question;
        answer_drop("Move", false, &question, [pin] { QCOMPARE(pin->file_selection()->drop_target(), 1); });
        effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
        QCOMPARE(target->Drop(data.Get(), MK_LBUTTON, over, &effect), S_OK);
        QVERIFY2(question.contains("moved.txt") && question.contains("box"), qPrintable(question));
        QCOMPARE(pin->file_selection()->drop_target(), -1);
        QTRY_VERIFY(QFileInfo::exists(QDir(box).filePath("moved.txt")));
        QTRY_VERIFY(!QFileInfo::exists(moved));
        // A copy kept for good is not asked about again.
        for (const char *name : {"first.txt", "second.txt"}) {
            const QString copied = write(name, "c");
            data = shell_data({copied});
            effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            target->DragEnter(data.Get(), MK_LBUTTON, over, &effect);
            question.clear();
            const bool first = QString(name) == "first.txt";
            if (first) answer_drop("Copy", true, &question);
            effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            QCOMPARE(target->Drop(data.Get(), MK_LBUTTON, over, &effect), S_OK);
            QCOMPARE(question.isEmpty(), !first);
            QTRY_VERIFY(QFileInfo::exists(QDir(box).filePath(name)));
            QVERIFY(QFileInfo::exists(copied));
        }
        // The file is no folder.
        const POINTL beside{global(0).x(), global(0).y()};
        data = shell_data({notes});
        effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
        target->DragEnter(data.Get(), MK_LBUTTON, beside, &effect);
        QCOMPARE(effect, DWORD(DROPEFFECT_NONE));
        QCOMPARE(pin->file_selection()->drop_target(), -1);
        target->DragLeave();
#endif
    }

    // ---- Dragging content out ----

    void ctrlDraggingAPinDragsItsContentOutInsteadOfMovingIt() {
        QCOMPARE(get_pin_mouse_binding(config_, "drag_out"), QString("ctrl+dragleft"));
        QImage image(QSize(300, 200), QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        auto *pin = PinManager::instance()->create_pin(image, QPoint(100, 100), config_);
        const QPoint before = pin->pos();
        QDrag *drag = drag_from(pin, QPoint(40, 50), Qt::ControlModifier);
        QVERIFY(drag);
        QCOMPARE(pin->pos(), before);
        QCOMPARE(drag->supportedActions(), Qt::CopyAction);
        QVERIFY(drag->mimeData()->hasImage());
        QVERIFY(drag->mimeData()->hasFormat(DragOutMimeData::FILES_MIME));
#ifdef Q_OS_WIN
        // A URL list would make Word insert a link instead of the picture.
        QVERIFY(!drag->mimeData()->hasUrls());
#endif
        // The pin shrunk to fit the preview, held at the point it was grabbed.
        const QSize shown = pin->view->viewport()->size();
        const double factor = 240.0 / std::max(shown.width(), shown.height());
        QCOMPARE(drag->pixmap().deviceIndependentSize().toSize(), QSize(qRound(shown.width() * factor), qRound(shown.height() * factor)));
        QCOMPARE(drag->hotSpot(), QPoint(qRound(40 * factor), qRound(50 * factor)));
        // At 80% opacity, so where it will land shows through.
        QVERIFY(std::abs(max_alpha(drag->pixmap()) - 204) <= 1);
        const QColor middle = drag->pixmap().toImage().pixelColor(drag->pixmap().rect().center());
        QVERIFY(middle.red() <= 1 && std::abs(middle.green() - 128) <= 1 && middle.blue() <= 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        // A short press is no drag; it selects the pin.
        send_left(pin, QEvent::MouseButtonPress, QPoint(40, 50), Qt::LeftButton, Qt::ControlModifier);
        send_left(pin, QEvent::MouseButtonRelease, QPoint(40, 50), Qt::NoButton, Qt::ControlModifier);
        QVERIFY(pin->findChildren<QDrag *>().isEmpty());
        QVERIFY(!pin->is_closed());
        QVERIFY(PinSelection::instance().contains(pin));
        // Without Ctrl the pin moves as before.
        QVERIFY(!drag_from(pin, QPoint(40, 50), Qt::NoModifier));
        QCOMPARE(pin->pos(), before + QPoint(30, 0));
    }

    void anImagePinGivesItsAnnotatedImageAndAFileOnlyWhenAsked() {
        QImage image(QSize(120, 80), QImage::Format_RGB32);
        image.fill(Qt::blue);
        auto *pin = PinManager::instance()->create_pin(image, QPoint(100, 100), config_);
        pin->canvas->scene->addRect(QRectF(10, 10, 20, 20), Qt::NoPen, QBrush(Qt::red));
        const QString root = dir_.filePath("image_drag");
        DragOutMimeData data(pin->prepare_drag_out(viewport_global(pin, QPoint(60, 40))).content, root);
        QCOMPARE(data.formats(), (QStringList{DragOutMimeData::FILES_MIME, "application/x-qt-image"}));
        const QImage dragged = qvariant_cast<QImage>(data.imageData());
        QCOMPARE(dragged.size(), QSize(120, 80));
        QCOMPARE(dragged.pixelColor(20, 20), QColor(Qt::red));
        QCOMPARE(dragged.pixelColor(90, 60), QColor(Qt::blue));
        // Written for Explorer only once it asks.
        QVERIFY(!QDir(root).exists());
        const QStringList files = data.file_paths();
        QCOMPARE(files.size(), 1);
        QVERIFY(QFileInfo(files[0]).fileName().startsWith("pinned_"));
        QCOMPARE(QFileInfo(files[0]).suffix(), QString("png"));
        const QImage written(files[0]);
        QCOMPARE(written.size(), QSize(120, 80));
        QCOMPARE(written.pixelColor(20, 20), QColor(Qt::red));
        // In the format auto-save uses.
        config_->set_screenshot_format("JPG");
        DragOutMimeData jpg(pin->prepare_drag_out(viewport_global(pin, QPoint(60, 40))).content, root);
        const QString jpg_file = jpg.file_paths().value(0);
        QCOMPARE(QFileInfo(jpg_file).suffix(), QString("jpg"));
        QCOMPARE(QImageReader(jpg_file).format(), QByteArray("jpeg"));
        QCOMPARE(QImage(jpg_file).size(), QSize(120, 80));
    }

    void aTextPinGivesItsTextItsFormattingAndATextFile() {
        const QString text = QString::fromUtf8("加粗 words");
        auto *pin = PinManager::instance()->create_text_pin(std::make_unique<PinTextContent>(text, QString::fromUtf8("<b>加粗</b> words"), true), QPoint(100, 100), config_);
        const QString root = dir_.filePath("text_pin_drag");
        DragOutMimeData data(pin->prepare_drag_out(viewport_global(pin, QPoint(5, 5))).content, root);
        QCOMPARE(data.formats(), (QStringList{DragOutMimeData::FILES_MIME, "text/plain", "text/html"}));
        QCOMPARE(data.text(), text);
        QVERIFY(data.html().contains("<b>") || data.html().contains("font-weight"));
        QVERIFY(data.html().contains(QString::fromUtf8("加粗")));
        const QStringList files = data.file_paths();
        QCOMPARE(files.size(), 1);
        QCOMPARE(QFileInfo(files[0]).suffix(), QString("txt"));
        QCOMPARE(read_all(files[0]), text.toUtf8());
        // Shown without its formatting, it gives none.
        auto *plain = PinManager::instance()->create_text_pin(std::make_unique<PinTextContent>(text, QString::fromUtf8("<b>加粗</b> words"), false), QPoint(100, 300), config_);
        DragOutMimeData unformatted(plain->prepare_drag_out(viewport_global(plain, QPoint(5, 5))).content, root);
        QCOMPARE(unformatted.formats(), (QStringList{DragOutMimeData::FILES_MIME, "text/plain"}));
    }

    void aFileCardDragsTheSelectedFilesTheFileUnderThePointerOrEveryFile() {
        const auto a = write("a.txt", "a");
        const auto b = write("b.txt", "b");
        const auto c = write("c.txt", "c");
        const auto d = write("d.txt", "d");
        // Three columns, two rows: the last two cells are empty.
        const PinFileCard card({a, b, c, d}, QSize(800, 400));
        auto *pin = PinManager::instance()->create_file_pin(card, QPoint(100, 100), config_);
        const auto global = [pin](const QPointF &scene_pos) { return pin->view->viewport()->mapToGlobal(pin->view->mapFromScene(scene_pos)); };
        const QString root = dir_.filePath("file_drag");
        const auto on_b = pin->prepare_drag_out(global(QRectF(card.cell_rect(1)).center()));
        DragOutMimeData one(on_b.content, root);
        QCOMPARE(one.formats(), QStringList{DragOutMimeData::FILES_MIME});
        QCOMPARE(one.file_paths(), QStringList{b});
        // The preview is that card alone, and the drag selects nothing.
        const QSize cell = pin->view->mapFromScene(QRectF(card.cell_rect(1))).boundingRect().size();
        QCOMPARE(on_b.preview.deviceIndependentSize().toSize().width(), std::min(cell.width(), 240));
        QVERIFY(pin->file_selection()->selected_files().isEmpty());
        // From a selected file, the whole selection goes.
        pin->file_selection()->click(1, Qt::ControlModifier);
        pin->file_selection()->click(3, Qt::ControlModifier);
        DragOutMimeData selected(pin->prepare_drag_out(global(QRectF(card.cell_rect(3)).center())).content, root);
        QCOMPARE(selected.file_paths(), (QStringList{b, d}));
        // From another file, that file alone, and the selection stays.
        DragOutMimeData other(pin->prepare_drag_out(global(QRectF(card.cell_rect(0)).center())).content, root);
        QCOMPARE(other.file_paths(), QStringList{a});
        QCOMPARE(pin->file_selection()->selected_files(), (QStringList{b, d}));
        // Off the cards, as the context menu does, every file.
        const QPointF blank = QRectF(card.cell_rect(5)).center();
        QCOMPARE(pin->file_at(global(blank)), -1);
        DragOutMimeData every(pin->prepare_drag_out(global(blank)).content, root);
        QCOMPARE(every.file_paths(), (QStringList{a, b, c, d}));
        // Nothing is written: the files are handed out where they are.
        QVERIFY(!QDir(root).exists());
    }
};

QTEST_MAIN(PinMediaTests)
#include "test_pin_media.moc"
