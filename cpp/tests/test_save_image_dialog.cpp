#include "core/i18n.h"
#include "core/platform_utils.h"
#include "core/save.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/segmented.h"
#include "ui/save_image_dialog.h"
#include <array>
#include <QApplication>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <atomic>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QDir>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <QWheelEvent>

using namespace jietuba;

namespace {
SaveOptions quality_options(int quality) {
    SaveOptions options;
    options.quality = quality;
    return options;
}

// Gradients plus noise, so lossy formats change size with quality.
QImage noisy_image(int width = 320, int height = 200) {
    QImage image(width, height, QImage::Format_ARGB32);
    QRandomGenerator random(7);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            image.setPixel(x, y, qRgba((x * 255 / width + random.bounded(40)) & 0xFF, (y * 255 / height + random.bounded(40)) & 0xFF, random.bounded(256), 255));
    return image;
}

qint64 wait_encoded(SaveImageDialog &dialog) {
    QSignalSpy spy(&dialog, &SaveImageDialog::encode_finished);
    if (!spy.wait(30000)) return -2;
    // Later changes may still be queued; settle on the latest settings.
    while (spy.wait(SaveImageDialog::ENCODE_DELAY_MS + 300)) {}
    return dialog.encoded_bytes();
}

// Clicks the button with text in the next confirmation dialog that opens.
void answer_next_dialog(const QString &text) {
    QTimer::singleShot(0, [text] {
        for (auto *widget : QApplication::topLevelWidgets()) {
            auto *standard = qobject_cast<StandardDialog *>(widget);
            if (!standard || !standard->isVisible()) continue;
            for (auto *button : standard->button_box->buttons())
                if (button->text() == text) {
                    button->click();
                    return;
                }
        }
        answer_next_dialog(text);
    });
}

// Types names into the next tag name dialogs, one after another, and saves; an empty one cancels.
void answer_name_dialog(const QString &name, const QStringList &later = {}) {
    QTimer::singleShot(0, [name, later] {
        auto *dialog = qobject_cast<PathTagNameDialog *>(QApplication::activeModalWidget());
        if (!dialog || !dialog->isVisible()) return answer_name_dialog(name, later);
        if (!later.isEmpty()) answer_name_dialog(later.first(), later.mid(1));
        if (name.isEmpty()) return dialog->reject();
        dialog->name_edit->setText(name);
        dialog->save_button->click();
    });
}

// Calls action on the next save dialog once it runs.
void on_save_dialog(const std::function<void(SaveImageDialog *)> &action) {
    QTimer::singleShot(0, [action] {
        auto *dialog = qobject_cast<SaveImageDialog *>(QApplication::activeModalWidget());
        if (!dialog || !dialog->isVisible()) return on_save_dialog(action);
        action(dialog);
    });
}

// Saves the next tag name dialog as offered, reporting the selected suggestion.
void accept_name_dialog(QString *offered) {
    QTimer::singleShot(0, [offered] {
        auto *dialog = qobject_cast<PathTagNameDialog *>(QApplication::activeModalWidget());
        if (!dialog || !dialog->isVisible()) return accept_name_dialog(offered);
        *offered = dialog->name_edit->selectedText();
        dialog->save_button->click();
    });
}
}

class SaveImageDialogTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;

    void select_format(SaveImageDialog &dialog, const QString &format) {
        dialog.format_combo->setCurrentIndex(dialog.format_combo->findData(format));
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
    }

    void init() {
        settings_->clear();
        config_->set_screenshot_save_path(dir_.filePath("shots"));
    }

    void cleanup() {
        for (auto *widget : QApplication::topLevelWidgets()) widget->close();
    }

    void encodedBytesAreTheWrittenBytes() {
        const auto image = noisy_image();
        qint64 previous = 0;
        for (int quality : {30, 60, 90}) {
            const auto bytes = SaveService::encode_image(image, "JPG", quality_options(quality));
            QVERIFY(bytes.size() > previous);
            previous = bytes.size();
            const auto path = dir_.filePath(QString("q%1.jpg").arg(quality));
            QVERIFY(SaveService::save_qimage_to_path(image, path, "JPG", quality_options(quality)));
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), bytes);
        }
        QVERIFY(SaveService::encode_image(image, "WEBP", quality_options(30)).size() < SaveService::encode_image(image, "WEBP", quality_options(90)).size());
        // Lossless formats ignore the quality.
        QCOMPARE(SaveService::encode_image(image, "PNG", quality_options(10)), SaveService::encode_image(image, "PNG", quality_options(90)));
        QCOMPARE(SaveService::encode_image(image, "BMP", quality_options(10)), SaveService::encode_image(image, "BMP", quality_options(-1)));
        QVERIFY(SaveService::encode_image(image, "PDF", {}).startsWith("%PDF-"));
        const auto pdf = dir_.filePath("page.pdf");
        QVERIFY(SaveService::save_qimage_to_path(image, pdf, "PDF", {}));
        QCOMPARE(QFileInfo(pdf).size(), static_cast<qint64>(SaveService::encode_image(image, "PDF", {}).size()));
        QVERIFY(SaveService::encode_image(QImage(), "PNG", {}).isEmpty());
        // A JPG side is limited to 65535 pixels.
        QVERIFY(SaveService::encode_image(QImage(70000, 1, QImage::Format_RGB32), "JPG", {}).isEmpty());
    }

    // Expected values come from encode_image at each quality, searched here one by one.
    void encodeWithinFindsTheHighestQualityThatFits() {
        const auto image = noisy_image();
        for (const QString format : {"JPG", "WEBP"}) {
            std::vector<qint64> sizes(101);
            for (int quality = 1; quality <= 100; ++quality) sizes[quality] = SaveService::encode_image(image, format, quality_options(quality)).size();
            for (const int target : {20, 55, 90}) {
                const qint64 limit = sizes[target];
                // WebP sizes do not always grow with quality: the search may stop short of the best
                // fitting quality, but not before the run of fitting qualities from 1.
                int best = 1, run = 0;
                for (int quality = 1; quality <= 100; ++quality)
                    if (sizes[quality] <= limit) best = quality;
                while (run < 100 && sizes[run + 1] <= limit) ++run;
                const auto [quality, bytes] = SaveService::encode_within(image, format, limit, {});
                QVERIFY2(bytes.size() <= limit, qPrintable(format));
                QCOMPARE(bytes, SaveService::encode_image(image, format, quality_options(quality)));
                QVERIFY2(quality >= run && quality <= best, qPrintable(QString("%1: %2 not in [%3, %4]").arg(format).arg(quality).arg(run).arg(best)));
                if (format == "JPG") QCOMPARE(quality, best);
            }
            const auto [lowest, too_big] = SaveService::encode_within(image, format, 100, {});
            QCOMPARE(lowest, 1);
            QCOMPARE(too_big, SaveService::encode_image(image, format, quality_options(1)));
            QCOMPARE(SaveService::encode_within(image, format, sizes[100], {}).first, 100);
        }
    }

    void fileNameProblems() {
        QVERIFY(SaveImageDialog::file_name_problem("shot_1").isEmpty());
        QVERIFY(SaveImageDialog::file_name_problem(QString::fromUtf8("截图 1")).isEmpty());
        for (const char *bad : {"", "  ", "a:b", "a/b", "a?b", "a\"b", "end.", "end ", "CON", "com1", "nul.txt"})
            QVERIFY2(!SaveImageDialog::file_name_problem(bad).isEmpty(), bad);
    }

    // The options panel scrolls on a small screen: the wheel over any of its values never changes them.
    void theWheelOverTheOptionsChangesNothing() {
        SaveImageDialog dialog(noisy_image(), "shot", config_);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        select_format(dialog, "JPG");
        QApplication::processEvents();
        dialog.quality_slider->setValue(50);
        QSignalSpy quality(dialog.quality_slider, &QSlider::valueChanged);
        QSignalSpy width(dialog.width_spin, &QSpinBox::valueChanged);
        QSignalSpy limit(dialog.size_limit_spin, &QSpinBox::valueChanged);
        QSignalSpy format(dialog.format_combo, &QComboBox::currentIndexChanged);
        for (QWidget *control : std::initializer_list<QWidget *>{dialog.quality_slider, dialog.width_spin, dialog.size_limit_spin, dialog.format_combo}) {
            dialog.panel_scroll->ensureWidgetVisible(control);
            QApplication::processEvents();
            for (const int delta : {-120, 120})
                QTest::wheelEvent(dialog.windowHandle(), control->mapTo(&dialog, control->rect().center()), QPoint(0, delta));
        }
        QCOMPARE(quality.count() + width.count() + limit.count() + format.count(), 0);
    }

    // The window the dialog belongs to can close under it, as a capture closed with Esc: the
    // save is cancelled like a dismissed dialog.
    void aSaveWhoseWindowClosesIsCancelled() {
        QWidget kept;
        kept.show();
        on_save_dialog([](SaveImageDialog *dialog) { dialog->reject(); });
        QCOMPARE(SaveImageDialog::run(&kept, noisy_image(), "shot", config_).first, SaveImageDialog::Outcome::CANCELLED);
        auto *owner = new QWidget;
        owner->show();
        QPointer<QWidget> owner_alive(owner);
        on_save_dialog([owner](SaveImageDialog *) { owner->deleteLater(); });
        QCOMPARE(SaveImageDialog::run(owner, noisy_image(), "shot", config_).first, SaveImageDialog::Outcome::CANCELLED);
        QVERIFY(owner_alive.isNull());
    }

    // Enter settles the typed size and goes on to the next number; only Save, or Enter in the name, saves.
    void enterInANumberBoxGoesToTheNextInsteadOfSaving() {
        settings_->setValue("app/screenshot_format", "PNG");
        SaveImageDialog dialog(noisy_image(), "typed_size", config_);
        dialog.lock_button->setChecked(true);
        dialog.show();
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        const auto type = [](QSpinBox *spin, const QString &text, Qt::Key enter) {
            spin->selectAll();
            QTest::keyClicks(spin, text);
            QTest::keyClick(spin, enter);
        };
        dialog.width_spin->setFocus();
        type(dialog.width_spin, "160", Qt::Key_Return);
        QCOMPARE(dialog.target_size(), QSize(160, 100));
        QCOMPARE(QApplication::focusWidget(), dialog.height_spin);
        // The next value is ready to be typed over.
        QCOMPARE(dialog.height_spin->findChild<QLineEdit *>()->selectedText(), QString("100"));
        // The size limit is hidden for a lossless format, so the height is the last one.
        type(dialog.height_spin, "50", Qt::Key_Enter);
        QCOMPARE(dialog.target_size(), QSize(80, 50));
        QCOMPARE(QApplication::focusWidget(), dialog.height_spin);
        select_format(dialog, "JPG");
        QTest::keyClick(dialog.height_spin, Qt::Key_Return);
        QCOMPARE(QApplication::focusWidget(), dialog.size_limit_spin);
        type(dialog.size_limit_spin, "300", Qt::Key_Return);
        QCOMPARE(dialog.size_limit_spin->value(), 300);
        QCOMPARE(QApplication::focusWidget(), dialog.size_limit_spin);
        QVERIFY(dialog.isVisible());
        QVERIFY(dialog.saved_path().isEmpty());
        QVERIFY(!QFile::exists(dialog.target_path()));
        dialog.name_edit->setFocus();
        QTest::keyClick(dialog.name_edit, Qt::Key_Return);
        QTRY_VERIFY(!dialog.isVisible());
        QVERIFY(QFile::exists(dialog.saved_path()));
    }

    // The limit lives in the quality block, so lossless formats never show it.
    void sizeLimitPicksTheQualityAndIsRemembered() {
        const auto image = noisy_image();
        const auto chosen_by_hand = config_->get_save_dialog_quality();
        SaveImageDialog dialog(image, "shot", config_);
        QVERIFY(!dialog.size_limit_check->isChecked());
        select_format(dialog, "PNG");
        QVERIFY(dialog.quality_block->isHidden());
        QCOMPARE(dialog.size_limit_bytes(), qint64(0));
        select_format(dialog, "JPG");
        dialog.quality_slider->setValue(90);
        wait_encoded(dialog);
        const int kb = static_cast<int>(SaveService::encode_image(image, "JPG", quality_options(40)).size() / 1000);
        dialog.size_limit_spin->setValue(kb);
        dialog.size_limit_check->setChecked(true);
        QVERIFY(!dialog.quality_slider->isEnabled());
        QCOMPARE(dialog.size_limit_bytes(), qint64(kb) * 1000);
        const auto bytes = wait_encoded(dialog);
        QVERIFY(bytes > 0 && bytes <= qint64(kb) * 1000);
        const int fitted = dialog.current_quality();
        QVERIFY(fitted < 40);
        QCOMPARE(bytes, static_cast<qint64>(SaveService::encode_image(image, "JPG", quality_options(fitted)).size()));
        QVERIFY(dialog.size_limit_hint->isHidden());
        QVERIFY(config_->get_save_dialog_size_limited());
        QCOMPARE(config_->get_save_dialog_size_limit_kb(), qint64(kb));

        // Saving writes the fitted bytes and keeps the quality chosen by hand for later.
        dialog.directory_edit->setText(QDir::toNativeSeparators(dir_.filePath("limited")));
        dialog.save_button->click();
        QCOMPARE(QFileInfo(dir_.filePath("limited/shot.jpg")).size(), bytes);
        QCOMPARE(config_->get_save_dialog_quality(), chosen_by_hand);

        // The next dialog starts limited; a limit no quality meets says so.
        SaveImageDialog next(noisy_image(800, 600), "shot", config_);
        QVERIFY(next.size_limit_check->isChecked());
        next.size_limit_spin->setValue(SaveImageDialog::SIZE_LIMIT_KB_MIN);
        QVERIFY(wait_encoded(next) > SaveImageDialog::SIZE_LIMIT_KB_MIN * 1000);
        QCOMPARE(next.current_quality(), 1);
        QVERIFY(!next.size_limit_hint->isHidden());
        next.size_limit_check->setChecked(false);
        QVERIFY(next.size_limit_hint->isHidden());
        QVERIFY(next.quality_slider->isEnabled());
        QCOMPARE(next.size_limit_bytes(), qint64(0));
    }

    // Saving before the fitted encode is in still fits the limit.
    void saveRightAfterSettingALimitFits() {
        const auto image = noisy_image();
        config_->set_save_dialog_size_limited(true);
        config_->set_save_dialog_size_limit_kb(static_cast<int>(SaveService::encode_image(image, "JPG", quality_options(30)).size() / 1000));
        config_->set_save_dialog_format("JPG");
        SaveImageDialog dialog(image, "early", config_);
        dialog.directory_edit->setText(QDir::toNativeSeparators(dir_.filePath("early")));
        QVERIFY(dialog.encoded_bytes() < 0);
        dialog.save_button->click();
        QTRY_COMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        const auto size = QFileInfo(dir_.filePath("early/early.jpg")).size();
        QVERIFY(size > 0 && size <= dialog.size_limit_bytes());
    }

    // Only the option of the saved format is kept for next time, and nothing is when the window is cancelled.
    void thePageSizeIsRememberedOnSaving() {
        config_->set_png_compression("medium");
        config_->set_pdf_page_size("image");
        const auto choose = [](SaveImageDialog &dialog) {
            dialog.png_combo->setCurrentIndex(dialog.png_combo->findData("high"));
            dialog.pdf_combo->setCurrentIndex(dialog.pdf_combo->findData("a4_portrait"));
        };
        {
            SaveImageDialog dialog(noisy_image(), "page", config_);
            select_format(dialog, "PDF");
            choose(dialog);
            dialog.reject();
        }
        QCOMPARE(config_->get_pdf_page_size(), QString("image"));
        SaveImageDialog dialog(noisy_image(), "page", config_);
        select_format(dialog, "PDF");
        choose(dialog);
        SaveOptions portrait;
        portrait.pdf_page = SaveOptions::PdfPageSize::A4Portrait;
        const auto expected = static_cast<qint64>(SaveService::encode_image(noisy_image(), "PDF", portrait).size());
        QCOMPARE(wait_encoded(dialog), expected);
        dialog.directory_edit->setText(QDir::toNativeSeparators(dir_.filePath("remembered")));
        dialog.save_button->click();
        QTRY_COMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(QFileInfo(dir_.filePath("remembered/page.pdf")).size(), expected);
        QCOMPARE(config_->get_pdf_page_size(), QString("a4_portrait"));
        QCOMPARE(config_->get_png_compression(), QString("medium"));
    }

    void theChosenPngLevelIsSavedAndRemembered() {
        config_->set_png_compression("low");
        SaveImageDialog dialog(noisy_image(), "later", config_);
        select_format(dialog, "PNG");
        QCOMPARE(dialog.png_combo->currentData().toString(), QString("low"));
        const auto low = wait_encoded(dialog);
        dialog.png_combo->setCurrentIndex(dialog.png_combo->findData("high"));
        SaveOptions high;
        high.png = SaveOptions::PngCompression::High;
        const auto expected = static_cast<qint64>(SaveService::encode_image(noisy_image(), "PNG", high).size());
        QVERIFY(expected != low);
        const auto path = dir_.filePath("later/later.png");
        dialog.directory_edit->setText(QDir::toNativeSeparators(QFileInfo(path).absolutePath()));
        dialog.save_button->click();
        QTRY_COMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(QFileInfo(path).size(), expected);
        QCOMPARE(dialog.encoded_bytes(), expected);
        QCOMPARE(config_->get_png_compression(), QString("high"));
    }

    // Save pressed before the estimate is in waits for that encode, with the settings locked, and
    // writes its bytes instead of encoding again on the UI thread.
    void saveBeforeTheEstimateWaitsForIt() {
        SaveImageDialog dialog(noisy_image(), "waiting", config_);
        select_format(dialog, "PNG");
        const auto path = dir_.filePath("waiting/waiting.png");
        dialog.directory_edit->setText(QDir::toNativeSeparators(QFileInfo(path).absolutePath()));
        QVERIFY(dialog.encoded_bytes() < 0);
        dialog.save_button->click();
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(!dialog.format_combo->isEnabled());
        QVERIFY(!dialog.save_button->isEnabled());
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Rejected));
        QTRY_COMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        QVERIFY(dialog.encoded_bytes() > 0);
        QCOMPARE(QFileInfo(path).size(), dialog.encoded_bytes());
        QCOMPARE(QImage(path).size(), QSize(320, 200));
        QCOMPARE(QDir::fromNativeSeparators(dialog.saved_path()), path);
    }

    // The offscreen screen (800 high) is shorter than the panel at 200%. Row heights need real
    // fonts; theSizeLimitRowFitsEveryLanguage checks them on the desktop.
    void aShortScreenScrollsThePanelWithSaveStillInView() {
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        get_dialog_scale().set_percent(200);
        SaveImageDialog dialog(noisy_image(), "shot", config_);
        dialog.show();
        QApplication::processEvents();
        QVERIFY(dialog.height() <= dialog.screen()->availableGeometry().height());
        auto *bar = dialog.panel_scroll->verticalScrollBar();
        QVERIFY(bar->maximum() > 0);
        QVERIFY(!dialog.panel_scroll->isAncestorOf(dialog.save_button));
        QVERIFY(dialog.rect().contains(QRect(dialog.save_button->mapTo(&dialog, QPoint(0, 0)), dialog.save_button->size())));
        // Scrolling reaches the last row.
        auto *viewport = dialog.panel_scroll->viewport();
        auto *last = dialog.file_size_label;
        QVERIFY(!viewport->rect().contains(QRect(last->mapTo(viewport, QPoint(0, 0)), last->size())));
        bar->setValue(bar->maximum());
        QVERIFY(viewport->rect().contains(QRect(last->mapTo(viewport, QPoint(0, 0)), last->size())));
    }

    // Widths need real fonts, which the offscreen platform does not have.
    void theSizeLimitRowFitsEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        config_->set_save_dialog_format("JPG");
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *language : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                XmlTranslator translator;
                QVERIFY(translator.load_from_xml(QString(":/translations/app_%1.xml").arg(language)));
                QCoreApplication::installTranslator(&translator);
                SaveImageDialog dialog(noisy_image(), "shot", config_);
                QCoreApplication::removeTranslator(&translator);
                dialog.show();
                QApplication::processEvents();
                const QString where = QString("%1 at %2%").arg(language).arg(percent);
                // The warning appears on a dialog already shown, at its smallest height.
                dialog.resize(dialog.width(), dialog.minimumHeight());
                QApplication::processEvents();
                // Desktop screens (768 high and up) fit the whole panel at 100%.
                if (percent == 100) QVERIFY2(dialog.panel_scroll->verticalScrollBar()->maximum() == 0, qPrintable(where));
                const int height = dialog.height();
                dialog.size_limit_hint->show();
                QApplication::processEvents();
                QVERIFY2(dialog.height() == height, qPrintable(QString("%1: grew from %2 to %3").arg(where).arg(height).arg(dialog.height())));
                // Its room is reserved, so it scrolls only when the screen capped the window.
                if (height < dialog.screen()->availableGeometry().height())
                    QVERIFY2(dialog.panel_scroll->verticalScrollBar()->maximum() == 0, qPrintable(QString("%1: the warning scrolls").arg(where)));
                auto *check = dialog.size_limit_check;
                auto *panel = check->parentWidget();
                QVERIFY2(check->width() >= check->sizeHint().width(),
                         qPrintable(QString("%1: %2 is %3 wide, needs %4").arg(where, check->text()).arg(check->width()).arg(check->sizeHint().width())));
                auto *field = dialog.size_limit_spin->parentWidget();
                const QRect field_rect(field->mapTo(panel, QPoint(0, 0)), field->size());
                QVERIFY2(panel->rect().contains(field_rect), qPrintable(where));
                QVERIFY2(QRect(check->mapTo(panel, QPoint(0, 0)), check->size()).right() < field_rect.left(), qPrintable(where));
                QVERIFY2(dialog.size_limit_spin->width() >= dialog.size_limit_spin->fontMetrics().horizontalAdvance("100000"), qPrintable(where));
                auto *hint = dialog.size_limit_hint;
                QVERIFY2(hint->height() >= hint->heightForWidth(hint->width()), qPrintable(QString("%1: the hint is cut").arg(where)));
                QCOMPARE(panel->width(), dialog_scaled(SaveImageDialog::PANEL_WIDTH));
                // The other formats' options show each choice whole, in no more room than the quality takes.
                for (const auto &[format, combo] : {std::pair{"PNG", dialog.png_combo}, std::pair{"PDF", dialog.pdf_combo}}) {
                    select_format(dialog, format);
                    QApplication::processEvents();
                    QVERIFY2(combo->isVisible() && dialog.height() == height, qPrintable(where));
                    for (int index = 0; index < combo->count(); ++index) {
                        const int needs = QFontMetrics(combo->font()).horizontalAdvance(combo->itemText(index));
                        QVERIFY2(static_cast<ComboBox *>(combo)->text_rect().width() >= needs, qPrintable(QString("%1: %2 needs %3, has %4").arg(where, combo->itemText(index)).arg(needs).arg(static_cast<ComboBox *>(combo)->text_rect().width())));
                    }
                }
                select_format(dialog, "JPG");
            }
        }
    }

    void sizeFollowsTheLockAndTheMode() {
        SaveImageDialog dialog(noisy_image(320, 200), "shot", config_);
        // Unlocked by default: each side on its own.
        QVERIFY(!dialog.lock_button->isChecked());
        dialog.width_spin->setValue(160);
        QCOMPARE(dialog.target_size(), QSize(160, 200));
        QVERIFY(dialog.reset_size_button->isEnabled());
        // Locking keeps the original ratio from the width, and is remembered.
        dialog.lock_button->setChecked(true);
        QCOMPARE(dialog.target_size(), QSize(160, 100));
        QVERIFY(config_->get_app_setting("save_dialog_aspect_locked").toBool());
        QVERIFY(SaveImageDialog(noisy_image(320, 200), "shot", config_).lock_button->isChecked());
        dialog.height_spin->setValue(400);
        QCOMPARE(dialog.target_size(), QSize(640, 400));
        wait_encoded(dialog);
        QCOMPARE(dialog.preview->image().size(), QSize(640, 400));
        // Percentages of the original; the same size shown either way.
        dialog.size_mode->setCurrentItem("percent");
        QVERIFY(dialog.percent_mode());
        QCOMPARE(dialog.width_spin->value(), 200);
        QCOMPARE(dialog.height_spin->value(), 200);
        dialog.width_spin->setValue(50);
        QCOMPARE(dialog.target_size(), QSize(160, 100));
        QCOMPARE(dialog.height_spin->value(), 50);
        dialog.lock_button->setChecked(false);
        dialog.height_spin->setValue(25);
        QCOMPARE(dialog.target_size(), QSize(160, 50));
        dialog.size_mode->setCurrentItem("value");
        QCOMPARE(dialog.width_spin->value(), 160);
        QCOMPARE(dialog.height_spin->value(), 50);
        dialog.reset_size_button->click();
        QCOMPARE(dialog.target_size(), QSize(320, 200));
        QVERIFY(!dialog.reset_size_button->isEnabled());
    }

    void saveWritesTheShownSizeAndRemembers() {
        SaveImageDialog dialog(noisy_image(), "shot", config_);
        const auto folder = dir_.filePath("chosen");
        dialog.directory_edit->setText(QDir::toNativeSeparators(folder));
        dialog.name_edit->setText("result");
        select_format(dialog, "WEBP");
        dialog.quality_slider->setValue(70);
        dialog.lock_button->setChecked(true);
        dialog.width_spin->setValue(160);
        const auto shown = wait_encoded(dialog);
        QVERIFY(shown > 0);
        dialog.save_button->click();
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        const auto path = QDir(folder).filePath("result.webp");
        QCOMPARE(QDir::fromNativeSeparators(dialog.saved_path()), path);
        QCOMPARE(QFileInfo(path).size(), shown);
        QCOMPARE(QImage(path).size(), QSize(160, 100));
        QCOMPARE(config_->get_app_setting("save_dialog_format").toString(), QString("WEBP"));
        QCOMPARE(QDir::fromNativeSeparators(config_->get_app_setting("save_dialog_last_dir").toString()), folder);
        QCOMPARE(config_->get_save_dialog_quality(), 70);
        // The quality of the saves that skip the dialog is not the dialog's to change.
        QCOMPARE(config_->get_screenshot_quality(), config_->app_defaults().value("screenshot_quality").toInt());

        // The next dialog starts where this one ended.
        SaveImageDialog next(noisy_image(), "shot", config_);
        QCOMPARE(next.current_format(), QString("WEBP"));
        QCOMPARE(next.current_quality(), 70);
        QCOMPARE(QDir::fromNativeSeparators(next.directory_edit->text()), folder);
        QCOMPARE(next.target_size(), QSize(320, 200));
    }

    void existingFileAsksBeforeReplacing() {
        const auto folder = dir_.filePath("replace");
        QVERIFY(QDir().mkpath(folder));
        const auto path = QDir(folder).filePath("same.png");
        QFile existing(path);
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.write("keep");
        existing.close();
        SaveImageDialog dialog(noisy_image(), "same", config_);
        dialog.directory_edit->setText(folder);
        select_format(dialog, "PNG");
        answer_next_dialog("No");
        dialog.save_button->click();
        QVERIFY(dialog.saved_path().isEmpty());
        QCOMPARE(QFileInfo(path).size(), qint64(4));
        answer_next_dialog("Yes");
        dialog.save_button->click();
        QTRY_COMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(QImage(path).size(), QSize(320, 200));
    }

    void pathTagsFollowTheirNamingRules() {
        const auto tags = load_path_tags(config_);
        QCOMPARE(tags.size(), size_t(1));
        QCOMPARE(QDir::fromNativeSeparators(tags[0].path), QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
        PathTagBar bar(config_, 330);
        const auto a = dir_.filePath("a"), b = dir_.filePath("b");
        QCOMPARE(bar.add_tag("A", a), PathTagBar::AddResult::DONE);
        QCOMPARE(load_path_tags(config_).size(), size_t(2));
        // The same name for the same folder: told so, nothing changes.
        answer_next_dialog("OK");
        QCOMPARE(bar.add_tag("A", a), PathTagBar::AddResult::CANCELLED);
        // A name another folder uses: agreeing asks for another name.
        answer_next_dialog("OK");
        QCOMPARE(bar.add_tag("A", b), PathTagBar::AddResult::RETRY);
        answer_next_dialog("Cancel");
        QCOMPARE(bar.add_tag("A", b), PathTagBar::AddResult::CANCELLED);
        // A folder already tagged, however it is written: agreeing renames its tag.
        answer_next_dialog("OK");
        QCOMPARE(bar.add_tag("Renamed", QDir::toNativeSeparators(a) + QDir::separator()), PathTagBar::AddResult::DONE);
        QCOMPARE(bar.tags().size(), size_t(2));
        QCOMPARE(bar.tags()[1].name, QString("Renamed"));
        // Renaming to a name in use asks again; the second name is taken.
        QCOMPARE(bar.add_tag("B", b), PathTagBar::AddResult::DONE);
        answer_name_dialog("B", {"C"});
        answer_next_dialog("OK");
        bar.rename_tag(1);
        QCOMPARE(bar.tags()[1].name, QString("C"));
        bar.remove_tag(1);
        QCOMPARE(load_path_tags(config_).size(), size_t(2));
        // Deleting the last tag brings the Desktop back.
        bar.remove_tag(0);
        bar.remove_tag(0);
        QCOMPARE(bar.tags().size(), size_t(1));
        QCOMPARE(bar.chips.size(), size_t(1));
    }
};

QTEST_MAIN(SaveImageDialogTests)
#include "test_save_image_dialog.moc"
