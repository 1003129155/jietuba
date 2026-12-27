#include "clipboard/core/manager.h"
#include "app/bootstrap.h"
#include "core/constants.h"
#include "core/elevation.h"
#include "core/package_identity.h"
#include "core/global_hotkey.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/startup_task.h"
#include "settings/tool_settings.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSemaphore>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <atomic>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace jietuba;
#ifndef Q_OS_WIN
// The Windows headers define this as a macro of the same value.
using global_hotkey::MOD_NOREPEAT;
#endif

namespace {
const QString EXE = R"(C:\Apps\Jietuba & Co\jietuba_lite.exe)";
const QString USER = R"(PC\user)";
// A program that is not on disk.
const QString GONE = R"(C:\Gone\jietuba_lite.exe)";

// Records schtasks calls; /Query answers from command (nullopt = no task). Calls through UAC are
// recorded in elevated_calls as well and answer elevated_code when set (-1: UAC cancelled).
struct FakeSchtasks {
    std::optional<QString> command;
    QMap<QString, int> codes;
    QStringList calls;
    QStringList elevated_calls;
    std::optional<int> elevated_code;
    QByteArray created_xml;
    std::function<void()> on_run;

    std::pair<int, QByteArray> elevated(const QStringList &args) {
        elevated_calls << args.value(0);
        if (elevated_code) return {*elevated_code, {}};
        return (*this)(args);
    }

    std::pair<int, QByteArray> operator()(const QStringList &args) {
        const QString verb = args.value(0);
        calls << verb;
        if (codes.contains(verb)) return {codes.value(verb), {}};
        if (verb == "/Query") {
            if (!command) return {1, {}};
            // Like the real output: UTF-8 bytes and CR CR LF line ends under a UTF-16 declaration.
            return {0, elevation::build_task_xml(*command, USER).replace("\n", "\r\r\n").toUtf8()};
        }
        if (verb == "/Create") {
#ifdef Q_OS_WIN
            // Opened like schtasks does: sharing reads only, so a writer still holding the file fails here.
            const std::wstring path = args.value(args.indexOf("/XML") + 1).toStdWString();
            HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (handle == INVALID_HANDLE_VALUE) return {1, {}};
            char buffer[8192];
            DWORD read = 0;
            while (ReadFile(handle, buffer, sizeof(buffer), &read, nullptr) && read > 0) created_xml.append(buffer, static_cast<qsizetype>(read));
            CloseHandle(handle);
#else
            QFile file(args.value(args.indexOf("/XML") + 1));
            if (!file.open(QIODevice::ReadOnly)) return {1, {}};
            created_xml.append(file.readAll());
#endif
            command = EXE;
        }
        if (verb == "/Delete") {
            if (!command) return {1, {}};
            command.reset();
        }
        if (verb == "/Run" && on_run) on_run();
        return {0, {}};
    }
};

// A fake schtasks and environment for one test; the real ones come back afterwards.
struct ElevationFixture {
    std::shared_ptr<FakeSchtasks> fake = std::make_shared<FakeSchtasks>();
    explicit ElevationFixture(const QString &state) {
        elevation::set_schtasks_runner_for_test([fake = fake](const QStringList &args) { return (*fake)(args); });
        elevation::set_elevated_schtasks_runner_for_test([fake = fake](const QStringList &args) { return fake->elevated(args); });
        elevation::set_environment_for_test(EXE, state, USER);
    }
    ~ElevationFixture() {
        elevation::set_schtasks_runner_for_test({});
        elevation::set_elevated_schtasks_runner_for_test({});
        elevation::set_environment_for_test(std::nullopt, std::nullopt, std::nullopt);
        elevation::set_self_launcher_for_test({});
    }
};

void write_record(const QString &path, const QByteArray &content) {
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(content);
}
}

// Expected values come from the Python reference (scripts/generate_core_fixtures.py).
class CoreTests : public QObject {
    Q_OBJECT
    QJsonObject fixtures_;
private slots:
    void initTestCase() {
        QFile file(JIETUBA_CORE_FIXTURE_PATH);
        QVERIFY(file.open(QIODevice::ReadOnly));
        fixtures_ = QJsonDocument::fromJson(file.readAll()).object();
        QVERIFY(!fixtures_.isEmpty());
    }
    void levelNames() {
        const auto names = fixtures_["level_names"].toObject();
        for (auto it = names.begin(); it != names.end(); ++it) QCOMPARE(LogLevel::name(it.key().toInt()), it.value().toString());
    }
    void renderTranslatedTemplates() {
        int checked = 0;
        for (const auto &value : fixtures_["render"].toArray()) {
            const auto item = value.toObject();
            // The reference raises KeyError for a missing field; the translation logs the raw template instead.
            const auto expected = item["expected"].isNull() ? item["template"].toString() : item["expected"].toString();
            LogMsg::Args args;
            const auto object = item["args"].toObject();
            for (auto it = object.begin(); it != object.end(); ++it) args.emplace_back(it.key(), it.value().toVariant());
            set_language(item["language"].toString());
            QCOMPARE(LogMsg(item["template"].toString(), args, true).render(), expected);
            ++checked;
        }
        QVERIFY(checked > 100);
        set_language("ja");
    }

    void globalHotkeyRoutesAndParsing() {
        const auto cases = fixtures_["global_hotkey"].toObject();
        int checked = 0;
        for (const auto &value : cases["route"].toArray()) {
            const auto item = value.toObject();
            const QString text = item["text"].toString();
            // Bound alone here, unlike in the reference.
#ifdef Q_OS_WIN
            const bool backquote = QStringList{"`", "oem3", "backquote", "grave"}.contains(text);
            QCOMPARE(global_hotkey::route_name(global_hotkey::route(text)), backquote ? QString("register") : item["route"].toString());
#endif
            std::optional<std::pair<int, int>> parsed;
            try {
                parsed = global_hotkey::parse_hotkey(text);
            } catch (const std::invalid_argument &) {
            }
            if (item["parsed"].isNull()) {
                QVERIFY2(!parsed, qPrintable(text));
            } else {
                QVERIFY2(parsed, qPrintable(text));
                QCOMPARE(parsed->first, item["parsed"].toArray()[0].toInt());
                QCOMPARE(parsed->second, item["parsed"].toArray()[1].toInt());
            }
            ++checked;
        }
        QVERIFY(checked > 500);
#ifdef Q_OS_MACOS
        // macOS routes by its own keyboard and system shortcuts; "ctrl" is the Command key.
        using global_hotkey::Route;
        QCOMPARE(global_hotkey::route(""), Route::Unset);
        QCOMPARE(global_hotkey::route("mouseback"), Route::Mouse);
        QCOMPARE(global_hotkey::route("ctrl+alt+1"), Route::Register);
        QCOMPARE(global_hotkey::route("f5"), Route::Register);
        QCOMPARE(global_hotkey::route("`"), Route::Register);
        QCOMPARE(global_hotkey::route("a"), Route::Invalid);
        QCOMPARE(global_hotkey::route("ctrl+nothing"), Route::Invalid);
        // A Mac keyboard has no PrtSc; Command+Shift+3 is the system's screenshot.
        QCOMPARE(global_hotkey::route("ctrl+printscreen"), Route::Invalid);
        QCOMPARE(global_hotkey::route("ctrl+shift+3"), Route::Reserved);
#endif
    }
    void globalHotkeyFormatting() {
        const auto cases = fixtures_["global_hotkey"].toObject();
        for (const auto &value : cases["format"].toArray()) {
            const auto item = value.toObject();
            const auto text = global_hotkey::format_hotkey(item["mods"].toInt(), item["vk"].toInt());
            if (item["expected"].isNull()) QVERIFY(!text);
            else QCOMPARE(text.value_or("<none>"), item["expected"].toString());
        }
#ifdef Q_OS_WIN
        for (const auto &value : cases["route_of"].toArray()) {
            const auto item = value.toObject();
            const int mods = item["mods"].toInt(), vk = item["vk"].toInt();
            const bool backquote = !(mods & ~MOD_NOREPEAT) && vk == 0xC0;
            QCOMPARE(global_hotkey::route_name(global_hotkey::route_of(mods, vk)), backquote ? QString("register") : item["expected"].toString());
        }
#endif
        const auto names = cases["modifier_names"].toObject();
        for (auto it = names.begin(); it != names.end(); ++it) {
            QStringList expected;
            for (const auto &name : it.value().toArray()) expected.append(name.toString());
            QCOMPARE(global_hotkey::modifier_names(it.key().toInt()), expected);
            QCOMPARE(global_hotkey::modifier_mask(expected), it.key().toInt());
        }
    }
    // Alone, the hook takes PrtSc, and function keys only for a hook-first hotkey.
    void hookBindsFunctionKeysAloneOnlyWhenHookFirst() {
#ifndef Q_OS_WIN
        // No hook takes a hotkey over outside Windows.
        QVERIFY(!global_hotkey::hook_can_bind(global_hotkey::MOD_CONTROL, 'A'));
        QVERIFY(!global_hotkey::hook_can_bind(0, 0x70, true));
#else
        using namespace global_hotkey;
        QVERIFY(hook_can_bind(MOD_CONTROL, 'A'));
        QVERIFY(hook_can_bind(0, VK_SNAPSHOT));
        QVERIFY(!hook_can_bind(0, 0x7B));
        QVERIFY(hook_can_bind(0, 0x7B, true));
        QVERIFY(hook_can_bind(0, 0x70, true));
        QVERIFY(hook_can_bind(0, 0x87, true));
        QVERIFY(!hook_can_bind(0, 0x88, true));
        QVERIFY(!hook_can_bind(0, 0x24, true));
        QVERIFY(!hook_can_bind(0, 'A', true));
#endif
    }

    void elevationTaskXml() {
        const auto cases = fixtures_["elevation_task_xml"].toArray();
        QVERIFY(!cases.isEmpty());
        for (const auto &value : cases) {
            const auto c = value.toObject();
            QCOMPARE(elevation::build_task_xml(c["command"].toString(), c["user"].toString()), c["expected"].toString());
        }
    }
    void elevationInstallWritesUtf16WithBom() {
        ElevationFixture fixture(elevation::ELEVATED);
        QVERIFY(elevation::install_task());
        const QByteArray xml = fixture.fake->created_xml;
        QVERIFY(xml.startsWith(QByteArray("\xff\xfe", 2)));
        QCOMPARE(QString::fromUtf16(reinterpret_cast<const char16_t *>(xml.constData() + 2), (xml.size() - 2) / 2), elevation::build_task_xml(EXE, USER));
        QCOMPARE(elevation::task_name(), QString("Jietuba RunAsAdmin (user)"));
    }
    void elevationQueryAndSelfMatch() {
        ElevationFixture fixture(elevation::ELEVATED);
        QVERIFY(!elevation::query_task_command());
        fixture.fake->command = EXE;
        QCOMPARE(elevation::query_task_command().value_or(QString()), EXE);
#ifdef Q_OS_WIN
        QVERIFY(elevation::points_to_self(QString(EXE).toUpper().replace('\\', '/')));
#else
        // A backslash is no separator here.
        QVERIFY(elevation::points_to_self(QString(EXE).toUpper()));
#endif
        QVERIFY(!elevation::points_to_self(QString(R"(C:\Other\jietuba_lite.exe)")));
        QVERIFY(!elevation::points_to_self(std::nullopt));
        QVERIFY(!elevation::points_to_self(QString()));
    }
    void elevationRemovingAMissingTaskSucceedsWithoutAsking() {
        ElevationFixture fixture(elevation::CAN_ELEVATE);
        QVERIFY(elevation::remove_task());
        QVERIFY(fixture.fake->elevated_calls.isEmpty());
        QVERIFY(!fixture.fake->calls.contains("/Delete"));
        fixture.fake->command = EXE;
        fixture.fake->codes["/Delete"] = 1;
        QVERIFY(!elevation::remove_task());
    }
    void elevationOnlyUnelevatedChangesAskForUac() {
        for (const auto &[state, elevated] : {std::pair{elevation::ELEVATED, false}, std::pair{elevation::CAN_ELEVATE, true}}) {
            ElevationFixture fixture(state);
            QVERIFY(elevation::install_task());
            QVERIFY(elevation::remove_task());
            QCOMPARE(fixture.fake->elevated_calls == QStringList({"/Create", "/Delete"}), elevated);
            QVERIFY(elevation::run_task());
            QVERIFY(!fixture.fake->elevated_calls.contains("/Run"));
        }
    }
    // The return value is whether admin mode is in effect.
    void elevationApplyStartup() {
        {
            ElevationFixture fixture(elevation::ELEVATED);
            QVERIFY(elevation::apply_startup(true, true, false));
            QCOMPARE(fixture.fake->command.value_or(QString()), EXE);
            QVERIFY(!elevation::apply_startup(false, false, true));
            QVERIFY(!fixture.fake->command);
        }
        {
            ElevationFixture fixture(elevation::ELEVATED);
            fixture.fake->codes["/Create"] = 1;
            QVERIFY(!elevation::apply_startup(true, true, false));
        }
        {
            ElevationFixture fixture(elevation::ELEVATED);
            QVERIFY(!elevation::apply_startup(true, false, false));
            QVERIFY(fixture.fake->calls.isEmpty());
        }
        {
            // The welcome wizard without elevation leaves the task alone.
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            QVERIFY(elevation::apply_startup(true, true, true));
            QVERIFY(fixture.fake->calls.isEmpty());
        }
        {
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            QVERIFY(elevation::apply_startup(true, true, false, true));
            QCOMPARE(fixture.fake->elevated_calls, QStringList{"/Create"});
        }
        {
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            fixture.fake->elevated_code = -1;
            QVERIFY(!elevation::apply_startup(true, true, false, true));
        }
        {
            // A task that could not be removed still counts as in effect.
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            fixture.fake->command = EXE;
            fixture.fake->elevated_code = -1;
            QVERIFY(elevation::apply_startup(false, false, true, true));
            QVERIFY(fixture.fake->command);
        }
    }
    // Applying again with the task already running this program changes nothing and asks nothing.
    void elevationApplyStartupLeavesAWorkingTask() {
        ElevationFixture fixture(elevation::CAN_ELEVATE);
        fixture.fake->command = EXE;
        QVERIFY(elevation::apply_startup(true, true, true, true));
        QVERIFY(fixture.fake->elevated_calls.isEmpty());
        // A task for a program that is gone is written again, through UAC.
        fixture.fake->command = GONE;
        QVERIFY(elevation::apply_startup(true, true, true, true));
        QCOMPARE(fixture.fake->elevated_calls, QStringList{"/Create"});
        QCOMPARE(fixture.fake->command.value_or(QString()), EXE);
    }
    void elevationStaleTaskNeedsAnotherMissingProgram() {
        ElevationFixture fixture(elevation::CAN_ELEVATE);
        QVERIFY(elevation::task_is_stale(GONE));
        QVERIFY(!elevation::task_is_stale(std::nullopt));
        QVERIFY(!elevation::task_is_stale(QString()));
        // This program is never stale, and neither is another one that exists.
        QVERIFY(!elevation::task_is_stale(EXE));
        QVERIFY(!elevation::task_is_stale(QCoreApplication::applicationFilePath()));
    }
    void elevationRepairPointsAStaleTaskAtThisProgram() {
        {
            ElevationFixture fixture(elevation::ELEVATED);
            fixture.fake->command = GONE;
            QVERIFY(elevation::repair_task());
            QCOMPARE(fixture.fake->command.value_or(QString()), EXE);
        }
        QTemporaryDir dir;
        QFile other(dir.filePath("other.exe"));
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.close();
        // Left alone: no task, a task for this program, a task for another copy that still exists.
        for (const auto &command : {std::optional<QString>(), std::optional<QString>(EXE), std::optional<QString>(other.fileName())}) {
            ElevationFixture fixture(elevation::ELEVATED);
            fixture.fake->command = command;
            QVERIFY(!elevation::repair_task());
            QVERIFY(!fixture.fake->calls.contains("/Create"));
        }
        // An instance that would need UAC to change the task leaves it too.
        ElevationFixture fixture(elevation::CAN_ELEVATE);
        fixture.fake->command = GONE;
        QVERIFY(!elevation::repair_task());
        QVERIFY(fixture.fake->calls.isEmpty());
        QVERIFY(fixture.fake->elevated_calls.isEmpty());
    }
    // A packaged app cannot register the highest-privilege logon task, so the administrator option stays hidden.
    void aPackagedAppIsNeverOfferedElevation() {
        elevation::set_environment_for_test(std::nullopt, std::nullopt, std::nullopt);
        jietuba::set_packaged_for_test(true);
        const QString packaged = elevation::elevation_state();
        jietuba::set_packaged_for_test(std::nullopt);
        QCOMPARE(packaged, elevation::STANDARD);
    }

    // Only an application categorized as a game, in a window that leaves nothing of a screen, counts as one on macOS.
    void macGameCategoriesAndScreenCoverage() {
        for (const auto &[category, game] : {std::pair<const char *, bool>{"public.app-category.games", true}, {"public.app-category.action-games", true},
                                             {"public.app-category.role-playing-games", true}, {"public.app-category.utilities", false},
                                             {"public.app-category.board-gamesx", false}, {"com.example.my-games", false}, {"", false}})
            QCOMPARE(is_game_category(category), game);
        const QRectF screen(0, 0, 1512, 982), second(1512, 0, 1920, 1080);
        QVERIFY(covers_screen_area(screen, screen, 0));
        // Below a camera housing 38 points high.
        QVERIFY(covers_screen_area(QRectF(0, 38, 1512, 944), screen, 38));
        QVERIFY(!covers_screen_area(QRectF(0, 38, 1512, 944), screen, 0));
        QVERIFY(!covers_screen_area(QRectF(0, 0, 1512, 900), screen, 38));
        QVERIFY(covers_screen_area(second, second, 0));
        QVERIFY(!covers_screen_area(screen, second, 0));
        QVERIFY(!covers_screen_area(screen, QRectF(), 0));
    }

    // Only Disabled and Enabled are the program's to change; the user's and a policy's choices say why.
    void startupTaskStatesDecideTheSwitch() {
        using startup_task::State;
        struct Case {
            State state;
            bool on, locked, reason;
        };
        for (const auto &c : {Case{State::Disabled, false, false, false}, Case{State::Enabled, true, false, false}, Case{State::DisabledByUser, false, true, true},
                              Case{State::DisabledByPolicy, false, true, true}, Case{State::EnabledByPolicy, true, true, true}, Case{State::Unavailable, false, true, false},
                              Case{State::NeedsApproval, false, false, true}}) {
            QCOMPARE(startup_task::is_on(c.state), c.on);
            QCOMPARE(startup_task::is_locked(c.state), c.locked);
            QCOMPARE(!startup_task::locked_reason(c.state).isEmpty(), c.reason);
        }
        QCOMPARE(startup_task::locked_reason(State::EnabledByPolicy), startup_task::locked_reason(State::DisabledByPolicy));
        // Each language names the page of Windows Settings in its own words.
        const std::pair<const char *, QString> pages[] = {{"zh", QString::fromUtf8("设置 → 应用 → 启动")}, {"zh_TW", QString::fromUtf8("設定 → 應用程式 → 啟動")},
                                                          {"en", "Settings > Apps > Startup"}, {"ja", QString::fromUtf8("設定 > アプリ > スタートアップ")},
                                                          {"ko", QString::fromUtf8("설정 > 앱 > 시작 프로그램")}};
        for (const auto &[code, page] : pages) {
            XmlTranslator translator;
            QVERIFY(translator.load_from_xml(QString(":/translations/app_%1.xml").arg(code)));
            QCoreApplication::installTranslator(&translator);
            const auto uninstall = qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });
            QVERIFY2(startup_task::locked_reason(State::DisabledByUser).contains(page), code);
            QVERIFY2(startup_task::locked_reason(State::DisabledByPolicy) != startup_task::locked_reason(State::DisabledByUser), code);
        }
    }

    // Tests never reach Windows: under the sandbox the calls answer Unavailable unless a backend is set.
    void startupTaskCallsStayInsideTests() {
        startup_task::set_backend_for_test(std::nullopt);
        QVERIFY(!test_sandbox_dir().isEmpty());
        QCOMPARE(startup_task::query(), startup_task::State::Unavailable);
        QCOMPARE(startup_task::enable(), startup_task::State::Unavailable);
        QCOMPARE(startup_task::disable(), startup_task::State::Unavailable);
    }

    // A read that started before a change answers after it with the old state; the change's answer stays.
    void aStartupTaskReadOverlappingAChangeIsDropped() {
        using startup_task::State;
        QSemaphore release_read;
        std::atomic<int> reads{0}, reads_done{0}, enables{0};
        startup_task::set_backend_for_test(startup_task::Backend{[&] {
                                                                      ++reads;
                                                                      release_read.acquire();
                                                                      ++reads_done;
                                                                      return State::Disabled;
                                                                  },
                                                                  [&] {
                                                                      ++enables;
                                                                      return State::Enabled;
                                                                  },
                                                                  [] { return State::Disabled; }});
        const auto restore = qScopeGuard([] { startup_task::set_backend_for_test(std::nullopt); });
        StartupTaskSwitch task;
        QList<State> reported;
        connect(&task, &StartupTaskSwitch::state_changed, &task, [&reported](State state) { reported << state; });
        task.refresh();
        QTRY_COMPARE(reads.load(), 1);
        task.set_on(true);
        QTRY_COMPARE(reported, QList<State>{State::Enabled});
        release_read.release();
        QTRY_COMPARE(reads_done.load(), 1);
        QTest::qWait(50);
        QCOMPARE(reported, QList<State>{State::Enabled});
        QCOMPARE(task.state(), std::optional<State>(State::Enabled));
        QCOMPARE(enables.load(), 1);
    }

    // While a change runs, reads and further changes wait for its answer instead of racing it.
    void aStartupTaskChangeHoldsOffReadsAndChanges() {
        using startup_task::State;
        QSemaphore release_change;
        std::atomic<int> reads{0}, disables{0};
        startup_task::set_backend_for_test(startup_task::Backend{[&] {
                                                                      ++reads;
                                                                      return State::Enabled;
                                                                  },
                                                                  [] { return State::Enabled; },
                                                                  [&] {
                                                                      ++disables;
                                                                      release_change.acquire();
                                                                      return State::Disabled;
                                                                  }});
        const auto restore = qScopeGuard([] { startup_task::set_backend_for_test(std::nullopt); });
        StartupTaskSwitch task;
        QList<State> reported;
        connect(&task, &StartupTaskSwitch::state_changed, &task, [&reported](State state) { reported << state; });
        QVERIFY(!task.state());
        task.set_on(false);
        QTRY_COMPARE(disables.load(), 1);
        task.refresh();
        task.set_on(true);
        task.set_on(false);
        release_change.release();
        QTRY_COMPARE(reported, QList<State>{State::Disabled});
        QTest::qWait(50);
        QCOMPARE(reads.load(), 0);
        QCOMPARE(disables.load(), 1);
        // Afterwards a read goes through.
        task.refresh();
        QTRY_COMPARE(reported, (QList<State>{State::Disabled, State::Enabled}));
    }

    // A request waits for Windows, skips what already matches, and puts a locked switch back.
    void aStartupTaskRequestOnlyChangesWhatWindowsAllows() {
        using startup_task::State;
        std::atomic<State> current{State::DisabledByUser};
        std::atomic<int> enables{0}, disables{0};
        startup_task::set_backend_for_test(startup_task::Backend{[&] { return current.load(); },
                                                                  [&] {
                                                                      ++enables;
                                                                      return State::Enabled;
                                                                  },
                                                                  [&] {
                                                                      ++disables;
                                                                      return State::Disabled;
                                                                  }});
        const auto restore = qScopeGuard([] { startup_task::set_backend_for_test(std::nullopt); });
        StartupTaskSwitch task;
        QList<State> reported;
        connect(&task, &StartupTaskSwitch::state_changed, &task, [&reported](State state) { reported << state; });
        // Nothing is known yet.
        task.request(true);
        QTest::qWait(50);
        QCOMPARE(enables.load(), 0);
        QVERIFY(reported.isEmpty());
        task.refresh();
        QTRY_COMPARE(reported, QList<State>{State::DisabledByUser});
        // Locked off by the user: no change, and the state comes back to reset the switch.
        task.request(true);
        QCOMPARE(reported, (QList<State>{State::DisabledByUser, State::DisabledByUser}));
        // Already off: nothing to report.
        task.request(false);
        QCOMPARE(reported.size(), 2);
        QCOMPARE(enables.load() + disables.load(), 0);
        current = State::Disabled;
        task.refresh();
        QTRY_COMPARE(reported.size(), 3);
        task.request(true);
        QTRY_COMPARE(reported.size(), 4);
        QCOMPARE(reported.last(), State::Enabled);
        QCOMPARE(enables.load(), 1);
        task.request(true);
        QCOMPARE(enables.load(), 1);
        task.request(false);
        QTRY_COMPARE(reported.last(), State::Disabled);
        QCOMPARE(disables.load(), 1);
    }

    void elevationHandOff() {
        QTemporaryDir dir;
        const QString record = dir.filePath("jietuba_lite.exe.pid");
        {
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            fixture.fake->command = EXE;
            write_record(record, "111\n5\n");
            fixture.fake->on_run = [&record] { write_record(record, "222\n9\n"); };
            QVERIFY(hand_off_to_admin_task(10, 200, record));
        }
        {
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            fixture.fake->command = EXE;
            write_record(record, "111\n5\n");
            QVERIFY(!hand_off_to_admin_task(10, 200, record));
            QVERIFY(fixture.fake->calls.contains("/Run"));
            fixture.fake->codes["/Run"] = 1;
            QVERIFY(!hand_off_to_admin_task(10, 200, record));
        }
        for (const QString &state : {elevation::ELEVATED, elevation::STANDARD}) {
            ElevationFixture fixture(state);
            fixture.fake->command = EXE;
            QVERIFY(!hand_off_to_admin_task(10, 200, record));
            QVERIFY(fixture.fake->calls.isEmpty());
        }
        {
            // The task's program is gone: this program starts itself elevated through UAC instead.
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            fixture.fake->command = GONE;
            write_record(record, "111\n5\n");
            int launched = 0;
            elevation::set_self_launcher_for_test([&] {
                ++launched;
                write_record(record, "222\n9\n");
                return true;
            });
            QVERIFY(hand_off_to_admin_task(10, 200, record));
            QCOMPARE(launched, 1);
            QVERIFY(!fixture.fake->calls.contains("/Run"));
            // Declined at the UAC prompt: start normally.
            elevation::set_self_launcher_for_test([] { return false; });
            QVERIFY(!hand_off_to_admin_task(10, 200, record));
        }
        // No task, or one for another copy that still exists: nothing to hand off to.
        QFile other(dir.filePath("other.exe"));
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.close();
        for (const auto &command : {std::optional<QString>(), std::optional<QString>(other.fileName())}) {
            ElevationFixture fixture(elevation::CAN_ELEVATE);
            int launched = 0;
            elevation::set_self_launcher_for_test([&launched] {
                ++launched;
                return true;
            });
            fixture.fake->command = command;
            QVERIFY(!hand_off_to_admin_task(10, 200, record));
            QVERIFY(!fixture.fake->calls.contains("/Run"));
            QCOMPARE(launched, 0);
        }
    }

    // Not from the reference: the test executables' defaults must land in the sandbox
    // (tests/test_sandbox.cpp), never in the user's data folder.
    void testDefaultsStayInTheSandbox() {
        const QString sandbox = QDir::toNativeSeparators(test_sandbox_dir());
        QVERIFY(!sandbox.isEmpty());
        QVERIFY(QDir::toNativeSeparators(get_app_data_dir()).startsWith(sandbox));
        QVERIFY(QDir::toNativeSeparators(clipboard::ClipboardManager::default_db_path()).startsWith(sandbox));
        auto &store = get_tool_settings_manager()->qsettings.settings();
        QCOMPARE(store.format(), QSettings::IniFormat);
        QVERIFY(QDir::toNativeSeparators(store.fileName()).startsWith(sandbox));
#ifdef Q_OS_MACOS
        // Foundation's folders and the home folder follow the sandbox too.
        for (const auto location : {QStandardPaths::GenericDataLocation, QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation,
                                    QStandardPaths::PicturesLocation, QStandardPaths::HomeLocation})
            QVERIFY2(QStandardPaths::writableLocation(location).startsWith(sandbox), qPrintable(QStandardPaths::writableLocation(location)));
        QVERIFY(QDir::homePath().startsWith(sandbox));
#endif
    }

    // The shortcut that names the program on its notifications carries its app ID, follows the
    // language, and leaves other programs' shortcuts alone.
    void startMenuShortcutCarriesTheAppIdAndFollowsTheLanguage() {
#ifndef Q_OS_WIN
        QSKIP("Start menu shortcuts are a Windows feature");
#else
        QTemporaryDir dir;
        const QString program = QCoreApplication::applicationFilePath();
        const QString foreign = QDir(dir.path()).filePath("jietuba.lnk");
        ensure_start_menu_shortcut(dir.path(), "jietuba", {}, program, "someone.else");
        QCOMPARE(shortcut_app_id(foreign), QString("someone.else"));

        const QString simplified = QDir(dir.path()).filePath(QString::fromUtf8("截图吧.lnk"));
        ensure_start_menu_shortcut(dir.path(), QString::fromUtf8("截图吧"), {"jietuba"}, program, "jietuba.test");
        QCOMPARE(shortcut_app_id(simplified), QString("jietuba.test"));
        QVERIFY(QFileInfo::exists(foreign));

        const QString traditional = QDir(dir.path()).filePath(QString::fromUtf8("截圖吧.lnk"));
        ensure_start_menu_shortcut(dir.path(), QString::fromUtf8("截圖吧"), {QString::fromUtf8("截图吧"), "jietuba"}, program, "jietuba.test");
        QVERIFY(!QFileInfo::exists(simplified));
        QCOMPARE(shortcut_app_id(traditional), QString("jietuba.test"));
        QCOMPARE(shortcut_app_id(foreign), QString("someone.else"));

        // A shortcut of that name belonging to something else is not taken over.
        ensure_start_menu_shortcut(dir.path(), "jietuba", {}, program, "jietuba.test");
        QCOMPARE(shortcut_app_id(foreign), QString("someone.else"));
        QVERIFY(shortcut_app_id(QDir(dir.path()).filePath("missing.lnk")).isEmpty());
#endif
    }
private:
    static void set_language(const QString &language) {
        // load_language also installs catalogs; the logger only reads the current code.
        I18nManager::load_language(language);
    }
};

QTEST_MAIN(CoreTests)
#include "test_core.moc"
