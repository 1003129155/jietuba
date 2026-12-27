#include "core/i18n.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "stub_input_hub.h"
#include "translation/languages.h"
#include "translation/overlay_translation_worker.h"
#include "translation/provider.h"
#include "translation/providers/volcengine.h"
#include "translation/registry.h"
#include "translation/service.h"
#include "translation/setup_prompt.h"
#include "translation/worker.h"
#include "translation/smart_translation_controller.h"
#include "translation/translation_dialog.h"
#include "translation/translation_manager.h"
#include "translation/translation_popup.h"
#include "translation/ui/widgets.h"
#include "ui/fluent_lite/inputs.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDate>
#include <QInputMethodEvent>
#include <QLabel>
#include <QMenu>
#include <QMutex>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextLayout>
#include <QTest>
#include <QThread>
#include <atomic>
#include <functional>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace jietuba;

namespace {
std::atomic_int provider_calls = 0;
std::atomic_int provider_delay_ms = 0;

// The engines asked, in the order their requests ran, and the one that answers late.
QMutex asked_lock;
QStringList asked_engines;
QString slow_engine;

QStringList asked() {
    const QMutexLocker locker(&asked_lock);
    return asked_engines;
}

// Answers "[target] text" without a network, any but the first engine with its id in front; text containing "fail" fails.
class FakeProvider : public TranslationProvider {
public:
    explicit FakeProvider(const ProviderConfig &config, const QString &id = "fake", const QString &name = "Fake Engine") : config_(config), id_(id), name_(name) {
        min_timeout = 2;
    }
    QString provider_id() const override { return id_; }
    QString display_name() const override { return name_; }
    bool is_configured() const override { return !config_.value("api_key").toString().isEmpty(); }
    TranslationResult translate(const TranslationRequest &request) override {
        ++provider_calls;
        bool slow = false;
        {
            const QMutexLocker locker(&asked_lock);
            asked_engines << id_;
            slow = slow_engine == id_;
        }
        if (slow) QThread::msleep(400);
        if (provider_delay_ms > 0) QThread::msleep(provider_delay_ms);
        if (request.text.contains("fail")) return TranslationResult::failure(TranslationErrorCode::NETWORK_ERROR, "network down");
        const QString answer = QString("[%1] %2").arg(request.target_lang, request.text);
        return TranslationResult{true, id_ == "fake" ? answer : id_ + " " + answer, id_ == "fake" ? QString("EN") : QString("DE"), std::nullopt, {}};
    }
private:
    ProviderConfig config_;
    QString id_, name_;
};

class FakeConfig : public TranslationConfig {
public:
    QString api_key = "secret";
    QString active = "fake";
    // Further engines set up.
    QStringList also;
    QString get_translation_provider() const override { return active; }
    QVariantMap get_translation_provider_config(const QString &id) const override {
        return {{"api_key", id == "fake" ? api_key : also.contains(id) ? QString("secret") : QString()}};
    }
};

std::atomic_int quota_requests = 0;
std::atomic<QThread *> quota_request_thread = nullptr;
// Answers QuotaProvider's requests when set.
std::function<TranslationResult(const TranslationRequest &)> quota_script;

// Volcengine with its declared quota but without a network; one request at a time.
class QuotaProvider : public TranslationProvider {
public:
    explicit QuotaProvider(const ProviderConfig &) {
        quota_limit_chars = VolcengineTranslateProvider::QUOTA_LIMIT_CHARS;
        parallel_requests = 1;
    }
    QString provider_id() const override { return "volcengine"; }
    QString display_name() const override { return "Volcengine"; }
    bool is_configured() const override { return true; }
    TranslationResult translate(const TranslationRequest &request) override {
        ++quota_requests;
        quota_request_thread = QThread::currentThread();
        if (quota_script) return quota_script(request);
        return TranslationResult{true, "hi", "zh-Hans", std::nullopt, {}};
    }
};

// The settings configuration, noting the thread each usage write runs on.
class RecordingConfig : public TranslationConfig {
public:
    explicit RecordingConfig(std::shared_ptr<TranslationConfig> inner) : inner_(std::move(inner)) {}
    QString get_translation_provider() const override { return inner_->get_translation_provider(); }
    QVariantMap get_translation_provider_config(const QString &provider_id) const override { return inner_->get_translation_provider_config(provider_id); }
    qint64 get_translation_usage_chars(const QString &provider_id) const override { return inner_->get_translation_usage_chars(provider_id); }
    void add_translation_usage_chars(const QString &provider_id, qint64 chars) override {
        add_threads << QThread::currentThread();
        inner_->add_translation_usage_chars(provider_id, chars);
    }
    bool get_translation_quota_enabled(const QString &provider_id) const override { return inner_->get_translation_quota_enabled(provider_id); }
    qint64 get_translation_quota_limit(const QString &provider_id) const override { return inner_->get_translation_quota_limit(provider_id); }
    QList<QThread *> add_threads;
private:
    std::shared_ptr<TranslationConfig> inner_;
};

// The default service's settings configuration over a registry holding QuotaProvider.
std::shared_ptr<TranslationService> quota_service(std::shared_ptr<TranslationConfig> config = nullptr) {
    auto registry = std::make_shared<ProviderRegistry>();
    registry->register_provider("volcengine", [](const ProviderConfig &config) { return std::make_unique<QuotaProvider>(config); });
    return std::make_shared<TranslationService>(registry, config ? config : create_default_translation_service()->config);
}

TranslationResult run_worker(const TranslationService &service, const QString &text = QString::fromUtf8("你好世界")) {
    TranslationWorker worker(service, TranslationRequest(text, "EN"), "volcengine");
    std::optional<TranslationResult> received;
    QObject receiver;
    QObject::connect(&worker, &TranslationWorker::finished_signal, &receiver, [&received](const TranslationResult &result) { received = result; });
    worker.start();
    const bool finished = QTest::qWaitFor([&received] { return received.has_value(); }, 5000);
    worker.wait(3000);
    // The bookkeeping is queued to this thread ahead of the result.
    QCoreApplication::processEvents();
    return finished ? *received : TranslationResult::failure(TranslationErrorCode::UNKNOWN, "worker timed out");
}
}

#ifdef Q_OS_WIN
// Feeds the window the messages its native window would get.
class NativeWindow : public TranslationDialog {
public:
    NativeWindow() { winId(); }
};
#endif

class TranslationUiTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    std::shared_ptr<FakeConfig> config_;
    std::unique_ptr<TranslationManager> manager_;

    TranslationManager *manager() {
        if (!manager_) {
            auto registry = std::make_shared<ProviderRegistry>();
            ProviderMetadata metadata;
            metadata.provider_id = "fake";
            metadata.display_name = "Fake Engine";
            registry->register_provider("fake", [](const ProviderConfig &config) { return std::make_unique<FakeProvider>(config); }, metadata);
            for (const auto &[id, name] : {std::pair<QString, QString>("second", "Second Engine"), std::pair<QString, QString>("third", "Third Engine")}) {
                metadata.provider_id = id;
                metadata.display_name = name;
                registry->register_provider(id, [id, name](const ProviderConfig &config) { return std::make_unique<FakeProvider>(config, id, name); }, metadata);
            }
            manager_ = std::make_unique<TranslationManager>(std::make_shared<TranslationService>(registry, config_));
        }
        return manager_.get();
    }

    static TranslationDialog *open_window() {
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) return found;
        return nullptr;
    }

    static EngineSection *section(TranslationDialog *window, const QString &engine) {
        for (auto *found : window->sections())
            if (found->engine_id() == engine) return found;
        return nullptr;
    }

    // The engines unfolded, in the order they are listed.
    static QStringList unfolded(TranslationDialog *window) {
        QStringList result;
        for (auto *found : window->sections())
            if (found->is_open()) result << found->engine_id();
        return result;
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        get_tool_settings_manager(settings_);
    }

    void init() {
        // The windows remember the last chosen languages.
        settings_->clear();
        config_ = std::make_shared<FakeConfig>();
        provider_calls = 0;
        provider_delay_ms = 0;
        asked_engines.clear();
        slow_engine.clear();
        quota_requests = 0;
        quota_request_thread = nullptr;
    }

    void cleanup() {
        if (manager_) manager_->shutdown(3000);
        manager_.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // ---- Monthly quota guard ----

    void usageIsBucketedByMonth() {
        auto *config = get_tool_settings_manager();
        config->add_translation_usage_chars("volcengine", 10);
        config->add_translation_usage_chars("volcengine", 5);
        config->add_translation_usage_chars("volcengine", 0);
        config->add_translation_usage_chars("volcengine", -3);
        QCOMPARE(config->get_translation_usage_chars("volcengine"), qint64(15));
        const auto month = QDate::currentDate().toString("yyyyMM");
        QCOMPARE(settings_->value("translation/usage/" + month + "/volcengine").toLongLong(), qint64(15));
        // Other months' counters are kept but not read.
        settings_->setValue("translation/usage/" + QDate::currentDate().addMonths(-1).toString("yyyyMM") + "/volcengine", 999);
        QCOMPARE(config->get_translation_usage_chars("volcengine"), qint64(15));
        QCOMPARE(config->get_translation_usage_chars("tencent"), qint64(0));
    }

    void theServiceBlocksAtTheLimitWithoutARequest() {
        get_tool_settings_manager()->add_translation_usage_chars("volcengine", 1990000);
        const auto result = quota_service()->translate(TranslationRequest(QString::fromUtf8("你好"), "EN"), "volcengine");
        QCOMPARE(result.error_code, std::optional(TranslationErrorCode::QUOTA_EXCEEDED));
        QVERIFY(result.error_message.contains("1990000/1990000"));
        QCOMPARE(quota_requests.load(), 0);
    }

    void theServiceRecordsCodePointsAfterSuccess() {
        auto service = quota_service();
        QVERIFY(service->translate(TranslationRequest(QString::fromUtf8("你好世界"), "EN"), "volcengine").success);
        QCOMPARE(get_tool_settings_manager()->get_translation_usage_chars("volcengine"), qint64(4));
        // An emoji counts once, not as two UTF-16 units.
        QVERIFY(service->translate(TranslationRequest(QString::fromUtf8("\U0001F600a"), "EN"), "volcengine").success);
        QCOMPARE(get_tool_settings_manager()->get_translation_usage_chars("volcengine"), qint64(6));
    }

    void aCustomLimitAppliesAndTheGuardCanBeOff() {
        auto *config = get_tool_settings_manager();
        auto service = quota_service();
        config->set_volcengine_translate_quota_limit("10");
        config->add_translation_usage_chars("volcengine", 10);
        const TranslationRequest request(QString::fromUtf8("你好"), "EN");
        const auto blocked = service->translate(request, "volcengine");
        config->set_volcengine_translate_quota_enabled(false);
        const auto allowed = service->translate(request, "volcengine");
        QCOMPARE(blocked.error_code, std::optional(TranslationErrorCode::QUOTA_EXCEEDED));
        QVERIFY(allowed.success);
        QCOMPARE(quota_requests.load(), 1);
        // Counted with the guard off too, so the figure is right when it is back on.
        QCOMPARE(config->get_translation_usage_chars("volcengine"), qint64(12));
    }

    // Overlay translation counts toward the engine it started with, and what was translated
    // before it failed or was cancelled counts too.
    void overlayTranslationCountsWhatWasTranslated() {
        auto *settings = get_tool_settings_manager();
        settings->set_translation_provider("volcengine");
        const auto service = quota_service();
        const auto translated = [](const QString &) { return TranslationResult{true, "hi", "zh-Hans", std::nullopt, {}}; };
        const auto run = [&](const QStringList &texts, const std::function<TranslationResult(OverlayTranslationWorker &, const QString &)> &script) {
            QVector<OverlayTextBlock> blocks;
            for (const auto &text : texts) {
                OverlayTextBlock block;
                block.source = text;
                block.line_texts = {text};
                blocks << block;
            }
            const qint64 before = settings->get_translation_usage_chars("volcengine");
            OverlayTranslationWorker worker(QImage(40, 40, QImage::Format_RGB32), {{"target_lang", "EN"}}, service);
            worker.set_blocks(blocks);
            quota_script = [&worker, &script](const TranslationRequest &request) { return script(worker, request.text); };
            // Another engine picked meanwhile.
            settings->set_translation_provider("google");
            worker.start();
            worker.wait(5000);
            QCoreApplication::processEvents();
            quota_script = nullptr;
            settings->set_translation_provider("volcengine");
            return settings->get_translation_usage_chars("volcengine") - before;
        };
        QCOMPARE(run({QString::fromUtf8("你好世界")}, [&](OverlayTranslationWorker &, const QString &text) { return translated(text); }), qint64(4));
        QCOMPARE(run({QString::fromUtf8("你好"), QString::fromUtf8("再见了")}, [&](OverlayTranslationWorker &, const QString &text) {
                     return text == QString::fromUtf8("你好") ? translated(text) : TranslationResult::failure(TranslationErrorCode::AUTH_FAILED, "invalid key");
                 }),
                 qint64(2));
        QCOMPARE(run({QString::fromUtf8("你好"), QString::fromUtf8("再见了")}, [&](OverlayTranslationWorker &worker, const QString &text) {
                     if (text == QString::fromUtf8("你好")) return translated(text);
                     worker.abort();
                     return TranslationResult::failure(TranslationErrorCode::NETWORK_ERROR, "cancelled");
                 }),
                 qint64(2));
    }

    void theWorkerRequestsOffThreadAndRecordsOnTheGuiThread() {
        auto config = std::make_shared<RecordingConfig>(create_default_translation_service()->config);
        const auto result = run_worker(*quota_service(config));
        QVERIFY(result.success);
        QCOMPARE(quota_requests.load(), 1);
        QVERIFY(quota_request_thread.load() && quota_request_thread.load() != QThread::currentThread());
        // Compared as pointers only: the worker thread is gone by now.
        QCOMPARE(config->add_threads.size(), 1);
        QVERIFY(config->add_threads.first() == QThread::currentThread());
        QCOMPARE(get_tool_settings_manager()->get_translation_usage_chars("volcengine"), qint64(4));
    }

    // ---- The full window through the manager ----

    void translatingFillsTheWindowWithTheResult() {
        auto *m = manager();
        QSignalSpy started(m, &TranslationManager::translation_started);
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        m->translate("hello", QPoint(20, 20));
        QVERIFY(m->is_dialog_open());
        QCOMPARE(started.count(), 1);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), true);
        QCOMPARE(finished.first().at(1).toString(), QString("[zh-Hans] hello"));
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window);
        QCOMPARE(window->source_edit->toPlainText(), QString("hello"));
        QCOMPARE(window->target_edit->toPlainText(), QString("[zh-Hans] hello"));
        QVERIFY(!window->target_edit->property("error").toBool());
        QCOMPARE(window->current_section()->name(), QString("Fake Engine"));

        // The window is reused for the next text.
        m->translate("again");
        QTRY_COMPARE(finished.count(), 2);
        QCOMPARE(window->target_edit->toPlainText(), QString("[zh-Hans] again"));
        int dialogs = 0;
        for (auto *widget : QApplication::topLevelWidgets()) dialogs += qobject_cast<TranslationDialog *>(widget) && widget->isVisible();
        QCOMPARE(dialogs, 1);
        m->close_dialog();
        QVERIFY(!m->is_dialog_open());
    }

    void aDetectedLanguageGoesWithItsText() {
        auto *m = manager();
        m->translate("hello", QPoint(40, 40));
        auto *window = open_window();
        QVERIFY(window);
        QTRY_COMPARE(window->get_source_lang(), QString("EN"));
        QSignalSpy requests(window, &TranslationDialog::translate_requested);
        window->source_edit->setPlainText("bonjour");
        QCOMPARE(window->get_source_lang(), QString("auto"));
        window->translate_button->click();
        QCOMPARE(requests.last().at(1).toString(), QString("auto"));
        QTRY_COMPARE(window->get_source_lang(), QString("EN"));
        // One the user chose stays.
        const int french = window->source_language->findData("FR");
        window->source_language->setCurrentIndex(french);
        emit window->source_language->activated(french);
        window->source_edit->setPlainText("salut");
        QCOMPARE(window->get_source_lang(), QString("FR"));
        // A result for text edited meanwhile says nothing about the new text.
        window->source_language->setCurrentIndex(window->source_language->findData("auto"));
        window->set_loading();
        window->source_edit->setPlainText("something else");
        window->set_translation_result("translated", "EN");
        QCOMPARE(window->get_source_lang(), QString("auto"));
    }

    // While translating, or after a failure, the target box holds no translation: swapping changes the languages
    // and leaves the original where it is, asking again when a translation was under way.
    void swappingWithoutATranslationKeepsTheOriginal() {
        auto *m = manager();
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        m->translate("please fail");
        QTRY_COMPARE(finished.count(), 1);
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window);
        window->source_language->setCurrentIndex(window->source_language->findData("JA"));
        window->target_language->setCurrentIndex(window->target_language->findData("EN"));
        QSignalSpy requests(window, &TranslationDialog::translate_requested);
        window->swap_button->click();
        QCOMPARE(window->get_source_lang(), QString("EN"));
        QCOMPARE(window->get_target_lang(), QString("JA"));
        QCOMPARE(window->source_edit->toPlainText(), QString("please fail"));
        QVERIFY(window->target_edit->property("error").toBool());
        QCOMPARE(requests.count(), 0);
        window->set_loading();
        window->swap_button->click();
        QCOMPARE(window->source_edit->toPlainText(), QString("please fail"));
        QCOMPARE(requests.count(), 1);
        QCOMPARE(requests.first().at(1).toString(), QString("JA"));
        QCOMPARE(requests.first().at(2).toString(), QString("EN"));
        QTRY_COMPARE(finished.count(), 2);
    }

    void failuresAndAMissingEngineShowInTheWindow() {
        auto *m = manager();
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        m->translate("please fail");
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), false);
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window);
        QVERIFY(window->target_edit->property("error").toBool());
        QVERIFY(window->target_edit->toPlainText().contains("network down"));

        config_->api_key.clear();
        const int calls = provider_calls;
        m->translate("hello");
        QCOMPARE(provider_calls.load(), calls);
        QVERIFY(window->target_edit->toPlainText().contains("API key not configured"));
        QVERIFY(window->target_edit->property("error").toBool());
        // Opening the window empty still shows why nothing will translate.
        m->translate("");
        QVERIFY(window->target_edit->toPlainText().contains("API key not configured"));
    }

    // ---- Several engines in the window ----

    // A new text goes to one engine only; unfolding another one asks it too and leaves the first result where it is.
    void unfoldingAnEngineAsksItForTheSameText() {
        config_->also = {"second", "third"};
        auto *m = manager();
        m->translate("hello");
        auto *window = open_window();
        QVERIFY(window);
        QCOMPARE(window->sections().size(), size_t(3));
        QCOMPARE(unfolded(window), QStringList{"fake"});
        QTRY_COMPARE(window->target_edit->toPlainText(), QString("[zh-Hans] hello"));
        QCOMPARE(asked(), QStringList{"fake"});

        section(window, "second")->header->click();
        QCOMPARE(unfolded(window), (QStringList{"fake", "second"}));
        QTRY_COMPARE(section(window, "second")->view->toPlainText(), QString("second [zh-Hans] hello"));
        QCOMPARE(section(window, "fake")->view->toPlainText(), QString("[zh-Hans] hello"));
        QVERIFY(section(window, "third")->view->toPlainText().isEmpty());
        QCOMPARE(asked(), (QStringList{"fake", "second"}));

        // Folding and unfolding shows the result there is.
        section(window, "fake")->header->click();
        QCOMPARE(unfolded(window), QStringList{"second"});
        section(window, "fake")->header->click();
        QCOMPARE(section(window, "fake")->view->toPlainText(), QString("[zh-Hans] hello"));
        QTest::qWait(50);
        QCOMPARE(asked().size(), 2);
    }

    // The next text goes to the engine unfolded last, in this window and the next; the default engine stays as it is.
    void theWindowKeepsTheEngineLastUnfolded() {
        config_->also = {"second", "third"};
        auto *m = manager();
        m->translate("hello");
        auto *window = open_window();
        QTRY_COMPARE(section(window, "fake")->state(), EngineSection::State::RESULT);
        section(window, "third")->header->click();
        QTRY_COMPARE(section(window, "third")->state(), EngineSection::State::RESULT);
        window->source_edit->setPlainText("new text");
        window->translate_button->click();
        QCOMPARE(unfolded(window), QStringList{"third"});
        QVERIFY(section(window, "fake")->view->toPlainText().isEmpty());
        QTRY_COMPARE(window->target_edit->toPlainText(), QString("third [zh-Hans] new text"));
        QCOMPARE(asked(), (QStringList{"fake", "third", "third"}));
        QCOMPARE(config_->active, QString("fake"));
        QCOMPARE(get_tool_settings_manager()->get_translation_window_engine(), QString("third"));

        m->close_dialog();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        m->translate("later");
        QCOMPARE(unfolded(open_window()), QStringList{"third"});
        // Folding the engine just tried goes back to the one before it.
        section(open_window(), "second")->header->click();
        QCOMPARE(get_tool_settings_manager()->get_translation_window_engine(), QString("second"));
        section(open_window(), "second")->header->click();
        QCOMPARE(get_tool_settings_manager()->get_translation_window_engine(), QString("third"));
        // Its credentials removed, the default takes over.
        config_->also = {"second"};
        m->translate("last");
        QCOMPARE(unfolded(open_window()), QStringList{"fake"});
        QVERIFY(!section(open_window(), "third"));
        QTRY_COMPARE(open_window()->target_edit->toPlainText(), QString("[zh-Hans] last"));
    }

    // An answer for a text the window no longer shows is dropped, and the translate button waits for its own request only.
    void aLateAnswerForAnEarlierTextIsDropped() {
        config_->also = {"second"};
        slow_engine = "second";
        auto *m = manager();
        m->translate("early");
        auto *window = open_window();
        QTRY_COMPARE(section(window, "fake")->state(), EngineSection::State::RESULT);
        section(window, "second")->header->click();
        QVERIFY(window->translate_button->isEnabled());
        section(window, "second")->header->click();
        window->source_edit->setPlainText("late");
        window->translate_button->click();
        QTRY_COMPARE(section(window, "fake")->view->toPlainText(), QString("[zh-Hans] late"));
        QTest::qWait(600);
        QCOMPARE(section(window, "second")->state(), EngineSection::State::EMPTY);
        section(window, "second")->header->click();
        QTRY_COMPARE(section(window, "second")->view->toPlainText(), QString("second [zh-Hans] late"));
        // Closing the window while an engine is still asked is safe.
        window->source_edit->setPlainText("closing");
        section(window, "second")->header->click();
        section(window, "second")->header->click();
        m->close_dialog();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QTest::qWait(500);
    }

    // Swapping moves the result of the engine in use; the other results belonged to the text that moved away.
    void swappingKeepsOnlyTheEngineInUse() {
        config_->also = {"second"};
        auto *m = manager();
        m->translate("hello");
        auto *window = open_window();
        QTRY_COMPARE(section(window, "fake")->state(), EngineSection::State::RESULT);
        section(window, "second")->header->click();
        QTRY_COMPARE(section(window, "second")->state(), EngineSection::State::RESULT);
        // The source language stays the one the first engine detected.
        QCOMPARE(window->get_source_lang(), QString("EN"));
        window->swap_button->click();
        QCOMPARE(window->source_edit->toPlainText(), QString("second [zh-Hans] hello"));
        QCOMPARE(window->target_edit->toPlainText(), QString("hello"));
        QCOMPARE(unfolded(window), QStringList{"second"});
        QCOMPARE(section(window, "fake")->state(), EngineSection::State::EMPTY);
        // The swapped text can be asked of the other one.
        section(window, "fake")->header->click();
        QTRY_COMPARE(section(window, "fake")->view->toPlainText(), QString("[en] second [zh-Hans] hello"));
        QCOMPARE(window->sections().size(), size_t(2));
        QCOMPARE(unfolded(window).size(), 2);
    }

    // ---- The two layouts ----

    void theWindowFollowsTheWindowScale() {
        get_dialog_scale().set_percent(150);
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        const QRect screen(0, 0, 3840, 2100);
        const auto stacked = TranslationDialog::initial_size_for_available_geometry(screen);
        QCOMPARE(QSize(stacked.first, stacked.second), QSize(690, 1020));
        {
            TranslationDialog window;
            QCOMPARE(window.minimumSize(), QSize(600, 720));
            QCOMPARE(window.dashboard_title_bar->height(), 63);
            QCOMPARE(window.translate_button->sizeHint().height(), 48);
        }
        get_ui_scale().set_percent(200);
        QCOMPARE(TranslationDialog::initial_size_for_available_geometry(screen), stacked);
        TranslationPopup popup;
        popup.show_popup("hello", QPoint(10, 10));
        QCOMPARE(popup.width(), 630);
    }

#ifdef Q_OS_WIN
#endif

    // Spacing the lines leaves the undo history alone: a text replaced as a whole comes back.
    void replacingTheWholeTextCanBeUndone() {
        TranslationDialog window("first line\nsecond line");
        auto *edit = window.source_edit;
        edit->selectAll();
        QTest::keyClicks(edit, "x");
        QCOMPARE(edit->toPlainText(), QString("x"));
        edit->undo();
        QCOMPARE(edit->toPlainText(), QString("first line\nsecond line"));
        edit->selectAll();
        edit->cut();
        edit->undo();
        QCOMPARE(edit->toPlainText(), QString("first line\nsecond line"));
        QCOMPARE(edit->document()->lastBlock().blockFormat().lineHeightType(), int(QTextBlockFormat::ProportionalHeight));
    }

    // Real fonts tell whether every text fits; the CMake entry runs this on the Windows platform.
    void theTranslationWindowsFitEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs real fonts");
        for (const int percent : {100, 150}) {
            get_dialog_scale().set_percent(percent);
            for (const QString language : {"en", "zh", "zh_TW", "ja", "ko", "ru"}) {
                XmlTranslator translator;
                QVERIFY(translator.load_from_xml(QString(":/translations/app_%1.xml").arg(language)));
                QCoreApplication::installTranslator(&translator);
                const auto uninstall = qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });
                TranslationDialog window(QString("a ").repeated(6000));
                window.show();
                for (const bool beside : {false, true}) {
                    const auto where = QString("%1 %2% %3").arg(language).arg(percent).arg(beside ? "beside" : "stacked").toUtf8();
                    window.set_beside(beside);
                    window.resize(window.minimumSize());
                    window.layout()->activate();
                    QCoreApplication::processEvents();
                    QCOMPARE(window.size(), window.minimumSize());
                    for (QWidget *widget : std::initializer_list<QWidget *>{window.source_language, window.target_language, window.character_count, window.translate_button})
                        QVERIFY2(widget->width() >= widget->sizeHint().width(), where + " " + widget->metaObject()->className());
                    const auto count_right = window.character_count->mapTo(&window, QPoint(window.character_count->width(), 0)).x();
                    QVERIFY2(count_right <= window.translate_button->mapTo(&window, QPoint()).x(), where);
                    QVERIFY2(window.clear_source_button->geometry().right() < window.character_count->x(), where);
                    if (beside) {
                        const auto left = [&window](QWidget *widget) { return widget->mapTo(&window, QPoint()).x(); };
                        QVERIFY2(std::abs(window.swap_button->mapTo(&window, window.swap_button->rect().center()).x() - window.width() / 2) <= 1, where);
                        const auto chosen = window.get_target_lang();
                        for (const auto &[code, name] : translation_languages()) {
                            window.set_target_lang(code);
                            window.layout()->activate();
                            QCoreApplication::processEvents();
                            QVERIFY2(left(window.target_language) + window.target_language->width() <= left(window.translate_button), where + " " + name.toUtf8());
                        }
                        window.set_target_lang(chosen);
                    }
                    window.set_busy(true);
                    QVERIFY2(window.translate_button->fontMetrics().horizontalAdvance(window.translate_button->text()) + 2 * dialog_scaled(10) <= window.translate_button->width(), where);
                    window.set_busy(false);
                }
                window.set_beside(false);
                TranslationPopup popup;
                popup.show_popup({}, QPoint(10, 10));
                QCoreApplication::processEvents();
                const auto placeholder = popup.source_edit->fontMetrics().horizontalAdvance(popup.source_edit->placeholderText());
                QVERIFY2(popup.source_edit->mapTo(&popup, QPoint(placeholder, 0)).x() < popup.speak_source_button->mapTo(&popup, QPoint()).x(), qPrintable(language));
                for (const auto &[code, name] : translation_languages()) {
                    popup.set_target_lang(code);
                    popup.set_engines({{"a", QString("M").repeated(40)}, {"b", "b"}}, "a", true);
                    popup.show_popup("hello", QPoint(10, 10));
                    popup.show_result("done");
                    QVERIFY2(popup.lang_button->width() >= popup.lang_button->sizeHint().width(), qPrintable(name));
                    QVERIFY2(popup.engine_button->width() >= popup.engine_button->sizeHint().width(), qPrintable(name));
                    QVERIFY2(popup.lang_button->geometry().right() < popup.speak_result_button->x(), qPrintable(name));
                    QVERIFY2(popup.full_button->geometry().right() < popup.width(), qPrintable(name));
                }
                popup.set_target_lang("PT");
                popup.set_engines({{"a", "a"}}, "a", false);
                popup.show_popup("hello", QPoint(10, 10));
                QCoreApplication::processEvents();
                QVERIFY2(popup.engine_button->toolTip().isEmpty(), qPrintable(language));
                QVERIFY2(popup.engine_button->width() >= popup.engine_button->sizeHint().width(), qPrintable(language));
                QVERIFY2(popup.lang_button->geometry().right() < popup.speak_result_button->x(), qPrintable(language));
            }
        }
        get_dialog_scale().set_percent(100);
    }

    // ---- The compact popup through the manager ----

    // A target language saved in the settings reaches the open window and popup at once,
    // and showing it does not write the resolved language back over "Auto (System)".
    void openSurfacesFollowTheTargetLanguageSavedInTheSettings() {
        auto *m = manager();
        get_tool_settings_manager()->set_translation_target_lang("");
        QSignalSpy finished(m, &TranslationManager::translation_finished);

        m->translate("");
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window);
        m->apply_target_lang("JA");
        QCOMPARE(window->get_target_lang(), QString("JA"));
        QVERIFY(get_tool_settings_manager()->get_saved_translation_target_lang().isEmpty());
        window->source_edit->setPlainText("window text");
        window->translate_button->click();
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(window->target_edit->toPlainText(), QString("[ja] window text"));

        m->open_compact_input(QPoint(10, 10));
        TranslationPopup *popup = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationPopup *>(widget); found && found->isVisible()) popup = found;
        QVERIFY(popup);
        m->apply_target_lang("EN");
        QCOMPARE(popup->current_target_lang(), QString("EN"));
        popup->source_edit->setPlainText("popup text");
        QTRY_COMPARE(finished.count(), 2);
        QCOMPARE(popup->result_edit->toPlainText(), QString("[en] popup text"));
        QVERIFY(get_tool_settings_manager()->get_saved_translation_target_lang().isEmpty());
        m->close_dialog();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    void selectionTranslationUsesTheCompactPopup() {
        auto *m = manager();
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        m->translate_compact("  selected text  ", QPoint(10, 10));
        TranslationPopup *popup = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationPopup *>(widget); found && found->isVisible()) popup = found;
        QVERIFY(popup);
        QVERIFY(!m->is_dialog_open());
        QCOMPARE(popup->source_edit->toPlainText(), QString("selected text"));
        // Selection translation never steals focus, but the text stays editable.
        QVERIFY(popup->testAttribute(Qt::WA_ShowWithoutActivating));
        QVERIFY(!popup->source_edit->isReadOnly());
        QTRY_COMPARE(popup->result_edit->toPlainText(), QString("[zh-Hans] selected text"));
        QVERIFY(popup->copy_button->isEnabled());
        // Copying puts the translation on the clipboard.
        popup->copy_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("[zh-Hans] selected text"));

        // Manual entry reuses the same popup and takes focus.
        m->open_compact_input(QPoint(10, 10));
        TranslationPopup *again = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationPopup *>(widget); found && found->isVisible()) again = found;
        QCOMPARE(again, popup);
        QVERIFY(!popup->testAttribute(Qt::WA_ShowWithoutActivating));
        const int before = finished.count();
        popup->source_edit->setPlainText("typed by hand");
        QTRY_COMPARE(finished.count(), before + 1);
        QCOMPARE(popup->result_edit->toPlainText(), QString("[zh-Hans] typed by hand"));

        // Opening the full window promotes the content without asking again.
        const int calls = provider_calls;
        popup->full_button->click();
        QVERIFY(m->is_dialog_open());
        QVERIFY(!popup->isVisible());
        QCOMPARE(provider_calls.load(), calls);
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window);
        QCOMPARE(window->source_edit->toPlainText(), QString("typed by hand"));
        QCOMPARE(window->target_edit->toPlainText(), QString("[zh-Hans] typed by hand"));
    }

    void aNewerRequestSupersedesTheRunningOne() {
        provider_delay_ms = 300;
        auto *m = manager();
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        m->translate("first");
        m->translate("second");
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 5000);
        QTest::qWait(500);
        // Only the latest request's result is delivered.
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(1).toString(), QString("[zh-Hans] second"));
        // Shutdown waits for the superseded worker too.
        m->shutdown(3000);
        QCOMPARE(provider_calls.load(), 2);
    }

    // A recognition overtaken by a newer request is dropped: its late result translates nothing,
    // and the window is not left waiting for it.
    void aRecognitionOvertakenByANewerRequestIsDropped() {
        auto *m = manager();
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        const int stale = m->begin_ocr_translation();
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window && !window->source_edit->isEnabled());
        // The placeholder is not sent: nothing can be translated until the recognition ends.
        QVERIFY(!window->translate_button->isEnabled());
        m->translate_compact("selected");
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.last().at(1).toString(), QString("[zh-Hans] selected"));
        QVERIFY(window->source_edit->isEnabled());
        QVERIFY(window->translate_button->isEnabled());
        QVERIFY(window->source_edit->toPlainText().isEmpty());
        m->complete_ocr_translation(stale, true, "late text");
        QTest::qWait(200);
        QCOMPARE(finished.count(), 1);
        QVERIFY(window->source_edit->toPlainText().isEmpty());

        const int current = m->begin_ocr_translation();
        m->complete_ocr_translation(current, true, "fresh text");
        QCOMPARE(window->source_edit->toPlainText(), QString("fresh text"));
        QVERIFY(window->target_edit->property("loading").toBool());
        QTRY_COMPARE(finished.count(), 2);
        QCOMPARE(finished.last().at(1).toString(), QString("[zh-Hans] fresh text"));
        // Its ticket is spent once used.
        m->complete_ocr_translation(current, true, "again");
        QCOMPARE(window->source_edit->toPlainText(), QString("fresh text"));
    }

    // ---- The popup and window on their own ----

    void thePopupClosesOnAClickOutsideWhenAsked() {
        StubHub stub(TranslationPopup::WATCHER);
        TranslationPopup popup;
        popup.set_input_hub(stub.hub.get());
        const auto outside = [&popup] { return popup.frameGeometry().bottomRight() + QPoint(30, 30); };

        // Off by default: nothing is watched.
        popup.show_popup("hello", QPoint(100, 100));
        QVERIFY(stub.native->mouse_watchers.isEmpty());
        stub.button(0, true, outside());
        QCoreApplication::processEvents();
        QVERIFY(popup.isVisible());
        popup.hide();

        get_tool_settings_manager()->set_translation_popup_auto_close(true);
        popup.show_popup("hello", QPoint(100, 100));
        QCOMPARE(stub.native->mouse_watchers, QStringList{TranslationPopup::WATCHER});
        // A press on it, a release outside, and another watcher's press keep it.
        stub.button(0, true, popup.frameGeometry().center());
        stub.button(0, false, outside());
        stub.button(0, true, outside(), "someone else");
        QCoreApplication::processEvents();
        QVERIFY(popup.isVisible());

        // Its own menu is a separate window outside it.
        QMenu menu(&popup);
        menu.addAction("item");
        menu.popup(outside());
        QTRY_VERIFY(menu.isVisible());
        QVERIFY(!menu.frameGeometry().intersects(popup.frameGeometry()));
        stub.button(0, true, menu.frameGeometry().center());
        QCoreApplication::processEvents();
        QVERIFY(popup.isVisible());
        menu.close();

        // Any button elsewhere closes it, and it stops watching.
        stub.button(2, true, popup.frameGeometry().topLeft() - QPoint(5, 5));
        QTRY_VERIFY(!popup.isVisible());
        QVERIFY(stub.native->mouse_watchers.isEmpty());

        // Turned off again, the next show watches nothing.
        get_tool_settings_manager()->set_translation_popup_auto_close(false);
        popup.show_popup("hello", QPoint(100, 100));
        QVERIFY(stub.native->mouse_watchers.isEmpty());
        popup.hide();
    }

    // The first line's own layout edits, selects and measures like the usual one.
    void aShorterFirstLineEditsLikeAnyText() {
        ReadingEdit plain, edit;
        for (auto *view : {&plain, &edit}) {
            view->setFont(QFont("Microsoft YaHei UI", 11));
            view->setPlainText("one\ntwo\n\nfour");
        }
        edit.set_first_line_gap(100);
        QVERIFY(std::abs(edit.text_height(300) - plain.text_height(300)) <= 1);

        edit.resize(300, 400);
        edit.show();
        edit.setPlainText(QString("the quick brown fox jumps over the lazy dog ").repeated(4) + QString::fromUtf8("\n\n第二段的文字也要能点中"));
        const auto *first = edit.document()->firstBlock().layout();
        QVERIFY(first->lineCount() > 2);
        QVERIFY(first->lineAt(0).width() == first->lineAt(1).width() - 100);
        // Every place the caret can stand is the one a click there gives; wrapped line ends belong to the next line.
        auto cursor = edit.textCursor();
        for (int position = 0; position < edit.document()->characterCount(); ++position) {
            cursor.setPosition(position);
            QCOMPARE(edit.cursorForPosition(edit.cursorRect(cursor).center()).position(), position);
        }
        cursor.setPosition(first->lineAt(1).textStart());
        edit.setTextCursor(cursor);
        QTest::keyClick(&edit, Qt::Key_Up);
        QCOMPARE(edit.textCursor().position(), 0);
        QTest::keyClick(&edit, Qt::Key_End, Qt::ControlModifier);
        QCOMPARE(edit.textCursor().position(), edit.document()->characterCount() - 1);

        const auto before = edit.toPlainText();
        QTest::keyClicks(&edit, "xy");
        QCOMPARE(edit.toPlainText(), before + "xy");
        edit.undo();
        QCOMPARE(edit.toPlainText(), before);
        // Text an input method is composing takes part in the lines and shows with its caret, then becomes text.
        cursor.setPosition(5);
        edit.setTextCursor(cursor);
        const auto uncomposed = edit.viewport()->grab().toImage();
        const QString composing = QString::fromUtf8("にほんご");
        QInputMethodEvent compose(composing, {{QInputMethodEvent::Cursor, 2, 1, {}}});
        QCoreApplication::sendEvent(&edit, &compose);
        QCOMPARE(first->preeditAreaText(), composing);
        QCOMPARE(edit.toPlainText(), before);
        QVERIFY(edit.viewport()->grab().toImage() != uncomposed);
        QVERIFY(first->lineAt(0).naturalTextWidth() <= first->lineAt(0).width());
        QInputMethodEvent commit;
        commit.setCommitString(QString::fromUtf8("日本語"));
        QCoreApplication::sendEvent(&edit, &commit);
        QVERIFY(first->preeditAreaText().isEmpty());
        QCOMPARE(edit.toPlainText(), before.left(5) + QString::fromUtf8("日本語") + before.mid(5));
        edit.undo();
        QCOMPARE(edit.toPlainText(), before);
        // A selection reaches the painting.
        const auto unselected = edit.viewport()->grab().toImage();
        edit.selectAll();
        QVERIFY(edit.viewport()->grab().toImage() != unselected);
        edit.clear();
        plain.clear();
        QVERIFY(std::abs(edit.text_height(300) - plain.text_height(300)) <= 1);
    }

    // ---- The selection probe behind the translation hotkey ----

    // The rules of the probe that reads the focused element before it copies.
    void theAccessibilityAnswerDecidesTheNextStep() {
        QCOMPARE(selection_step(false, "picked words"), SelectionStep::Translate);
        QCOMPARE(selection_step(false, {}), SelectionStep::Copy);
        QCOMPARE(selection_step(false, " \n\t"), SelectionStep::Copy);
        QCOMPARE(selection_step(true, "secret"), SelectionStep::GiveUp);
        QCOMPARE(selection_step(true, {}), SelectionStep::GiveUp);
    }

    void aCopyIsAwaitedUntilItsTextArrives() {
        // Nothing written: keep waiting, then give up.
        QCOMPARE(copy_state(false, false, 0, 0), CopyState::Waiting);
        QCOMPARE(copy_state(false, false, COPY_LIMIT_MS - 1, 0), CopyState::Waiting);
        QCOMPARE(copy_state(false, false, COPY_LIMIT_MS, 0), CopyState::Nothing);
        // Text ends the wait at once; a write without it has a moment to be filled.
        QCOMPARE(copy_state(true, true, 20, 0), CopyState::Text);
        QCOMPARE(copy_state(true, false, 200, COPY_SETTLE_MS - 1), CopyState::Waiting);
        QCOMPARE(copy_state(true, false, 200, COPY_SETTLE_MS), CopyState::NotText);
        // A write just before the limit still gets that moment.
        QCOMPARE(copy_state(true, false, COPY_LIMIT_MS + 20, 20), CopyState::Waiting);
    }

    // The probe uses the application's manager; DeepL without a key answers locally,
    // so nothing goes to the network.
    void theSelectionProbeOpensThePopupWithTheCopiedText() {
        get_tool_settings_manager()->set_translation_provider("deepl");
        get_tool_settings_manager()->set_accessor_value("deepl_api_key", "");
        const auto visible_popup = []() -> TranslationPopup * {
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *found = qobject_cast<TranslationPopup *>(widget); found && found->isVisible()) return found;
            return nullptr;
        };
        SmartTranslationController controller;
        // Text from a caller that owns its selection goes straight to the popup.
        controller.translate_selection("   ");
        QVERIFY(!visible_popup());
        controller.translate_selection("  owned text ");
        QVERIFY(visible_popup());
        QCOMPARE(visible_popup()->source_edit->toPlainText(), QString("owned text"));
        visible_popup()->hide();
        QVERIFY(controller.hotkey().owner == &controller);

#ifdef Q_OS_MACOS
        QSKIP("the hotkey reads the selection through accessibility there, not from a clipboard item");
#endif
        // With clipboard monitoring, the copied text arrives as a clipboard item.
        controller.clipboard_monitor_available = [] { return true; };
        controller.on_clipboard_item("text", "ignored before a probe");
        QVERIFY(!visible_popup());
        controller.trigger();
        QVERIFY(controller.probe_active());
        // Items before the copy is sent belong to someone else.
        controller.on_clipboard_item("text", "too early");
        QVERIFY(controller.probe_active());
        QTest::qWait(SmartTranslationController::COPY_DELAY_MS + 40);
        controller.on_clipboard_item("text", "  copied text  ");
        QVERIFY(!controller.probe_active());
        QCOMPARE(visible_popup()->source_edit->toPlainText(), QString("copied text"));
        visible_popup()->hide();

        // An image instead of text opens the popup for typing.
        controller.trigger();
        QTest::qWait(SmartTranslationController::COPY_DELAY_MS + 40);
        controller.on_clipboard_item("image", "");
        QVERIFY(!controller.probe_active());
        QVERIFY(visible_popup());
        QVERIFY(visible_popup()->source_edit->toPlainText().isEmpty());
        visible_popup()->hide();

        // Nothing at all: typing after the timeout.
        controller.trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.probe_active(), SmartTranslationController::PROBE_TIMEOUT_MS + 500);
        QVERIFY(visible_popup());
        visible_popup()->hide();

        // Without monitoring the clipboard is read once after the copy; what it holds depends on
        // the foreground program, so either the text or typing opens.
        controller.clipboard_monitor_available = nullptr;
        QApplication::clipboard()->setText("clipboard text");
        controller.trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.probe_active(), SmartTranslationController::PROBE_TIMEOUT_MS + 500);
        QVERIFY(visible_popup());
        // A newer probe makes the older one's timers do nothing.
        visible_popup()->hide();
        controller.trigger();
        controller.translate_selection("direct");
        QTest::qWait(SmartTranslationController::PROBE_TIMEOUT_MS + 100);
        QCOMPARE(visible_popup()->source_edit->toPlainText(), QString("direct"));
        TranslationManager::cleanup();
    }
};

QTEST_MAIN(TranslationUiTests)
#include "test_translation_ui.moc"
