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
#endif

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
        QVERIFY2(QRegularExpression("^recognition_\\d{8}_\\d{6}\\.docx$").match(offer->name).hasMatch(), qPrintable(offer->name));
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

    void exportToAFileThatCannotBeWrittenSaysSo() {
        auto *window = translatable_window(prefixing(std::make_shared<std::atomic_int>(0)));
        QVERIFY(window);
        QVERIFY(!window->findChild<QDialog *>());
        QVERIFY(!window->export_to(result_export::Format::Docx, dir_.filePath("missing-folder/result.docx")));
        QVERIFY(window->findChild<QDialog *>());
        QVERIFY(!QFileInfo::exists(dir_.filePath("missing-folder")));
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
#endif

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
};

QTEST_MAIN(ResultWindowTests)
#include "test_result_windows.moc"
