#include "app/permission_guide.h"
#include "app/welcome/pages.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_dialog.h"
#include <QApplication>
#include <QLabel>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QtTest>
#include <set>

using namespace jietuba;
using permissions::Kind;

namespace {
QList<StandardDialog *> guides() {
    QList<StandardDialog *> found;
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *dialog = qobject_cast<StandardDialog *>(widget); dialog && dialog->isVisible()) found.append(dialog);
    return found;
}
QPushButton *button(QDialog *dialog, const char *name) { return dialog->findChild<QPushButton *>(name); }
QString state_text(QDialog *dialog) { return dialog->findChild<QLabel *>("permission_state")->text(); }
}

class PermissionGuideTests : public QObject {
    Q_OBJECT
private:
    std::set<Kind> granted_;
    int quits_ = 0;

private slots:
    void init() {
        granted_.clear();
        quits_ = 0;
        permissions::set_allowed_for_test([this](Kind kind) { return granted_.contains(kind); });
        install_permission_guide([this] { ++quits_; });
    }

    void cleanup() {
        for (auto *dialog : guides()) delete dialog;
        permissions::set_guide({});
        permissions::set_allowed_for_test({});
    }

    void ensureShowsOneGuide() {
        granted_ = {Kind::Accessibility};
        QVERIFY(permissions::ensure(Kind::Accessibility));
        QCOMPARE(guides().size(), 0);
        QVERIFY(!permissions::ensure(Kind::ScreenRecording));
        QCOMPARE(guides().size(), 1);
        QPointer<StandardDialog> first = guides().first();
        QVERIFY(first->label->text().contains("jietuba"));
        // Sized by its content, not the default window size.
        QVERIFY(first->height() < 480);
        QVERIFY(!permissions::ensure(Kind::ScreenRecording));
        QCOMPARE(guides().size(), 1);
        QCOMPARE(guides().first(), first.data());
        // Another permission takes its place.
        granted_.clear();
        QVERIFY(!permissions::ensure(Kind::Accessibility));
        QCOMPARE(guides().size(), 1);
        QVERIFY(!first);
    }

    void closesOnceAllowed() {
        QPointer<QDialog> dialog = show_permission_guide(Kind::Accessibility);
        QVERIFY(button(dialog, "permission_open"));
        QVERIFY(button(dialog, "permission_later"));
        QVERIFY(!button(dialog, "permission_reopen"));
        const QString refused = state_text(dialog);
        granted_ = {Kind::Accessibility};
        QTRY_VERIFY_WITH_TIMEOUT(dialog && state_text(dialog) != refused, 2500);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog, 3000);
    }

    void screenRecordingStaysAndReopens() {
        QPointer<QDialog> dialog = show_permission_guide(Kind::ScreenRecording);
        QVERIFY(button(dialog, "permission_reopen"));
        const QString refused = state_text(dialog);
        granted_ = {Kind::ScreenRecording};
        QTRY_VERIFY_WITH_TIMEOUT(state_text(dialog) != refused, 2500);
        QTest::qWait(1800);
        QVERIFY(dialog && dialog->isVisible());
        button(dialog, "permission_reopen")->click();
        // On macOS only a bundle can be opened again, which a test program is not.
        QCOMPARE(quits_, ON_MAC ? 0 : 1);
    }

    // A quit that was called off must not start a second copy later.
    void reopensOnlyOnceTheProgramHasEnded() {
#ifdef Q_OS_WIN
        QSKIP("needs /bin/sh");
#else
        const auto run = [](qint64 pid) {
            QProcess shell;
            shell.start("/bin/sh", reopen_arguments(pid, "a.app", "/bin/echo", 2));
            return shell.waitForFinished() ? shell.readAllStandardOutput() : QByteArray("hung");
        };
        QCOMPARE(run(QCoreApplication::applicationPid()), QByteArray());
        QProcess ended;
        ended.start("/bin/sh", {"-c", "exit 0"});
        const qint64 pid = ended.processId();
        QVERIFY(ended.waitForFinished());
        // echo takes the -n meant for open.
        QCOMPARE(run(pid), QByteArray("a.app"));
#endif
    }

    void laterCloses() {
        QPointer<QDialog> dialog = show_permission_guide(Kind::Accessibility);
        button(dialog, "permission_later")->click();
        QTRY_VERIFY(!dialog);
    }

    void followsTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        const int normal = show_permission_guide(Kind::Accessibility)->sizeHint().width();
        for (auto *dialog : guides()) delete dialog;
        get_ui_scale().set_percent(200);
        QCOMPARE(show_permission_guide(Kind::Accessibility)->sizeHint().width(), normal);
        for (auto *dialog : guides()) delete dialog;
        get_dialog_scale().set_percent(150);
        QVERIFY(show_permission_guide(Kind::Accessibility)->sizeHint().width() >= 660);
    }

    void everyButtonFitsInEveryLanguage() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() == "offscreen") QSKIP("needs real fonts");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                for (const Kind kind : {Kind::ScreenRecording, Kind::Accessibility}) {
                    auto *dialog = qobject_cast<StandardDialog *>(show_permission_guide(kind));
                    QVERIFY(QTest::qWaitForWindowExposed(dialog));
                    for (auto *each : dialog->button_box->buttons()) {
                        QVERIFY2(each->width() >= each->sizeHint().width(), qPrintable(QString("%1 %2").arg(code, each->property("text").toString())));
                        QVERIFY(dialog->rect().contains(QRect(each->mapTo(dialog, QPoint()), each->size())));
                    }
                    delete dialog;
                }
            }
        }
    }

    void theWizardPageFollowsThePermissions() {
        PermissionPage page;
        const auto states = [&page] {
            QStringList found;
            for (auto *label : page.findChildren<QLabel *>())
                if (label->text().startsWith(QChar(0x2713))) found << label->text();
            return found.size();
        };
        QCOMPARE(states(), 0);
        granted_ = {Kind::Accessibility};
        QTRY_COMPARE_WITH_TIMEOUT(states(), 1, 3000);
        QSignalSpy reopen(&page, &PermissionPage::reopen_requested);
        const auto button = [&page]() -> QPushButton * {
            for (auto *each : page.findChildren<QPushButton *>())
                if (!each->isHidden() && each->property("text").toString() == welcome_tr("重新打开截图吧")) return each;
            return nullptr;
        };
        QVERIFY(button());
        button()->click();
        QCOMPARE(reopen.size(), 1);
        granted_ = {Kind::Accessibility, Kind::ScreenRecording};
        QTRY_COMPARE_WITH_TIMEOUT(states(), 2, 3000);
        QVERIFY(!button());
    }

    void theWizardPageFitsInEveryLanguage() {
        if (QGuiApplication::platformName() == "offscreen") QSKIP("needs real fonts");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        QStringList problems;
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                PermissionPage page;
                page.setAttribute(Qt::WA_DontShowOnScreen);
                configure_dialog_controls(page);
                // The room the wizard's window leaves a page.
                page.illus_area->hide();
                page.resize(dialog_scaled(516), dialog_scaled(440));
                page.show();
                QTest::qWait(60);
                const QString where = QString("%1 %2%").arg(code).arg(percent);
                for (auto *label : page.findChildren<QLabel *>()) {
                    if (!label->isVisible() || label->text().isEmpty()) continue;
                    if (!page.rect().contains(QRect(label->mapTo(&page, QPoint()), label->size()))) problems << QString("%1: %2 leaves the page").arg(where, label->text());
                    const int height = label->wordWrap() ? label->heightForWidth(label->width()) : label->sizeHint().height();
                    if (label->height() < height) problems << QString("%1: %2 needs height %3, has %4").arg(where, label->text()).arg(height).arg(label->height());
                    if (!label->wordWrap() && label->width() < label->sizeHint().width()) problems << QString("%1: %2 is cut").arg(where, label->text());
                }
                for (auto *each : page.findChildren<QPushButton *>())
                    if (each->isVisible() && each->width() < each->sizeHint().width()) problems << QString("%1: button %2 is cut").arg(where, each->property("text").toString());
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }
};

QTEST_MAIN(PermissionGuideTests)
#include "test_permission_guide.moc"
