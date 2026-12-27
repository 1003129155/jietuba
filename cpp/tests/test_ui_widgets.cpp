#include "test_fonts.h"
#include "annotation/annotation_toolbar.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/watermark_item.h"
#include "core/qt_utils.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/installed_fonts.h"
#include "core/shortcut_manager.h"
#include "core/ui_scale.h"
#include "core/updater_process.h"
#include "pin/pin_toolbar.h"
#include "settings/color_formats.h"
#include "settings/tool_settings.h"
#include "stitch/scroll_toolbar.h"
#include "ui/base_settings_panel.h"
#include "ui/busy_ring.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/cards.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/switch.h"
#include "ui/fluent_lite/theme.h"
#include "ui/hotkey_edit.h"
#include "tools/mosaic_settings_panel.h"
#include "tools/arrow_settings_panel.h"
#include "canvas/items/arrow_item.h"
#include "tools/paint_settings_panel.h"
#include "tools/shape_settings_panel.h"
#include "ui/color_picker_button.h"
#include "ui/color_picker_dialog.h"
#include "canvas/magnifier.h"
#include "tools/number_settings_panel.h"
#include "tools/text_settings_panel.h"
#include "canvas/items/text_item.h"
#include "ui/inapp_key_edit.h"
#include "ui/key_chip.h"
#include "ui/reorderable_rows.h"
#include "ui/screenshot_countdown.h"
#include "app/settings_ui/color_format_dialog.h"
#include "ui/settings_components.h"
#include "app/settings_ui/dialog.h"
#include "ui/toast.h"
#include "tools/toolbar.h"
#include "ui/toolbar_layout.h"
#include "ui/toolbar_layout_dialog.h"
#include "ui/wait_bar.h"
#include "tools/watermark_input_dialog.h"
#include "translation/translation_panel.h"
#include "translation/languages.h"
#include "ui/segmented_toggle.h"
#include "tools/watermark_settings_panel.h"
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QFrame>
#include <QFontDatabase>
#include <QGlyphRun>
#include <QRawFont>
#include <QTextLayout>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QToolButton>
#include <QStyleOptionComboBox>
#include <QAbstractItemView>
#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <stdexcept>
#include <memory>
#include <QMouseEvent>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <QHash>
#include <QSet>
#include <QXmlStreamReader>
#include <QTest>
#include <QTimer>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QToolButton>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace jietuba;
namespace tl = jietuba::toolbar_layout;

namespace {
// Runs action on the next modal dialog once it is open; the caller then opens it.
void on_next_modal(std::function<void(QWidget *)> action) {
    QTimer::singleShot(0, qApp, [action] {
        QTimer *poll = new QTimer(qApp);
        poll->setInterval(10);
        QObject::connect(poll, &QTimer::timeout, qApp, [poll, action] {
            if (auto *modal = QApplication::activeModalWidget()) {
                poll->stop();
                poll->deleteLater();
                action(modal);
            }
        });
        poll->start();
    });
}

QPushButton *button_with_text(QWidget *parent, const QString &text) {
    for (auto *button : parent->findChildren<QPushButton *>())
        if (button->text() == text) return button;
    return nullptr;
}

QJsonArray layout_with(const QString &first = {}, const QMap<QString, QString> &modes = {}, const tl::LayoutProfile &profile = tl::SCREENSHOT) {
    QStringList order = profile.order;
    if (!first.isEmpty()) {
        order.removeAll(first);
        order.prepend(first);
    }
    QJsonArray layout;
    for (const auto &key : order) layout.append(QJsonArray{key, modes.value(key, tl::SHOW)});
    return layout;
}

// The buttons actually laid out on the toolbar, left to right.
QStringList toolbar_row(Toolbar &toolbar) {
    const QList<std::pair<QString, QWidget *>> buttons = {
        {"long_screenshot", toolbar.long_screenshot_btn}, {"save", toolbar.save_btn}, {"copy", toolbar.copy_btn},
        {"screenshot_translate", toolbar.screenshot_translate_btn}, {"text_recognize", toolbar.text_recognize_btn},
        {"scan_code", toolbar.scan_code_btn}, {"formula_recognize", toolbar.formula_recognize_btn}, {"gif", toolbar.gif_btn}, {"collage", toolbar.collage_btn}, {"pen", toolbar.pen_btn},
        {"highlighter", toolbar.highlighter_btn}, {"mosaic", toolbar.mosaic_btn}, {"spotlight", toolbar.spotlight_btn},
        {"watermark", toolbar.watermark_btn}, {"arrow", toolbar.arrow_btn}, {"number", toolbar.number_btn},
        {"rect", toolbar.rect_btn}, {"ellipse", toolbar.ellipse_btn}, {"text", toolbar.text_btn},
        {"eraser", toolbar.eraser_btn}, {"undo", toolbar.undo_btn}, {"redo", toolbar.redo_btn},
        {"cancel", toolbar.cancel_btn}, {"pin", toolbar.pin_btn}, {"confirm", toolbar.confirm_btn}, {"more", toolbar.more_btn}};
    QList<std::pair<int, QString>> shown;
    for (const auto &[key, button] : buttons)
        if (button && button->parentWidget() == &toolbar && !button->isHidden()) shown.append({button->x(), key});
    std::sort(shown.begin(), shown.end());
    QStringList row;
    for (const auto &entry : shown) row << entry.second;
    return row;
}

QString mode_in(const QJsonArray &layout, const QString &key) {
    for (const auto &entry : layout)
        if (entry.toArray()[0].toString() == key) return entry.toArray()[1].toString();
    return {};
}

// Drags a row's grip so the row lands where global_y is.
void drag_grip(DraggableRow *row, int global_y) {
    auto *grip = row->grip;
    const QPoint local(grip->width() / 2, grip->height() / 2);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(local), QPointF(grip->mapToGlobal(local)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(grip, &press);
    const QPoint target(grip->mapToGlobal(local).x(), global_y);
    QMouseEvent move(QEvent::MouseMove, QPointF(grip->mapFromGlobal(target)), QPointF(target), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(grip, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(grip->mapFromGlobal(target)), QPointF(target), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(grip, &release);
}

bool close_to(double a, double b) { return std::abs(a - b) < 0.005; }
}

class UiWidgetTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
    }

    void init() {
        settings_->clear();
        config_->set_screenshot_watermark_text("WATERMARK");
    }

    void cleanup() {
        for (auto *widget : QApplication::topLevelWidgets()) widget->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // ---- Key chips ----

    void hotkeyEditMarksIdleOkAndConflicts() {
        HotkeyEdit widget;
        widget.show();
        QCOMPARE(widget.status_state(), QString("idle"));
        QVERIFY(!widget.edit->errorState());
        widget.set_validation_error("duplicated");
        QCOMPARE(widget.status_state(), QString("error"));
        QVERIFY(widget.edit->errorState());
        QCOMPARE(widget.validation_error(), QString("duplicated"));
        widget.set_validation_error();
        // A key typed into the editor becomes the binding, modifiers first.
        QSignalSpy changed(&widget, &HotkeyEdit::textChanged);
        QKeyEvent press(QEvent::KeyPress, Qt::Key_K, Qt::ControlModifier | Qt::AltModifier);
        widget.edit->capture_key(&press);
        QCOMPARE(widget.text(), QString("ctrl+alt+k"));
        QVERIFY(changed.count() >= 1);
        // An unlikely combination is free on this desktop.
        widget.setText("ctrl+alt+shift+f12");
        QTRY_COMPARE(widget.status_state(), QString("ok"));
        QVERIFY(widget.validate_now());
        StatusIcon icon;
        icon.setState("error", "taken");
        QCOMPARE(icon.state(), QString("error"));
        QCOMPARE(icon.toolTip(), QString("taken"));
        QVERIFY(!icon.grab().isNull());
    }

    // ---- Standard dialogs ----

    void confirmDialogsAnswerByButtonAndTitleBarClose() {
        QWidget parent;
        on_next_modal([](QWidget *modal) { static_cast<QDialog *>(modal)->reject(); });
        QVERIFY(!show_confirm_dialog(&parent, "Delete", "Delete this item?"));
        on_next_modal([](QWidget *modal) { button_with_text(modal, "Yes")->click(); });
        QVERIFY(show_confirm_dialog(&parent, "Delete", "Delete this item?"));
        // Enter answers with the button drawn as the primary one.
        on_next_modal([](QWidget *modal) { QTest::keyClick(modal, Qt::Key_Return); });
        QVERIFY(show_confirm_dialog(&parent, "Delete", "Delete this item?"));

        const std::vector<DialogButton> buttons = {{"save", "Save", QDialogButtonBox::AcceptRole}, {"cancel", "Cancel", QDialogButtonBox::RejectRole}};
        on_next_modal([](QWidget *modal) { static_cast<QDialog *>(modal)->reject(); });
        QCOMPARE(show_custom_confirm_dialog(&parent, "Save", "Save changes?", buttons), QVariant("cancel"));
        on_next_modal([](QWidget *modal) { button_with_text(modal, "Save")->click(); });
        QCOMPARE(show_custom_confirm_dialog(&parent, "Save", "Save changes?", buttons), QVariant("save"));

        bool fluent_box = false;
        on_next_modal([&fluent_box](QWidget *modal) {
            auto *box = modal->findChild<QCheckBox *>();
            fluent_box = qobject_cast<CheckBox *>(box);
            box->setChecked(true);
            button_with_text(modal, "Yes")->click();
        });
        const auto [confirmed, checked] = show_confirm_checkbox_dialog(&parent, "Quit", "Quit now?", "Don't ask again");
        QVERIFY(confirmed && checked);
        // The system style draws its tick off-centre.
        QVERIFY(fluent_box);
    }

    // Ticked and answered yes, a question answers itself from then on, until every question is restored.
    void aYesCanBeKeptButNeverANo() {
        QWidget parent;
        int asked = 0;
        const auto answer = [&asked](const char *button, bool tick) {
            on_next_modal([&asked, button, tick](QWidget *modal) {
                ++asked;
                auto *box = modal->findChild<QCheckBox *>("remember_answer");
                // Never ticked beforehand.
                QVERIFY(box && !box->isChecked());
                box->setChecked(tick);
                button_with_text(modal, button)->click();
            });
        };
        const auto ask = [&parent](RememberedQuestion question = RememberedQuestion::SMALL_PIN) {
            return confirm_unless_remembered(&parent, question, "Pin Too Small", "Pin it anyway?");
        };
        QVERIFY(!has_remembered_answers());
        answer("OK", false);
        QVERIFY(ask());
        answer("Cancel", true);
        QVERIFY(!ask());
        QVERIFY(!has_remembered_answers());
        answer("OK", true);
        QVERIFY(ask());
        QCOMPARE(asked, 3);
        QVERIFY(has_remembered_answers());
        // No dialog, so nothing to answer it.
        QVERIFY(ask());
        QCOMPARE(asked, 3);
        // The others still ask.
        answer("Cancel", false);
        QVERIFY(!ask(RememberedQuestion::MANY_FILES));
        QCOMPARE(asked, 4);
        forget_remembered_answers();
        QVERIFY(!has_remembered_answers());
        answer("OK", false);
        QVERIFY(ask());
        QCOMPARE(asked, 5);
    }

    void aChoiceKeepsWhichAnswerWasPicked() {
        QWidget parent;
        const auto ask = [&parent] {
            return choose_unless_remembered(&parent, RememberedQuestion::DROP_INTO_FOLDER, "Copy or Move?", "a.txt", {{"copy", "Copy"}, {"move", "Move"}});
        };
        const auto tick_and = [](const std::function<void(QWidget *)> &close) {
            on_next_modal([close](QWidget *modal) {
                modal->findChild<QCheckBox *>("remember_answer")->setChecked(true);
                close(modal);
            });
        };
        tick_and([](QWidget *modal) { button_with_text(modal, "Cancel")->click(); });
        QCOMPARE(ask(), QString());
        tick_and([](QWidget *modal) { static_cast<QDialog *>(modal)->reject(); });
        QCOMPARE(ask(), QString());
        QVERIFY(!has_remembered_answers());
        // An answer another window keeps meanwhile is not lost.
        tick_and([this](QWidget *modal) {
            config_->set_remembered_answers({"small_pin=yes"});
            // The keys alone will do: down to the next answer, Enter to give it.
            auto *choices = modal->findChild<QComboBox *>("question_choices");
            QCOMPARE(modal->focusWidget(), choices);
            QCOMPARE(choices->currentText(), QString("Copy"));
            QTest::keyClick(choices, Qt::Key_Down);
            QTest::keyClick(choices, Qt::Key_Return);
        });
        QCOMPARE(ask(), QString("move"));
        QCOMPARE(ask(), QString("move"));
        QCOMPARE(config_->get_remembered_answers(), (QStringList{"small_pin=yes", "drop_into_folder=move"}));
        // One that is no longer among the answers is asked for again and replaced.
        config_->set_remembered_answers({"drop_into_folder=link"});
        tick_and([](QWidget *modal) { button_with_text(modal, "OK")->click(); });
        QCOMPARE(ask(), QString("copy"));
        QCOMPARE(config_->get_remembered_answers(), QStringList{"drop_into_folder=copy"});
    }

    void theQuestionDialogFollowsTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        const auto measure = [](int dialog_percent, int panel_percent) {
            get_dialog_scale().set_percent(dialog_percent);
            get_ui_scale().set_percent(panel_percent);
            QSize size;
            int margin = 0, title = 0;
            on_next_modal([&](QWidget *modal) {
                // The hint, as a small screen would limit the window itself.
                size = modal->sizeHint();
                margin = static_cast<StandardDialog *>(modal)->content_layout()->contentsMargins().left();
                title = static_cast<StandardDialog *>(modal)->title_label->font().pixelSize();
                static_cast<QDialog *>(modal)->reject();
            });
            choose_unless_remembered(nullptr, RememberedQuestion::DROP_INTO_FOLDER, "Title", "Message", {{"a", "A"}, {"b", "B"}});
            return std::tuple(size, margin, title);
        };
        const auto [size, margin, title] = measure(100, 100);
        QCOMPARE(margin, 20);
        QCOMPARE(title, 16);
        // The width depends on the fonts here; theQuestionDialogFitsEveryLanguage has the exact one.
        QVERIFY(size.width() >= 400);
        const auto large = measure(150, 100);
        const QSize grown = std::get<0>(large);
        QVERIFY2(std::abs(grown.width() - size.width() * 1.5) <= 12 && std::abs(grown.height() - size.height() * 1.5) <= 12,
                 qPrintable(QString("%1x%2 from %3x%4").arg(grown.width()).arg(grown.height()).arg(size.width()).arg(size.height())));
        QCOMPARE(std::get<1>(large), 30);
        QCOMPARE(std::get<2>(large), 24);
        QVERIFY(measure(150, 200) == large);
    }

    // The questions answered by yes alone; the one about a drop is measured with the pins.
    void theQuestionDialogFitsEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        struct Question {
            RememberedQuestion id;
            const char *context, *title, *message;
        };
        const Question questions[] = {
            {RememberedQuestion::SMALL_PIN, "PinWindow", "Pin Too Small", "This pin is only %1 × %2 pixels. Pin it anyway?"},
            {RememberedQuestion::MANY_PINS, "PinWindow", "Pin Many Images", "Pin %1 images at once? So many windows may slow the computer down."},
            {RememberedQuestion::MANY_FILES, "PinWindow", "Open Many Files", "Open %1 files at once?"},
            {RememberedQuestion::DELETE_CLIPBOARD_ITEM, "ClipboardWindow", "Confirm Delete", "Are you sure you want to delete this item?"},
            {RememberedQuestion::DISCARD_RECORDING, "GifRecordWindow", "不保留这段录像？", "录像会移到回收站。"},
            {RememberedQuestion::DISCARD_RECORDING, "GifRecordWindow", "不保留这段录像？", "录像会移到废纸篓。"},
            {RememberedQuestion::DISCARD_RECORDING, "GifRecordWindow", "不保留这段录像？", "丢弃后无法找回。"},
        };
        QStringList problems;
        int measured = 0;
        for (const int percent : {100, 150, 200})
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                get_dialog_scale().set_percent(percent);
                QVERIFY(I18nManager::load_language(code));
                for (const auto &question : questions) {
                    const QString where = QString("%1 at %2%, %3").arg(code).arg(percent).arg(QString::fromUtf8(question.title));
                    on_next_modal([&, where](QWidget *modal) {
                        auto *dialog = static_cast<StandardDialog *>(modal);
                        ++measured;
                        if (dialog->width() != dialog_scaled(400)) problems << where + QString(": %1 wide").arg(dialog->width());
                        for (auto *label : {dialog->title_label, dialog->label})
                            if (label->height() < label->heightForWidth(label->width())) problems << where + ": cut text: " + label->text();
                        for (auto *button : dialog->findChildren<QAbstractButton *>())
                            if (!button->text().isEmpty() && button->width() < button->sizeHint().width()) problems << where + ": cut button: " + button->text();
                        dialog->reject();
                    });
                    confirm_unless_remembered(nullptr, question.id, i18n_tr(question.title, question.context), i18n_tr(question.message, question.context));
                }
            }
        QCOMPARE(measured, 126);
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // A window closed while its dialog runs, as a capture closed with Esc under a confirmation,
    // deletes the dialog with it; the caller gets the declined answer.
    void aDialogWhoseWindowClosesWhileItRunsGivesTheDeclinedAnswer() {
        const auto close_owner_while_running = [](const std::function<void(QWidget *)> &run) {
            auto *owner = new QWidget;
            owner->show();
            QPointer<QWidget> owner_alive(owner), dialog_alive;
            on_next_modal([owner, &dialog_alive](QWidget *modal) {
                dialog_alive = modal;
                owner->deleteLater();
            });
            run(owner);
            QVERIFY(owner_alive.isNull());
            QVERIFY(dialog_alive.isNull());
        };
        bool confirmed = true;
        close_owner_while_running([&](QWidget *owner) { confirmed = show_confirm_dialog(owner, "Pin Too Small", "Pin it anyway?"); });
        QVERIFY(!confirmed);
        QVariant chosen;
        close_owner_while_running([&](QWidget *owner) {
            chosen = show_custom_confirm_dialog(owner, "Title", "Message",
                                                {{"save", "Save", QDialogButtonBox::AcceptRole}, {"cancel", "Cancel", QDialogButtonBox::RejectRole}});
        });
        QCOMPARE(chosen, QVariant("cancel"));
        std::pair<bool, bool> answer{true, false};
        close_owner_while_running([&](QWidget *owner) { answer = show_confirm_checkbox_dialog(owner, "Title", "Message", "Remember", true); });
        QCOMPARE(answer, std::make_pair(false, true));
        close_owner_while_running([&](QWidget *owner) { confirmed = confirm_unless_remembered(owner, RememberedQuestion::SMALL_PIN, "Title", "Message"); });
        QVERIFY(!confirmed && !has_remembered_answers());
        close_owner_while_running([](QWidget *owner) { show_text_dialog(owner, "Title", "Content"); });
        close_owner_while_running([](QWidget *owner) { show_update_dialog(owner, "Title", "Notes", "Download", "https://example.invalid", "Get"); });
    }

    void execDialogLocksOnlyItsOwner() {
        QWidget owner, other;
        owner.show();
        other.show();
        QDialog dialog;
        bool owner_blocked = false, other_blocked = true;
        on_next_modal([&](QWidget *modal) {
            owner_blocked = blocking_modal(&owner) == modal;
            other_blocked = blocking_modal(&other) != nullptr;
            static_cast<QDialog *>(modal)->reject();
        });
        QCOMPARE(exec_dialog(&dialog, &owner), int(QDialog::Rejected));
        QVERIFY(owner_blocked);
        QVERIFY(!other_blocked);
    }

    void aModelessWarningStaysAboveItsToolWindow() {
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        QWidget owner(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        owner.show();
        auto *warning = show_modeless_warning_dialog(&owner, "Warning", "Invalid selection");
        QCOMPARE(warning->windowModality(), Qt::NonModal);
        QVERIFY(warning->testAttribute(Qt::WA_ShowWithoutActivating));
        const auto tool = reinterpret_cast<HWND>(owner.winId());
        const auto dialog = reinterpret_cast<HWND>(warning->winId());
        QVERIFY(IsWindowVisible(dialog));
        QCOMPARE(GetWindow(dialog, GW_OWNER), tool);
        auto above = GetWindow(tool, GW_HWNDPREV);
        while (above && above != dialog) above = GetWindow(above, GW_HWNDPREV);
        QCOMPARE(above, dialog);
        warning->close();
#else
        QSKIP("needs -platform windows");
#endif
    }

    // ---- Toolbar layout ----

    void layoutsNormalizeAndRoundTrip() {
        for (const QJsonValue &stored : {QJsonValue(), QJsonValue(QJsonArray()), QJsonValue("garbage"), QJsonValue(3)})
            QCOMPARE(tl::normalize_layout(stored), tl::default_layout());
        const auto layout = tl::normalize_layout(QJsonArray{QJsonArray{"mosaic", tl::HIDE}, QJsonArray{"nope", tl::SHOW}, QJsonArray{"mosaic", tl::SHOW}, "xy", 3,
                                                            QJsonArray{"save", "weird"}, QJsonArray{"confirm", tl::HIDE}});
        QMap<QString, QString> modes;
        QStringList keys;
        for (const auto &entry : layout) {
            keys << entry.toArray()[0].toString();
            modes[entry.toArray()[0].toString()] = entry.toArray()[1].toString();
        }
        auto sorted_keys = keys;
        auto sorted_default = tl::default_order();
        sorted_keys.sort();
        sorted_default.sort();
        QCOMPARE(sorted_keys, sorted_default);
        QCOMPARE(modes["mosaic"], tl::HIDE);
        QCOMPARE(modes["save"], tl::SCREENSHOT.default_mode("save"));
        // Confirm is always on the toolbar.
        QCOMPARE(modes["confirm"], tl::SHOW);
        // It keeps the place it is given, with its visibility forced, and stores that way.
        QCOMPARE(tl::default_order().last(), QString("confirm"));
        const auto moved = tl::save_layout(*config_, layout_with("confirm", {{"confirm", tl::MORE}}));
        QCOMPARE(moved, layout_with("confirm"));
        QCOMPARE(tl::load_layout(*config_), moved);
        // A button missing from an old layout comes back after its default neighbour, in its default mode.
        QJsonArray old;
        for (const auto &key : tl::default_order())
            if (key != "scan_code" && key != "formula_recognize") old.append(QJsonArray{key, tl::SHOW});
        const auto upgraded = tl::normalize_layout(old);
        QStringList upgraded_keys;
        for (const auto &entry : upgraded) upgraded_keys << entry.toArray()[0].toString();
        QCOMPARE(upgraded_keys.indexOf("formula_recognize"), upgraded_keys.indexOf("scan_code") + 1);
        QCOMPARE(mode_in(upgraded, "formula_recognize"), tl::MORE);
        QVERIFY(!tl::PIN.order.contains("formula_recognize"));
        QVERIFY(!tl::ANNOTATION.order.contains("formula_recognize"));
        QCOMPARE(upgraded_keys.indexOf("scan_code"), upgraded_keys.indexOf("text_recognize") + 1);
        QCOMPARE(upgraded[upgraded_keys.indexOf("scan_code")].toArray()[1].toString(), tl::MORE);
        const auto custom = layout_with("pin", {{"text", tl::HIDE}, {"mosaic", tl::MORE}});
        QCOMPARE(tl::save_layout(*config_, custom), custom);
        QCOMPARE(tl::load_layout(*config_), custom);
        config_->set_app_setting(tl::SCREENSHOT.setting_key, "{not json");
        QCOMPARE(tl::load_layout(*config_), tl::default_layout());
    }

    void theToolbarFoldsHidesAndRereadsItsLayout() {
        Toolbar toolbar;
        toolbar.show();
        QCOMPARE(toolbar.confirm_btn->toolTip(), QStringLiteral("Confirm"));
        // Low-frequency buttons start folded into "...".
        QVERIFY(toolbar.scan_code_btn->parentWidget() != &toolbar || toolbar.scan_code_btn->isHidden());
        QVERIFY(toolbar.formula_recognize_btn->parentWidget() != &toolbar || toolbar.formula_recognize_btn->isHidden());
        QVERIFY(toolbar.collage_btn->parentWidget() != &toolbar || toolbar.collage_btn->isHidden());
        QSignalSpy formula(&toolbar, &Toolbar::formula_recognize_clicked);
        QSignalSpy collage(&toolbar, &Toolbar::collage_clicked);
        toolbar.more_btn->click();
        QVERIFY(toolbar.formula_recognize_btn->isVisible());
        toolbar.formula_recognize_btn->click();
        QCOMPARE(formula.count(), 1);
        QVERIFY(!toolbar.more_popup()->isVisible());
        toolbar.more_btn->click();
        toolbar.collage_btn->click();
        QCOMPARE(collage.count(), 1);
        QVERIFY(!toolbar.more_popup()->isVisible());
        QVERIFY(toolbar.copy_btn->isHidden());
        QCOMPARE(toolbar.more_btn->width(), toolbar.drag_handle->width());
        QCOMPARE(toolbar.more_btn->geometry().right(), toolbar.rect().right());

        const QMap<QString, QString> folded = {{"text_recognize", tl::MORE}, {"scan_code", tl::MORE}, {"spotlight", tl::MORE}, {"watermark", tl::MORE}};
        tl::save_layout(*config_, layout_with("pin", folded));
        toolbar.reload_layout();
        QVERIFY(toolbar_row(toolbar).contains("formula_recognize"));
        const int baseline_width = toolbar.width();
        auto fewer = folded;
        fewer["mosaic"] = tl::MORE;
        fewer["text"] = tl::HIDE;
        tl::save_layout(*config_, layout_with("pin", fewer));
        toolbar.reload_layout();
        QVERIFY(toolbar.width() < baseline_width);
        QVERIFY(toolbar.text_btn->isHidden() || toolbar.text_btn->parentWidget() != &toolbar);
        QVERIFY(toolbar.pin_btn->x() < toolbar.pen_btn->x());
        // Confirm takes the position it was given, here ahead of save.
        tl::save_layout(*config_, layout_with("confirm", fewer));
        toolbar.reload_layout();
        QVERIFY(toolbar.confirm_btn->isVisible());
        QVERIFY(toolbar.confirm_btn->x() < toolbar.save_btn->x());
        // A hidden tool still works when selected another way.
        toolbar.select_tool("text");
        QCOMPARE(toolbar.current_tool, std::optional<QString>("text"));

        // Folded buttons live in the "..." popup and still work.
        QSignalSpy saved(&toolbar, &Toolbar::save_clicked);
        tl::save_layout(*config_, layout_with({}, {{"mosaic", tl::MORE}, {"save", tl::MORE}}));
        toolbar.reload_layout();
        toolbar.more_btn->click();
        auto *popup = toolbar.mosaic_btn->parentWidget();
        QVERIFY(popup != &toolbar && popup->isVisible());
        QCOMPARE(toolbar.save_btn->parentWidget(), popup);
        toolbar.save_btn->click();
        QCOMPARE(saved.count(), 1);
        QVERIFY(!popup->isVisible());
        toolbar.more_btn->click();
        toolbar.mosaic_btn->click();
        QCOMPARE(toolbar.current_tool, std::optional<QString>("mosaic"));
        QVERIFY(!popup->isVisible());
        // Moving between "..." and the popup keeps it open; leaving both closes it after a grace period.
        QEnterEvent enter(QPointF(1, 1), QPointF(1, 1), QPointF(1, 1));
        QApplication::sendEvent(toolbar.more_btn, &enter);
        QTRY_VERIFY(popup->isVisible());
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(toolbar.more_btn, &leave);
        QVERIFY(popup->isVisible());
        QTRY_VERIFY(!popup->isVisible());
        // Unfolded buttons move back onto the toolbar.
        tl::save_layout(*config_, tl::default_layout());
        toolbar.reload_layout();
        QCOMPARE(toolbar.save_btn->parentWidget(), &toolbar);
    }

    void pinAndScreenshotLayoutsAreSeparate() {
        tl::save_layout(*config_, layout_with({}, {{"pen", tl::HIDE}, {"save", tl::MORE}}));
        tl::save_layout(*config_, layout_with("text", {{"mosaic", tl::HIDE}}, tl::PIN), tl::PIN);
        PinToolbar pin_toolbar(nullptr, config_);
        const auto row = toolbar_row(pin_toolbar);
        QCOMPARE(row.first(), QString("text"));
        QCOMPARE(row.last(), QString("more"));
        QVERIFY(!row.contains("mosaic"));
        for (const char *key : {"pen", "save", "spotlight", "watermark", "screenshot_translate"}) QVERIFY2(row.contains(key), key);
        for (const char *key : {"long_screenshot", "confirm"}) QVERIFY2(!row.contains(key), key);
        Toolbar toolbar;
        const auto screenshot_row = toolbar_row(toolbar);
        QVERIFY(!screenshot_row.contains("pen"));
        QVERIFY(screenshot_row.contains("mosaic"));
    }

    void theTranslationPanelReportsItsChoicesAndFollowsThePanelScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        get_ui_scale().set_percent(100);
        TranslationPanel panel;
        QSignalSpy original(&panel, &TranslationPanel::original_shown_changed);
        QSignalSpy language(&panel, &TranslationPanel::target_language_changed);
        QSignalSpy provider(&panel, &TranslationPanel::provider_changed);
        // What the host sets is not reported back to it.
        panel.set_providers({{"deepl", "DeepL API"}, {"baidu", "Baidu"}}, "baidu");
        panel.set_target_language("ja");
        panel.set_original_shown(true);
        QCOMPARE(panel.provider(), QString("baidu"));
        QCOMPARE(panel.target_language(), QString("JA"));
        QVERIFY(panel.original_shown());
        QCOMPARE(panel.view_toggle->current(), 1);
        QCOMPARE(original.count() + language.count() + provider.count(), 0);
        // The translation segment clicked: the translation shows again.
        panel.show();
        QTest::mouseClick(panel.view_toggle, Qt::LeftButton, {}, panel.view_toggle->segment_rect(0).center());
        QCOMPARE(original.count(), 1);
        QCOMPARE(original.last().first().toBool(), false);
        // Clicking the chosen segment again changes nothing.
        QTest::mouseClick(panel.view_toggle, Qt::LeftButton, {}, panel.view_toggle->segment_rect(0).center());
        QCOMPARE(original.count(), 1);
        panel.language_combo->setCurrentIndex(panel.language_combo->findData("KO"));
        QCOMPARE(language.last().first().toString(), QString("KO"));
        // The service list behind the arrow holds the services with the current one chosen.
        QCOMPARE(panel.service_combo->count(), 2);
        QCOMPARE(panel.service_combo->currentText(), QString("Baidu"));
        panel.service_combo->setCurrentIndex(0);
        QCOMPARE(provider.count(), 1);
        QCOMPARE(provider.last().first().toString(), QString("deepl"));
        QCOMPARE(panel.provider(), QString("deepl"));
        QVERIFY(!panel.view_toggle->toolTip().isEmpty());
        QVERIFY(!panel.service_combo->toolTip().isEmpty());
        const QString expand_tip = panel.expand_btn->toolTip();
        QVERIFY(!expand_tip.isEmpty());
        panel.set_expanded(true);
        QVERIFY(!panel.expand_btn->toolTip().isEmpty() && panel.expand_btn->toolTip() != expand_tip);
        panel.set_expanded(false);
        QTRY_VERIFY(!panel.sliding());
        // A long custom model name is cut rather than widening the panel without end.
        panel.set_providers({{"custom_llm", QString(80, 'W')}}, "custom_llm");
        QCOMPARE(panel.service_combo->width(), scaled(TranslationPanel::BASE_SERVICE_MAX_WIDTH));
        QCOMPARE(panel.provider(), QString("custom_llm"));
        QCOMPARE(provider.count(), 1);
        panel.set_providers({{"deepl", "DeepL API"}, {"baidu", "Baidu"}}, "baidu");

        // The language list holds the longest name whole, whatever is chosen.
        int longest = 0;
        for (const auto &[code, name] : translation_languages()) longest = std::max(longest, panel.language_combo->fontMetrics().horizontalAdvance(name));
        QVERIFY(panel.language_combo->width() - scaled(PillComboBox::BASE_PADDING_LEFT) - scaled(PillComboBox::BASE_ARROW_COLUMN) >= longest);

        const QSize normal = panel.sizeHint();
        const int normal_language = panel.language_combo->width();
        // The window scale leaves a panel alone; the panel scale resizes it.
        get_dialog_scale().set_percent(150);
        panel.apply_scale();
        QCOMPARE(panel.sizeHint(), normal);
        get_ui_scale().set_percent(150);
        panel.apply_scale();
        QCOMPARE(panel.view_toggle->height(), SegmentedToggle::BASE_HEIGHT * 3 / 2);
        QCOMPARE(panel.expand_btn->width(), TranslationPanel::BASE_BTN * 3 / 2);
        QVERIFY(panel.language_combo->width() > normal_language * 13 / 10);
        QVERIFY(panel.sizeHint().width() > normal.width());
    }

    // Every language's words fit the translation bar at every panel scale, measured with the
    // desktop's fonts: both segments of the toggle, "To", and the longest language name.
    // The save messages in the corner toast, in every language at every window scale: one line, never elided.
    void saveMessagesFitTheToastInEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        const QRect area(0, 0, 1280, 720);
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                for (const auto &[source, context] : {std::pair{"Not saved: cannot create the save folder", "MainApp"},
                                                      std::pair{"Not saved: cannot write the file", "MainApp"},
                                                      std::pair{"Not in the clipboard history: cannot write its data", "MainApp"},
                                                      std::pair{"Not in the clipboard history: the disk is full", "MainApp"}, std::pair{"Screenshot saved", "ActionTools"}}) {
                    const QString message = i18n_tr(source, context);
                    const auto where = [&](const QString &what) { return QString("%1 at %2%: %3").arg(code).arg(percent).arg(what); };
                    if (QString(code) != "en") QVERIFY2(message != QString(source), qPrintable(where("not translated")));
                    QPointer<Toast> toast = new Toast(message, area);
                    const auto close = qScopeGuard([&toast] {
                        if (toast) toast->close();
                    });
                    QVERIFY2(toast->label->text() == message, qPrintable(where(toast->label->text())));
                }
            }
        }
    }

    void theTranslationBarFitsEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_ui_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150, 200}) {
            get_ui_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                TranslationPanel panel;
                panel.show();
                QApplication::processEvents();
                panel.layout()->activate();
                const auto where = [&](const QString &what) { return qPrintable(QString("%1 at %2%: %3").arg(code).arg(percent).arg(what)); };
                if (QString(code) != "en") QVERIFY2(panel.view_toggle->labels() != QStringList({"Translated", "Original"}), where("not translated"));
                QFont bold = panel.view_toggle->font();
                bold.setWeight(QFont::DemiBold);
                for (int index = 0; index < panel.view_toggle->labels().size(); ++index) {
                    const auto &label = panel.view_toggle->labels()[index];
                    QVERIFY2(panel.view_toggle->segment_rect(index).width() >= QFontMetrics(bold).horizontalAdvance(label), where(label));
                }
                QVERIFY2(panel.view_toggle->width() >= panel.view_toggle->sizeHint().width(), where("the toggle is squeezed"));
                QVERIFY2(panel.into_label->width() >= panel.into_label->sizeHint().width(), where(panel.into_label->text()));
                int longest = 0;
                for (const auto &[language_code, name] : translation_languages()) longest = std::max(longest, panel.language_combo->fontMetrics().horizontalAdvance(name));
                QVERIFY2(panel.language_combo->width() - scaled(PillComboBox::BASE_PADDING_LEFT) - scaled(PillComboBox::BASE_ARROW_COLUMN) >= longest, where("a language name is cut"));
                for (QWidget *part : std::initializer_list<QWidget *>{panel.view_toggle, panel.into_label, panel.language_combo, panel.expand_btn})
                    QVERIFY2(panel.rect().contains(part->geometry()), where(QString("the bar is %1 wide").arg(panel.width())));
                QVERIFY2(panel.width() <= scaled(420), where(QString("the bar is %1 wide").arg(panel.width())));
                // Unfolded, the service list and the arrow are inside it too.
                panel.set_providers({{"deepl", "DeepL API"}, {"amazon", "Amazon Translate"}}, "deepl");
                panel.set_expanded(true);
                QTRY_VERIFY(!panel.sliding());
                const QRect service(panel.service_combo->mapTo(&panel, QPoint(0, 0)), panel.service_combo->size());
                QVERIFY2(panel.rect().contains(service) && panel.rect().contains(panel.expand_btn->geometry()), where("the unfolded bar"));
                QVERIFY2(service.right() < panel.expand_btn->geometry().left(), where("the service runs under the arrow"));
                panel.set_expanded(false);
            }
        }
    }

    void toolbarPlacementFollowsTheSelectionAndScreen() {
        // The default capture toolbar is about as wide as the 800 px offscreen screen; fold a few so it has room to line up.
        tl::save_layout(*config_, layout_with({}, {{"quick_save", tl::MORE}, {"upload", tl::MORE}, {"scan_code", tl::MORE}, {"formula_recognize", tl::MORE}, {"spotlight", tl::MORE},
                                                   {"watermark", tl::MORE}, {"highlighter", tl::MORE}, {"mosaic", tl::MORE}}));
        Toolbar toolbar;
        toolbar.show();
        const auto screen = QGuiApplication::primaryScreen()->geometry();
        // Below the selection, right-aligned.
        const QRectF selection(screen.right() - 250, screen.height() / 4.0, 200, 100);
        toolbar.position_near_rect(selection);
        QVERIFY(toolbar.y() >= selection.bottom());
        // Aligned by "Confirm", so the pointer lands on it after the drag.
        const int confirm_right = toolbar.x() + toolbar.confirm_btn->geometry().right();
        QVERIFY2(std::abs(confirm_right - selection.right()) <= 6, qPrintable(QString("%1 vs %2").arg(confirm_right).arg(selection.right())));
        // Moving Save after Confirm keeps the toolbar in place and puts Save by the selection.
        const auto original = toolbar.geometry();
        auto layout = tl::load_layout(*config_);
        layout.append(layout.takeAt(tl::default_order().indexOf("save")));
        tl::save_layout(*config_, layout);
        toolbar.reload_layout();
        toolbar.position_near_rect(selection);
        QCOMPARE(toolbar.geometry(), original);
        QVERIFY(toolbar.confirm_btn->x() < toolbar.save_btn->x());
        QCOMPARE(toolbar.x() + toolbar.save_btn->geometry().right(), confirm_right);
        QSignalSpy confirmed(&toolbar, &Toolbar::confirm_clicked);
        toolbar.confirm_btn->click();
        QCOMPARE(confirmed.count(), 1);
        // No room below: above.
        const QRectF bottom(selection.x(), screen.bottom() - 30, 200, 30);
        toolbar.position_near_rect(bottom);
        QVERIFY(toolbar.geometry().bottom() <= bottom.top());
        // No room on either side: inside the selection, along its bottom edge.
        toolbar.position_near_rect(QRectF(screen));
        QVERIFY(toolbar.geometry().bottom() <= screen.bottom());
        QVERIFY(toolbar.geometry().bottom() >= screen.bottom() - toolbar.height());
        // Never off the left edge.
        toolbar.position_near_rect(QRectF(0, 100, 20, 20));
        QVERIFY(toolbar.x() >= screen.left());
        // Selecting tools is exclusive; clicking the active one again cancels it.
        toolbar.pen_btn->click();
        QVERIFY(toolbar.pen_btn->isChecked());
        toolbar.rect_btn->click();
        QVERIFY(!toolbar.pen_btn->isChecked() && toolbar.rect_btn->isChecked());
        toolbar.rect_btn->click();
        QVERIFY(!toolbar.current_tool);
        // Every tool brings up its own panel.
        for (const char *tool : {"pen", "highlighter", "rect", "arrow", "number", "text", "mosaic"}) {
            toolbar.select_tool(tool);
            QVERIFY2(toolbar.current_tool == std::optional<QString>(tool), tool);
        }
        QVERIFY(toolbar.mosaic_panel && toolbar.mosaic_panel->isVisible());
        toolbar.hide_all_panels();
        QVERIFY(!toolbar.mosaic_panel->isVisible());
        toolbar.set_current_color(QColor("#00ff00"));
        QCOMPARE(toolbar.current_color, QColor("#00ff00"));
        toolbar.set_stroke_width(9);
        toolbar.set_opacity(128);
        toolbar.set_number_next_value(7);
    }

    void theLayoutDialogReordersChangesModesAndRestores() {
        QMap<QString, QIcon> icons;
        for (const auto &key : tl::default_order()) icons[key] = QIcon();
        ToolbarLayoutDialog dialog(tl::default_layout(), icons);
        dialog.show();
        QApplication::processEvents();
        auto *list = dialog.findChild<ReorderableRowList *>();
        QVERIFY(list);
        QMap<QString, ToolbarLayoutRow *> rows;
        for (auto *row : list->rows()) rows[static_cast<ToolbarLayoutRow *>(row)->key] = static_cast<ToolbarLayoutRow *>(row);
        QCOMPARE(rows.size(), tl::default_order().size());
        // Confirm is listed: its visibility is fixed, its place is not.
        QVERIFY(rows.contains("confirm"));
        QCOMPARE(rows["confirm"]->mode(), tl::SHOW);
        QVERIFY(!rows["confirm"]->combo->isEnabled());
        QVERIFY(rows["confirm"]->grip->isEnabled());
        drag_grip(rows["confirm"], rows["save"]->mapToGlobal(QPoint(0, 1)).y());
        drag_grip(rows["pin"], list->rows().first()->mapToGlobal(QPoint(0, 1)).y());
        rows["mosaic"]->set_mode(tl::MORE);
        QCOMPARE(rows["mosaic"]->mode(), tl::MORE);
        const auto entries = dialog.entries();
        QStringList keys;
        for (const auto &entry : entries) keys << entry.toArray()[0].toString();
        QCOMPARE(keys.first(), QString("pin"));
        QCOMPARE(keys.indexOf("confirm") + 1, keys.indexOf("save"));
        QCOMPARE(entries.size(), tl::default_order().size());
        // The dialog fits its rows on screen.
        QVERIFY(dialog.height() <= QGuiApplication::primaryScreen()->availableGeometry().height());
        auto *restore = button_with_text(&dialog, "Restore defaults");
        QVERIFY(restore);
        restore->click();
        QCOMPARE(dialog.entries(), tl::default_layout());
    }

    // Every input that steps with the wheel leaves it to a scroll area around it, and keeps it where nothing scrolls.
    void inputsStepWithTheWheelOnlyOutsideScrollAreas() {
        for (const bool scrolls : {true, false}) {
            QWidget window;
            window.resize(300, 200);
            auto *content = scrolls ? new QWidget : &window;
            auto *layout = new QVBoxLayout(content);
            auto *combo = new ComboBox;
            combo->addItems({"a", "b", "c"});
            combo->setCurrentIndex(1);
            auto *spin = new SpinBox;
            spin->setValue(50);
            auto *decimals = new DoubleSpinBox;
            decimals->setValue(50);
            auto *slider = new ValueSlider;
            slider->setValue(50);
            for (QWidget *control : std::initializer_list<QWidget *>{combo, spin, decimals, slider}) layout->addWidget(control);
            QScrollArea *area = nullptr;
            if (scrolls) {
                content->setMinimumHeight(1000);
                layout->addStretch(1);
                area = new QScrollArea(&window);
                area->setWidgetResizable(true);
                area->setWidget(content);
                area->setGeometry(window.rect());
            }
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            const std::pair<QWidget *, std::function<double()>> controls[] = {{combo, [&] { return combo->currentIndex(); }},
                                                                              {spin, [&] { return spin->value(); }},
                                                                              {decimals, [&] { return decimals->value(); }},
                                                                              {slider->slider(), [&] { return slider->value(); }}};
            for (const auto &[control, value] : controls) {
                const char *name = control->metaObject()->className();
                if (area) area->verticalScrollBar()->setValue(0);
                const double before = value();
                QTest::wheelEvent(window.windowHandle(), control->mapTo(&window, control->rect().center()), QPoint(0, -120));
                QVERIFY2((value() == before) == scrolls, name);
                if (area) QVERIFY2(area->verticalScrollBar()->value() > 0, name);
            }
        }
    }

    // ---- Watermark panel and text input ----

    void theToolbarWatermarkButtonAddsAndAsksForText() {
        Toolbar toolbar;
        toolbar.show();
        QSignalSpy requested(&toolbar, &Toolbar::watermark_requested);
        QSignalSpy texts(&toolbar, &Toolbar::watermark_text_changed);
        QVERIFY(!toolbar.watermark_panel);
        toolbar.watermark_btn->click();
        QVERIFY(toolbar.watermark_panel && toolbar.watermark_panel->isVisible());
        QCOMPARE(requested.count(), 1);
        QCOMPARE(toolbar.watermark_panel->text_field->template_text(), QString("WATERMARK"));
        // The text field opens the editor; its answer becomes the new text.
        on_next_modal([](QWidget *modal) {
            auto *dialog = qobject_cast<WatermarkInputDialog *>(modal);
            dialog->edit->setPlainText("ACME");
            dialog->accept();
        });
        emit toolbar.watermark_panel->text_field->clicked();
        QCOMPARE(texts.count(), 1);
        QCOMPARE(texts.last().at(0).toString(), QString("ACME"));
        QCOMPARE(toolbar.watermark_panel->text_field->template_text(), QString("ACME"));
        // Cancelling changes nothing; clearing empties it.
        on_next_modal([](QWidget *modal) { static_cast<QDialog *>(modal)->reject(); });
        emit toolbar.watermark_panel->text_field->clicked();
        QCOMPARE(texts.count(), 1);
        emit toolbar.watermark_panel->text_field->cleared();
        QCOMPARE(texts.last().at(0).toString(), QString());
        // Another tool hides the panel; clicking the button again only collapses it.
        toolbar.pen_btn->click();
        QVERIFY(!toolbar.watermark_panel->isVisible());
        toolbar.watermark_btn->click();
        QCOMPARE(requested.count(), 2);
        toolbar.watermark_btn->click();
        QVERIFY(!toolbar.current_tool);
        QCOMPARE(requested.count(), 2);
    }

    // ---- Colour formats ----

    // The in-app shortcut editor records combinations as the parser's lower-case text.
    void inAppKeyEditRecordsCombinationsAndTheMiddleButton() {
        // Focused, as when a person types into it: unfocused keys go to the shortcut handlers.
        InAppKeyEdit edit;
        edit.show();
        edit.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&edit));
        edit.setFocus();
        const auto press = [&edit](int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier, const QString &text = {}) {
            QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
            QApplication::sendEvent(&edit, &event);
        };
        const auto release = [&edit](int key, Qt::KeyboardModifiers modifiers) {
            QKeyEvent event(QEvent::KeyRelease, key, modifiers);
            QApplication::sendEvent(&edit, &event);
        };
        // Holding modifiers shows the unfinished prefix; letting go walks it back. A modifier
        // key's own event carries the state before it, and modifiers() toggles the key in.
        press(Qt::Key_Control, Qt::NoModifier);
        QCOMPARE(edit.text(), QString("ctrl+"));
        press(Qt::Key_Shift, Qt::ControlModifier);
        QCOMPARE(edit.text(), QString("ctrl+shift+"));
        release(Qt::Key_Shift, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(edit.text(), QString("ctrl+"));
        release(Qt::Key_Control, Qt::ControlModifier);
        QCOMPARE(edit.text(), QString());
        press(Qt::Key_Z, Qt::ControlModifier | Qt::AltModifier);
        QCOMPARE(edit.text(), QString("ctrl+alt+z"));
        // Releasing after a full combination keeps it.
        release(Qt::Key_Control, Qt::ControlModifier | Qt::AltModifier);
        QCOMPARE(edit.text(), QString("ctrl+alt+z"));
        press(Qt::Key_F7);
        QCOMPARE(edit.text(), QString("f7"));
        // Letting go of a lone modifier puts back the value from before it, not an empty one.
        press(Qt::Key_Alt, Qt::NoModifier);
        QCOMPARE(edit.text(), QString("alt+"));
        release(Qt::Key_Alt, Qt::AltModifier);
        QCOMPARE(edit.text(), QString("f7"));
        // So does leaving it unfinished.
        press(Qt::Key_Control, Qt::NoModifier);
        edit.clearFocus();
        QCOMPARE(edit.text(), QString("f7"));
        edit.setFocus();
        // Tab is recorded instead of moving the focus.
        press(Qt::Key_Tab);
        QCOMPARE(edit.text(), QString("tab"));
        press(Qt::Key_Backspace);
        QCOMPARE(edit.text(), QString());
        press(Qt::Key_A, Qt::NoModifier, "a");
        QCOMPARE(edit.text(), QString("a"));
        // Escape is reserved and clears.
        press(Qt::Key_Escape);
        QCOMPARE(edit.text(), QString());
        // The middle button with modifiers records a mouse binding.
        QTest::mousePress(&edit, Qt::MiddleButton, Qt::ShiftModifier, QPoint(5, 5));
        QCOMPARE(edit.text(), QString("shift+") + MOUSE_BUTTON_MIDDLE);
        QVERIFY(edit.property("_captures_inapp_mouse_shortcut").toBool());

        // For shortcuts used inside text fields, typing and caret keys are refused.
        InAppKeyEdit strict(nullptr, false, false);
        strict.show();
        strict.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&strict));
        strict.setFocus();
        const auto strict_press = [&strict](int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier, const QString &text = {}) {
            QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
            QApplication::sendEvent(&strict, &event);
        };
        strict_press(Qt::Key_A, Qt::NoModifier, "a");
        strict_press(Qt::Key_Left);
        QCOMPARE(strict.text(), QString());
        strict_press(Qt::Key_A, Qt::ControlModifier, "\x01");
        QCOMPARE(strict.text(), QString("ctrl+a"));
        // Without mouse support the middle button records nothing.
        QTest::mousePress(&strict, Qt::MiddleButton, Qt::NoModifier, QPoint(5, 5));
        QCOMPARE(strict.text(), QString("ctrl+a"));
    }

    // An input method would insert its text ("·" for the ` key) past the key check.
    void shortcutEditorsTurnTheInputMethodOff() {
        const auto accepts_input_method = [](QWidget *widget) {
            QInputMethodQueryEvent query(Qt::ImEnabled);
            QApplication::sendEvent(widget, &query);
            return query.value(Qt::ImEnabled).toBool();
        };
        QLineEdit plain;
        QVERIFY(accepts_input_method(&plain));
        HotkeyEdit global;
        QVERIFY(!accepts_input_method(global.edit));
        InAppKeyEdit in_app;
        QVERIFY(!accepts_input_method(&in_app));
    }

    // ` is the one typing key that binds alone.
    void theBackquoteKeyBindsAloneAsAGlobalHotkey() {
        HotkeyEdit editor;
        const auto press = [&editor](int key, const QString &text, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
            QApplication::sendEvent(editor.edit, &event);
        };
        editor.setText("f1");
        for (const auto &[key, text] : {std::pair{Qt::Key_A, "a"}, std::pair{Qt::Key_1, "1"}, std::pair{Qt::Key_Semicolon, ";"}}) {
            press(key, text);
            QCOMPARE(editor.text(), QString("f1"));
        }
        press(Qt::Key_QuoteLeft, "`");
        QCOMPARE(editor.text(), QString("`"));
        press(Qt::Key_QuoteLeft, "`", Qt::ControlModifier);
        QCOMPARE(editor.text(), QString("ctrl+`"));
    }

    // Every embedded catalog loads, and a count reads naturally in each language.
    void everyEmbeddedCatalogLoadsWithItsPlurals() {
        const std::vector<std::tuple<QString, QString, QString>> languages = {
            {"en", "1 line", "3 lines"}, {"zh", QString::fromUtf8("1行"), QString::fromUtf8("3行")}, {"zh_TW", QString::fromUtf8("1行"), QString::fromUtf8("3行")},
            {"ja", QString::fromUtf8("1行"), QString::fromUtf8("3行")}, {"ko", QString::fromUtf8("1줄"), QString::fromUtf8("3줄")},
            {"ru", QString::fromUtf8("1 строка"), QString::fromUtf8("3 строки")}};
        for (const auto &[language, one, three] : languages) {
            XmlTranslator translator;
            QVERIFY2(translator.load_from_xml(QString(":/translations/app_%1.xml").arg(language)), qPrintable(language));
            QCoreApplication::installTranslator(&translator);
            const auto uninstall = qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });
            QCOMPARE(QCoreApplication::translate("ClipboardWindow", "%n line(s)", nullptr, 1), one);
            QCOMPARE(QCoreApplication::translate("ClipboardWindow", "%n line(s)", nullptr, 3), three);
        }
    }

    // Every catalog carries the same sources, so a switch never drops a line back to English.
    void catalogsCoverTheSameSources() {
        const QDir dir(QStringLiteral(JIETUBA_TRANSLATIONS_DIR));
        const auto names = dir.entryList({"app_*.xml"}, QDir::Files, QDir::Name);
        QCOMPARE(names.size(), 6);
        QHash<QString, QSet<QString>> sources;
        for (const auto &name : names) {
            QFile file(dir.filePath(name));
            QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(name));
            QXmlStreamReader xml(&file);
            QSet<QString> set;
            while (!xml.atEnd()) {
                if (xml.readNext() == QXmlStreamReader::StartElement && xml.name() == QLatin1String("source"))
                    set.insert(xml.readElementText());
            }
            QVERIFY2(!xml.hasError(), qPrintable(name));
            sources.insert(name, set);
        }
        const auto reference = sources.value(names.first());
        QVERIFY(reference.size() > 1000);
        for (const auto &name : names) {
            const auto difference = reference - sources.value(name);
            QVERIFY2(difference.isEmpty(),
                     qPrintable(QString("%1 misses: %2").arg(name, QStringList(difference.values()).join(", "))));
        }
    }

    // Each font menu: installed common fonts, a separator, then every installed family once.
    static void verify_font_menu(const QComboBox *combo, int first) {
        const auto installed = get_installed_font_families();
        QVERIFY(installed.size() > COMMON_TEXT_FONTS.size());
        // Only what Qt can draw: a font installed after startup would show its name but draw another.
        const auto known = QFontDatabase::families();
        for (const auto &font : installed) {
            QVERIFY2(known.contains(font.family, Qt::CaseInsensitive), qPrintable(font.family));
            QVERIFY2(known.contains(font.display, Qt::CaseInsensitive), qPrintable(font.display));
        }
        int separator = -1;
        for (int i = first; i < combo->count(); ++i)
            if (combo->itemData(i, Qt::AccessibleDescriptionRole).toString() == "separator") separator = i;
        QVERIFY(separator > first);
        for (int i = first; i < separator; ++i) {
            const auto family = font_family_at(combo, i);
            QVERIFY2(get_common_text_fonts().contains(family), qPrintable(family));
            QVERIFY2(std::any_of(installed.begin(), installed.end(), [&](const FontFamilyName &f) { return f.family == family; }), qPrintable(family));
        }
        QCOMPARE(combo->count() - separator - 1, installed.size());
        QSet<QString> families;
        for (int i = separator + 1; i < combo->count(); ++i) {
            QCOMPARE(combo->itemText(i), installed[i - separator - 1].display);
            families.insert(font_family_at(combo, i).toLower());
            if (i > separator + 1) QVERIFY(combo->itemText(i - 1).compare(combo->itemText(i), Qt::CaseInsensitive) <= 0);
        }
        QCOMPARE(families.size(), installed.size());
        QVERIFY(families.contains("arial"));
    }

    static QString uncommon_family(const QComboBox *combo) {
        for (int i = combo->count() - 1; i >= 0; --i)
            if (const auto family = font_family_at(combo, i); !get_common_text_fonts().contains(family)) return family;
        return {};
    }

    // A family the menu offers is kept; one that is not installed falls back to the default.
    void installedFontsPassTheTextFontCheck() {
        const int font_id = QFontDatabase::addApplicationFont(system_font_file("consola.ttf"));
        QVERIFY(font_id >= 0);
        const auto family = QFontDatabase::applicationFontFamilies(font_id).value(0);
        QVERIFY(!get_common_text_fonts().contains(family));
        const QString zh("zh");
        QCOMPARE(normalize_text_font_family(family, &zh), family);
        QCOMPARE(normalize_text_font_family(family.toLower(), &zh), family.toLower());
        QCOMPARE(normalize_text_font_family("No Such Font Family", &zh), get_default_text_font_for_language(&zh));
        QCOMPARE(normalize_text_font_family(QString(), &zh), get_default_text_font_for_language(&zh));
        QCOMPARE(normalize_text_font_family("SimSun", &zh), ON_MAC ? get_default_text_font_for_language(&zh) : QString("SimSun"));
    }

    // The panels' stylesheet makes every widget transparent; a combo list left to it opens as a
    // see-through window, which Windows shows black.
    void everyPanelsComboListsOpenOnWhite() {
        std::vector<std::unique_ptr<QWidget>> panels;
        panels.push_back(std::make_unique<ArrowSettingsPanel>());
        panels.push_back(std::make_unique<ShapeSettingsPanel>());
        panels.push_back(std::make_unique<PaintSettingsPanel>());
        panels.push_back(std::make_unique<TextSettingsPanel>());
        auto number = std::make_unique<NumberSettingsPanel>();
        number->set_label_section_visible(true);
        panels.push_back(std::move(number));
        panels.push_back(std::make_unique<MosaicSettingsPanel>());
        panels.push_back(std::make_unique<WatermarkSettingsPanel>());
        auto translation = std::make_unique<TranslationPanel>();
        translation->set_providers({{"deepl", "DeepL API"}, {"baidu", "Baidu"}}, "baidu");
        translation->set_expanded(true);
        panels.push_back(std::move(translation));
        int checked = 0;
        for (const auto &panel : panels) {
            panel->show();
            const auto combos = panel->findChildren<QComboBox *>();
            for (int index = 0; index < combos.size(); ++index) {
                auto *combo = combos[index];
                if (combo->count() == 0) continue;
                combo->showPopup();
                QApplication::processEvents();
                const QImage list = combo->view()->grab().toImage();
                // Inside the border, in the padding under the last row.
                const QColor below(list.pixelColor(list.width() / 2, list.height() - 2));
                QVERIFY2(below.alpha() == 255 && below.lightness() > 240,
                         qPrintable(QString("%1 combo %2: %3").arg(panel->metaObject()->className()).arg(index).arg(below.name(QColor::HexArgb))));
                combo->hidePopup();
                ++checked;
            }
        }
        // The number panel's three label combos are among them.
        QVERIFY(checked >= 3);
    }

    // ---- Colour dialog ----

    void colorTextParsesAndFormatsEachFormat() {
        using D = ColorPickerDialog;
        const QColor blue("#3366CC");
        QCOMPARE(D::parse_color(D::HEX, "#3366cc")->color, blue);
        QCOMPARE(D::parse_color(D::HEX, " 36c ")->color, blue);
        const auto translucent = D::parse_color(D::HEX, "3366CC80");
        QVERIFY(translucent && translucent->has_alpha);
        QCOMPARE(translucent->color.alpha(), 128);
        QVERIFY(!D::parse_color(D::HEX, "#3366C").has_value());
        QVERIFY(!D::parse_color(D::HEX, "#GG0000").has_value());
        QCOMPARE(D::parse_color(D::RGB, "51, 102, 204")->color, blue);
        QCOMPARE(D::parse_color(D::RGB, "rgb(51 102 204)")->color, blue);
        QVERIFY(!D::parse_color(D::RGB, "256, 0, 0").has_value());
        QVERIFY(!D::parse_color(D::RGB, "51, 102").has_value());
        QVERIFY(!D::parse_color(D::RGB, "51, -1, 204").has_value());
        // hsl(220, 60%, 50%): chroma 0.6, so channels 0.2 / 0.4 / 0.8.
        QCOMPARE(D::parse_color(D::HSL, "220, 60%, 50%")->color, blue);
        QCOMPARE(D::parse_color(D::HSL, "hsl(220deg 60% 50%)")->color, blue);
        QCOMPARE(D::parse_color(D::HSL, "360, 100%, 50%")->color, QColor(255, 0, 0));
        QVERIFY(!D::parse_color(D::HSL, "220, 120%, 50%").has_value());
        QCOMPARE(D::parse_color(D::HSV, "hsv(220deg 75% 80%)")->color, blue);
        QCOMPARE(D::parse_color(D::HSV, "360, 100, 100")->color, QColor(255, 0, 0));
        QVERIFY(!D::parse_color(D::HSV, "220, 101, 80").has_value());
        QVERIFY(!D::parse_color(D::HSV, "361, 75, 80").has_value());
        QCOMPARE(D::format_color(D::HEX, blue), QString("#3366CC"));
        QCOMPARE(D::format_color(D::RGB, blue), QString("51, 102, 204"));
        QCOMPARE(D::format_color(D::HSV, blue), QString("220, 75%, 80%"));
        QCOMPARE(D::format_color(D::HSV, QColor(128, 128, 128), 0.5), QString("180, 0%, 50%"));
        QCOMPARE(D::format_color(D::HSL, blue), QString("220, 60%, 50%"));
        // A grey has no hue of its own and shows the one it is given.
        QCOMPARE(D::format_color(D::HSL, QColor(128, 128, 128), 0.5), QString("180, 0%, 50%"));
    }

    void colorDialogFollowsTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        get_dialog_scale().set_percent(100);
        ColorPickerDialog normal(QColor("#3366CC"));
        QCOMPARE(normal.size(), QSize(260, 380));
        QCOMPARE(normal.square->field_rect().size(), QSizeF(244, 199));
        QCOMPARE(normal.format_combo->size(), QSize(61, 30));
        QCOMPARE(normal.value_group->size(), QSize(181, 30));
        QVERIFY(normal.ok_button->width() >= 60);
        QCOMPARE(normal.ok_button->height(), 31);
        QCOMPARE(normal.eyedropper_button->size(), QSize(32, 33));
        // Track ends in line with the eyedropper's right side plus the gap, thumbs whole at both ends.
        QCOMPARE(normal.hue_slider->track_rect().height(), 10.0);
        get_dialog_scale().set_percent(150);
        ColorPickerDialog large(QColor("#3366CC"));
        // Rounded half to even: 298.5 -> 298, 91.5 -> 92, 46.5 -> 46.
        QCOMPARE(large.width(), 390);
        QCOMPARE(large.square->field_rect().size(), QSizeF(366, 298));
        QCOMPARE(large.format_combo->size(), QSize(92, 45));
        QVERIFY(large.ok_button->width() >= 90);
        QCOMPARE(large.ok_button->height(), 46);
        QCOMPARE(large.hue_slider->track_rect().height(), 15.0);
        normal.value_edit->ensurePolished();
        large.value_edit->ensurePolished();
        QCOMPARE(normal.value_edit->font().pixelSize(), 14);
        QCOMPARE(large.value_edit->font().pixelSize(), 21);
        get_ui_scale().set_percent(200);
        ColorPickerDialog panels_scaled(QColor("#3366CC"));
        QCOMPARE(panels_scaled.size(), large.size());
    }

    // Settings cards, switches and buttons are window-scale widgets: they follow it and ignore the panel scale.
    void settingsControlsFollowTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        struct Built {
            std::unique_ptr<SwitchSettingCard> card;
            int sub_height, button_height, combo_height;
        };
        const auto build = [](int window, int panel) {
            get_dialog_scale().set_percent(window);
            get_ui_scale().set_percent(panel);
            Built built{std::make_unique<SwitchSettingCard>(IconSource{}, "Title", "Description"), 0, 0, 0};
            auto *card = built.card.get();
            auto *sub = new SubSwitchSettingCard("Sub", "", card);
            auto *button = new PushButton("Edit", card);
            auto *combo = new ComboBox(card);
            combo->addItem("One");
            configure_dialog_controls(*card);
            built.sub_height = sub->minimumHeight();
            button->ensurePolished();
            combo->ensurePolished();
            built.button_height = button->sizeHint().height();
            built.combo_height = combo->sizeHint().height();
            return built;
        };
        {
            const auto built = build(100, 100);
            QCOMPARE(built.card->minimumHeight(), 68);
            QCOMPARE(built.sub_height, 52);
            QCOMPARE(built.card->switchButton->size(), QSize(40, 20));
            QCOMPARE(built.card->iconBadge->size(), QSize(20, 20));
            QCOMPARE(built.button_height, 32);
            QCOMPARE(built.combo_height, 32);
        }
        {
            const auto built = build(150, 100);
            QCOMPARE(built.card->minimumHeight(), 102);
            QCOMPARE(built.sub_height, 78);
            QCOMPARE(built.card->switchButton->size(), QSize(60, 30));
            QCOMPARE(built.card->iconBadge->size(), QSize(30, 30));
            QCOMPARE(built.button_height, 48);
            QCOMPARE(built.combo_height, 48);
        }
        {
            const auto built = build(100, 200);
            QCOMPARE(built.card->minimumHeight(), 68);
            QCOMPARE(built.sub_height, 52);
            QCOMPARE(built.card->switchButton->size(), QSize(40, 20));
            QCOMPARE(built.button_height, 32);
            QCOMPARE(built.combo_height, 32);
        }
    }

    // An overlay of the capture, so it follows the panel scale and ignores the window scale.
    void screenshotCountdownFollowsThePanelScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        get_dialog_scale().set_percent(100);
        get_ui_scale().set_percent(100);
        ScreenshotCountdown normal(nullptr);
        QCOMPARE(normal.size(), QSize(96, 96));
        get_dialog_scale().set_percent(150);
        ScreenshotCountdown window_scaled(nullptr);
        QCOMPARE(window_scaled.size(), normal.size());
        get_ui_scale().set_percent(150);
        ScreenshotCountdown panel_scaled(nullptr);
        QCOMPARE(panel_scaled.size(), QSize(144, 144));
    }

    // Every colour control goes through choose_color; the style setting picks the dialog.
    void chooseColorFollowsTheStyleSetting() {
        QVERIFY(!use_system_color_dialog(config_));
        on_next_modal([](QWidget *modal) {
            auto *dialog = qobject_cast<ColorPickerDialog *>(modal);
            QVERIFY(dialog);
            dialog->setCurrentColor(QColor("#00AA00"));
            dialog->accept();
        });
        auto chosen = choose_color(QColor("#123456"));
        QVERIFY(chosen.has_value());
        QCOMPARE(*chosen, QColor("#00AA00"));

        config_->set_app_setting("color_picker_style", "system");
        QVERIFY(use_system_color_dialog(config_));
        QList<QColor> seen;
        const auto record = [&seen](const QColor &color) { seen.append(color); };
        // Without the alpha channel the system dialog reports opaque colours too.
        on_next_modal([](QWidget *modal) {
            auto *dialog = qobject_cast<QColorDialog *>(modal);
            QVERIFY(dialog);
            QVERIFY(!dialog->testOption(QColorDialog::ShowAlphaChannel));
            QCOMPARE(dialog->windowTitle(), QString("Mask"));
            dialog->setCurrentColor(QColor(17, 34, 51, 90));
            dialog->accept();
        });
        chosen = choose_color(QColor("#123456"), nullptr, "Mask", ColorPickerDialog::NoOption, record);
        QVERIFY(chosen.has_value());
        QCOMPARE(*chosen, QColor(17, 34, 51));
        QVERIFY(!seen.isEmpty());
        QCOMPARE(seen.last(), QColor(17, 34, 51));
        // A cancel hands the initial colour back to the live callback.
        seen.clear();
        on_next_modal([](QWidget *modal) {
            auto *dialog = qobject_cast<QColorDialog *>(modal);
            QVERIFY(dialog);
            QVERIFY(dialog->testOption(QColorDialog::ShowAlphaChannel));
            QCOMPARE(dialog->windowTitle(), i18n_tr("Select Color", "ColorPickerDialog"));
            dialog->setCurrentColor(QColor("#FF0000"));
            dialog->reject();
        });
        QVERIFY(!choose_color(QColor("#123456"), nullptr, {}, ColorPickerDialog::ShowAlphaChannel, record).has_value());
        QVERIFY(seen.contains(QColor("#FF0000")));
        QCOMPARE(seen.last(), QColor("#123456"));
        // The panels' colour button opens the same choice.
        ColorPickerButton button(QColor("red"), true);
        on_next_modal([](QWidget *modal) {
            auto *dialog = qobject_cast<QColorDialog *>(modal);
            QVERIFY(dialog);
            dialog->setCurrentColor(QColor("#00AA00"));
            dialog->accept();
        });
        button.click();
        QCOMPARE(button.color(), QColor("#00AA00"));
    }

    // The QColorDialog eyedropper: the dialog grabs mouse and keyboard with a cross cursor and
    // previews the pixel under the pointer; a release picks there with the dialog's opacity,
    // Esc restores the colour, hue included. Space toggles it, Enter picks and accepts.
    void eyedropperPreviewsPicksAndRestores() {
        // Red left of x = 50, blue from there.
        ColorPickerDialog::set_screen_sampler_for_test([](const QPoint &pt) { return pt.x() < 50 ? QColor(255, 0, 0) : QColor(0, 0, 255); });
        const auto reset_sampler = qScopeGuard([] { ColorPickerDialog::set_screen_sampler_for_test({}); });
        const QColor start(0, 255, 0, 128);
        ColorPickerDialog dialog(start);
        dialog.show();
        dialog.move(300, 200);
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        const auto move_to = [&dialog](int x, int y) {
            QMouseEvent move(QEvent::MouseMove, dialog.mapFromGlobal(QPointF(x, y)), QPointF(x, y), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&dialog, &move);
        };
        const auto release = [&dialog] {
            const QPointF global = QCursor::pos();
            QMouseEvent up(QEvent::MouseButtonRelease, dialog.mapFromGlobal(global), global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&dialog, &up);
        };

        QCursor::setPos(10, 10);
        dialog.eyedropper_button->click();
        QVERIFY(dialog.picking_screen());
        QVERIFY(dialog.eyedropper_button->isChecked());
        QCOMPARE(dialog.eyedropper_button->grab().toImage().pixelColor(4, 4), QColor("#58748D"));
        QCOMPARE(QWidget::mouseGrabber(), &dialog);
        QCOMPARE(QWidget::keyboardGrabber(), &dialog);
        QVERIFY(QApplication::overrideCursor());
        QCOMPARE(QApplication::overrideCursor()->shape(), Qt::CrossCursor);
        QVERIFY(dialog.pick_catcher()->isVisible());
        QCOMPARE(dialog.currentColor(), QColor(255, 0, 0, 128));
        move_to(80, 10);
        QCOMPARE(dialog.currentColor(), QColor(0, 0, 255, 128));
        // Outside the dialog the timer follows the pointer and keeps the catcher under it.
        QCursor::setPos(20, 30);
        QTRY_COMPARE(dialog.currentColor(), QColor(255, 0, 0, 128));
        QCOMPARE(dialog.pick_catcher()->geometry(), QRect(18, 28, 5, 5));
        QTest::keyClick(&dialog, Qt::Key_Escape);
        QVERIFY(!dialog.picking_screen());
        QVERIFY(dialog.isVisible());
        QCOMPARE(dialog.currentColor(), start);
        QVERIFY(close_to(dialog.square->hue(), 120.0 / 360));
        QVERIFY(!dialog.eyedropper_button->isChecked());
        QVERIFY(!QWidget::mouseGrabber());
        QVERIFY(!QWidget::keyboardGrabber());
        QVERIFY(!QApplication::overrideCursor());
        QVERIFY(!dialog.pick_catcher()->isVisible());

        // The release picks where the pointer is.
        dialog.eyedropper_button->click();
        move_to(10, 10);
        QCursor::setPos(80, 10);
        release();
        QVERIFY(!dialog.picking_screen());
        QCOMPARE(dialog.currentColor(), QColor(0, 0, 255, 128));

        // Space starts and picks; Enter picks and accepts. Offscreen windows take the activation
        // when shown, the catcher too, and the shortcut needs the dialog active.
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        QCOMPARE(QApplication::focusWidget(), &dialog);
        QCursor::setPos(10, 10);
        QTest::keyClick(&dialog, Qt::Key_Space);
        QVERIFY(dialog.picking_screen());
        QTest::keyClick(&dialog, Qt::Key_Space);
        QVERIFY(!dialog.picking_screen());
        QCOMPARE(dialog.currentColor(), QColor(255, 0, 0, 128));
        dialog.eyedropper_button->click();
        QCursor::setPos(80, 10);
        QTest::keyClick(&dialog, Qt::Key_Return);
        QVERIFY(!dialog.picking_screen());
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QCOMPARE(dialog.selectedColor(), QColor(0, 0, 255, 128));
        QVERIFY(!QWidget::mouseGrabber());

        // Closing the dialog ends it.
        ColorPickerDialog closing(start);
        closing.show();
        closing.eyedropper_button->click();
        QVERIFY(closing.picking_screen());
        closing.reject();
        QVERIFY(!closing.picking_screen());
        QVERIFY(!QWidget::mouseGrabber());
        QVERIFY(!QApplication::overrideCursor());
    }

    // On the real desktop the catcher sits under the pointer, so the click lands on it rather
    // than on the window below, and the never-painted catcher stays out of the screen grab.
    void eyedropperCatcherTakesTheClickOnTheDesktop() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
#ifdef Q_OS_WIN
        const QRect area = QGuiApplication::primaryScreen()->availableGeometry();
        QWidget target;
        target.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        target.setStyleSheet("background: #c81e3c;");
        target.setGeometry(area.left() + 40, area.top() + 40, 80, 80);
        target.show();
        QVERIFY(QTest::qWaitForWindowExposed(&target));
        ColorPickerDialog dialog(QColor(0, 128, 0));
        dialog.show();
        dialog.move(area.left() + 200, area.top() + 40);
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        const QPoint saved = QCursor::pos();
        const auto restore_pointer = qScopeGuard([saved] { QCursor::setPos(saved); });
        const QPoint over = target.geometry().center();
        const auto top_at = [](const QPoint &pt) { return GetAncestor(WindowFromPoint(POINT{pt.x(), pt.y()}), GA_ROOT); };
        dialog.eyedropper_button->click();
        QVERIFY(dialog.picking_screen());
        QCursor::setPos(over);
        QTRY_COMPARE(dialog.currentColor(), QColor(0xc8, 0x1e, 0x3c));
        QCOMPARE(top_at(over), reinterpret_cast<HWND>(dialog.pick_catcher()->winId()));
        QCOMPARE(QWidget::mouseGrabber(), &dialog);
        QTest::keyClick(&dialog, Qt::Key_Escape);
        QVERIFY(!dialog.picking_screen());
        QCOMPARE(dialog.currentColor(), QColor(0, 128, 0));
        QCOMPARE(top_at(over), reinterpret_cast<HWND>(target.winId()));
#endif
    }

    // A script none of the UI fonts covers takes the font Windows picks for it: Qt does so only with
    // scripts/qt_patches applied, and otherwise ranks every installed font first (Tahoma for Thai).
    void uiFontFallsBackToTheFontWindowsPicks() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        QFont font;
        font.setFamilies(FONT_FAMILIES());
        font.setPixelSize(16);
        QTextLayout layout(QStringLiteral("\u0e20\u0e32\u0e29\u0e32\u0e44\u0e17\u0e22"), font);
        layout.beginLayout();
        layout.createLine();
        layout.endLayout();
        const auto runs = layout.glyphRuns();
        QVERIFY(!runs.isEmpty());
        QCOMPARE(runs.first().rawFont().familyName(), QString("Leelawadee UI"));
    }
};

QTEST_MAIN(UiWidgetTests)
#include "test_ui_widgets.moc"
