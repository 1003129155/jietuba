#include "test_fonts.h"
#include "barcode/reader.h"
#include "barcode/result_window.h"
#include "core/file_names.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "ocr/formula_recognizer.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "settings/tool_settings.h"
#include "text_recognition/original_image_view.h"
#include "text_recognition/recognizer.h"
#include "text_recognition/result_window.h"
#include "text_recognition/table_view.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/titlebar.h"
#include "ui/fluent_lite/labels.h"
#include "caption_check.h"
#include "scripted_translation.h"
#include "text_recognition/translation_view.h"
#include "translation/setup_prompt.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/theme.h"
#include "ui/wait_bar.h"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QHeaderView>
#include <QJsonArray>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSplitter>
#include <QSplitterHandle>
#include <QTextBlock>
#include <QThread>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <QWheelEvent>
#include <atomic>
#include <functional>
#include <memory>
#ifdef Q_OS_MACOS
#include "mac_test_pasteboard.h"
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace jietuba;

namespace {
QString font_family;

QImage text_image(const QString &text, const QSize &size = QSize(420, 90)) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setPen(Qt::black);
    painter.setFont(QFont(font_family, 28));
    painter.drawText(image.rect(), Qt::AlignCenter, text);
    painter.end();
    return image;
}

QImage blank_image() {
    QImage image(200, 80, QImage::Format_RGB32);
    image.fill(Qt::white);
    return image;
}

// Listing a model only checks that its files exist; without a runtime they are never opened.
void write_placeholder_model(const QString &root) {
    const QDir folder(QDir(root).filePath("placeholder"));
    QVERIFY(QDir().mkpath(folder.path()));
    for (const char *name : {"det.onnx", "rec.onnx"}) {
        QFile file(folder.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }
    QFile manifest(folder.filePath("model.json"));
    QVERIFY(manifest.open(QIODevice::WriteOnly));
    manifest.write(R"({"name": "placeholder", "det": "det.onnx", "rec": "rec.onnx"})");
}

// A drawn three-by-three table with rules, large enough for either engine.
QImage table_image() {
    QImage image(600, 200, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setPen(Qt::black);
    for (int y : {10, 70, 130, 190}) painter.drawLine(10, y, 590, y);
    for (int x : {10, 200, 400, 590}) painter.drawLine(x, 10, x, 190);
    painter.setFont(QFont(font_family, 24));
    const QStringList cells = {"Name", "Qty", "Price", "Apple", "12", "3.50", "Pear", "7", "1.20"};
    for (int k = 0; k < cells.size(); ++k) painter.drawText(QRect(10 + 190 * (k % 3) + 20, 10 + 60 * (k / 3), 170, 60), Qt::AlignVCenter | Qt::AlignLeft, cells[k]);
    painter.end();
    return image;
}

text_table::Table small_table() { return {2, 2, {{0, 0, 1, 1, "Name"}, {0, 1, 1, 1, "Qty"}, {1, 0, 1, 1, "Pear"}, {1, 1, 1, 1, "7"}}}; }

// The first line stops short of the right edge, so the layout keeps the two apart.
const QVector<OcrTextLine> SMALL_LINES = {{"Name Qty", 0, 60, 0, 20}, {"Pear 7", 0, 100, 30, 50}};

// Two recognized lines on a 400 × 200 image: "Hello world" across the top, "第二行" below it.
OcrResult two_line_result() {
    OcrResult result;
    result.data = {OcrLine{{{10, 10}, {230, 10}, {230, 40}, {10, 40}}, "Hello world", 1},
                   OcrLine{{{10, 60}, {100, 60}, {100, 90}, {10, 90}}, QString::fromUtf8("第二行"), 1}};
    return result;
}

QImage plain_image(int width = 400, int height = 200) {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::white);
    return image;
}

#ifdef Q_OS_WIN
// Reaches the window's native event handler the way the system's sizing loop does.
struct NativeMessages : TextRecognitionWindow {
    using TextRecognitionWindow::TextRecognitionWindow;
    void post(UINT message, qintptr handle_offset = 0) {
        MSG msg{};
        msg.hwnd = reinterpret_cast<HWND>(internalWinId() + handle_offset);
        msg.message = message;
        qintptr result = 0;
        nativeEvent("windows_generic_MSG", &msg, &result);
    }
};
#endif

QRectF area_bounds(const QVector<QPolygonF> &areas) {
    QRectF bounds;
    for (const auto &area : areas) bounds = bounds.isNull() ? area.boundingRect() : bounds.united(area.boundingRect());
    return bounds;
}

using ServiceFactory = std::function<std::shared_ptr<TranslationService>()>;

// Translates every text to "T:" and the text, counting the texts asked for.
ServiceFactory prefixing(std::shared_ptr<std::atomic_int> asked) {
    return [asked] {
        return scripted_service([asked](const QString &text) {
            ++*asked;
            return translated_as("T:" + text);
        });
    };
}

// The translation's paragraph as shown, and whether it is greyed as not translated yet.
std::pair<QString, bool> shown_paragraph(RecognitionTranslationView *view, int number) {
    const auto block = view->text_edit->document()->findBlockByNumber(number);
    const auto format = block.begin().fragment().charFormat();
    return {block.text(), format.hasProperty(QTextFormat::ForegroundBrush) && format.foreground().color() == css_color(ui_tokens(view).fg_disabled)};
}

void select_in(QTextEdit *edit, int from, int to) {
    auto cursor = edit->textCursor();
    cursor.setPosition(from);
    cursor.setPosition(to, QTextCursor::KeepAnchor);
    edit->setTextCursor(cursor);
}

// Runs check on the next popup menu, then closes it.
void inspect_next_menu(std::function<void(QMenu *)> check) {
    QTimer::singleShot(0, qApp, [check] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        check(menu);
        menu->close();
    });
}

// Picks the menu entry whose text starts with label from the next popup menu.
void choose_from_next_menu(const QString &label) {
    QTimer::singleShot(0, qApp, [label] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto *action : menu->actions())
            if (action->text().startsWith(label)) menu->setActiveAction(action);
        QTest::keyClick(menu, Qt::Key_Return);
    });
}

// What the save dialog offered before it was answered.
struct SaveDialogOffer {
    bool shown = false;
    QString folder, name, filter;
};

// Answers the next save dialog with the file to write, or cancels it when path is empty.
std::shared_ptr<SaveDialogOffer> answer_next_save_dialog(const QString &path) {
    auto offer = std::make_shared<SaveDialogOffer>();
    auto *timer = new QTimer;
    auto started = std::make_shared<QElapsedTimer>();
    started->start();
    QObject::connect(timer, &QTimer::timeout, [timer, started, offer, path] {
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        auto *edit = dialog ? dialog->findChild<QLineEdit *>("fileNameEdit") : nullptr;
        const bool give_up = started->elapsed() > 10000;
        if ((!edit || !dialog->isVisible()) && !give_up) return;
        timer->stop();
        timer->deleteLater();
        if (!dialog) return;
        offer->shown = true;
        offer->folder = dialog->directory().absolutePath();
        offer->name = edit ? edit->text() : QString();
        offer->filter = dialog->selectedNameFilter();
        if (path.isEmpty() || give_up || !edit) {
            dialog->reject();
            return;
        }
        dialog->setDirectory(QFileInfo(path).absolutePath());
        edit->setText(QFileInfo(path).fileName());
        static_cast<QDialog *>(dialog)->accept();
    });
    timer->start(50);
    return offer;
}

QByteArray read_all(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// The entries of the next popup menu, which is then closed.
std::shared_ptr<QStringList> list_next_menu() {
    auto entries = std::make_shared<QStringList>();
    inspect_next_menu([entries](QMenu *menu) {
        for (auto *action : menu->actions()) entries->append(action->text());
    });
    return entries;
}
}

class ResultWindowTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;
    QImage codes_image_;

    // 仅构造清单要求的文件大小。推理由测试线程返回，CI 不下载模型。
    void install_formula_fixture(const QString &root) {
        QVERIFY(!root.isEmpty());
        ppocr_models::set_models_root_for_test(root);
        set_oneocr_available_for_test(false);
        const QDir dir(ppocr_models::formula_dir());
        QVERIFY(QDir().mkpath(dir.path()));
        const auto files = ppocr_models::catalog().value("formula").toObject().value("files").toArray();
        for (const auto &value : files) {
            const auto file = value.toObject();
            QFile output(dir.filePath(file.value("name").toString()));
            QVERIFY(output.open(QIODevice::WriteOnly));
            QVERIFY(output.resize(file.value("size").toInteger()));
        }
        QVERIFY(ppocr_models::formula_installed());
    }

    // A window with two recognized lines, multiline, on the given service; its own blank result is in first.
    TextRecognitionWindow *translatable_window(const ServiceFactory &service, const text_table::Table &table = {}) {
        config_->set_ocr_layout_mode("multiline");
        auto *window = new TextRecognitionWindow(plain_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->translation->make_service = service;
        window->show();
        if (!QTest::qWaitFor([window] { return !window->status_label->text().startsWith("Recognizing"); }, 30000)) return nullptr;
        const auto result = two_line_result();
        window->on_recognized(group_ocr_lines(result), {}, table, result);
        return window;
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
        // The offscreen platform has no font directory; recognizable text needs a real font.
        const int font_id = QFontDatabase::addApplicationFont(system_font_file("arial.ttf"));
        QVERIFY(font_id >= 0);
        font_family = QFontDatabase::applicationFontFamilies(font_id).value(0);
        codes_image_ = QImage(JIETUBA_BARCODE_FIXTURE_DIR "/barcodes.png");
        QVERIFY(!codes_image_.isNull());
    }

    void init() { settings_->clear(); }

    void cleanup() {
        for (auto *widget : QApplication::topLevelWidgets()) widget->close();
        shutdown_recognition(10000);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // ---- Text recognition ----

    void recognizedTextLandsInAnEditableBoxAndCopies() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        auto *window = show_text_recognition(text_image("Hello 2026"), QRect(100, 100, 420, 90));
        QVERIFY(window);
        QPointer<TextRecognitionWindow> alive = window;
        // It waits in a recognizing state first.
        QVERIFY(!window->copy_button->isEnabled());
        QVERIFY(!window->layout_button->isEnabled() || window->text_edit->toPlainText().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(window->copy_button->isEnabled(), 30000);
        QVERIFY(window->text_edit->toPlainText().contains("Hello"));
        QVERIFY(!window->text_edit->isReadOnly());
        QVERIFY(window->status_label->text().contains(QString::number(window->text_edit->toPlainText().size())));
        // The edited text is what gets copied.
        window->text_edit->setPlainText("edited text");
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("edited text"));
        QCOMPARE(window->copy_button->text(), QString("Copied"));
        // The window lives until it is closed.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(alive);
        window->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!alive);
    }

    void aBlankImageSaysWhyAndLeavesCopyDisabled() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        auto *window = show_text_recognition(blank_image());
        QTRY_VERIFY_WITH_TIMEOUT(window->status_label->text().contains("No text found"), 30000);
        QVERIFY(!window->copy_button->isEnabled());
    }

    void missingModelsSayWhereToGetThem() {
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        set_oneocr_available_for_test(false);
        const auto restore = qScopeGuard([] {
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
        });
        auto *window = show_text_recognition(blank_image());
        QTRY_VERIFY_WITH_TIMEOUT(window->status_label->text().contains("No PP-OCR model is installed"), 30000);
        QVERIFY(!window->copy_button->isEnabled());
        window->close();
    }

    // A model is installed but the runtime is not: the window names the runtime, in every language.
    void missingRuntimeSaysWhereToGetIt() {
        QTemporaryDir models;
        QVERIFY(models.isValid());
        write_placeholder_model(models.path());
        ppocr_models::set_models_root_for_test(models.path());
        set_oneocr_available_for_test(false);
        const auto restore = qScopeGuard([] {
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
        });
        const std::vector<std::pair<QString, QString>> languages = {
            {"en", "ONNX Runtime, which PP-OCR needs, is not installed"},
            {"zh", QString::fromUtf8("没有安装 PP-OCR 所需的 ONNX Runtime")},
            {"zh_TW", QString::fromUtf8("沒有安裝 PP-OCR 所需的 ONNX Runtime")},
            {"ja", QString::fromUtf8("PP-OCR に必要な ONNX Runtime がインストールされていません")},
            {"ko", QString::fromUtf8("PP-OCR에 필요한 ONNX Runtime이 설치되어 있지 않습니다")}};
        for (const auto &[language, expected] : languages) {
            XmlTranslator translator;
            QVERIFY(translator.load_from_xml(QString(":/translations/app_%1.xml").arg(language)));
            QCoreApplication::installTranslator(&translator);
            const auto uninstall = qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });
            auto *window = show_text_recognition(blank_image());
            QTRY_VERIFY2_WITH_TIMEOUT(window->status_label->text().contains(expected), qPrintable(language), 30000);
            QVERIFY(!window->copy_button->isEnabled());
            window->close();
            shutdown_recognition(10000);
        }
    }

    void closingWhileRecognizingDoesNotBlockOrReport() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        QApplication::clipboard()->setText("before");
        config_->set_ocr_copy_on_close(true);
        auto *window = show_text_recognition(text_image("Closing early"));
        window->close();
        shutdown_recognition(30000);
        QApplication::processEvents();
        // Nothing was recognized into the window, so nothing was copied on close.
        QCOMPARE(QApplication::clipboard()->text(), QString("before"));
    }

    void copyOnCloseAndPinStateFollowTheSettings() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        auto *window = show_text_recognition(text_image("Pinned text"));
        QTRY_VERIFY_WITH_TIMEOUT(window->copy_button->isEnabled(), 30000);
        // On top by default; the choice is remembered.
        QVERIFY(window->pin_button->isChecked());
        window->pin_button->click();
        QVERIFY(!config_->get_ocr_result_on_top());
        // The layout menu's switch is a setting.
        choose_from_next_menu("Copy text when closing");
        window->layout_button->click();
        QVERIFY(config_->get_ocr_copy_on_close());
        window->text_edit->setPlainText("copied on close");
        QApplication::clipboard()->setText("before");
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString("copied on close"));
        // The next window opens with the remembered state.
        auto *next = show_text_recognition(text_image("Again"));
        QApplication::processEvents();
        QVERIFY(!next->pin_button->isChecked());
    }

    void aRelayoutCanBeUndoneBackToTheEdit() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        auto *window = show_text_recognition(text_image("Hello World"));
        QTRY_VERIFY_WITH_TIMEOUT(window->copy_button->isEnabled(), 30000);
        const auto recognized = window->text_edit->toPlainText();
        QVERIFY(recognized.contains(' '));
        window->text_edit->selectAll();
        QTest::keyClicks(window->text_edit, "my edit");
        QCOMPARE(window->text_edit->toPlainText(), QString("my edit"));
        choose_from_next_menu("Remove spaces");
        window->layout_button->click();
        QVERIFY(config_->get_ocr_remove_spaces());
        // Spaces are only removed between CJK characters; the layout re-renders from the recognized lines.
        QCOMPARE(window->text_edit->toPlainText(), recognized);
        window->text_edit->undo();
        QCOMPARE(window->text_edit->toPlainText(), QString("my edit"));
        // The first result itself cannot be undone away.
        window->text_edit->undo();
        window->text_edit->undo();
        QVERIFY(!window->text_edit->toPlainText().isEmpty());
    }

    void theCopyDirectlySwitchWritesTheSetting() {
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
        QApplication::processEvents();
        QTest::mouseClick(window->copy_directly_switch, Qt::LeftButton, Qt::NoModifier, QPoint(8, window->copy_directly_switch->height() / 2));
        QVERIFY(config_->get_ocr_copy_directly_enabled());
        QTest::keyClick(window->copy_directly_switch, Qt::Key_Space);
        QVERIFY(!config_->get_ocr_copy_directly_enabled());
        // Switched elsewhere (the tray, the settings page), the open window follows.
        config_->set_ocr_copy_directly_enabled(true);
        QVERIFY(window->copy_directly_switch->isChecked());
        config_->set_ocr_copy_directly_enabled(false);
        QVERIFY(!window->copy_directly_switch->isChecked());
        window->copy_directly_switch->setEnabled(false);
        QTest::mouseClick(window->copy_directly_switch, Qt::LeftButton);
        QVERIFY(!config_->get_ocr_copy_directly_enabled());
    }

    void aClickedSwitchTakesNoFocus() {
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
        QApplication::processEvents();
        auto *switch_ = window->close_after_copy_switch;
        QTest::mouseClick(switch_, Qt::LeftButton, Qt::NoModifier, QPoint(8, switch_->height() / 2));
        QVERIFY(switch_->isChecked());
        QVERIFY(window->focusWidget() != switch_);
        QVERIFY(switch_->focusPolicy() & Qt::TabFocus);
    }

    void theToastCopiesWithoutAWindow() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        QApplication::clipboard()->setText("before");
        QVERIFY(copy_text_recognition(text_image("Toast 42")));
        QTRY_VERIFY_WITH_TIMEOUT(QApplication::clipboard()->text().contains("Toast"), 30000);
        // A failure leaves the clipboard alone.
        QApplication::clipboard()->setText("kept");
        copy_text_recognition(blank_image());
        shutdown_recognition(30000);
        QApplication::processEvents();
        QCOMPARE(QApplication::clipboard()->text(), QString("kept"));
    }

    void recognizeAsyncReportsLinesInReadingOrder() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        QVector<OcrTextLine> lines;
        QString reason = "pending";
        QObject context;
        QImage image(420, 160, QImage::Format_RGB32);
        image.fill(Qt::white);
        QPainter painter(&image);
        painter.setPen(Qt::black);
        painter.setFont(QFont(font_family, 26));
        painter.drawText(QRect(0, 10, 420, 60), Qt::AlignCenter, "First line");
        painter.drawText(QRect(0, 90, 420, 60), Qt::AlignCenter, "Second line");
        painter.end();
        recognize_async(image, &context, [&](const QVector<OcrTextLine> &result, const QString &why, const text_table::Table &, const OcrResult &) {
            lines = result;
            reason = why;
        });
        QTRY_VERIFY_WITH_TIMEOUT(reason != "pending", 30000);
        QCOMPARE(reason, QString());
        QCOMPARE(lines.size(), 2);
        QVERIFY(lines[0].text.contains("First"));
        QVERIFY(lines[1].text.contains("Second"));
        QVERIFY(lines[0].top < lines[1].top);
        // A thread whose context is gone never calls back.
        bool called = false;
        {
            QObject gone;
            recognize_async(image, &gone, [&](const QVector<OcrTextLine> &, const QString &, const text_table::Table &, const OcrResult &) { called = true; });
        }
        shutdown_recognition(30000);
        QApplication::processEvents();
        QVERIFY(!called);
        // Shutting down with nothing running returns at once.
        shutdown_recognition(10);
    }

    // ---- Table view ----
    void theTableViewShowsMergedCellsAndUndoesEdits() {
        RecognizedTableView view;
        const text_table::Table table{3, 3, {{0, 0, 2, 1, "A"}, {0, 1, 1, 2, "B"}, {1, 1, 1, 1, "c"}, {1, 2, 1, 1, "d"}, {2, 0, 1, 1, "e"}, {2, 1, 1, 1, "f"}, {2, 2, 1, 1, "g"}}};
        view.set_table(table, false);
        QCOMPARE(view.rowCount(), 3);
        QCOMPARE(view.columnCount(), 3);
        QCOMPARE(view.rowSpan(0, 0), 2);
        QCOMPARE(view.columnSpan(0, 1), 2);
        QCOMPARE(view.item(1, 2)->text(), QString("d"));
        QVERIFY(!view.undo_stack()->canUndo());
        QVERIFY(view.content_width() >= 3 * 48);
        // An edit reaches the table once the editor is done, and undoes.
        view.item(1, 2)->setText("D");
        QTRY_COMPARE(text_table::cell_at(view.table(), 1, 2)->text, QString("D"));
        view.undo_stack()->undo();
        QCOMPARE(view.item(1, 2)->text(), QString("d"));
        view.undo_stack()->redo();
        QCOMPARE(view.item(1, 2)->text(), QString("D"));
        // Deleting a row and a column, then undoing both.
        view.setCurrentCell(2, 2);
        view.delete_selected_rows();
        QCOMPARE(view.rowCount(), 2);
        view.setCurrentCell(1, 2);
        view.delete_selected_columns();
        QCOMPARE(view.columnCount(), 2);
        QCOMPARE(view.columnSpan(0, 1), 1);
        view.undo_stack()->undo();
        view.undo_stack()->undo();
        QCOMPARE(view.rowCount(), 3);
        QCOMPARE(view.columnSpan(0, 1), 2);
        // A fresh table cannot be undone away; the last row and column stay.
        view.set_table({1, 1, {{0, 0, 1, 1, "x"}}}, false);
        QVERIFY(!view.undo_stack()->canUndo());
        view.setCurrentCell(0, 0);
        view.delete_selected_rows();
        view.delete_selected_columns();
        QCOMPARE(view.rowCount(), 1);
        QCOMPARE(view.columnCount(), 1);
    }

    void theTableViewCopiesTheSelectionAndClearsWithDelete() {
        RecognizedTableView view;
        view.set_table({2, 3, {{0, 0, 1, 1, "a"}, {0, 1, 1, 1, "b"}, {0, 2, 1, 1, "c"}, {1, 0, 1, 1, "d"}, {1, 1, 1, 1, "e"}, {1, 2, 1, 1, "f"}}}, false);
        view.resize(400, 200);
        view.show();
        view.setRangeSelected(QTableWidgetSelectionRange(0, 1, 1, 2), true);
        QTest::keyClick(&view, Qt::Key_C, Qt::ControlModifier);
        const auto *mime = QApplication::clipboard()->mimeData();
        QCOMPARE(mime->text(), QString("b\tc\ne\tf"));
        QVERIFY(mime->html().contains("<td>e</td>"));
        // Delete clears the selected cells; Ctrl+Z brings them back, Ctrl+Y clears again.
        QTest::keyClick(&view, Qt::Key_Delete);
        QCOMPARE(view.item(1, 2)->text(), QString());
        QCOMPARE(view.item(0, 0)->text(), QString("a"));
        QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(view.item(1, 2)->text(), QString("f"));
        QTest::keyClick(&view, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(view.item(1, 2)->text(), QString());
        // Without a selection the current cell is copied.
        view.clearSelection();
        view.setCurrentCell(0, 0, QItemSelectionModel::NoUpdate);
        view.copy_selection();
        QCOMPARE(QApplication::clipboard()->text(), QString("a"));
        // The context menu acts on the clicked cell's row.
        const QPoint at = view.visualItemRect(view.item(1, 0)).center();
        choose_from_next_menu("Delete row");
        QContextMenuEvent event(QContextMenuEvent::Mouse, at, view.viewport()->mapToGlobal(at));
        QApplication::sendEvent(view.viewport(), &event);
        QCOMPARE(view.rowCount(), 1);
        QCOMPARE(view.item(0, 0)->text(), QString("a"));
        // Only one row left: deleting rows is off; undo is offered.
        inspect_next_menu([](QMenu *menu) {
            for (auto *action : menu->actions()) {
                if (action->text().startsWith("Delete row")) QVERIFY(!action->isEnabled());
                if (action->text().startsWith("Undo")) QVERIFY(action->isEnabled());
            }
        });
        QContextMenuEvent again(QContextMenuEvent::Mouse, view.visualItemRect(view.item(0, 0)).center(), view.viewport()->mapToGlobal(at));
        QApplication::sendEvent(view.viewport(), &again);
    }

    void theTableMenuInsertsMergesSplitsAndPastes() {
        RecognizedTableView view;
        // A | B B
        // A | c d
        view.set_table({2, 3, {{0, 0, 2, 1, "A"}, {0, 1, 1, 2, "B"}, {1, 1, 1, 1, "c"}, {1, 2, 1, 1, "d"}}}, false);
        view.resize(400, 200);
        view.show();
        const auto menu_at = [&](int row, int column, const QString &label) {
            const QPoint at = view.visualRect(view.model()->index(row, column)).center();
            choose_from_next_menu(label);
            QContextMenuEvent event(QContextMenuEvent::Mouse, at, view.viewport()->mapToGlobal(at));
            QApplication::sendEvent(view.viewport(), &event);
        };
        // Inserting below c's row adds a row and moves to it; inside A's rows A grows.
        menu_at(1, 1, "Insert row below");
        QCOMPARE(view.rowCount(), 3);
        QCOMPARE(view.currentRow(), 2);
        menu_at(1, 1, "Insert row above");
        QCOMPARE(view.rowSpan(0, 0), 3);
        QCOMPARE(view.item(1, 1)->text(), QString());
        view.undo_stack()->undo();
        view.undo_stack()->undo();
        QCOMPARE(view.rowCount(), 2);
        // Right of B's columns, a column after both of them.
        menu_at(0, 1, "Insert column right");
        QCOMPARE(view.columnCount(), 4);
        QCOMPARE(view.columnSpan(0, 1), 2);
        QCOMPARE(view.currentColumn(), 3);
        menu_at(1, 1, "Insert column left");
        QCOMPARE(view.columnSpan(0, 2), 2);
        QCOMPARE(view.item(1, 2)->text(), QString("c"));
        view.undo_stack()->undo();
        view.undo_stack()->undo();

        // c and d merge into one cell with both texts; split is offered only on merged cells.
        inspect_next_menu([](QMenu *menu) {
            for (auto *action : menu->actions()) {
                if (action->text().startsWith("Merge cells") || action->text().startsWith("Split cells")) QVERIFY(!action->isEnabled());
                if (action->text().startsWith("Redo")) QVERIFY(action->isEnabled());
            }
        });
        const QPoint c_at = view.visualItemRect(view.item(1, 1)).center();
        QContextMenuEvent probe(QContextMenuEvent::Mouse, c_at, view.viewport()->mapToGlobal(c_at));
        QApplication::sendEvent(view.viewport(), &probe);
        view.setRangeSelected(QTableWidgetSelectionRange(1, 1, 1, 2), true);
        menu_at(1, 1, "Merge cells");
        QCOMPARE(view.columnSpan(1, 1), 2);
        QCOMPARE(view.item(1, 1)->text(), QString("c d"));
        // Split acts on the merged cell the current cell is in.
        view.clearSelection();
        view.setCurrentCell(1, 1);
        menu_at(1, 1, "Split cells");
        QCOMPARE(view.columnSpan(1, 1), 1);
        QCOMPARE(view.item(1, 1)->text(), QString("c d"));
        QCOMPARE(view.item(1, 2)->text(), QString());

        // Rows across A delete both of A's rows; the last row stays, so that is off.
        view.setCurrentCell(0, 0);
        inspect_next_menu([](QMenu *menu) {
            for (auto *action : menu->actions())
                if (action->text().startsWith("Delete row")) QVERIFY(!action->isEnabled());
        });
        const QPoint a_at = view.visualItemRect(view.item(0, 0)).center();
        QContextMenuEvent rows(QContextMenuEvent::Mouse, a_at, view.viewport()->mapToGlobal(a_at));
        QApplication::sendEvent(view.viewport(), &rows);

        // Pasting a spreadsheet's copy from c grows the table; Ctrl+X empties what it copied.
        QApplication::clipboard()->setText("1\t2\t3\n4\t5\t6\n");
        view.setCurrentCell(1, 1);
        QTest::keyClick(&view, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(view.rowCount(), 3);
        QCOMPARE(view.columnCount(), 4);
        QCOMPARE(view.item(1, 3)->text(), QString("3"));
        QCOMPARE(view.item(2, 1)->text(), QString("4"));
        QCOMPARE(view.rowSpan(0, 0), 2);
        QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(view.rowCount(), 2);
        // One value fills every selected cell.
        QApplication::clipboard()->setText("x");
        view.setRangeSelected(QTableWidgetSelectionRange(1, 1, 1, 2), true);
        QTest::keyClick(&view, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(view.item(1, 1)->text(), QString("x"));
        QCOMPARE(view.item(1, 2)->text(), QString("x"));
        QTest::keyClick(&view, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("x\tx"));
        QCOMPARE(view.item(1, 2)->text(), QString());
    }

    void theTableHasSpreadsheetHeaders() {
        RecognizedTableView view;
        view.set_table({3, 3, {{0, 0, 1, 1, "Item"}, {0, 1, 1, 1, "Qty"}, {0, 2, 1, 1, "Note"}, {1, 0, 1, 1, "a"}, {1, 1, 1, 1, "1,000"}, {1, 2, 1, 1, "x"},
                               {2, 0, 1, 1, "b"}, {2, 1, 1, 1, "2.5"}, {2, 2, 1, 1, "y"}}},
                       false);
        view.resize(500, 300);
        view.show();
        QApplication::processEvents();
        auto *columns = view.horizontalHeader();
        auto *rows = view.verticalHeader();
        QVERIFY(view.headers_visible());
        QCOMPARE(view.model()->headerData(2, Qt::Horizontal).toString(), QString("C"));
        QCOMPARE(view.model()->headerData(0, Qt::Vertical).toString(), QString("1"));
        // A column's header selects the column; its numbers are summed in the status.
        QTest::mouseClick(columns->viewport(), Qt::LeftButton, {}, QPoint(columns->sectionViewportPosition(1) + 5, columns->height() / 2));
        QVERIFY(view.selectionModel()->isColumnSelected(1, QModelIndex()));
        QCOMPARE(view.selection_summary(), QString("Average: 501.25   Count: 3   Sum: 1,002.5"));
        // Text alone is counted; one cell has no summary.
        view.clearSelection();
        view.setRangeSelected(QTableWidgetSelectionRange(1, 2, 2, 2), true);
        QCOMPARE(view.selection_summary(), QString("Count: 2"));
        view.clearSelection();
        view.setCurrentCell(1, 1);
        QCOMPARE(view.selection_summary(), QString());
        // A row's header selects the row; its menu acts on the row right-clicked.
        QTest::mouseClick(rows->viewport(), Qt::LeftButton, {}, QPoint(rows->width() / 2, rows->sectionViewportPosition(2) + 5));
        QVERIFY(view.selectionModel()->isRowSelected(2, QModelIndex()));
        choose_from_next_menu("Delete row");
        emit rows->customContextMenuRequested(QPoint(rows->width() / 2, rows->sectionViewportPosition(1) + 5));
        QCOMPARE(view.rowCount(), 2);
        QCOMPARE(view.item(1, 0)->text(), QString("b"));
        choose_from_next_menu("Delete column");
        emit columns->customContextMenuRequested(QPoint(columns->sectionViewportPosition(2) + 5, columns->height() / 2));
        QCOMPARE(view.columnCount(), 2);
        // The menu turns the headers off and says so, for the window to remember.
        QSignalSpy chosen(&view, &RecognizedTableView::headers_visibility_chosen);
        choose_from_next_menu("Show row and column headers");
        const QPoint at = view.visualItemRect(view.item(0, 0)).center();
        QContextMenuEvent event(QContextMenuEvent::Mouse, at, view.viewport()->mapToGlobal(at));
        QApplication::sendEvent(view.viewport(), &event);
        QVERIFY(!view.headers_visible());
        QVERIFY(columns->isHidden() && rows->isHidden());
        QCOMPARE(chosen.size(), 1);
        QCOMPARE(chosen.front().front().toBool(), false);
    }

    void tableHeadersStayDistinctFromTheCells() {
        const auto theme = get_ui_theme()->mode();
        const auto restore = qScopeGuard([theme] { get_ui_theme()->set_mode(ui_theme_mode_value(theme), false); });
        for (const char *mode : {"light", "dark"}) {
            get_ui_theme()->set_mode(mode, false);
            RecognizedTableView view;
            view.set_table(small_table(), false);
            view.resize(400, 200);
            const auto &t = ui_tokens(&view);
            // The table card's fill as the window shows it: a card on the content layer.
            const QColor background = painted_over(css_color(t.card), layer_backdrop(&view));
            view.setStyleSheet(view.styleSheet() + QString("QTableWidget { background: %1; }").arg(background.name()));
            view.show();
            QApplication::processEvents();
            const auto sample = [](QWidget *widget) { return widget->grab().toImage().pixelColor(4, 4); };
            const QColor header = sample(view.horizontalHeader()->viewport());
            QCOMPARE(sample(view.verticalHeader()->viewport()), header);
            QVERIFY(std::abs(header.lightness() - background.lightness()) >= 18);
            QCOMPARE(header.alpha(), 255);
            view.setRangeSelected(QTableWidgetSelectionRange(0, 0, 0, 0), true);
            QCOMPARE(sample(view.horizontalHeader()->viewport()), css_color(t.accent_strong));
            QCOMPARE(sample(view.verticalHeader()->viewport()), css_color(t.accent_strong));
            const auto shots = qEnvironmentVariable("JIETUBA_OCR_HEADER_SHOTS");
            if (!shots.isEmpty()) {
                QVERIFY(QDir().mkpath(shots));
                QVERIFY(view.grab().save(QDir(shots).filePath(QString("table-headers-%1.png").arg(mode))));
            }
        }
    }

    void ctrlWheelZoomsTheTable() {
        RecognizedTableView view;
        view.set_table(small_table(), false);
        view.resize(400, 200);
        view.show();
        QApplication::processEvents();
        const int font = view.font().pixelSize();
        const int row = view.rowHeight(0);
        QSignalSpy zoomed(&view, &RecognizedTableView::zoom_changed);
        const auto wheel = [&](int delta, Qt::KeyboardModifiers modifiers = Qt::ControlModifier) {
            const QPointF at(50, 20);
            QWheelEvent event(at, view.viewport()->mapToGlobal(at), {}, {0, delta}, Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
            QApplication::sendEvent(view.viewport(), &event);
        };
        wheel(120);
        QCOMPARE(view.zoom_percent(), 110);
        QCOMPARE(zoomed.size(), 1);
        QVERIFY(view.font().pixelSize() > font);
        QVERIFY(view.rowHeight(0) > row);
        // Half notches from a touchpad add up.
        wheel(60);
        QCOMPARE(view.zoom_percent(), 110);
        wheel(60);
        QCOMPARE(view.zoom_percent(), 120);
        // Without Ctrl the wheel scrolls.
        wheel(-120, Qt::NoModifier);
        QCOMPARE(view.zoom_percent(), 120);
        wheel(-120 * 50);
        QCOMPARE(view.zoom_percent(), RecognizedTableView::MIN_ZOOM);
        wheel(120 * 50);
        QCOMPARE(view.zoom_percent(), RecognizedTableView::MAX_ZOOM);
        QTest::keyClick(&view, Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(view.zoom_percent(), RecognizedTableView::MAX_ZOOM - RecognizedTableView::ZOOM_STEP);
        QTest::keyClick(&view, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(view.zoom_percent(), 100);
        QCOMPARE(view.font().pixelSize(), font);
        QCOMPARE(view.rowHeight(0), row);
        QTest::keyClick(&view, Qt::Key_Equal, Qt::ControlModifier);
        QCOMPARE(view.zoom_percent(), 110);
    }

    void ctrlWheelZoomsTheText_data() {
        QTest::addColumn<int>("scale");
        QTest::newRow("normal") << 100;
        QTest::newRow("large-window") << 150;
    }

    void ctrlWheelZoomsTheText() {
        QFETCH(int, scale);
        get_dialog_scale().set_percent(scale);
        const auto theme = get_ui_theme()->mode();
        const auto restore = qScopeGuard([theme] {
            get_dialog_scale().set_percent(100);
            get_ui_theme()->set_mode(ui_theme_mode_value(theme), false);
        });
        config_->set_ocr_show_original(false);
        config_->set_ocr_result_view("text");
        auto *window = show_text_recognition(blank_image());
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, small_table());
        auto *edit = window->text_edit;
        auto *zoom = edit->findChild<ResultZoom *>();
        QVERIFY(zoom);
        const int font = edit->font().pixelSize();
        QCOMPARE(font, dialog_scaled(15));
        const int cursor_height = edit->cursorRect().height();
        edit->moveCursor(QTextCursor::End);
        edit->insertPlainText("!");
        const QString text = edit->toPlainText();
        const int undo_steps = edit->document()->availableUndoSteps();
        auto cursor = edit->textCursor();
        cursor.setPosition(0);
        cursor.setPosition(4, QTextCursor::KeepAnchor);
        edit->setTextCursor(cursor);
        const auto wheel = [&](int delta, Qt::KeyboardModifiers modifiers = Qt::ControlModifier) {
            const QPointF at(50, 20);
            QWheelEvent event(at, edit->viewport()->mapToGlobal(at), {}, {0, delta}, Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
            QApplication::sendEvent(edit->viewport(), &event);
        };
        wheel(120);
        QCOMPARE(zoom->percent(), 110);
        QVERIFY(edit->font().pixelSize() > font);
        QVERIFY(edit->cursorRect().height() > cursor_height);
        QCOMPARE(window->status_label->text(), QString("Selected 4 characters · 110%"));
        wheel(60);
        QCOMPARE(zoom->percent(), 110);
        wheel(60);
        QCOMPARE(zoom->percent(), 120);
        wheel(-120, Qt::NoModifier);
        QCOMPARE(zoom->percent(), 120);
        wheel(-120 * 50);
        QCOMPARE(zoom->percent(), 50);
        wheel(120 * 50);
        QCOMPARE(zoom->percent(), 300);
        QTest::keyClick(edit, Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(zoom->percent(), 290);
        QTest::keyClick(edit, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(zoom->percent(), 100);
        QCOMPARE(edit->font().pixelSize(), font);
        QCOMPARE(window->status_label->text(), QString("Selected 4 characters"));
        QTest::keyClick(edit, Qt::Key_Equal, Qt::ControlModifier);
        QCOMPARE(zoom->percent(), 110);
        QTest::keyClick(edit, Qt::Key_Plus, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(zoom->percent(), 120);
        QCOMPARE(edit->toPlainText(), text);
        QCOMPARE(edit->textCursor().selectedText(), QString("Name"));
        QCOMPARE(edit->document()->availableUndoSteps(), undo_steps);
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("Name"));
        get_ui_theme()->set_mode("dark", false);
        get_ui_theme()->set_mode("light", false);
        QCOMPARE(zoom->percent(), 120);
        QVERIFY(edit->font().pixelSize() > font);
        window->view_switch->setCurrentItem("table");
        QVERIFY(window->showing_table());
        window->table_view->set_zoom_percent(160);
        window->view_switch->setCurrentItem("text");
        QVERIFY(!window->showing_table());
        QCOMPARE(zoom->percent(), 120);
        QCOMPARE(window->table_view->zoom_percent(), 160);
        edit->undo();
        QVERIFY(!edit->toPlainText().endsWith('!'));
        edit->redo();
        QCOMPARE(edit->toPlainText(), text);
        choose_from_next_menu("Remove line breaks");
        window->layout_button->click();
        QCOMPARE(zoom->percent(), 120);
        QVERIFY(window->status_label->text().endsWith(" · 120%"));
        QVERIFY(edit->font().pixelSize() > font);
        window->close();
    }

    void columnEdgesDragAndFitTheWidth() {
        RecognizedTableView view;
        const QString long_text = QString("A cell text long enough to wrap in a column of the usual fitted width. ").repeated(3);
        view.set_table({2, 3, {{0, 0, 1, 1, long_text}, {0, 1, 1, 1, "b"}, {0, 2, 1, 1, "c"}, {1, 0, 1, 1, "d"}, {1, 1, 1, 1, "e"}, {1, 2, 1, 1, "f"}}}, false);
        view.resize(600, 300);
        view.show();
        QApplication::processEvents();
        auto *columns = view.horizontalHeader();
        const auto total = [&] {
            int sum = 0;
            for (int c = 0; c < view.columnCount(); ++c) sum += view.columnWidth(c);
            return sum;
        };
        // Fitted, the long text wraps.
        QVERIFY(view.columnWidth(0) < view.sizeHintForColumn(0));
        const int wrapped_row = view.rowHeight(0);
        // A double-click on the edge fits the column to its text on one line.
        emit columns->sectionHandleDoubleClicked(0);
        QCOMPARE(view.columnWidth(0), view.sizeHintForColumn(0));
        QVERIFY(view.columnWidth(0) > view.fontMetrics().horizontalAdvance(long_text));
        QVERIFY(view.rowHeight(0) <= wrapped_row);
        // A dragged width stays while the view resizes; the other columns fill the rest.
        columns->resizeSection(0, 100);
        columns->resizeSection(1, 150);
        QCOMPARE(view.columnWidth(1), 150);
        view.resize(1400, 300);
        QApplication::processEvents();
        QCOMPARE(view.columnWidth(1), 150);
        QCOMPARE(total(), view.viewport()->width());
        // Zooming keeps its share.
        view.set_zoom_percent(200);
        QCOMPARE(view.columnWidth(1), 300);
        // A fresh table starts over.
        view.set_zoom_percent(100);
        view.set_table(small_table(), false);
        QApplication::processEvents();
        QCOMPARE(total(), view.viewport()->width());
        QVERIFY(view.columnWidth(1) != 150);
    }

    void theWindowRemembersTheHeadersAndShowsZoomAndSums() {
        config_->set_ocr_result_view("table");
        config_->set_ocr_show_original(false);
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, {2, 2, {{0, 0, 1, 1, "7"}, {0, 1, 1, 1, "8"}, {1, 0, 1, 1, "9"}, {1, 1, 1, 1, "x"}}});
        auto *view = window->table_view;
        QVERIFY(view->headers_visible());
        QCOMPARE(window->status_label->text(), QString("2 rows × 2 columns"));
        view->setRangeSelected(QTableWidgetSelectionRange(0, 0, 1, 1), true);
        QCOMPARE(window->status_label->text(), QString("Average: 8   Count: 4   Sum: 24"));
        view->set_zoom_percent(130);
        QCOMPARE(window->status_label->text(), QString("Average: 8   Count: 4   Sum: 24 · 130%"));
        view->clearSelection();
        QCOMPARE(window->status_label->text(), QString("2 rows × 2 columns · 130%"));
        emit view->headers_visibility_chosen(false);
        QVERIFY(!config_->get_ocr_table_headers());
        window->close();
        TextRecognitionWindow next(blank_image());
        QVERIFY(!next.table_view->headers_visible());
    }

    // ---- Original image ----
    void theOriginalImageFitsZoomsAndCopies() {
        OriginalImageView pane(plain_image(800, 400));
        pane.resize(400, 300);
        pane.show();
        QApplication::processEvents();
        QCOMPARE(pane.size_label->text(), QString("800 × 400 px"));
        // Fitted, and a large image is shrunk.
        QCOMPARE(pane.fit(), OriginalImageView::Fit::Window);
        QVERIFY(pane.scale() < 0.5);
        QVERIFY(pane.scale_label->text().endsWith('%'));
        pane.fit_button->click();
        QCOMPARE(pane.fit(), OriginalImageView::Fit::Actual);
        QCOMPARE(pane.scale(), 1.0);
        QCOMPARE(pane.scale_label->text(), QString("100%"));
        // The wheel zooms by steps; zooming stops at the ends of the range.
        const QPointF middle = pane.view()->viewport()->rect().center();
        QWheelEvent wheel(middle, pane.view()->viewport()->mapToGlobal(middle), {}, QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(pane.view()->viewport(), &wheel);
        QVERIFY(std::abs(pane.scale() - 1.15) < 1e-9);
        QCOMPARE(pane.fit(), OriginalImageView::Fit::Custom);
        pane.zoom_by(1000, middle);
        QCOMPARE(pane.scale(), OriginalImageView::MAX_SCALE);
        QVERIFY(!pane.zoom_in_button->isEnabled());
        pane.zoom_out_button->click();
        QVERIFY(pane.zoom_in_button->isEnabled());
        pane.zoom_by(1e-6, middle);
        QCOMPARE(pane.scale(), OriginalImageView::MIN_SCALE);
        QVERIFY(!pane.zoom_out_button->isEnabled());
        // A double click off the text switches between fitting and 1:1.
        QTest::mouseDClick(pane.view()->viewport(), Qt::LeftButton, Qt::NoModifier, middle.toPoint());
        QCOMPARE(pane.fit(), OriginalImageView::Fit::Window);
        QTest::mouseDClick(pane.view()->viewport(), Qt::LeftButton, Qt::NoModifier, middle.toPoint());
        QCOMPARE(pane.fit(), OriginalImageView::Fit::Actual);
        // Dragging off the text moves the image.
        const int before = pane.view()->horizontalScrollBar()->value();
        QTest::mousePress(pane.view()->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 100));
        QMouseEvent drag(QEvent::MouseMove, QPointF(120, 100), pane.view()->viewport()->mapToGlobal(QPointF(120, 100)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(pane.view()->viewport(), &drag);
        QTest::mouseRelease(pane.view()->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(120, 100));
        QCOMPARE(pane.view()->horizontalScrollBar()->value(), before + 80);
        pane.copy_button->click();
#ifdef Q_OS_MACOS
        QCOMPARE(mac_test::pasteboard_image_size(), QSize(800, 400));
#else
        QCOMPARE(QApplication::clipboard()->image().size(), QSize(800, 400));
#endif
    }

    void theOriginalImageSelectsItsTextAndShowsTheResultSelection() {
        OriginalImageView pane(plain_image());
        pane.resize(500, 300);
        pane.show();
        pane.set_text(OcrTextLayout(two_line_result()));
        pane.view()->setFocus();
        QTest::keyClick(pane.view()->viewport(), Qt::Key_A, Qt::ControlModifier);
        QVERIFY(pane.text_selection()->has_selection());
        QTest::keyClick(pane.view(), Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("Hello world\n第二行"));
        // A press on the text starts a selection rather than a drag.
        const QPoint on_text = pane.view()->mapFromScene(QPointF(40, 25));
        const int scrolled = pane.view()->horizontalScrollBar()->value();
        QTest::mousePress(pane.view()->viewport(), Qt::LeftButton, Qt::NoModifier, on_text);
        QTest::mouseRelease(pane.view()->viewport(), Qt::LeftButton, Qt::NoModifier, on_text);
        QCOMPARE(pane.view()->horizontalScrollBar()->value(), scrolled);
        QVERIFY(!pane.text_selection()->has_selection());
        const QPolygonF area(QRectF(10, 60, 30, 30));
        pane.set_highlight({area});
        QCOMPARE(pane.highlight(), QVector<QPolygonF>({area}));
        // The pointer turns to an I-beam over text with no button held, as on a pin.
        auto *viewport = pane.view()->viewport();
        QVERIFY(viewport->hasMouseTracking());
        const auto hover = [&](const QPoint &at) {
            QMouseEvent move(QEvent::MouseMove, at, viewport->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &move);
            return viewport->cursor().shape();
        };
        QCOMPARE(hover(on_text), Qt::IBeamCursor);
        QCOMPARE(hover(pane.view()->mapFromScene(QPointF(300, 150))), Qt::ArrowCursor);
    }

    void theWindowHasOneSelectionAtATime() {
        config_->set_ocr_layout_mode("multiline");
        config_->set_ocr_result_view("text");
        auto *window = new TextRecognitionWindow(plain_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        const auto result = two_line_result();
        window->on_recognized(group_ocr_lines(result), {}, small_table(), result);
        QVERIFY(!window->showing_table());
        auto *image = window->original_view;
        const auto select_text = [&](int from, int to) {
            auto cursor = window->text_edit->textCursor();
            cursor.setPosition(from);
            cursor.setPosition(to, QTextCursor::KeepAnchor);
            window->text_edit->setTextCursor(cursor);
        };
        const auto select_image = [&] {
            image->view()->setFocus();
            QTest::keyClick(image->view()->viewport(), Qt::Key_A, Qt::ControlModifier);
        };
        select_text(0, 5);
        QVERIFY(!image->highlight().isEmpty());
        QCOMPARE(window->status_label->text(), QString("Selected 5 characters"));
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("Hello"));
        // Selecting on the image clears the text's selection and its shading; Copy takes the image's.
        select_image();
        QVERIFY(image->text_selection()->has_selection());
        QVERIFY(!window->text_edit->textCursor().hasSelection());
        QVERIFY(image->highlight().isEmpty());
        QCOMPARE(window->status_label->text(), QString("Selected 15 characters"));
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("Hello world\n第二行"));
        // And the other way round.
        select_text(12, 14);
        QVERIFY(!image->text_selection()->has_selection());
        QVERIFY(!image->highlight().isEmpty());
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("第二"));
        // Nothing selected: everything.
        select_text(3, 3);
        QCOMPARE(window->status_label->text(), QString("Recognized 15 characters"));
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("Hello world\n第二行"));

        // The table likewise; one cell alone copies the whole table.
        window->view_switch->setCurrentItem("table");
        QVERIFY(window->showing_table());
        auto *table = window->table_view;
        table->setCurrentCell(1, 0);
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("Name\tQty\nPear\t7"));
        table->setRangeSelected(QTableWidgetSelectionRange(1, 0, 1, 1), true);
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("Pear\t7"));
        select_image();
        QVERIFY(table->selectedRanges().isEmpty());
        QCOMPARE(window->status_label->text(), QString("Selected 15 characters"));
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("Hello world\n第二行"));
        table->setCurrentCell(0, 0);
        QVERIFY(!image->text_selection()->has_selection());
        QCOMPARE(window->status_label->text(), QString("2 rows × 2 columns"));
        // Closing the image drops its selection.
        select_image();
        window->original_switch->setChecked(false);
        QCOMPARE(window->status_label->text(), QString("2 rows × 2 columns"));
    }

    void selectedTextIsShadedOnTheOriginalImage() {
        config_->set_ocr_layout_mode("multiline");
        auto *window = new TextRecognitionWindow(plain_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        const auto result = two_line_result();
        window->on_recognized(group_ocr_lines(result), {}, {}, result);
        QCOMPARE(window->text_edit->toPlainText(), QString::fromUtf8("Hello world\n第二行"));
        auto select = [&](int from, int to) {
            auto cursor = window->text_edit->textCursor();
            cursor.setPosition(from);
            cursor.setPosition(to, QTextCursor::KeepAnchor);
            window->text_edit->setTextCursor(cursor);
            return window->original_view->highlight();
        };
        // "Hello" lies at the start of the first line, "第二" at the start of the second.
        const auto hello = select(0, 5);
        QCOMPARE(hello.size(), 1);
        QVERIFY(QRectF(10, 10, 220, 30).contains(area_bounds(hello)));
        QVERIFY(area_bounds(hello).width() < 120);
        const auto second = select(12, 14);
        QCOMPARE(second.size(), 1);
        QVERIFY(QRectF(10, 60, 90, 30).contains(area_bounds(second)));
        QCOMPARE(select(0, 14).size(), 2);
        QVERIFY(select(3, 3).isEmpty());
        // Typed text comes from nowhere; the recognized text after it still points home.
        auto cursor = window->text_edit->textCursor();
        cursor.setPosition(0);
        cursor.insertText("XY");
        QCOMPARE(select(0, 2).size(), 0);
        QCOMPARE(area_bounds(select(2, 7)), area_bounds(hello));
        cursor.setPosition(8);
        cursor.setPosition(13, QTextCursor::KeepAnchor);
        cursor.insertText("there");
        QVERIFY(select(8, 13).isEmpty());
        // A new layout lays the text out afresh and points it all home again.
        config_->set_ocr_punctuation("halfwidth");
        window->on_recognized(group_ocr_lines(result), {}, {}, result);
        QCOMPARE(area_bounds(select(0, 5)), area_bounds(hello));
        // Turned off, the image keeps nothing selected.
        window->original_switch->setChecked(false);
        QVERIFY(window->original_view->isHidden());
        QVERIFY(!window->original_view->text_selection()->has_selection());
    }

    void undoAndRedoKeepTheShadingOnTheOriginalImage() {
        config_->set_ocr_layout_mode("multiline");
        auto *window = new TextRecognitionWindow(plain_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        const auto result = two_line_result();
        window->on_recognized(group_ocr_lines(result), {}, {}, result);
        auto select = [&](int from, int to) {
            auto cursor = window->text_edit->textCursor();
            cursor.setPosition(from);
            cursor.setPosition(to, QTextCursor::KeepAnchor);
            window->text_edit->setTextCursor(cursor);
            return area_bounds(window->original_view->highlight());
        };
        const QRectF hello = select(0, 5), second = select(12, 14);
        QVERIFY(!hello.isNull() && !second.isNull());
        // A new layout, then undoing and redoing it.
        choose_from_next_menu("Remove line breaks");
        window->layout_button->click();
        QCOMPARE(window->text_edit->toPlainText(), QString::fromUtf8("Hello world第二行"));
        QCOMPARE(select(11, 13), second);
        window->text_edit->undo();
        QCOMPARE(window->text_edit->toPlainText(), QString::fromUtf8("Hello world\n第二行"));
        QCOMPARE(select(0, 5), hello);
        QCOMPARE(select(12, 14), second);
        window->text_edit->redo();
        QCOMPARE(select(11, 13), second);
        // Deleted recognized text points home again when the deletion is undone.
        window->text_edit->undo();
        auto cursor = window->text_edit->textCursor();
        cursor.setPosition(0);
        cursor.setPosition(5, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        QVERIFY(select(0, 3).width() < hello.width());
        window->text_edit->undo();
        QCOMPARE(select(0, 5), hello);
        // After an edit on a new branch, nothing is taken from the old one.
        cursor.setPosition(0);
        cursor.insertText("Z");
        QCOMPARE(select(1, 6), hello);
        QVERIFY(select(0, 1).isNull());
    }

    void selectedCellsAreShadedOnTheOriginalImage() {
        config_->set_ocr_result_view("table");
        auto *window = new TextRecognitionWindow(plain_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        const QRectF a(10, 10, 40, 20), b(100, 10, 40, 20);
        const text_table::Table table{2, 2, {{0, 0, 1, 1, "a", {a}}, {0, 1, 1, 1, "b", {b}}, {1, 0, 1, 1, "c", {}}, {1, 1, 1, 1, "d", {}}}};
        window->on_recognized(SMALL_LINES, {}, table);
        QVERIFY(window->showing_table());
        window->table_view->setCurrentCell(0, 1);
        QCOMPARE(window->original_view->highlight(), QVector<QPolygonF>({QPolygonF(b)}));
        window->table_view->setRangeSelected(QTableWidgetSelectionRange(0, 0, 0, 1), true);
        QCOMPARE(window->original_view->highlight().size(), 2);
        // An edited cell no longer points into the image.
        window->table_view->item(0, 1)->setText("B");
        QTRY_COMPARE(text_table::cell_at(window->table_view->table(), 0, 1)->text, QString("B"));
        window->table_view->setCurrentCell(0, 1);
        QVERIFY(window->original_view->highlight().isEmpty());
        // Back in the text view the table's shading goes.
        window->view_switch->setCurrentItem("text");
        QVERIFY(window->original_view->highlight().isEmpty());
    }

    // ---- Translation ----

    void theTranslationStartsOffAndTranslatesOnlyWhenAsked() {
        config_->set_translation_target_lang("ZH");
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked));
        QVERIFY(window);
        QVERIFY(!window->translate_switch->isChecked());
        QVERIFY(window->translation->isHidden());
        QTest::qWait(50);
        QCOMPARE(asked->load(), 0);
        const QSize size = window->size();
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QVERIFY(!window->translation->isHidden());
        QVERIFY(window->translation->retranslate_button->isVisible());
        QTRY_COMPARE(finished.count(), 1);
        // One request for the whole text, as the translation window sends it.
        QCOMPARE(window->translation->text(), QString::fromUtf8("T:Hello world\n第二行"));
        QCOMPARE(asked->load(), 1);
        // The result side is split; the window keeps its size.
        QCOMPARE(window->size(), size);
        QVERIFY(window->translation->notice_label->isHidden());

        // Unchanged, the button sends nothing.
        window->translation->retranslate_button->click();
        QTRY_COMPARE(finished.count(), 2);
        QCOMPARE(asked->load(), 1);

        // An edit is not sent by itself; the button sends the text again.
        auto cursor = window->text_edit->textCursor();
        cursor.setPosition(12);
        cursor.insertText("Hi ");
        QTest::qWait(100);
        QCOMPARE(asked->load(), 1);
        QCOMPARE(window->translation->text(), QString::fromUtf8("T:Hello world\n第二行"));
        window->translation->retranslate_button->click();
        QTRY_COMPARE(finished.count(), 3);
        QCOMPARE(asked->load(), 2);
        QCOMPARE(window->translation->text(), QString::fromUtf8("T:Hello world\nHi 第二行"));

        // Off and on again shows what is there without asking.
        window->translate_switch->setChecked(false);
        QVERIFY(window->translation->isHidden());
        window->translate_switch->setChecked(true);
        QTest::qWait(100);
        QCOMPARE(asked->load(), 2);
        QCOMPARE(window->translation->text(), QString::fromUtf8("T:Hello world\nHi 第二行"));

        // Another target language translates it all again.
        config_->set_translation_target_lang("ZH");
        choose_from_next_menu("English");
        window->translation->language_button->click();
        QCOMPARE(config_->get_translation_target_lang(), QString("EN"));
        QCOMPARE(window->translation->language_button->text(), QString("English"));
        QTRY_COMPARE(finished.count(), 4);
        QCOMPARE(asked->load(), 3);

        // The switch is not remembered: the next window starts off.
        TextRecognitionWindow next(plain_image());
        QVERIFY(!next.translate_switch->isChecked());
        QVERIFY(next.translation->isHidden());
    }

    void theTranslationsCopyButtonCopiesItAndClosingLeavesItThere() {
        config_->set_ocr_copy_on_close(true);
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);
        auto *copy = window->translation->copy_button;
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        // A selection in the result does not change what it copies.
        select_in(window->text_edit, 0, 5);
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("T:Hello world\n第二行"));
        QCOMPARE(copy->text(), QString("Copied"));
        QCOMPARE(window->copy_button->text(), QString("Copy"));
        select_in(window->translation->text_edit, 0, 7);
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("T:Hello"));
        // Closing does not put the source over the translation just copied.
        const QPointer<TextRecognitionWindow> alive = window;
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString("T:Hello"));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!alive);

        // After copying the source again it is copied on close as before.
        window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);
        QSignalSpy again(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(again.count(), 1);
        window->translation->copy_button->click();
        window->text_edit->setFocus();
        select_in(window->text_edit, 0, 5);
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("Hello"));
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("Hello world\n第二行"));
    }

    // Copied with Ctrl+C or the pane's own menu, the translation stays on the clipboard too.
    void aTranslationCopiedInThePaneIsNotReplacedOnClose() {
        config_->set_ocr_copy_on_close(true);
        const text_table::Table table{1, 2, {{0, 0, 1, 1, "a"}, {0, 1, 1, 1, "b"}}};
        const auto open_translated = [this, &table](bool cells) -> TextRecognitionWindow * {
            config_->set_ocr_result_view(cells ? "table" : "text");
            auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)), table);
            if (!window) return nullptr;
            QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
            window->translate_switch->setChecked(true);
            return QTest::qWaitFor([&finished] { return finished.count() > 0; }, 10000) ? window : nullptr;
        };
        auto *window = open_translated(false);
        QVERIFY(window);
        auto *translated = window->translation->text_edit;
        select_in(translated, 0, 7);
        QTest::keyClick(translated, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("T:Hello"));
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString("T:Hello"));

        window = open_translated(false);
        QVERIFY(window);
        translated = window->translation->text_edit;
        select_in(translated, 2, 7);
        choose_from_next_menu("Copy");
        const QPoint point = translated->viewport()->rect().center();
        QContextMenuEvent menu_event(QContextMenuEvent::Mouse, point, translated->viewport()->mapToGlobal(point));
        QApplication::sendEvent(translated->viewport(), &menu_event);
        QCOMPARE(QApplication::clipboard()->text(), QString("Hello"));
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString("Hello"));

        window = open_translated(true);
        QVERIFY(window);
        auto *cells = window->translation->table_view;
        cells->setCurrentCell(0, 1);
        QTest::keyClick(cells, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("T:b"));
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString("T:b"));
    }

    void exportStandsBesideCopyAndKeepsOnlyItsIconWhereTheRowIsNarrow() {
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);
        auto *button = window->export_button;
        const auto place = [window](QWidget *part) { return QRect(part->mapTo(window, QPoint()), part->size()); };
        window->original_switch->setChecked(false);
        window->resize(dialog_scaled(1200), window->height());
        QTRY_VERIFY(!button->icon_only());
        QTRY_VERIFY(button->width() >= button->labelled_width());
        QVERIFY(button->toolTip().isEmpty());
        QCOMPARE(place(button).top(), place(window->copy_button).top());
        QVERIFY(place(button).right() < place(window->copy_button).left());
        QVERIFY(place(button).left() > place(window->translate_switch).right());

        // Its menu opens under it.
        int menu_top = -1;
        QTimer::singleShot(0, window, [&] {
            if (auto *menu = QApplication::activePopupWidget()) {
                menu_top = menu->y();
                menu->close();
            }
        });
        button->click();
        QVERIFY(menu_top >= button->mapToGlobal(QPoint(0, button->height())).y());

        // Squeezed by the image, the row drops this label and leaves the others whole.
        window->original_switch->setChecked(true);
        window->splitter->setSizes({10000, 1});
        QTRY_VERIFY(button->icon_only());
        QTRY_COMPARE(button->width(), button->icon_width());
        QCOMPARE(button->toolTip(), button->text());
        for (QWidget *part : std::initializer_list<QWidget *>{window->layout_button, window->original_switch, window->translate_switch, window->copy_button})
            QVERIFY(part->width() >= part->sizeHint().width());

        window->original_switch->setChecked(false);
        QTRY_VERIFY(!button->icon_only());
        QTRY_VERIFY(button->width() >= button->labelled_width());
        window->close();
    }

    void exportWritesTheViewShowingWhereTheUserChose() {
        const QString out = dir_.filePath("exports");
        QVERIFY(QDir().mkpath(out));
        config_->set_screenshot_save_path(out);
        config_->set_ocr_result_view("text");
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)), small_table());
        QVERIFY(window);
        QVERIFY(window->export_button->isEnabled());

        // The text goes as a document only.
        const auto text_formats = list_next_menu();
        window->export_button->click();
        QCOMPARE(*text_formats, QStringList({"PDF (.pdf)", "Word (.docx)"}));

        // The dialog opens in the screenshot folder, on a name made of the time and the format's extension.
        choose_from_next_menu("Word");
        auto offer = answer_next_save_dialog(QDir(out).filePath("result.docx"));
        window->export_button->click();
        QVERIFY(offer->shown);
        QCOMPARE(offer->folder, out);
        QVERIFY2(QRegularExpression("^Recognition result_\\d{8}_\\d{6}\\.docx$").match(offer->name).hasMatch(), qPrintable(offer->name));
        QCOMPARE(offer->filter, QString("Word (*.docx)"));
        const QByteArray word = read_all(QDir(out).filePath("result.docx"));
        QVERIFY(word.startsWith("PK"));
        QVERIFY(word.contains("Hello world") && word.contains(QString::fromUtf8("第二行").toUtf8()));
        QVERIFY(!word.contains("T:"));

        // Closing the dialog writes nothing.
        choose_from_next_menu("PDF");
        offer = answer_next_save_dialog({});
        window->export_button->click();
        QVERIFY(offer->shown);
        QVERIFY(QDir(out).entryList({"*.pdf"}).isEmpty());

        // The table goes as a workbook, a CSV, or a document; a name without the extension gets it.
        window->view_switch->setCurrentItem("table");
        const auto table_formats = list_next_menu();
        window->export_button->click();
        QCOMPARE(*table_formats, QStringList({"Excel (.xlsx)", "CSV (.csv)", "PDF (.pdf)", "Word (.docx)"}));
        choose_from_next_menu("Excel");
        answer_next_save_dialog(QDir(out).filePath("sheet.xlsx"));
        window->export_button->click();
        const QByteArray workbook = read_all(QDir(out).filePath("sheet.xlsx"));
        QVERIFY(workbook.startsWith("PK") && workbook.contains("Pear") && workbook.contains("name=\"Recognition result\""));
        QVERIFY(!workbook.contains("Translation"));
        choose_from_next_menu("CSV");
        answer_next_save_dialog(QDir(out).filePath("plain"));
        window->export_button->click();
        QCOMPARE(read_all(QDir(out).filePath("plain.csv")), QByteArray("\xEF\xBB\xBFName,Qty\r\nPear,7\r\n"));
        QVERIFY(!QFileInfo::exists(QDir(out).filePath("plain")));
    }

    // With a folder set for recognition results an export is written there at once, never over an earlier one.
    void exportGoesStraightToItsFolder() {
        const QString out = dir_.filePath("documents");
        const auto restore = qScopeGuard([this] {
            config_->set_recognition_save_location("ask");
            config_->set_recognition_save_path(QString());
            config_->set_save_filename_patterns({});
        });
        config_->set_recognition_save_location("custom");
        config_->set_recognition_save_path(out);
        auto rules = file_names::defaults();
        rules[file_names::Recognition] = "notes";
        config_->set_save_filename_patterns(rules);
        config_->set_ocr_result_view("text");
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);
        for (int times = 0; times < 2; ++times) {
            choose_from_next_menu("Word");
            window->export_button->click();
        }
        QCOMPARE(QDir(out).entryList(QDir::Files), QStringList({"notes.docx", "notes_1.docx"}));
        QVERIFY(read_all(QDir(out).filePath("notes_1.docx")).startsWith("PK"));
        // A file in the folder's place: the dialog opens after all.
        config_->set_recognition_save_path(QDir(out).filePath("notes.docx"));
        choose_from_next_menu("Word");
        const auto offer = answer_next_save_dialog({});
        window->export_button->click();
        QVERIFY(offer->shown);
        QCOMPARE(offer->name, QString("notes.docx"));
    }

    void exportConfirmsReplacementAfterAddingTheExtension() {
        const QString selected = dir_.filePath("notes.v2");
        const QString target = selected + ".docx";
        QFile existing(target);
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.write("keep-this-file");
        existing.close();
        config_->set_ocr_result_view("text");
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);

        for (const auto role : {QDialogButtonBox::NoRole, QDialogButtonBox::YesRole}) {
            QString question;
            QTimer answer;
            connect(&answer, &QTimer::timeout, &answer, [&] {
                auto *prompt = qobject_cast<StandardDialog *>(QApplication::activeModalWidget());
                if (!prompt) return;
                answer.stop();
                question = prompt->label->text();
                for (auto *button : prompt->button_box->buttons()) {
                    if (prompt->button_box->buttonRole(button) != role) continue;
                    button->click();
                    return;
                }
                prompt->reject();
            });
            answer.start(10);
            choose_from_next_menu("Word");
            answer_next_save_dialog(selected);
            window->export_button->click();
            QVERIFY(question.contains("notes.v2.docx"));
            QVERIFY(!QFileInfo::exists(selected));
            if (role == QDialogButtonBox::NoRole)
                QCOMPARE(read_all(target), QByteArray("keep-this-file"));
            else
                QVERIFY(read_all(target).startsWith("PK"));
        }
    }

    void exportTakesTheTranslationAlongOnceItIsThere() {
        const QString out = dir_.filePath("translated-exports");
        QVERIFY(QDir().mkpath(out));
        config_->set_screenshot_save_path(out);
        config_->set_ocr_result_view("table");
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)), small_table());
        QVERIFY(window);
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);

        // A workbook gets a sheet for each, a CSV a second file that never replaces one that is there.
        choose_from_next_menu("Excel");
        answer_next_save_dialog(QDir(out).filePath("both.xlsx"));
        window->export_button->click();
        const QByteArray workbook = read_all(QDir(out).filePath("both.xlsx"));
        QVERIFY(workbook.contains("name=\"Original\"") && workbook.contains("name=\"Translation\""));
        QVERIFY(workbook.contains("T:Pear") && workbook.contains(">Pear<"));
        QFile taken(QDir(out).filePath("both_Translation.csv"));
        QVERIFY(taken.open(QIODevice::WriteOnly));
        taken.write("keep");
        taken.close();
        choose_from_next_menu("CSV");
        answer_next_save_dialog(QDir(out).filePath("both.csv"));
        window->export_button->click();
        QVERIFY(!read_all(QDir(out).filePath("both.csv")).contains("T:"));
        QVERIFY(read_all(QDir(out).filePath("both_Translation_2.csv")).contains("T:Pear"));
        QCOMPARE(read_all(taken.fileName()), QByteArray("keep"));

        // The text view has not been translated: only the result goes. Once it is, the translation follows on a page of its own.
        window->view_switch->setCurrentItem("text");
        choose_from_next_menu("Word");
        answer_next_save_dialog(QDir(out).filePath("one.docx"));
        window->export_button->click();
        QVERIFY(read_all(QDir(out).filePath("one.docx")).contains("Hello world"));
        QVERIFY(!read_all(QDir(out).filePath("one.docx")).contains("T:"));
        window->translation->retranslate_button->click();
        QTRY_COMPARE(finished.count(), 2);
        choose_from_next_menu("Word");
        answer_next_save_dialog(QDir(out).filePath("two.docx"));
        window->export_button->click();
        const QByteArray both = read_all(QDir(out).filePath("two.docx"));
        QVERIFY(both.contains("T:Hello world") && both.contains("pageBreakBefore"));

        // Hidden, the translation stays out of it.
        window->translate_switch->setChecked(false);
        choose_from_next_menu("Word");
        answer_next_save_dialog(QDir(out).filePath("three.docx"));
        window->export_button->click();
        QVERIFY(!read_all(QDir(out).filePath("three.docx")).contains("T:"));
    }

    void exportWaitsForTheTranslationToArrive() {
        config_->set_ocr_result_view("text");
        const auto hold = std::make_shared<std::atomic_bool>(true);
        const auto release = qScopeGuard([hold] { *hold = false; });
        auto *window = translatable_window(
            [hold] {
                return scripted_service([hold](const QString &text) {
                    while (*hold) QThread::msleep(5);
                    return translated_as("T:" + text);
                });
            },
            small_table());
        QVERIFY(window);
        QVERIFY(window->export_button->isEnabled());
        window->translate_switch->setChecked(true);
        QVERIFY(window->translation->busy_with(false));
        QVERIFY(!window->export_button->isEnabled());
        // Its other view is not on its way.
        window->view_switch->setCurrentItem("table");
        QVERIFY(window->export_button->isEnabled());
        window->view_switch->setCurrentItem("text");
        QVERIFY(!window->export_button->isEnabled());
        *hold = false;
        QTRY_VERIFY(window->export_button->isEnabled());
        // Stopped by the switch, it is not on its way either.
        *hold = true;
        window->text_edit->insertPlainText("more ");
        window->translation->retranslate_button->click();
        QVERIFY(!window->export_button->isEnabled());
        window->translate_switch->setChecked(false);
        QVERIFY(window->export_button->isEnabled());
    }

    void exportToAFileThatCannotBeWrittenSaysSo() {
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);
        QVERIFY(!window->findChild<QDialog *>());
        QVERIFY(!window->export_to(result_export::Format::Docx, dir_.filePath("missing-folder/result.docx")));
        QVERIFY(window->findChild<QDialog *>());
        QVERIFY(!QFileInfo::exists(dir_.filePath("missing-folder")));
    }

    // While the table translates, the text's pane says nothing of it: no bar, its own copy button, no notice.
    void theOtherViewsTranslationStaysInItsView() {
        const auto hold = std::make_shared<std::atomic_bool>(true);
        const auto release = qScopeGuard([hold] { *hold = false; });
        const auto asked = std::make_shared<std::atomic_int>(0);
        const text_table::Table table{1, 2, {{0, 0, 1, 1, "a"}, {0, 1, 1, 1, "b"}}};
        auto *window = translatable_window([hold, asked] {
            return scripted_service([hold, asked](const QString &text) {
                ++*asked;
                if (text != "b") return translated_as("T:" + text);
                while (*hold) QThread::msleep(5);
                return TranslationResult::failure(TranslationErrorCode::UNKNOWN, "no reply");
            });
        }, table);
        QVERIFY(window);
        auto *view = window->translation;
        QSignalSpy finished(view, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(asked->load(), 1);
        // Showing the table sends nothing; its button does.
        window->view_switch->setCurrentItem("table");
        QTest::qWait(100);
        QCOMPARE(asked->load(), 1);
        QVERIFY(!view->busy());
        QVERIFY(!view->copy_button->isEnabled());
        view->retranslate_button->click();
        QTRY_VERIFY(view->wait_bar->isVisible());
        QVERIFY(!view->copy_button->isEnabled());
        window->view_switch->setCurrentItem("text");
        QVERIFY(view->busy_with(true));
        QVERIFY(view->wait_bar->isHidden());
        QVERIFY(view->copy_button->isEnabled());
        *hold = false;
        QTRY_COMPARE(finished.count(), 2);
        QVERIFY(view->notice_label->isHidden());
        QVERIFY(view->copy_button->isEnabled());
        window->view_switch->setCurrentItem("table");
        QVERIFY(!view->notice_label->isHidden());
        QVERIFY(view->notice_label->text().contains("could not be translated"));
        window->view_switch->setCurrentItem("text");
        QVERIFY(view->notice_label->isHidden());
        window->close();
    }

    // Copy with the pane focused and half of it translated copies the result, not translations mixed with greyed sources.
    void copyBeforeTheTranslationArrivesTakesTheResult() {
        config_->set_ocr_result_view("table");
        const auto hold = std::make_shared<std::atomic_bool>(true);
        const auto release = qScopeGuard([hold] { *hold = false; });
        auto *window = translatable_window([hold] {
            return scripted_service([hold](const QString &text) {
                while (*hold && text == "b") QThread::msleep(5);
                return translated_as("T:" + text);
            });
        }, text_table::Table{1, 2, {{0, 0, 1, 1, "a"}, {0, 1, 1, 1, "b"}}});
        QVERIFY(window);
        window->translate_switch->setChecked(true);
        auto *cells = window->translation->table_view;
        QTRY_COMPARE(cells->item(0, 0)->text(), QString("T:a"));
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window));
        cells->setFocus();
        QTRY_VERIFY(cells->hasFocus());
        QVERIFY(window->translation->busy());
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("a\tb"));
        *hold = false;
        QTRY_VERIFY(!window->translation->busy());
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("T:a\tT:b"));
        window->close();
    }

    void theSourceShowsGreyedUntilItsTranslationArrives() {
        const auto hold = std::make_shared<std::atomic_bool>(true);
        const auto release = qScopeGuard([hold] { *hold = false; });
        const text_table::Table table{1, 2, {{0, 0, 1, 1, "a"}, {0, 1, 1, 1, "b"}}};
        auto *window = translatable_window([hold] {
            return scripted_service([hold](const QString &text) {
                while (*hold && (text.contains(QString::fromUtf8("第二行")) || text == "b")) QThread::msleep(5);
                return translated_as("T:" + text);
            });
        }, table);
        QVERIFY(window);
        auto *view = window->translation;
        window->translate_switch->setChecked(true);
        // The whole text waits greyed, with the bar running back and forth; the window keeps answering.
        QCOMPARE(shown_paragraph(view, 0), std::make_pair(QString("Hello world"), true));
        QCOMPARE(shown_paragraph(view, 1), std::make_pair(QString::fromUtf8("第二行"), true));
        QVERIFY(view->busy());
        QCOMPARE(view->wait_bar->maximum(), 0);
        QTRY_VERIFY(view->wait_bar->isVisible());
        QVERIFY(view->rect().contains(view->wait_bar->geometry()));
        // Nothing is offered for copying before it arrives.
        QVERIFY(!view->copy_button->isEnabled());
        *hold = false;
        QTRY_VERIFY(!view->busy());
        QCOMPARE(shown_paragraph(view, 0), std::make_pair(QString("T:Hello world"), false));
        QCOMPARE(shown_paragraph(view, 1), std::make_pair(QString::fromUtf8("第二行"), false));
        QVERIFY(view->wait_bar->isHidden());
        QVERIFY(view->copy_button->isEnabled());

        // The table fills in cell by cell, the bar counting the cells.
        *hold = true;
        window->view_switch->setCurrentItem("table");
        view->retranslate_button->click();
        auto *cells = view->table_view;
        QTRY_COMPARE(cells->item(0, 0)->text(), QString("T:a"));
        QVERIFY(!cells->item(0, 0)->data(Qt::ForegroundRole).isValid());
        QCOMPARE(cells->item(0, 1)->text(), QString("b"));
        QVERIFY(cells->item(0, 1)->data(Qt::ForegroundRole).isValid());
        QTRY_COMPARE(view->wait_bar->value(), 50);
        QVERIFY(!view->copy_button->isEnabled());
        *hold = false;
        QTRY_VERIFY(!view->busy());
        QCOMPARE(cells->item(0, 1)->text(), QString("T:b"));
        window->view_switch->setCurrentItem("text");

        // Closing while a paragraph is still out neither waits for it nor takes its reply.
        *hold = true;
        auto cursor = window->text_edit->textCursor();
        cursor.movePosition(QTextCursor::End);
        cursor.insertText("!");
        window->translation->retranslate_button->click();
        QVERIFY(view->busy());
        const QPointer<TextRecognitionWindow> alive = window;
        QElapsedTimer clock;
        clock.start();
        window->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!alive);
        QVERIFY(clock.elapsed() < 1000);
        *hold = false;
        QTest::qWait(100);
    }

    void translatedTextShadesNothingAndKeepsOneSelection() {
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked));
        QVERIFY(window);
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        auto *image = window->original_view;
        auto *translated = window->translation->text_edit;
        // The translation comes from no place in the image.
        select_in(translated, 0, 7);
        QVERIFY(image->highlight().isEmpty());
        QCOMPARE(window->status_label->text(), QString("Selected 7 characters"));
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("T:Hello"));
        // Selecting the result clears the translation's selection, and the other way round.
        select_in(window->text_edit, 0, 5);
        QVERIFY(!translated->textCursor().hasSelection());
        QVERIFY(!image->highlight().isEmpty());
        select_in(translated, 0, 7);
        QVERIFY(!window->text_edit->textCursor().hasSelection());
        QVERIFY(image->highlight().isEmpty());
        image->view()->setFocus();
        QTest::keyClick(image->view()->viewport(), Qt::Key_A, Qt::ControlModifier);
        QVERIFY(image->text_selection()->has_selection());
        QVERIFY(!translated->textCursor().hasSelection());
        select_in(translated, 2, 4);
        QVERIFY(!image->text_selection()->has_selection());

        // Without a selection, Copy takes the side the reader was in last.
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window));
        select_in(translated, 0, 0);
        translated->setFocus();
        QTRY_VERIFY(translated->hasFocus());
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("T:Hello world\n第二行"));
        window->text_edit->setFocus();
        QTRY_VERIFY(window->text_edit->hasFocus());
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString::fromUtf8("Hello world\n第二行"));

        // Both sides read at one size.
        window->translation->text_zoom->set_percent(130);
        QVERIFY(window->status_label->text().endsWith("130%"));
        QTest::keyClick(window->text_edit, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(window->translation->text_zoom->percent(), 100);
    }

    void translatedCellsShadeTheirSourceCells() {
        config_->set_ocr_result_view("table");
        const QRectF a(10, 10, 40, 20), b(100, 10, 40, 20);
        const text_table::Table table{2, 2, {{0, 0, 1, 1, "a", {a}}, {0, 1, 1, 1, "b", {b}}, {1, 0, 1, 1, "c", {}}, {1, 1, 1, 1, "", {}}}};
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked), table);
        QVERIFY(window);
        QVERIFY(window->showing_table());
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        auto *view = window->translation;
        QVERIFY(view->showing_table());
        auto *cells = view->table_view;
        QCOMPARE(cells->item(0, 0)->text(), QString("T:a"));
        QCOMPARE(cells->item(1, 0)->text(), QString("T:c"));
        // An empty cell is not sent.
        QCOMPARE(asked->load(), 3);
        QCOMPARE(cells->editTriggers(), QAbstractItemView::NoEditTriggers);
        // A translated cell shades its source cell, and only one side keeps a selection.
        window->table_view->setCurrentCell(0, 0);
        cells->setCurrentCell(0, 1);
        QCOMPARE(window->original_view->highlight(), QVector<QPolygonF>({QPolygonF(b)}));
        QVERIFY(window->table_view->selectedRanges().isEmpty());
        cells->setRangeSelected(QTableWidgetSelectionRange(0, 0, 0, 1), true);
        QCOMPARE(window->original_view->highlight().size(), 2);
        QCOMPARE(window->status_label->text(), QString("Count: 2"));
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("T:a\tT:b"));
        window->table_view->setCurrentCell(0, 0);
        QVERIFY(cells->selectedRanges().isEmpty());
        QCOMPARE(window->original_view->highlight(), QVector<QPolygonF>({QPolygonF(a)}));
        // One zoom for both tables.
        window->table_view->set_zoom_percent(150);
        QCOMPARE(cells->zoom_percent(), 150);
        // The text view is not translated by showing it, only by its button.
        window->view_switch->setCurrentItem("text");
        QTest::qWait(100);
        QCOMPARE(asked->load(), 3);
        QVERIFY(!view->showing_table());
        QVERIFY(!view->translated(false));
        view->retranslate_button->click();
        QTRY_COMPARE(finished.count(), 2);
        QVERIFY(!view->showing_table());
        QCOMPARE(view->text(), QString::fromUtf8("T:Hello world\n第二行"));
        // Back on the table nothing is sent again.
        window->view_switch->setCurrentItem("table");
        QTest::qWait(100);
        QCOMPARE(asked->load(), 4);
        QVERIFY(view->showing_table());
    }

    void numbersAreShownAsTheyAreWithoutBeingSent() {
        config_->set_ocr_result_view("table");
        const text_table::Table table{1, 4, {{0, 0, 1, 1, "Apple"}, {0, 1, 1, 1, "3.50"}, {0, 2, 1, 1, "2024-12-09"}, {0, 3, 1, 1, "-12%"}}};
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked), table);
        QVERIFY(window);
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(asked->load(), 1);
        auto *cells = window->translation->table_view;
        QCOMPARE(cells->item(0, 0)->text(), QString("T:Apple"));
        const QStringList kept = {"3.50", "2024-12-09", "-12%"};
        for (int column = 1; column <= kept.size(); ++column) {
            QCOMPARE(cells->item(0, column)->text(), kept[column - 1]);
            QVERIFY(!cells->item(0, column)->data(Qt::ForegroundRole).isValid());
        }
        window->close();

        // Numbers alone: nothing is sent, and the pane does not call them already translated.
        const text_table::Table numbers{1, 2, {{0, 0, 1, 1, "12"}, {0, 1, 1, 1, "7.5"}}};
        window = translatable_window(prefixing(asked), numbers);
        QVERIFY(window);
        QSignalSpy done(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(asked->load(), 1);
        QVERIFY(window->translation->notice_label->isHidden());
        QVERIFY(window->translation->wait_bar->isHidden());
    }

    // Chinese and Japanese write words right against a link or an address: those are sent.
    void wordsAgainstALinkOrAnAddressAreStillSent() {
        config_->set_ocr_result_view("table");
        const QStringList sent = {QString::fromUtf8("请发送简历至hr@abc.com"), QString::fromUtf8("感谢@小明的分享"),
                                  QString::fromUtf8("www.example.com是官网"), QString::fromUtf8("詳細はhttps://example.jpへ")};
        text_table::Table table{1, 5, {}};
        for (int column = 0; column < sent.size(); ++column) table.cells.push_back({0, column, 1, 1, sent[column]});
        table.cells.push_back({0, 4, 1, 1, "hr@abc.com"});
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked), table);
        QVERIFY(window);
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(asked->load(), sent.size());
        auto *cells = window->translation->table_view;
        for (int column = 0; column < sent.size(); ++column) QCOMPARE(cells->item(0, column)->text(), "T:" + sent[column]);
        QCOMPARE(cells->item(0, 4)->text(), QString("hr@abc.com"));
    }

    void theTranslatedTableKeepsItsShapeAndCopiesWhole() {
        config_->set_ocr_result_view("table");
        const text_table::Table source{4, 2, {{0, 0, 1, 2, "Title"}, {1, 0, 1, 1, "Pear"}, {1, 1, 1, 1, "USD 12.50"},
                                              {2, 0, 1, 1, "Pear"}, {2, 1, 1, 1, "mail@example.org"},
                                              {3, 0, 1, 1, QString::fromUtf8("2026年12月9日")}, {3, 1, 1, 1, "https://example.org"}}};
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked), source);
        QVERIFY(window);
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        // The title, and the pear once; the amount, address, date and link read alike in every language.
        QCOMPARE(asked->load(), 2);
        auto *cells = window->translation->table_view;
        QCOMPARE(cells->columnSpan(0, 0), 2);
        const QString expected = QString::fromUtf8("T:Title\t\nT:Pear\tUSD 12.50\nT:Pear\tmail@example.org\n2026年12月9日\thttps://example.org");
        QCOMPARE(text_table::table_tsv(cells->table()), expected);
        QCOMPARE(text_table::table_tsv(window->table_view->table()), text_table::table_tsv(source));
        // One selected cell copies the whole table, merged cells and all; Close after copying closes it.
        cells->setCurrentCell(1, 0);
        window->close_after_copy_switch->setChecked(true);
        window->translation->copy_button->click();
        QVERIFY(!window->isVisible());
        const auto *mime = QApplication::clipboard()->mimeData();
        QCOMPARE(mime->text(), expected);
        QVERIFY(mime->html().contains("colspan=\"2\""));
    }

    void theTranslationSaysWhatItCouldNotDo() {
        // One cell fails: it stays greyed and the pane says why.
        config_->set_ocr_result_view("table");
        auto *window = translatable_window([] {
            return scripted_service([](const QString &text) {
                if (text == "a") return TranslationResult::failure(TranslationErrorCode::UNKNOWN, "no reply");
                return translated_as("T:" + text);
            });
        }, text_table::Table{1, 2, {{0, 0, 1, 1, "a"}, {0, 1, 1, 1, "b"}}});
        QVERIFY(window);
        QSignalSpy finished(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(finished.count(), 1);
        auto *cells = window->translation->table_view;
        QCOMPARE(cells->item(0, 0)->text(), QString("a"));
        QVERIFY(cells->item(0, 0)->data(Qt::ForegroundRole).isValid());
        QCOMPARE(cells->item(0, 1)->text(), QString("T:b"));
        QVERIFY(!window->translation->notice_label->isHidden());
        QVERIFY(window->translation->notice_label->text().contains("could not be translated"));
        window->close();
        config_->set_ocr_result_view("text");

        // Nothing came back at all.
        window = translatable_window([] { return scripted_service([](const QString &) { return TranslationResult::failure(TranslationErrorCode::AUTH_FAILED, "bad key"); }); });
        QVERIFY(window);
        QSignalSpy failed(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY(window->translation->notice_label->text().contains("bad key"));
        QCOMPARE(shown_paragraph(window->translation, 0), std::make_pair(QString("Hello world"), true));
        QVERIFY(!window->translation->copy_button->isEnabled());
        window->close();

        // Already in the target language.
        window = translatable_window([] { return scripted_service([](const QString &text) { return translated_as(text); }); });
        QVERIFY(window);
        QSignalSpy same(window->translation, &RecognitionTranslationView::finished);
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(same.count(), 1);
        QVERIFY(window->translation->notice_label->text().startsWith("Nothing to translate"));
    }

    void anEngineNotSetUpIsOfferedInsteadOfTurningOn() {
        auto *window = translatable_window([] { return unconfigured_service(); });
        QVERIFY(window);
        window->translate_switch->setChecked(true);
        QVERIFY(!window->translate_switch->isChecked());
        QVERIFY(window->translation->isHidden());
        StandardDialog *prompt = nullptr;
        QTRY_VERIFY((prompt = qobject_cast<StandardDialog *>(QApplication::activeModalWidget())));
        QCOMPARE(prompt->parentWidget(), window);
        prompt->close();
    }

    void theDividerDragsAndIsRemembered() {
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked));
        QVERIFY(window);
        window->translate_switch->setChecked(true);
        QApplication::processEvents();
        auto *splitter = window->result_splitter;
        const auto share = [splitter] {
            const auto sizes = splitter->sizes();
            return 100.0 * sizes[0] / (sizes[0] + sizes[1]);
        };
        QVERIFY(std::abs(share() - 50) <= 1);
        // A thin line in a handle wide enough to catch.
        auto *handle = splitter->handle(1);
        QVERIFY(handle->height() >= 5);
        const QPoint middle = handle->rect().center();
        QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, middle);
        QTest::mouseMove(handle, middle + QPoint(0, 60));
        QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, middle + QPoint(0, 60));
        const int dragged = config_->get_ocr_translation_split();
        QVERIFY2(dragged > 55, qPrintable(QString::number(dragged)));
        QVERIFY(std::abs(share() - dragged) <= 1);
        // The next window opens at that share.
        auto *next = translatable_window(prefixing(asked));
        QVERIFY(next);
        next->translate_switch->setChecked(true);
        QApplication::processEvents();
        const auto sizes = next->result_splitter->sizes();
        QVERIFY(std::abs(100.0 * sizes[0] / (sizes[0] + sizes[1]) - dragged) <= 1);
        // A double-click halves it again.
        QTest::mouseDClick(next->result_splitter->handle(1), Qt::LeftButton, Qt::NoModifier, next->result_splitter->handle(1)->rect().center());
        QCOMPARE(config_->get_ocr_translation_split(), 50);
        const auto halved = next->result_splitter->sizes();
        QVERIFY(std::abs(halved[0] - halved[1]) <= 1);
    }

    void besideWidensTheWindowOnlyAsFarAsItsControlsNeedAndKeepsItOnScreen() {
        config_->set_ocr_show_original(false);
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);
        window->translate_switch->setChecked(true);
        QApplication::processEvents();
        const int width = window->width();
        // Controls 30 wider than the window holds side by side, with the window against the screen's right edge.
        auto *result_column = window->result_splitter->widget(0);
        window->translation->setMinimumWidth(width - result_column->minimumSizeHint().width() - window->result_splitter->handleWidth() - 2 + 30);
        const QRect available = window->screen()->availableGeometry();
        window->move(available.right() + 1 - window->frameGeometry().width(), window->y());
        QApplication::processEvents();
        window->translation->beside_button->click();
        QApplication::processEvents();
        QCOMPARE(window->width(), width + 30);
        QVERIFY(window->geometry().right() <= available.right());
        // Below again, it keeps that width.
        window->translation->below_button->click();
        QApplication::processEvents();
        QCOMPARE(window->width(), width + 30);
    }

    void theTranslationMovesBesideTheResultAndBack() {
        const auto asked = std::make_shared<std::atomic_int>(0);
        auto *window = translatable_window(prefixing(asked));
        QVERIFY(window);
        window->translate_switch->setChecked(true);
        QApplication::processEvents();
        auto *splitter = window->result_splitter;
        QCOMPARE(splitter->orientation(), Qt::Vertical);
        const QSize size = window->size();
        const auto bottom = [](QWidget *in, const char *name) {
            auto *row = in->findChild<QFrame *>(name);
            return row->mapTo(in, QPoint(0, row->height())).y();
        };
        const auto share = [splitter] {
            const auto sizes = splitter->sizes();
            return 100.0 * sizes[0] / (sizes[0] + sizes[1]);
        };
        window->translation->beside_button->click();
        QApplication::processEvents();
        QVERIFY(config_->get_ocr_translation_beside());
        QCOMPARE(splitter->orientation(), Qt::Horizontal);
        QCOMPARE(window->size(), size);
        // Side by side at the remembered share; the translation's header ends with the toolbar.
        QVERIFY(std::abs(share() - 50) <= 1);
        QCOMPARE(bottom(window, "translationHeader"), bottom(window, "recognitionToolbar"));
        QCOMPARE(window->translation->text_edit->mapTo(window, QPoint()).y(), window->text_edit->mapTo(window, QPoint()).y());
        // Picking the place it already has changes nothing.
        window->translation->beside_button->click();
        QCOMPARE(splitter->orientation(), Qt::Horizontal);
        // The next window opens with it beside.
        auto *next = translatable_window(prefixing(asked));
        QVERIFY(next);
        QCOMPARE(next->result_splitter->orientation(), Qt::Horizontal);
        QVERIFY(next->translation->beside());
        next->translate_switch->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(bottom(next, "translationHeader"), bottom(next, "recognitionToolbar"));
        next->translation->below_button->click();
        QApplication::processEvents();
        QVERIFY(!config_->get_ocr_translation_beside());
        QCOMPARE(next->result_splitter->orientation(), Qt::Vertical);
        QVERIFY(!next->translation->beside());
        const auto sizes = next->result_splitter->sizes();
        QVERIFY(std::abs(100.0 * sizes[0] / (sizes[0] + sizes[1]) - 50) <= 1);
    }

    void theOriginalImageSplitsTheWindowWithoutResizingIt() {
        for (const int percent : {100, 150}) {
            get_dialog_scale().set_percent(percent);
            const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
            config_->set_ocr_show_original(true);
            auto *window = new TextRecognitionWindow(plain_image());
            const int available = window->screen()->availableGeometry().width();
            // Opens wide enough for both sides; a screen narrower than the window's minimum gets the minimum.
            const int wide = dialog_scaled(OriginalImageView::WIDTH) + window->splitter->handleWidth() + dialog_scaled(TextRecognitionWindow::RESULT_WIDTH_BESIDE_IMAGE);
            QCOMPARE(window->width(), std::max(std::min(wide, available), window->minimumSizeHint().width()));
            window->resize(std::min(available, dialog_scaled(1100)), window->height());
            window->show();
            QApplication::processEvents();
            const int width = window->width();
            window->original_switch->setChecked(false);
            QVERIFY(!config_->get_ocr_show_original());
            QVERIFY(window->original_view->isHidden());
            QCOMPARE(window->width(), width);
            window->original_switch->setChecked(true);
            QVERIFY(window->original_view->isVisible());
            QCOMPARE(window->width(), width);
            // As wide as it opens, or what the result side's minimum leaves on a narrow screen.
            const int room = window->splitter->width() - window->splitter->handleWidth() - window->splitter->widget(1)->minimumSizeHint().width();
            QCOMPARE(window->splitter->sizes().value(0), std::min(dialog_scaled(OriginalImageView::WIDTH), room));
            delete window;
            // Off, the next window opens at the usual width.
            config_->set_ocr_show_original(false);
            TextRecognitionWindow narrow(plain_image());
            QCOMPARE(narrow.width(), std::min(dialog_scaled(TextRecognitionWindow::WIDTH), available));
            QVERIFY(narrow.original_view->isHidden());
        }
        // No image, no switch.
        TextRecognitionWindow bare{QImage()};
        QVERIFY(!bare.original_switch);
        QVERIFY(!bare.original_view);
    }

    void theWindowOpensAtTheSizeLastDragged() {
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        config_->set_ocr_show_original(false);
        const int available_width = QApplication::primaryScreen()->availableGeometry().width();
        const int available_height = QApplication::primaryScreen()->availableGeometry().height();
        {
            TextRecognitionWindow window(plain_image());
            QCOMPARE(window.size(), QSize(std::min(dialog_scaled(TextRecognitionWindow::WIDTH), available_width), std::min(dialog_scaled(TextRecognitionWindow::HEIGHT), available_height)));
        }
        // Kept before window scaling: 125% opens it a quarter larger.
        config_->set_ocr_result_size("620,470");
        for (const int percent : {100, 125}) {
            get_dialog_scale().set_percent(percent);
            TextRecognitionWindow window(plain_image());
            QCOMPARE(window.size(), QSize(std::min(dialog_scaled(620), available_width), std::min(dialog_scaled(470), available_height)));
        }
        get_dialog_scale().set_percent(100);
        // A screen too small for it gets the screen; a value that is no size is ignored.
        config_->set_ocr_result_size("9000,9000");
        {
            TextRecognitionWindow window(plain_image());
            QCOMPARE(window.size(), QSize(available_width, available_height));
        }
        config_->set_ocr_result_size("wide");
        {
            TextRecognitionWindow window(plain_image());
            QCOMPARE(window.size(), QSize(std::min(dialog_scaled(TextRecognitionWindow::WIDTH), available_width), std::min(dialog_scaled(TextRecognitionWindow::HEIGHT), available_height)));
        }
        // With the original image beside the result it has a size of its own.
        config_->set_ocr_result_size("620,470");
        config_->set_ocr_show_original(true);
        {
            TextRecognitionWindow window(plain_image());
            QVERIFY(window.original_switch->isChecked());
            QCOMPARE(window.height(), std::min(dialog_scaled(TextRecognitionWindow::HEIGHT), available_height));
        }
        config_->set_ocr_result_size_with_original("780,450");
        {
            TextRecognitionWindow window(plain_image());
            QCOMPARE(window.height(), 450);
            QCOMPARE(window.width(), std::max(std::min(780, available_width), window.minimumSizeHint().width()));
        }
    }

#ifdef Q_OS_WIN
    void draggingAnEdgeKeepsTheSize() {
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        config_->set_ocr_show_original(false);
        NativeMessages window(plain_image());
        QVERIFY(window.internalWinId());
        // A move or a snap ends the same way but never drags an edge.
        window.resize(dialog_scaled(700), dialog_scaled(500));
        window.post(WM_EXITSIZEMOVE);
        QVERIFY(config_->get_ocr_result_size().isEmpty());
        window.post(WM_SIZING);
        window.post(WM_EXITSIZEMOVE);
        QCOMPARE(config_->get_ocr_result_size(), QString("700,500"));
        // Each drag counts once.
        config_->set_ocr_result_size("");
        window.post(WM_EXITSIZEMOVE);
        QVERIFY(config_->get_ocr_result_size().isEmpty());
        // Kept before window scaling.
        get_dialog_scale().set_percent(125);
        window.resize(dialog_scaled(720), dialog_scaled(520));
        window.post(WM_SIZING);
        window.post(WM_EXITSIZEMOVE);
        QCOMPARE(config_->get_ocr_result_size(), QString("720,520"));
        get_dialog_scale().set_percent(100);
        // Another window's messages are not this one's.
        config_->set_ocr_result_size("");
        window.post(WM_SIZING, 1);
        window.post(WM_EXITSIZEMOVE, 1);
        window.post(WM_EXITSIZEMOVE);
        QVERIFY(config_->get_ocr_result_size().isEmpty());
        // With the original image beside the result the size goes to its own entry.
        window.original_switch->setChecked(true);
        window.resize(dialog_scaled(1000), dialog_scaled(540));
        window.post(WM_SIZING);
        window.post(WM_EXITSIZEMOVE);
        QCOMPARE(config_->get_ocr_result_size_with_original(), QString("1000,540"));
        QVERIFY(config_->get_ocr_result_size().isEmpty());
        // A maximized window's size is the screen's, not the user's.
        config_->set_ocr_result_size_with_original("");
        window.setWindowState(Qt::WindowMaximized);
        window.post(WM_SIZING);
        window.post(WM_EXITSIZEMOVE);
        QVERIFY(config_->get_ocr_result_size_with_original().isEmpty());
    }
#endif

    void ordinaryOcrNeverOffersFormulaEvenWhenInstalled() {
        QTemporaryDir models;
        const auto restore = qScopeGuard([] {
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
        });
        install_formula_fixture(models.path());
        auto *window = show_text_recognition(blank_image());
        QTRY_VERIFY(!window->status_label->text().startsWith("Recognizing"));
        QVERIFY(window->view_switch->isHidden());
        window->on_recognized(SMALL_LINES, {}, {});
        QVERIFY(window->view_switch->isHidden());
        window->on_recognized(SMALL_LINES, {}, small_table());
        QVERIFY(!window->view_switch->isHidden());
        QVERIFY(!window->view_switch->itemText("table").isEmpty());
        QVERIFY(window->view_switch->itemText("formula").isEmpty());
        window->view_switch->setCurrentItem("formula");
        QVERIFY(!window->formula_edit);
    }

    void formulaStartsAloneAndPreservesEditsAcrossViews() {
        QTemporaryDir models;
        const auto restore = qScopeGuard([] {
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
        });
        install_formula_fixture(models.path());
        std::atomic_int calls{};
        FormulaRecognizer worker(nullptr, 5000, [&] {
            return [&](const QImage &image, const std::atomic_bool &) -> QString {
                ++calls;
                return image == plain_image() ? QStringLiteral("x^{2}") : QString();
            };
        });
        set_formula_recognizer_for_test(&worker);
        config_->set_ocr_result_view("table");
        auto *window = show_text_recognition(plain_image(), {}, TextRecognitionWindow::Mode::Formula);
        auto asked = std::make_shared<std::atomic_int>(0);
        const auto hold = std::make_shared<std::atomic_bool>(true);
        const auto release = qScopeGuard([hold] { *hold = false; });
        window->translation->make_service = [asked, hold] {
            return scripted_service([asked, hold](const QString &text) {
                ++*asked;
                while (*hold) QThread::msleep(5);
                return translated_as("T:" + text);
            });
        };
        QVERIFY(window->showing_formula());
        QVERIFY(!window->copy_button->isEnabled() && !window->export_button->isEnabled());
        QVERIFY(window->translate_switch->isHidden() && window->layout_button->isHidden());
        QCOMPARE(window->view_switch->currentItem(), QString("formula"));
        QCOMPARE(config_->get_ocr_result_view(), QString("table"));
        window->view_switch->setCurrentItem("text");
        QVERIFY(!window->copy_button->isEnabled());
        QTRY_VERIFY(!worker.busy() && !window->status_label->text().startsWith("Recognizing"));
        QVERIFY(!window->showing_formula() && !window->copy_button->isEnabled());
        const auto result = two_line_result();
        window->on_recognized(group_ocr_lines(result), {}, small_table(), result);
        QCOMPARE(window->view_switch->currentItem(), QString("text"));
        QVERIFY(window->export_button->isEnabled());
        window->text_edit->insertPlainText("edit");
        const auto edited = window->text_edit->toPlainText();
        window->view_switch->setCurrentItem("table");
        window->table_view->setCurrentCell(1, 0);
        window->table_view->delete_selected_rows();
        window->view_switch->setCurrentItem("formula");
        QCOMPARE(window->formula_edit->toPlainText(), QString("x^{2}"));
        window->view_switch->setCurrentItem("table");
        QCOMPARE(window->table_view->rowCount(), 1);
        QCOMPARE(window->status_label->text(), QString("1 rows × 2 columns"));
        window->view_switch->setCurrentItem("formula");
        window->formula_edit->moveCursor(QTextCursor::End);
        window->formula_edit->insertPlainText("+y");
        window->view_switch->setCurrentItem("text");
        QCOMPARE(window->text_edit->toPlainText(), edited);
        QVERIFY(window->layout_button->isVisible());
        window->translate_switch->setChecked(true);
        QTRY_COMPARE(asked->load(), 1);
        window->view_switch->setCurrentItem("formula");
        QVERIFY(window->translation->isHidden() && window->translation->busy_with(false));
        window->view_switch->setCurrentItem("text");
        *hold = false;
        QTRY_VERIFY(window->translation->translated(false));
        QCOMPARE(asked->load(), 1);
        window->view_switch->setCurrentItem("formula");
        QVERIFY(window->translation->isHidden());
        QCOMPARE(window->formula_edit->toPlainText(), QString("x^{2}+y"));
        QVERIFY(!window->export_button->isEnabled());
        window->formula_edit->undo();
        QCOMPARE(window->formula_edit->toPlainText(), QString("x^{2}"));
        window->view_switch->setCurrentItem("text");
        QVERIFY(!window->translation->isHidden());
        QCOMPARE(asked->load(), 1);
        window->view_switch->setCurrentItem("formula");
        QCOMPARE(calls.load(), 1);
        window->formula_edit->setPlainText("one two");
        window->formula_edit->moveCursor(QTextCursor::Start);
        window->formula_edit->moveCursor(QTextCursor::EndOfWord, QTextCursor::KeepAnchor);
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("one"));
        config_->set_ocr_copy_on_close(true);
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString("one two"));
    }

    void formulaSurvivesNoTextAndOnlyItsOwnWindowCanCancelIt() {
        QTemporaryDir models;
        const auto restore = qScopeGuard([] {
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
        });
        install_formula_fixture(models.path());
        std::atomic_int calls{};
        FormulaRecognizer worker(nullptr, 10000, [&] {
            return [&](const QImage &, const std::atomic_bool &cancelled) -> QString {
                if (++calls == 1) return {};
                while (!cancelled.load()) QThread::msleep(2);
                return "stale";
            };
        });
        set_formula_recognizer_for_test(&worker);
        auto *first = show_text_recognition(blank_image(), {}, TextRecognitionWindow::Mode::Formula);
        QVERIFY(!first->view_switch->isHidden());
        QVERIFY(first->view_switch->itemText("table").isEmpty());
        QTRY_VERIFY(!worker.busy());
        const bool runtime = ppocr_runtime_supported(ppocr_models::runtime_path());
        QVERIFY(first->status_label->text().contains(runtime ? "failed" : "ONNX Runtime"));
        QVERIFY(!first->copy_button->isEnabled());
        first->view_switch->setCurrentItem("text");
        QTRY_VERIFY(first->status_label->text().contains("No PP-OCR model"));
        first->view_switch->setCurrentItem("formula");
        QTRY_COMPARE(calls.load(), 2);
        auto *second = show_text_recognition(blank_image(), {}, TextRecognitionWindow::Mode::Formula);
        QVERIFY(second->status_label->text().contains("busy"));
        config_->set_ocr_copy_on_close(true);
        QApplication::clipboard()->setText("keep");
        second->close();
        QVERIFY(worker.busy());
        first->close();
        QTRY_VERIFY(!worker.working());
        QCOMPARE(QApplication::clipboard()->text(), QString("keep"));
    }

    void formulaDirectCopyDoesNotOverwriteANewerCopy() {
        std::atomic_int calls{};
        FormulaRecognizer worker(nullptr, 5000, [&] {
            return [&](const QImage &, const std::atomic_bool &cancelled) -> QString {
                if (++calls == 1) return "x^{2}";
                while (!cancelled.load()) QThread::msleep(2);
                return "stale";
            };
        });
        set_formula_recognizer_for_test(&worker);
        auto *clipboard = QApplication::clipboard();
        clipboard->setText("before");
        recognize_formula_image(plain_image(), true);
        QTRY_COMPARE(clipboard->text(), QString("x^{2}"));
        for (auto *widget : QApplication::topLevelWidgets()) QVERIFY(!qobject_cast<TextRecognitionWindow *>(widget));
        recognize_formula_image(plain_image(), true);
        QTRY_COMPARE(calls.load(), 2);
        clipboard->setText("keep");
        QTRY_VERIFY(!worker.working());
        QCOMPARE(clipboard->text(), QString("keep"));
    }

    void realFormulaModelRecognizesTheOriginalOnce() {
        const auto root = qEnvironmentVariable("JIETUBA_FORMULA_MODELS");
        if (root.isEmpty()) QSKIP("no local formula model");
        ppocr_models::set_models_root_for_test(root);
        const auto restore = qScopeGuard([] { ppocr_models::set_models_root_for_test({}); });
        QVERIFY(ppocr_models::formula_installed());
        QVERIFY(check_formula_model(nullptr));
        recognize_formula_image(text_image("1 + 2 = 3"), false);
        TextRecognitionWindow *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *result = qobject_cast<TextRecognitionWindow *>(widget); result && result->isVisible()) window = result;
        QVERIFY(window && window->showing_formula());
        QVERIFY(!check_formula_model(nullptr));
        QTRY_VERIFY_WITH_TIMEOUT(window->copy_button->isEnabled(), 30000);
        QCOMPARE(window->formula_edit->toPlainText().remove(' '), QString("1+2=3"));
        QVERIFY(check_formula_model(nullptr));
        window->formula_edit->setPlainText("edited");
        window->view_switch->setCurrentItem("text");
        window->view_switch->setCurrentItem("formula");
        QCOMPARE(window->formula_edit->toPlainText(), QString("edited"));
        window->close_after_copy_switch->setChecked(true);
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("edited"));
        QVERIFY(!window->isVisible());
    }

    void textOnlyResultsShowNoTableSwitch() {
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        // The blank image's own result arrives first.
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, {});
        QVERIFY(window->view_switch->isHidden());
        QVERIFY(!window->showing_table());
        QCOMPARE(window->text_edit->toPlainText(), QString("Name Qty\nPear 7"));
    }

    void aTableAddsTheSwitchAndTheChosenViewOpensNextTime() {
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, small_table());
        QVERIFY(!window->view_switch->isHidden());
        // Text first until the table view is chosen.
        QVERIFY(!window->showing_table());
        QVERIFY(window->status_label->text().startsWith("Recognized"));
        window->view_switch->setCurrentItem("table");
        QVERIFY(window->showing_table());
        QCOMPARE(config_->get_ocr_result_view(), QString("table"));
        QCOMPARE(window->status_label->text(), QString("2 rows × 2 columns"));
        window->copy_button->click();
        const auto *mime = QApplication::clipboard()->mimeData();
        QCOMPARE(mime->text(), QString("Name\tQty\nPear\t7"));
        QVERIFY(mime->html().contains("<table"));
        // Deleting a row updates the count.
        window->table_view->setCurrentCell(1, 0);
        window->table_view->delete_selected_rows();
        QCOMPARE(window->status_label->text(), QString("1 rows × 2 columns"));
        window->view_switch->setCurrentItem("text");
        QCOMPARE(config_->get_ocr_result_view(), QString("text"));
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("Name Qty\nPear 7"));
        window->view_switch->setCurrentItem("table");
        window->close();

        auto *next = new TextRecognitionWindow(blank_image());
        next->setAttribute(Qt::WA_DeleteOnClose);
        QTRY_VERIFY_WITH_TIMEOUT(!next->status_label->text().startsWith("Recognizing"), 30000);
        next->on_recognized(SMALL_LINES, {}, small_table());
        QVERIFY(next->showing_table());
        // Choosing a view only by opening does not change the setting.
        QCOMPARE(config_->get_ocr_result_view(), QString("table"));
    }

    void copyOnCloseTakesTheTableShowing() {
        config_->set_ocr_copy_on_close(true);
        config_->set_ocr_result_view("table");
        auto *window = new TextRecognitionWindow(blank_image());
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, small_table());
        QApplication::clipboard()->setText("before");
        window->close();
        QCOMPARE(QApplication::clipboard()->text(), QString("Name\tQty\nPear\t7"));
        delete window;
    }

    void layoutOptionsReachTheCellsAndUndo() {
        config_->set_ocr_result_view("table");
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        const auto cjk = QString::fromUtf8("汉 字");
        window->on_recognized({{cjk + " 7", 0, 100, 0, 20}, {"a b", 0, 100, 30, 50}}, {}, {2, 2, {{0, 0, 1, 1, cjk}, {0, 1, 1, 1, "7"}, {1, 0, 1, 1, "a"}, {1, 1, 1, 1, "b"}}});
        QVERIFY(window->showing_table());
        // Line breaks do not apply to cells.
        inspect_next_menu([](QMenu *menu) {
            for (auto *action : menu->actions())
                if (action->text() == "Auto" || action->text() == "Keep every line") QVERIFY(!action->isEnabled());
        });
        window->layout_button->click();
        choose_from_next_menu("Remove spaces");
        window->layout_button->click();
        QCOMPARE(text_table::cell_at(window->table_view->table(), 0, 0)->text, QString::fromUtf8("汉字"));
        window->table_view->undo_stack()->undo();
        QCOMPARE(text_table::cell_at(window->table_view->table(), 0, 0)->text, cjk);
    }

    void aWideTableWidensTheWindowOnce() {
        config_->set_ocr_result_view("table");
        config_->set_ocr_show_original(false);
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        // Narrower than the default, which already takes most of the offscreen screen.
        window->resize(dialog_scaled(500), window->height());
        const int before = window->width();
        text_table::Table wide{1, 12, {}};
        for (int c = 0; c < 12; ++c) wide.cells.append({0, c, 1, 1, "A rather long cell text"});
        wide.rows = 2;
        for (int c = 0; c < 12; ++c) wide.cells.append({1, c, 1, 1, "x"});
        window->on_recognized(SMALL_LINES, {}, wide);
        QVERIFY(window->showing_table());
        QVERIFY(window->width() > before);
        QVERIFY(window->width() <= window->screen()->availableGeometry().width() * 0.8 + 1);
        QVERIFY(window->screen()->availableGeometry().contains(window->geometry().topLeft()));
    }

    void theGridLeavesTheOuterEdgeToTheCard() {
        config_->set_ocr_result_view("table");
        auto *window = new TextRecognitionWindow(blank_image());
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, small_table());
        QApplication::processEvents();
        auto *view = window->table_view;
        // Narrower than the card, the columns widen to fill it.
        int columns = 0;
        for (int c = 0; c < view->columnCount(); ++c) columns += view->columnWidth(c);
        QCOMPARE(columns, view->viewport()->width());
        QImage shot = view->viewport()->grab().toImage();
        int beside = view->columnViewportPosition(1) - 3;
        const int middle = view->rowHeight(0) / 2;
        QVERIFY(shot.pixelColor(beside + 2, middle).alpha() > 0);
        // The rows end above the card's bottom, so the last one closes the table.
        QVERIFY(shot.pixelColor(beside, view->rowViewportPosition(1) + view->rowHeight(1) - 1).alpha() > 0);
        // The card's border is the edge after the last column.
        QCOMPARE(shot.pixelColor(shot.width() - 1, middle).alpha(), 0);
        // Scrolled to the end, the last row sits on the border and draws no line of its own.
        text_table::Table tall{30, 2, {}};
        for (int r = 0; r < 30; ++r) tall.cells << text_table::Cell{r, 0, 1, 1, "a"} << text_table::Cell{r, 1, 1, 1, "b"};
        view->set_table(tall, false);
        QApplication::processEvents();
        view->scrollToBottom();
        QApplication::processEvents();
        shot = view->viewport()->grab().toImage();
        beside = view->columnViewportPosition(1) - 3;
        QCOMPARE(shot.pixelColor(beside, shot.height() - 1).alpha(), 0);
    }

    void closeAfterCopyClosesTheWindowOnCopy() {
        auto *window = new TextRecognitionWindow(blank_image());
        QPointer<TextRecognitionWindow> alive = window;
        window->show();
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, {});
        QVERIFY(!window->close_after_copy_switch->isChecked());
        window->close_after_copy_switch->setChecked(true);
        QVERIFY(config_->get_ocr_close_after_copy());
        // With copy-on-close as well, the clipboard is still written once.
        config_->set_ocr_copy_on_close(true);
        QApplication::clipboard()->setText("before");
        QSignalSpy changes(QApplication::clipboard(), &QClipboard::dataChanged);
        window->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("Name Qty\nPear 7"));
        QCOMPARE(changes.count(), 1);
        QVERIFY(!window->isVisible());
        QTRY_VERIFY(alive.isNull());
        // The next window keeps the enabled preference.
        TextRecognitionWindow next(blank_image());
        QVERIFY(next.close_after_copy_switch->isChecked());
    }

    void copyingKeepsTheIconVisibleAndRestartsTheFeedback() {
        const auto theme = get_ui_theme()->mode();
        const auto restore = qScopeGuard([theme] { get_ui_theme()->set_mode(ui_theme_mode_value(theme), false); });
        auto *window = new TextRecognitionWindow(blank_image());
        window->show();
        QTRY_VERIFY_WITH_TIMEOUT(!window->status_label->text().startsWith("Recognizing"), 30000);
        window->on_recognized(SMALL_LINES, {}, {});
        auto *button = window->copy_button;
        const auto button_size = button->size();
        const auto has_ink = [](const QImage &image, const QColor &ink) {
            int count = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const auto pixel = image.pixelColor(x, y);
                    if (pixel.alpha() > 180 && std::abs(pixel.red() - ink.red()) < 48 && std::abs(pixel.green() - ink.green()) < 48 &&
                        std::abs(pixel.blue() - ink.blue()) < 48)
                        ++count;
                }
            return count >= 4;
        };
        const auto verify_icon = [&] {
            const int side = widget_scaled(button, 14);
            const auto icon_rect = QRect(widget_scaled(button, 8) + 1, (button->height() - side) / 2, side, side);
            return has_ink(button->grab().toImage().copy(icon_rect), css_color(ui_tokens(button).fg));
        };
        for (const char *mode : {"light", "dark"}) {
            get_ui_theme()->set_mode(mode, false);
            QVERIFY(verify_icon());
            QTest::mousePress(button, Qt::LeftButton);
            QVERIFY(verify_icon());
            QTest::mouseRelease(button, Qt::LeftButton);
            QCOMPARE(button->text(), QString("Copied"));
            QCOMPARE(button->size(), button_size);
            QVERIFY(verify_icon());
            const auto shots = qEnvironmentVariable("JIETUBA_OCR_BUTTON_SHOTS");
            if (!shots.isEmpty()) {
                QVERIFY(QDir().mkpath(shots));
                QVERIFY(button->grab().save(QDir(shots).filePath(QString("copy-%1.png").arg(mode))));
            }
        }
        QTest::qWait(800);
        button->click();
        QTest::qWait(900);
        QCOMPARE(button->text(), QString("Copied"));
        QTRY_COMPARE_WITH_TIMEOUT(button->text(), QString("Copy"), 2000);
        QVERIFY(verify_icon());
    }

    void aPinnedWindowKeepsAClearlyVisibleFill() {
        const auto theme = get_ui_theme()->mode();
        const auto restore = qScopeGuard([theme] { get_ui_theme()->set_mode(ui_theme_mode_value(theme), false); });
        TextRecognitionWindow window(blank_image());
        auto *button = window.pin_button;
        for (const char *mode : {"light", "dark"}) {
            get_ui_theme()->set_mode(mode, false);
            button->setChecked(false);
            const QPoint sample(widget_scaled(button, 10), button->height() / 2);
            const auto off = button->grab().toImage().pixelColor(sample);
            button->setChecked(true);
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(button, &leave);
            const auto on = button->grab().toImage().pixelColor(sample);
            QCOMPARE(on, css_color(ui_tokens(button).accent_strong));
            QVERIFY(on != off);
            const auto shots = qEnvironmentVariable("JIETUBA_OCR_BUTTON_SHOTS");
            if (!shots.isEmpty()) {
                QVERIFY(QDir().mkpath(shots));
                QVERIFY(button->grab().save(QDir(shots).filePath(QString("pin-on-%1.png").arg(mode))));
                button->setChecked(false);
                QVERIFY(button->grab().save(QDir(shots).filePath(QString("pin-off-%1.png").arg(mode))));
            }
        }
    }

    void theViewSwitchSitsInsideTheTitleBar() {
        TextRecognitionWindow window(blank_image());
        QVERIFY(window.view_switch->sizeHint().height() <= window.titleBar()->height() - 2 * dialog_scaled(3));
    }

    void aDrawnTableIsFoundAndCopiedDirectly() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        auto *window = show_text_recognition(table_image());
        QTRY_VERIFY_WITH_TIMEOUT(window->copy_button->isEnabled(), 30000);
        QVERIFY(!window->view_switch->isHidden());
        QCOMPARE(window->table_view->table().rows, 3);
        QCOMPARE(window->table_view->table().columns, 3);
        window->close();
        // Copying directly takes the table when the table view was chosen last.
        config_->set_ocr_result_view("table");
        QApplication::clipboard()->setText("before");
        QVERIFY(copy_text_recognition(table_image()));
        QTRY_VERIFY_WITH_TIMEOUT(QApplication::clipboard()->mimeData()->html().contains("<table"), 30000);
        QVERIFY(QApplication::clipboard()->text().contains('\t'));
    }

    void theResultWindowFitsEveryLanguage() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        config_->set_ocr_result_view("table");
        // The longest language name, on the translation's language button.
        config_->set_translation_target_lang("UK");
        text_table::Table table{12, 2, {}};
        // Long numbers, for the longest selection summary.
        for (int r = 0; r < 12; ++r) table.cells << text_table::Cell{r, 0, 1, 1, "a"} << text_table::Cell{r, 1, 1, 1, "1,234,567.89"};
        // A four-digit count, as a page of text gives.
        const QVector<OcrTextLine> long_text = {{QString(1234, 'a'), 0, 100, 0, 20}};
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                auto *window = new TextRecognitionWindow(blank_image());
                QTRY_VERIFY_WITH_TIMEOUT(window->status_label->text() != i18n_tr("Recognizing...", "TextRecognitionWindow"), 30000);
                window->on_recognized(long_text, {}, table);
                // On, so the translation's language button is measured too.
                window->translation->make_service = [] { return scripted_service([](const QString &text) { return translated_as(text); }); };
                window->translate_switch->setChecked(true);
                window->resize(dialog_scaled(TextRecognitionWindow::WIDTH), dialog_scaled(TextRecognitionWindow::HEIGHT));
                // The title bar follows the window in its resize event, which a hidden window only gets when shown.
                QResizeEvent resized(window->size(), QSize());
                QApplication::sendEvent(window, &resized);
                window->layout()->activate();
                auto *bar = qobject_cast<FluentTitleBar *>(window->titleBar());
                QCOMPARE(bar->width(), window->width());
                bar->hBoxLayout->activate();
                const QRect switch_rect(window->view_switch->mapTo(window, QPoint()), window->view_switch->size());
                QVERIFY2(std::abs(switch_rect.center().x() - window->rect().center().x()) <= 1,
                         qPrintable(QString("%1 at %2%: switch %3, window %4, title %5/%6, pin %7")
                                        .arg(code).arg(percent).arg(switch_rect.center().x()).arg(window->rect().center().x())
                                        .arg(bar->titleLabel->width()).arg(bar->titleLabel->sizeHint().width()).arg(window->pin_button->width())));
                QVERIFY(switch_rect.left() > bar->titleLabel->geometry().right());
                QVERIFY(switch_rect.right() < window->pin_button->geometry().left());
                // A wrapping label's size hint allows for wrapping; its text must still fit on one line.
                const auto needs = [](QWidget *part) {
                    const auto *label = qobject_cast<QLabel *>(part);
                    return label && label->wordWrap() ? label->fontMetrics().horizontalAdvance(label->text()) : part->sizeHint().width();
                };
                const auto context = [&](const QString &what, QWidget *part) {
                    return qPrintable(QString("%1 at %2%: %3 is %4 wide, needs %5").arg(code).arg(percent).arg(what).arg(part->width()).arg(needs(part)));
                };
                // Below with the image, as the window opens; beside, at the width it opens with, with and without the image.
                struct Arrangement {
                    bool beside, image;
                    int width;
                };
                const int plain = dialog_scaled(TextRecognitionWindow::WIDTH);
                const int with_image = dialog_scaled(OriginalImageView::WIDTH) + window->splitter->handleWidth() + dialog_scaled(TextRecognitionWindow::RESULT_WIDTH_BESIDE_IMAGE);
                for (const auto &[beside, image, width] : {Arrangement{false, true, plain}, Arrangement{true, false, plain}, Arrangement{true, true, with_image}}) {
                    (beside ? window->translation->beside_button : window->translation->below_button)->click();
                    window->resize(width, dialog_scaled(TextRecognitionWindow::HEIGHT));
                    QResizeEvent arranged(window->size(), QSize());
                    QApplication::sendEvent(window, &arranged);
                    window->original_switch->setChecked(image);
                    const QString arrangement = QString(beside ? "beside" : "below") + (image ? " with the image" : "");
                    for (const char *view : {"table", "text"}) {
                        // The text view's status is the character count.
                        window->view_switch->setCurrentItem(view);
                        if (window->showing_table()) {
                            window->table_view->selectAll();
                            window->table_view->set_zoom_percent(RecognizedTableView::MAX_ZOOM);
                            QVERIFY(window->status_label->text().contains("14,814,814.68") && window->status_label->text().endsWith("300%"));
                        }
                        // The table view widens the window once; a hidden window lays out only on its resize event.
                        QResizeEvent widened(window->size(), QSize());
                        QApplication::sendEvent(window, &widened);
                        window->layout()->activate();
                        window->findChild<QFrame *>("recognitionToolbar")->layout()->activate();
                        window->findChild<QFrame *>("recognitionFooter")->layout()->activate();
                        window->findChild<QFrame *>("translationHeader")->layout()->activate();
                        // Nothing holds the window wider than it opens, but for the widening once beside the result without the image.
                        QVERIFY2(window->layout()->minimumSize().width() <= (beside && !image ? width * 5 / 4 : width),
                                 qPrintable(QString("%1 at %2%, %3, in the %4 view: needs %5 of %6")
                                                .arg(code).arg(percent).arg(arrangement, view).arg(window->layout()->minimumSize().width()).arg(width)));
                        for (const auto &[what, part] : std::initializer_list<std::pair<QString, QWidget *>>{
                                 {"the view switch", window->view_switch}, {"the title", bar->titleLabel}, {"the status", window->status_label},
                                 {"the copy-directly switch", window->copy_directly_switch}, {"the close-after-copy switch", window->close_after_copy_switch},
                                 {"the layout button", window->layout_button}, {"the copy button", window->copy_button}, {"the export button", window->export_button},
                                 {"the original image switch", window->original_switch}, {"the translation switch", window->translate_switch},
                                 {"the target language", window->translation->language_button}, {"the translation's copy button", window->translation->copy_button}})
                            QVERIFY2(part->width() >= needs(part), context(arrangement + ": " + what, part));
                    }
                }
                // Export keeps its label at the widths the result side opens with, without and with the image.
                auto *row = window->findChild<QFrame *>("recognitionToolbar");
                for (const int opening : {TextRecognitionWindow::WIDTH, TextRecognitionWindow::RESULT_WIDTH_BESIDE_IMAGE}) {
                    // The window's edges take a pixel each.
                    row->resize(dialog_scaled(opening) - 2, row->height());
                    QResizeEvent placed(row->size(), QSize());
                    QApplication::sendEvent(row, &placed);
                    QVERIFY2(!window->export_button->icon_only() && window->export_button->width() >= window->export_button->labelled_width(),
                             qPrintable(QString("%1 at %2%: the row is %3 wide, Export %4 of %5").arg(code).arg(percent).arg(row->width())
                                            .arg(window->export_button->width()).arg(window->export_button->labelled_width())));
                }
                delete window;
            }
        }
    }

    // ---- Barcode results ----

    void everyCodeGetsACardAndOnlyWebLinksOpen() {
        auto *window = show_barcode_result(codes_image_);
        QVERIFY(window);
        QCOMPARE(window->cards.size(), size_t(4));
        QVERIFY(window->summary_label->text().contains("4"));
        for (auto *card : window->cards) QVERIFY(!card->open_button);
        window->cards[1]->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("CODE128-0042"));
        QCOMPARE(window->cards[1]->copy_button->text(), QString("Copied"));
        window->copy_single_check->setChecked(true);
        QVERIFY(config_->get_barcode_copy_single_enabled());
        config_->set_barcode_copy_single_enabled(false);
        QVERIFY(!window->copy_single_check->isChecked());
    }

    void pointingAtACodeHighlightsBothSides() {
        auto *window = show_barcode_result(codes_image_);
        window->resize(1000, 700);
        QApplication::processEvents();
        const auto codes = read_codes(codes_image_);
        auto *view = window->image_view;
        // Image pixels to the view: fitted, centred, never enlarged.
        const double scale = std::min({double(view->width()) / codes_image_.width(), double(view->height()) / codes_image_.height(), 1.0});
        const QPointF offset((view->width() - codes_image_.width() * scale) / 2, (view->height() - codes_image_.height() * scale) / 2);
        const auto centre = codes[2].outline.boundingRect().center() * scale + offset;
        QMouseEvent move(QEvent::MouseMove, centre, QPointF(view->mapToGlobal(centre.toPoint())), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view, &move);
        for (int i = 0; i < 4; ++i) QCOMPARE(window->cards[i]->property("active").toBool(), i == 2);
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(view, &leave);
        for (auto *card : window->cards) QVERIFY(!card->property("active").toBool());
        // Entering a card highlights it too.
        QEnterEvent enter(QPointF(5, 5), QPointF(5, 5), QPointF(5, 5));
        QApplication::sendEvent(window->cards[0], &enter);
        QVERIFY(window->cards[0]->property("active").toBool());
        // Painting with a highlighted code works at any size.
        QVERIFY(!view->grab().isNull());
    }

    void oneCodeIsCopiedWithoutAWindowWhenAsked() {
        const auto codes = read_codes(codes_image_);
        const auto single = codes_image_.copy(codes[1].outline.boundingRect().toAlignedRect().adjusted(-20, -20, 20, 20));
        QCOMPARE(read_codes(single).size(), size_t(1));
        QApplication::clipboard()->setText("before");
        QCOMPARE(show_barcode_result(single, true), nullptr);
        QCOMPARE(QApplication::clipboard()->text(), QString("CODE128-0042"));
        // Several codes, or none, still open the window.
        QVERIFY(show_barcode_result(codes_image_, true));
        auto *empty = show_barcode_result(blank_image(), true);
        QVERIFY(empty);
        QVERIFY(empty->cards.empty());
    }

    // The pre-decoded entry only shows the given codes; a blank image must not be decoded over them.
    void predecodedCodesShareTheWindowAndCopyPolicy() {
        const std::vector<DecodedCode> codes{{QString::fromUtf8("中文扫码结果"), "QR Code", {}}};
        QApplication::clipboard()->setText("before");
        auto *window = show_barcode_result(blank_image(), codes, false);
        QVERIFY(window);
        QCOMPARE(window->cards.size(), size_t(1));
        QCOMPARE(QApplication::clipboard()->text(), QString("before"));
        QCOMPARE(window->cards[0]->findChild<CodeText *>()->toPlainText(), codes[0].text);
        QCOMPARE(show_barcode_result(blank_image(), codes, true), nullptr);
        QCOMPARE(QApplication::clipboard()->text(), codes[0].text);
        auto *multiple = show_barcode_result(blank_image(), std::vector<DecodedCode>{codes[0], codes[0]}, true);
        QVERIFY(multiple);
        QCOMPARE(multiple->cards.size(), size_t(2));
        auto *empty = show_barcode_result(blank_image(), std::vector<DecodedCode>{}, true);
        QVERIFY(empty);
        QVERIFY(empty->cards.empty());
        QCOMPARE(QApplication::clipboard()->text(), codes[0].text);
    }

    void webLinksGetAnOpenButton() {
        // Only http(s) links with a host can be opened; the card decides from the text.
        DecodedCode link;
        link.text = "https://example.com/path";
        link.format_name = "QR Code";
        link.outline = QPolygonF(QRectF(10, 10, 50, 50));
        DecodedCode mail = link;
        mail.text = "mailto:someone@example.com";
        DecodedCode bare = link;
        bare.text = "example.com";
        BarcodeResultWindow window(codes_image_, {link, mail, bare});
        QVERIFY(window.cards[0]->open_button);
        QVERIFY(!window.cards[1]->open_button);
        QVERIFY(!window.cards[2]->open_button);
    }

    void theResultWindowsShareTheStandardCaption() {
        use_test_app_icon();
        DecodedCode code;
        code.text = "example.com";
        code.outline = QPolygonF(QRectF(10, 10, 50, 50));
        BarcodeResultWindow barcode(codes_image_, {code});
        VERIFY_STANDARD_CAPTION(barcode);
        TextRecognitionWindow text(blank_image());
        VERIFY_STANDARD_CAPTION(text);
    }

    // The window has no confirm button: Enter in the table neither switches the view nor closes anything.
    void enterInTheTableKeepsTheView() {
        TextRecognitionWindow window(plain_image());
        window.setAttribute(Qt::WA_DeleteOnClose, false);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY_WITH_TIMEOUT(!window.status_label->text().startsWith("Recognizing"), 30000);
        window.on_recognized(SMALL_LINES, {}, small_table());
        window.view_switch->setCurrentItem("table");
        QVERIFY(window.showing_table());
        window.table_view->setFocus();
        QTest::keyClick(window.table_view, Qt::Key_Return);
        QVERIFY(window.isVisible());
        QVERIFY(window.showing_table());
        window.close();
    }
};

QTEST_MAIN(ResultWindowTests)
#include "test_result_windows.moc"
