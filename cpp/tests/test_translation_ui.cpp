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
    void post(UINT message) {
        MSG msg{};
        msg.hwnd = reinterpret_cast<HWND>(internalWinId());
        msg.message = message;
        qintptr result = 0;
        nativeEvent("windows_generic_MSG", &msg, &result);
    }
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

    static TranslationPopup *open_popup() {
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationPopup *>(widget); found && found->isVisible()) return found;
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

    void quotaCredentialsMapToProviderConfig() {
        auto *config = get_tool_settings_manager();
        config->set_volcengine_translate_access_key("ak");
        config->set_volcengine_translate_secret_key("sk");
        config->set_tencent_translate_secret_id("  id  ");
        config->set_tencent_translate_secret_key("key");
        // The request pacing is blank until set, which leaves the service its own default.
        const QString blank;
        QCOMPARE(config->get_translation_provider_config("volcengine"),
                 (QVariantMap{{"access_key_id", "ak"}, {"secret_access_key", "sk"}, {"parallel_requests", blank}, {"request_interval_ms", blank}}));
        QCOMPARE(config->get_translation_provider_config("tencent"),
                 (QVariantMap{{"secret_id", "id"}, {"secret_key", "key"}, {"parallel_requests", blank}, {"request_interval_ms", blank}}));
    }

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

    void providersWithoutAQuotaAreNotTracked() {
        auto service = create_default_translation_service();
        const auto deepl = service->provider("deepl");
        QVERIFY(!service->check_quota(*deepl));
        service->record_usage(*deepl, 100);
        QCOMPARE(get_tool_settings_manager()->get_translation_usage_chars("deepl"), qint64(0));
        // Both declared quotas are guarded.
        for (const QString provider_id : {"volcengine", "tencent"}) QVERIFY(service->provider(provider_id)->quota_limit_chars > 0);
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

    void theWorkerBlocksAtTheLimitWithoutARequest() {
        get_tool_settings_manager()->add_translation_usage_chars("volcengine", 1990000);
        const auto result = run_worker(*quota_service());
        QCOMPARE(result.error_code, std::optional(TranslationErrorCode::QUOTA_EXCEEDED));
        QCOMPARE(quota_requests.load(), 0);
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

    void theWindowsTranslateButtonAndLanguagesDriveRequests() {
        auto *m = manager();
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        m->translate("");
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window);
        window->source_edit->setPlainText("bonjour");
        QVERIFY(window->character_count->text().contains("7"));
        window->target_language->setCurrentIndex(window->target_language->findData("EN"));
        QCOMPARE(window->get_target_lang(), QString("EN"));
        window->translate_button->click();
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(window->target_edit->toPlainText(), QString("[en] bonjour"));
        // The swap mark is an icon in the accent colour, not the ⇄ character.
        QVERIFY(window->swap_button->text().isEmpty());
        for (const auto &[theme, accent] : {std::pair("light", LIGHT_TOKENS().accent_text), std::pair("dark", DARK_TOKENS().accent_text)}) {
            window->set_theme(theme);
            const QImage icon = window->swap_button->icon().pixmap(32, 32).toImage();
            QColor drawn(Qt::transparent);
            for (int y = 0; y < icon.height(); ++y)
                for (int x = 0; x < icon.width(); ++x)
                    if (icon.pixelColor(x, y).alpha() > drawn.alpha()) drawn = icon.pixelColor(x, y).toRgb();
            drawn.setAlpha(255);
            QCOMPARE(drawn, QColor(accent));
        }
        // Swapping moves the detected source into the target and the result into the source.
        window->source_language->setCurrentIndex(window->source_language->findData("JA"));
        window->swap_button->click();
        QCOMPARE(window->get_source_lang(), QString("EN"));
        QCOMPARE(window->get_target_lang(), QString("JA"));
        // Clearing empties the source.
        window->clear_source_button->click();
        QVERIFY(window->source_edit->toPlainText().isEmpty());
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

    // An edited text or another language is a new request: the engine unfolded is the only one asked.
    void unfoldingAfterAnEditAsksOnlyThatEngine() {
        config_->also = {"second"};
        auto *m = manager();
        m->translate("hello");
        auto *window = open_window();
        QTRY_COMPARE(window->current_section()->state(), EngineSection::State::RESULT);
        window->source_edit->setPlainText("changed");
        section(window, "second")->header->click();
        QCOMPARE(unfolded(window), QStringList{"second"});
        QTRY_COMPARE(window->target_edit->toPlainText(), QString("second [zh-Hans] changed"));
        QCOMPARE(asked(), (QStringList{"fake", "second"}));
        window->target_language->setCurrentIndex(window->target_language->findData("JA"));
        section(window, "fake")->header->click();
        QCOMPARE(unfolded(window), QStringList{"fake"});
        QTRY_COMPARE(window->target_edit->toPlainText(), QString("[ja] changed"));
    }

    // Only the engine that failed shows the error; unfolding it again tries again.
    void anErrorStaysInItsSectionAndIsRetried() {
        config_->also = {"second"};
        auto *m = manager();
        m->translate("please fail");
        auto *window = open_window();
        QTRY_COMPARE(section(window, "fake")->state(), EngineSection::State::FAILED);
        section(window, "second")->header->click();
        QTRY_COMPARE(section(window, "second")->state(), EngineSection::State::FAILED);
        QVERIFY(section(window, "second")->view->toPlainText().contains("network down"));
        QVERIFY(!section(window, "second")->copy_button->isEnabled());
        section(window, "second")->header->click();
        section(window, "second")->header->click();
        QCOMPARE(section(window, "second")->state(), EngineSection::State::LOADING);
        QTRY_COMPARE(asked(), (QStringList{"fake", "second", "second"}));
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

    // One engine has nothing to choose from; with none set up as the default, another that is takes its place.
    void aSingleEngineDoesNotFold() {
        auto *m = manager();
        m->translate("hello");
        auto *window = open_window();
        QCOMPARE(window->sections().size(), size_t(1));
        window->sections().front()->header->click();
        QVERIFY(window->sections().front()->is_open());
        QTRY_COMPARE(window->current_section()->state(), EngineSection::State::RESULT);
        config_->api_key.clear();
        config_->also = {"third"};
        m->translate("again");
        QCOMPARE(unfolded(window), QStringList{"third"});
        QTRY_COMPARE(window->target_edit->toPlainText(), QString("third [zh-Hans] again"));
    }

    // Engines set up or made the default in the settings reach the open window at once, without touching its results.
    void theOpenWindowListsEnginesSavedInTheSettings() {
        auto *m = manager();
        m->translate("");
        auto *window = open_window();
        QCOMPARE(window->sections().size(), size_t(1));
        const auto listed = [window] {
            QStringList ids;
            for (const auto *section : window->sections()) ids.append(section->engine_id());
            return ids;
        };
        // The default leads the list; the others keep their order.
        config_->also = {"second", "third"};
        m->refresh_engines();
        QCOMPARE(listed(), (QStringList{"fake", "second", "third"}));
        config_->active = "third";
        m->refresh_engines();
        QCOMPARE(listed(), (QStringList{"third", "fake", "second"}));
        config_->also = {"second"};
        config_->active = "second";
        m->refresh_engines();
        QCOMPARE(listed(), (QStringList{"second", "fake"}));
        QCOMPARE(unfolded(window), QStringList{"second"});
        window->source_edit->setPlainText("hello");
        window->translate_button->click();
        QTRY_COMPARE(window->target_edit->toPlainText(), QString("second [zh-Hans] hello"));
        config_->active = "fake";
        m->refresh_engines();
        QCOMPARE(listed(), (QStringList{"fake", "second"}));
        QCOMPARE(unfolded(window), QStringList{"second"});
        QCOMPARE(window->target_edit->toPlainText(), QString("second [zh-Hans] hello"));
        window->translate_button->click();
        QCOMPARE(unfolded(window), QStringList{"fake"});
        QTRY_COMPARE(window->target_edit->toPlainText(), QString("[zh-Hans] hello"));
    }

    // The popup asks the same engine as the window, picks another from its menu and hands its result over as that engine's.
    void thePopupPicksItsEngineToo() {
        config_->also = {"second"};
        auto *m = manager();
        m->translate_compact("hello", QPoint(10, 10));
        auto *popup = open_popup();
        QVERIFY(popup);
        QCOMPARE(popup->engine_button->text(), QString("Fake Engine"));
        QVERIFY(popup->engine_button->has_choice());
        QTRY_COMPARE(popup->result_edit->toPlainText(), QString("[zh-Hans] hello"));
        QTimer::singleShot(0, popup, [] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            for (auto *action : menu->actions())
                if (action->data().toString() == "second") menu->setActiveAction(action);
            QTest::keyClick(menu, Qt::Key_Return);
        });
        popup->engine_button->click();
        QCOMPARE(popup->engine_button->text(), QString("Second Engine"));
        QTRY_COMPARE(popup->result_edit->toPlainText(), QString("second [zh-Hans] hello"));
        QCOMPARE(get_tool_settings_manager()->get_translation_window_engine(), QString("second"));
        const int calls = provider_calls;
        popup->full_button->click();
        auto *window = open_window();
        QVERIFY(window);
        QCOMPARE(unfolded(window), QStringList{"second"});
        QCOMPARE(window->target_edit->toPlainText(), QString("second [zh-Hans] hello"));
        QCOMPARE(provider_calls.load(), calls);
        // The language detected in the popup comes along, so the two can be swapped.
        QCOMPARE(window->get_source_lang(), QString("DE"));
        window->swap_button->click();
        QCOMPARE(window->source_edit->toPlainText(), QString("second [zh-Hans] hello"));
        QCOMPARE(window->get_target_lang(), QString("DE"));
        // With one engine its name is a plain label.
        config_->also.clear();
        m->translate_compact("again", QPoint(10, 10));
        QVERIFY(!open_popup()->engine_button->has_choice());
    }

    // ---- The two layouts ----

    void theTitleBarSwitchesTheLayout() {
        config_->also = {"second"};
        auto *m = manager();
        m->translate("hello", QPoint(40, 40));
        auto *window = open_window();
        QTRY_COMPARE(window->current_section()->state(), EngineSection::State::RESULT);
        QVERIFY(!window->is_beside());
        QCOMPARE(window->size(), TranslationDialog::DEFAULT_SIZE);
        QVERIFY(window->source_pane->geometry().bottom() < window->engine_list->y());
        QVERIFY(window->dashboard_title_bar->maxBtn->isHidden());
        const auto tip = window->dashboard_title_bar->layout_button->toolTip();

        window->dashboard_title_bar->layout_button->click();
        QVERIFY(window->is_beside());
        QVERIFY(get_tool_settings_manager()->get_translation_window_beside());
        const auto screen = window->screen()->availableGeometry();
        QCOMPARE(window->size(), TranslationDialog::DEFAULT_SIZE_BESIDE.boundedTo(screen.size()).expandedTo(TranslationDialog::MINIMUM_SIZE_BESIDE));
        QCOMPARE(window->minimumSize(), TranslationDialog::MINIMUM_SIZE_BESIDE);
        window->layout()->activate();
        QVERIFY(window->source_pane->geometry().right() < window->engine_list->x());
        QVERIFY(std::abs(window->source_pane->width() - window->engine_list->width()) <= 1);
        QCOMPARE(window->source_pane->y(), window->engine_list->y());
        QVERIFY(!window->dashboard_title_bar->maxBtn->isHidden());
        QVERIFY(window->dashboard_title_bar->layout_button->toolTip() != tip);
        // The text and the results stay, and nothing is asked again.
        QCOMPARE(window->source_edit->toPlainText(), QString("hello"));
        QCOMPARE(window->target_edit->toPlainText(), QString("[zh-Hans] hello"));
        QCOMPARE(asked().size(), 1);

        // The next window opens the way this one was left.
        m->close_dialog();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        m->translate("again");
        window = open_window();
        QVERIFY(window->is_beside());
        window->dashboard_title_bar->layout_button->click();
        QCOMPARE(window->size(), TranslationDialog::DEFAULT_SIZE);
        QCOMPARE(window->minimumSize(), TranslationDialog::MINIMUM_SIZE);
        QCOMPARE(window->dashboard_title_bar->layout_button->toolTip(), tip);
    }

    // Beside the translation the button lies at the right end of the language band, the swap mark still in the middle.
    void theTranslateButtonFollowsTheLayout() {
        TranslationDialog window("hello");
        window.show();
        QSignalSpy requests(&window, &TranslationDialog::translate_requested);
        const auto left = [&window](QWidget *widget) { return widget->mapTo(&window, QPoint()).x(); };
        const auto middle = [&window](QWidget *widget) { return widget->mapTo(&window, widget->rect().center()); };
        QVERIFY(window.source_pane->isAncestorOf(window.translate_button));
        QVERIFY(left(window.character_count) + window.character_count->width() < left(window.translate_button));

        window.set_beside(true);
        window.layout()->activate();
        QCoreApplication::processEvents();
        QVERIFY(!window.source_pane->isAncestorOf(window.translate_button));
        QVERIFY(window.translate_button->isVisible());
        QVERIFY(left(window.translate_button) >= left(window.target_language) + window.target_language->width());
        QVERIFY(left(window.translate_button) + window.translate_button->width() < window.width());
        QVERIFY(std::abs(middle(window.translate_button).y() - middle(window.swap_button).y()) <= 1);
        QVERIFY(std::abs(middle(window.swap_button).x() - window.width() / 2) <= 1);
        // The count moves up to the edge the button left.
        QVERIFY(left(window.character_count) + window.character_count->width() > window.source_pane->width() - 30);
        window.translate_button->click();
        QCOMPARE(requests.size(), 1);
        window.set_busy(false);

        window.set_beside(false);
        window.layout()->activate();
        QCoreApplication::processEvents();
        QVERIFY(window.source_pane->isAncestorOf(window.translate_button));
        QVERIFY(window.translate_button->isVisible());
        QVERIFY(left(window.character_count) + window.character_count->width() < left(window.translate_button));
        QVERIFY(std::abs(middle(window.swap_button).x() - window.width() / 2) <= 1);
        window.translate_button->click();
        QCOMPARE(requests.size(), 2);
    }

    // The popup takes the height of its content in the same step, also when only the original changed.
    void thePopupFitsItsContentWhenOnlyTheOriginalChanges() {
        TranslationPopup fresh;
        fresh.show_popup({}, QPoint(10, 10), true);
        const auto top = [](TranslationPopup &popup) { return popup.source_edit->mapTo(&popup, QPoint()).y(); };
        const auto lines = QString("a line\n").repeated(20);
        TranslationPopup popup;
        popup.set_engines({{"a", "A"}}, "a", true);
        popup.show_popup(lines, QPoint(10, 10));
        popup.show_result(lines);
        QVERIFY(popup.height() > fresh.height());
        popup.hide();
        popup.show_popup({}, QPoint(10, 10), true);
        QCOMPARE(popup.height(), fresh.height());
        QCoreApplication::processEvents();
        QCOMPARE(top(popup), top(fresh));
        // Typing more lines grows it before a result is there.
        popup.source_edit->setPlainText(lines);
        QVERIFY(popup.result_edit->isHidden());
        QVERIFY(popup.height() > fresh.height());
        QCOMPARE(popup.height(), popup.sizeHint().height());
    }

    void theGearsOpenTheTranslationSettings() {
        int opened = 0;
        set_translation_settings_opener([&opened] { ++opened; });
        const auto restore = qScopeGuard([] { set_translation_settings_opener({}); });
        TranslationDialog window;
        window.show();
        auto *bar = window.dashboard_title_bar;
        QVERIFY(bar->settings_button->geometry().right() < bar->minBtn->x());
        QVERIFY(bar->settings_button->x() > bar->layout_button->geometry().right());
        QVERIFY(!bar->settings_button->toolTip().isEmpty());
        bar->settings_button->click();
        QCOMPARE(opened, 1);
        TranslationPopup popup;
        popup.show_popup("hello", QPoint(10, 10));
        QVERIFY(popup.settings_button->geometry().right() < popup.full_button->x());
        QVERIFY(popup.copy_button->geometry().right() < popup.settings_button->x());
        popup.settings_button->click();
        QCOMPARE(opened, 2);
        // Without an opener the click does nothing.
        set_translation_settings_opener({});
        popup.settings_button->click();
        QCOMPARE(opened, 2);
    }

    // At the right edge of the screen the wider layout still fits on it.
    void switchingTheLayoutKeepsTheWindowOnTheScreen() {
        TranslationDialog window;
        const auto screen = QGuiApplication::primaryScreen()->availableGeometry();
        window.move(screen.right() - window.width(), screen.top() + 10);
        window.show();
        window.set_beside(true);
        QVERIFY(window.x() >= screen.left());
        QVERIFY(window.geometry().right() <= std::max(screen.right(), screen.left() + window.width() - 1));
        window.set_beside(false);
    }

    // Leaving the maximised state through the layout button goes back to where the window was.
    void switchingTheLayoutWhileMaximisedReturnsToItsPlace() {
        TranslationDialog window;
        window.set_beside(true);
        window.show();
        const auto screen = window.screen()->availableGeometry();
        const QPoint place = screen.topLeft() + QPoint(60, 40);
        window.move(place);
        window.showMaximized();
        QTRY_VERIFY(window.isMaximized());
        QCoreApplication::processEvents();
        window.dashboard_title_bar->layout_button->click();
        QTest::qWait(100);
        QVERIFY(!window.isMaximized());
        QCOMPARE(window.pos(), place);
        QCOMPARE(window.size(), TranslationDialog::DEFAULT_SIZE.boundedTo(screen.size()).expandedTo(TranslationDialog::MINIMUM_SIZE));
    }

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
    // Dragging an edge keeps the size for that layout, before window scaling; switching the layout does not.
    void aDraggedSizeIsKeptPerLayout() {
        auto *config = get_tool_settings_manager();
        const QRect screen(0, 0, 1920, 1040);
        NativeWindow window;
        QVERIFY(window.internalWinId());
        window.resize(520, 700);
        window.post(WM_EXITSIZEMOVE);
        QVERIFY(config->get_translation_window_size().isEmpty());
        window.post(WM_SIZING);
        window.post(WM_EXITSIZEMOVE);
        QCOMPARE(config->get_translation_window_size(), QString("520,700"));
        window.set_beside(true);
        window.post(WM_EXITSIZEMOVE);
        QVERIFY(config->get_translation_window_size_beside().isEmpty());
        QCOMPARE(TranslationDialog::initial_size_for_available_geometry(screen), (std::pair<int, int>(940, 600)));
        window.set_beside(false);
        QCOMPARE(window.size(), QSize(520, 700).boundedTo(window.screen()->availableGeometry().size()).expandedTo(TranslationDialog::MINIMUM_SIZE));
        // Smaller than the window can be, or no size at all.
        config->set_translation_window_size("100,100");
        QCOMPARE(TranslationDialog::initial_size_for_available_geometry(screen), (std::pair<int, int>(400, 480)));
        config->set_translation_window_size("wide");
        QCOMPARE(TranslationDialog::initial_size_for_available_geometry(screen), (std::pair<int, int>(460, 680)));
    }
#endif

    // The original takes the height its text needs, up to a share of the window; a long result is scrolled with the engines.
    void theTextsShareTheHeight() {
        config_->also = {"second"};
        auto *m = manager();
        m->translate("short");
        auto *window = open_window();
        QTRY_COMPARE(window->current_section()->state(), EngineSection::State::RESULT);
        QCoreApplication::processEvents();
        const int low = window->source_edit->height();
        QCOMPARE(window->engine_list->verticalScrollBar()->maximum(), 0);
        // The folded engine lies at the bottom.
        QCOMPARE(section(window, "second")->mapTo(window, QPoint(0, section(window, "second")->height())).y(), window->height());
        window->source_edit->setPlainText(QString("a line\n").repeated(60));
        QCoreApplication::processEvents();
        QVERIFY(window->source_edit->height() > low);
        QVERIFY(window->source_edit->verticalScrollBar()->maximum() > 0);
        QVERIFY(window->engine_list->height() > window->height() * 0.35);
        window->translate_button->click();
        QTRY_COMPARE(window->current_section()->state(), EngineSection::State::RESULT);
        QTRY_VERIFY(window->engine_list->verticalScrollBar()->maximum() > 0);
        QCOMPARE(window->target_edit->verticalScrollBar()->maximum(), 0);
        window->source_edit->clear();
        QCOMPARE(window->source_edit->height(), low);
    }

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

    // No colours of its own: the window, its strips and its accent are those of the other windows.
    void theColoursAreThoseOfTheOtherWindows() {
        for (const auto *tokens : {&LIGHT_TOKENS(), &DARK_TOKENS()}) {
            const auto &palette = tokens->is_dark() ? dashboard_dark() : dashboard_light();
            QCOMPARE(QColor(palette.band), css_color(tokens->page_background));
            QCOMPARE(palette.window, painted_over(css_color(tokens->layer), css_color(tokens->page_background)).name());
            QCOMPARE(palette.accent_fill, tokens->accent_strong);
            // Painters and QPalette read these as plain colours.
            for (const auto &colour : {palette.window, palette.band, palette.popup, palette.text, palette.text_2, palette.text_3, palette.accent, palette.accent_fill, palette.accent_fill_hover,
                                       palette.accent_fill_pressed, palette.on_accent, palette.danger, palette.danger_fill})
                QVERIFY2(QColor::isValidColorName(colour), qPrintable(colour));
        }
        TranslationDialog window;
        window.show();
        const QStyle::State enabled = QStyle::State_Enabled;
        QCOMPARE(window.translate_button->control_box(enabled).fill, PrimaryPushButton().control_box(enabled).fill);
        QVERIFY(window.translate_button->paints_itself());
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

    // Closing the translation surfaces destroys the popup; the next request makes a new one.
    void closingTheSurfacesDestroysThePopup() {
        auto *m = manager();
        m->open_compact_input(QPoint(10, 10));
        QPointer<TranslationPopup> popup;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationPopup *>(widget); found && found->isVisible()) popup = found;
        QVERIFY(popup);
        m->close_dialog();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!popup);
    }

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

    void aMissingEngineShowsInThePopup() {
        config_->api_key.clear();
        auto *m = manager();
        m->open_compact_input(QPoint(10, 10));
        TranslationPopup *popup = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationPopup *>(widget); found && found->isVisible()) popup = found;
        QVERIFY(popup);
        QVERIFY(popup->result_edit->toPlainText().contains("API key not configured"));
        QVERIFY(popup->result_edit->property("error").toBool());
        m->translate_compact("selected", QPoint(10, 10));
        QVERIFY(popup->result_edit->property("error").toBool());
        QCOMPARE(provider_calls.load(), 0);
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

    // A target language picked while translating asks again in it; nothing comes back in the old one.
    void pickingAnotherLanguageWhileTranslatingAsksAgain() {
        provider_delay_ms = 300;
        auto *m = manager();
        QSignalSpy finished(m, &TranslationManager::translation_finished);
        m->translate("hello");
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window && window->target_edit->property("loading").toBool());
        window->target_language->setFocus();
        QTest::keyClick(window->target_language, Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QTest::qWait(500);
        QCOMPARE(finished.count(), 1);
        const QString result = finished.first().at(1).toString();
        QVERIFY2(result.endsWith("] hello") && result != "[zh-Hans] hello", qPrintable(result));
        QCOMPARE(provider_calls.load(), 2);
        // Picking the language already asked for does not ask again.
        m->translate("again");
        emit window->target_language->activated(window->target_language->currentIndex());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);
        QCOMPARE(provider_calls.load(), 3);
    }

    void themeChangesReachOpenSurfaces() {
        auto *m = manager();
        m->translate("");
        m->open_compact_input(QPoint(10, 10));
        m->translate("");
        TranslationDialog *window = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *found = qobject_cast<TranslationDialog *>(widget); found && found->isVisible()) window = found;
        QVERIFY(window);
        const auto before = window->styleSheet();
        const bool dark = get_ui_theme()->is_dark();
        get_ui_theme()->set_mode(dark ? "light" : "dark", false);
        QVERIFY(window->styleSheet() != before);
        get_ui_theme()->set_mode(dark ? "dark" : "light", false);
    }

    // ---- The popup and window on their own ----

    void thePopupShowsResultsErrorsAndRequestsTheFullWindow() {
        TranslationPopup popup;
        QSignalSpy full(&popup, &TranslationPopup::open_full_requested);
        QSignalSpy manual(&popup, &TranslationPopup::manual_translate_requested);
        popup.set_engines({{"fake", "Fake Engine"}}, "fake", true);
        popup.show_popup("hello", QPoint(10, 10));
        QCOMPARE(popup.source_edit->toPlainText(), QString("hello"));
        QVERIFY(!popup.copy_button->isEnabled());
        // A programmatic fill does not start the typing debounce.
        QTest::qWait(600);
        QCOMPARE(manual.count(), 0);
        popup.show_result(QString::fromUtf8("你好"), "EN");
        QCOMPARE(popup.result_edit->toPlainText(), QString::fromUtf8("你好"));
        QVERIFY(popup.copy_button->isEnabled());
        popup.show_error("network error");
        QVERIFY(popup.result_edit->property("error").toBool());
        QVERIFY(!popup.copy_button->isEnabled());
        popup.full_button->click();
        QCOMPARE(full.last(), (QList<QVariant>{"hello", "", "network error", ""}));
        // An empty popup takes no extra height.
        popup.show_popup("", QPoint(10, 10));
        QCOMPARE(popup.height(), popup.sizeHint().height());
        popup.source_edit->setPlainText("manual text");
        QTRY_COMPARE(manual.count(), 1);
        QCOMPARE(manual.last().at(0).toString(), QString("manual text"));
        popup.set_target_lang("JA");
        QCOMPARE(popup.current_target_lang(), QString("JA"));
        // A long name the user gave an engine is cut, with all of it in the tooltip.
        const QString long_name = "Some Very Long Translation Engine Name For Eliding";
        popup.set_engines({{"fake", long_name}}, "fake", true);
        QCOMPARE(popup.engine_button->toolTip(), long_name);
        QVERIFY(popup.engine_button->sizeHint().width() < popup.engine_button->fontMetrics().horizontalAdvance(long_name));
        popup.set_theme("light");
        popup.set_theme("dark");
    }

    void thePopupLanguageMenuSwitchesTheTarget() {
        TranslationPopup popup;
        QSignalSpy changed(&popup, &TranslationPopup::target_lang_changed);
        popup.show_popup("hello", QPoint(10, 10));
        QTimer::singleShot(0, &popup, [] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            for (auto *action : menu->actions())
                if (action->data().toString() == "EN") menu->setActiveAction(action);
            QTest::keyClick(menu, Qt::Key_Return);
        });
        popup.lang_button->setAttribute(Qt::WA_UnderMouse);
        popup.lang_button->click();
        QCOMPARE(popup.lang_button->underMouse(), popup.lang_button->rect().contains(popup.lang_button->mapFromGlobal(QCursor::pos())));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.first().at(0).toString(), QString("EN"));
        QCOMPARE(popup.current_target_lang(), QString("EN"));
    }

    void escapeClosesThePopup() {
        TranslationPopup popup;
        popup.set_engines({{"fake", "Fake Engine"}, {"second", "Second Engine"}}, "fake", true);
        // Pinned or not: the pin only covers clicks outside.
        for (const bool pinned : {true, false}) {
            get_tool_settings_manager()->set_translation_popup_auto_close(!pinned);
            for (QWidget *focus : {static_cast<QWidget *>(popup.source_edit), static_cast<QWidget *>(popup.result_edit), static_cast<QWidget *>(popup.engine_button)}) {
                popup.show_popup("hello", QPoint(100, 100));
                popup.show_result("translated", "EN");
                QTest::keyClick(focus, Qt::Key_Escape);
                QVERIFY(!popup.isVisible());
            }
        }
        // In its menu it closes only the menu.
        get_tool_settings_manager()->set_translation_popup_auto_close(false);
        popup.show_popup("hello", QPoint(100, 100));
        QTimer::singleShot(0, &popup, [] {
            if (auto *menu = QApplication::activePopupWidget()) QTest::keyClick(menu, Qt::Key_Escape);
        });
        popup.engine_button->click();
        QVERIFY(!QApplication::activePopupWidget());
        QVERIFY(popup.isVisible());
    }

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

    // The pin switches it for the popup already showing, and the choice is kept for the next one.
    void thePopupPinDecidesWhetherAClickOutsideCloses() {
        const auto restore = qScopeGuard([] { get_tool_settings_manager()->set_translation_popup_auto_close(false); });
        get_tool_settings_manager()->set_translation_popup_auto_close(false);
        StubHub stub(TranslationPopup::WATCHER);
        TranslationPopup popup;
        popup.set_input_hub(stub.hub.get());
        const auto press_outside = [&] { stub.button(0, true, popup.frameGeometry().bottomRight() + QPoint(30, 30)); };
        popup.show_popup("hello", QPoint(100, 100));
        QVERIFY(popup.pin_button->isVisible());
        QVERIFY(popup.pin_button->isChecked());
        const auto pinned_tip = popup.pin_button->toolTip();

        QTest::mouseClick(popup.pin_button, Qt::LeftButton);
        QVERIFY(!popup.pin_button->isChecked());
        QVERIFY(popup.pin_button->toolTip() != pinned_tip);
        QVERIFY(get_tool_settings_manager()->get_translation_popup_auto_close());
        QCOMPARE(stub.native->mouse_watchers, QStringList{TranslationPopup::WATCHER});

        QTest::mouseClick(popup.pin_button, Qt::LeftButton);
        QVERIFY(popup.pin_button->isChecked());
        QCOMPARE(popup.pin_button->toolTip(), pinned_tip);
        QVERIFY(!get_tool_settings_manager()->get_translation_popup_auto_close());
        QVERIFY(stub.native->mouse_watchers.isEmpty());
        press_outside();
        QCoreApplication::processEvents();
        QVERIFY(popup.isVisible());

        QTest::mouseClick(popup.pin_button, Qt::LeftButton);
        press_outside();
        QTRY_VERIFY(!popup.isVisible());
        popup.show_popup("again", QPoint(100, 100));
        QVERIFY(!popup.pin_button->isChecked());
        QCOMPARE(stub.native->mouse_watchers, QStringList{TranslationPopup::WATCHER});
        popup.hide();
    }

    // The buttons on the corner shorten the first line of the original only.
    void theOriginalRunsUnderTheButtonsAtFullWidth() {
        const QString text = QString("borrow up to six books at a time and renew them online ").repeated(4).trimmed();
        for (const int percent : {100, 150}) {
            get_dialog_scale().set_percent(percent);
            TranslationPopup popup;
            popup.show_popup(text, QPoint(100, 100));
            const auto *layout = popup.source_edit->document()->firstBlock().layout();
            QVERIFY(layout->lineCount() > 2);
            const QPoint origin = popup.source_edit->viewport()->mapTo(&popup, QPoint());
            const int left = popup.speak_source_button->mapTo(&popup, QPoint()).x(), bottom = popup.pin_button->mapTo(&popup, popup.pin_button->rect().bottomLeft()).y();
            const auto line = [&](int index) { return layout->lineAt(index).rect().translated(origin); };
            QVERIFY(line(0).right() < left);
            // Line heights mean something with real fonts only.
            if (QGuiApplication::platformName() != "offscreen") QVERIFY(line(1).top() > bottom);
            for (int index = 1; index < layout->lineCount(); ++index) QCOMPARE(line(index).right(), double(popup.width() - dialog_scaled(20)));
            QCOMPARE(popup.source_edit->toPlainText(), text);
        }
        get_dialog_scale().set_percent(100);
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

    // Text scrolled up under the buttons does not show between them.
    void scrolledTextHidesBehindTheButtons() {
        TranslationPopup popup;
        popup.set_theme("light");
        popup.show_popup(QString("WWWW MMMM ").repeated(120), QPoint(100, 100));
        auto *bar = popup.source_edit->verticalScrollBar();
        QVERIFY(bar->maximum() > 0);
        bar->setValue(bar->maximum() / 2);
        QTRY_COMPARE(popup.windowOpacity(), 1.0);
        const auto shown = popup.grab().toImage();
        const double ratio = shown.devicePixelRatio();
        const QRect pin(popup.pin_button->mapTo(&popup, QPoint()), popup.pin_button->size()), close(popup.close_button->mapTo(&popup, QPoint()), popup.close_button->size());
        // The strip between the pin and the close button.
        for (int y = dialog_scaled(13); y < pin.bottom(); ++y)
            QCOMPARE(shown.pixelColor(int((pin.right() + 1) * ratio), int(y * ratio)), QColor(dashboard_light().band));
        QVERIFY(close.left() > pin.right() + 1);
        // Nor do they cover the window's outline.
        const int edge = shown.width() - 1;
        QCOMPARE(shown.pixelColor(edge, int(pin.center().y() * ratio)), shown.pixelColor(edge, shown.height() / 2));
    }

    void thePopupHeaderIconsShareOneCentreLine() {
        // Where the drawn pixels of a button are centred, from its top.
        const auto ink_centre = [](QWidget *button) {
            QImage image(button->size() * 4, QImage::Format_ARGB32_Premultiplied);
            image.setDevicePixelRatio(4);
            image.fill(Qt::transparent);
            button->render(&image, {}, {}, QWidget::DrawChildren);
            int top = image.height(), bottom = -1;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (qAlpha(image.pixel(x, y)) > 96) {
                        top = std::min(top, y);
                        bottom = std::max(bottom, y);
                    }
            return button->mapTo(button->window(), QPoint()).y() + (top + bottom + 1) / 8.0;
        };
        for (const int percent : {100, 150}) {
            get_dialog_scale().set_percent(percent);
            TranslationPopup popup;
            popup.set_theme("light");
            popup.show_popup("hello", QPoint(100, 100));
            const double speaker = ink_centre(popup.speak_source_button), close = ink_centre(popup.close_button);
            QVERIFY2(std::abs(speaker - close) <= 0.5, qPrintable(QString("%1 vs %2").arg(speaker).arg(close)));
        }
        get_dialog_scale().set_percent(100);
    }

    // Beside the close button and as large, so the header keeps its height; a click leaves the caret in the text.
    void thePopupPinFitsTheHeader() {
        for (const int percent : {100, 150}) {
            get_dialog_scale().set_percent(percent);
            TranslationPopup popup;
            popup.show_popup({}, QPoint(100, 100), true);
            QCOMPARE(popup.pin_button->size(), popup.close_button->size());
            QCOMPARE(popup.pin_button->y(), popup.close_button->y());
            QVERIFY(popup.pin_button->geometry().right() < popup.close_button->x());
            QTRY_VERIFY(popup.source_edit->hasFocus());
            QTest::mouseClick(popup.pin_button, Qt::LeftButton);
            QVERIFY(popup.source_edit->hasFocus());
            get_tool_settings_manager()->set_translation_popup_auto_close(false);
        }
        get_dialog_scale().set_percent(100);
    }

    void anActivePopupClosesWhenAnotherWindowIsActivated() {
        get_tool_settings_manager()->set_translation_popup_auto_close(true);
        StubHub stub(TranslationPopup::WATCHER);
        QWidget other;
        other.setGeometry(600, 400, 100, 100);
        other.show();
        TranslationPopup popup;
        popup.set_input_hub(stub.hub.get());
        popup.show_popup({}, QPoint(100, 100), true);
        QTRY_VERIFY(popup.isActiveWindow());
        other.activateWindow();
        QTRY_VERIFY(!popup.isVisible());
        QVERIFY(stub.native->mouse_watchers.isEmpty());
    }

    void theWindowTracksLoadingErrorsAndSize() {
        TranslationDialog dialog("source", {}, nullptr, QPoint(10, 10));
        dialog.show();
        dialog.set_loading();
        const auto loading = dialog.target_edit->placeholderText() + dialog.target_edit->toPlainText();
        QVERIFY(!loading.isEmpty());
        dialog.on_translation_finished(false, {}, "boom");
        QVERIFY(dialog.target_edit->property("error").toBool());
        dialog.on_translation_finished(true, "done", {}, "FR");
        QCOMPARE(dialog.target_edit->toPlainText(), QString("done"));
        QVERIFY(!dialog.target_edit->property("error").toBool());
        dialog.update_content("new text", "EN", "JA");
        QCOMPARE(dialog.source_edit->toPlainText(), QString("new text"));
        QCOMPARE(dialog.get_target_lang(), QString("EN"));
        QCOMPARE(dialog.get_source_lang(), QString("JA"));
        // The window starts at its default size where the screen allows it, never below the minimum.
        const auto roomy = TranslationDialog::initial_size_for_available_geometry(QRect(0, 0, 1920, 1040));
        QCOMPARE(QSize(roomy.first, roomy.second), TranslationDialog::DEFAULT_SIZE);
        const auto lower = TranslationDialog::initial_size_for_available_geometry(QRect(0, 0, 900, 600));
        QCOMPARE(QSize(lower.first, lower.second), QSize(TranslationDialog::DEFAULT_SIZE.width(), 600));
        const auto tiny = TranslationDialog::initial_size_for_available_geometry(QRect(0, 0, 300, 300));
        QCOMPARE(QSize(tiny.first, tiny.second), TranslationDialog::MINIMUM_SIZE);
        // Copy buttons put each side on the clipboard.
        dialog.copy_source_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("new text"));
        dialog.copy_target_button->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("done"));
        dialog.set_theme("light");
        dialog.set_theme("dark");
    }

    void loadingDotsCycleAndStop() {
        QStringList ticks;
        EllipsisAnimator animator(nullptr, [&](const QString &text) { ticks.append(text); });
        animator.start();
        QVERIFY(animator.is_running());
        QTRY_VERIFY_WITH_TIMEOUT(ticks.size() >= 4, 3000);
        animator.stop();
        QVERIFY(!animator.is_running());
        const int count = ticks.size();
        QTest::qWait(EllipsisAnimator::INTERVAL_MS * 2);
        QCOMPARE(ticks.size(), count);
        QCOMPARE(EllipsisAnimator::text_for(0).endsWith('.'), false);
        QVERIFY(EllipsisAnimator::text_for(3).endsWith("..."));
        // Restarting begins from no dots, so the first tick shows one.
        ticks.clear();
        animator.start();
        QTRY_VERIFY(!ticks.isEmpty());
        QCOMPARE(ticks.first(), EllipsisAnimator::text_for(1));
        animator.stop();
        EllipsisAnimator silent;
        silent.start();
        QTest::qWait(EllipsisAnimator::INTERVAL_MS + 50);
        silent.stop();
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
