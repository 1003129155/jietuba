#include "core/constants.h"
#include "settings/tool_settings.h"
#include "translation/speech_service.h"
#include "translation/translation_dialog.h"
#include "translation/translation_popup.h"
#include "ui/fluent_lite/inputs.h"
#include <QComboBox>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace jietuba;

namespace {
// Never touches SAPI or makes a sound; every call can be made to fail.
class FakeSpeechBackend : public SpeechBackend {
public:
    explicit FakeSpeechBackend(const QStringList &locales = {"en_US", "fi_FI"}) {
        for (const auto &name : locales) add_voice(name);
    }
    void add_voice(const QString &locale_name) { voice_list.push_back({"Fake " + locale_name, QLocale(locale_name), locale_name}); }

    bool voices(std::vector<VoiceInfo> &found, QString &error) override {
        if (!fail_voices.isEmpty()) return error = fail_voices, false;
        found = voice_list;
        return true;
    }
    bool speak(const VoiceInfo &voice, const QString &text, const SpeechStyle &style, QString &error) override {
        if (!fail_speak.isEmpty()) return error = fail_speak, false;
        // Like SAPI, a token no longer registered cannot be set.
        if (std::none_of(voice_list.begin(), voice_list.end(), [&](const VoiceInfo &listed) { return listed.token == voice.token; }))
            return error = "voice not installed", false;
        spoken.push_back({voice.name, text});
        styles.push_back(style);
        done = false;
        position = 0;
        return true;
    }
    bool purge(QString &error) override {
        ++purges;
        if (!fail_purge.isEmpty()) return error = fail_purge, false;
        done = true;
        return true;
    }
    bool poll(SpeechStatus &status, QString &error) override {
        if (!fail_poll.isEmpty()) return error = fail_poll, false;
        status = {done, position, hresult};
        return true;
    }
    bool close(QString &error) override {
        closed = true;
        return purge(error);
    }

    std::vector<VoiceInfo> voice_list;
    std::vector<std::pair<QString, QString>> spoken;
    std::vector<SpeechStyle> styles;
    int purges = 0;
    bool done = true;
    qint64 position = 0;
    qint32 hresult = 0;
    bool closed = false;
    QString fail_voices, fail_speak, fail_purge, fail_poll;
};

#ifdef Q_OS_WIN
// Voice tokens written under HKEY_CURRENT_USER for one test and removed afterwards.
class RegistryVoices {
public:
    RegistryVoices() : name_(QString("speech_%1").arg(QCoreApplication::applicationPid())), root_(QString(PARENT) + "\\" + name_) {}
    ~RegistryVoices() { QSettings(PARENT, QSettings::NativeFormat).remove(name_); }
private:
    static constexpr const char *PARENT = "HKEY_CURRENT_USER\\Software\\jietuba_tests";
    QString name_, root_;
};
#endif
}

// Expected values for the pure logic come from tests/fixtures/translation.json.
class TranslationSpeechTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    QJsonObject fixtures_;
    std::shared_ptr<FakeSpeechBackend> backend_;
    double now_ = 1000.0;

    SpeechService *service() { return SpeechService::instance(); }

    TranslationDialog *make_dialog(const QString &lang = "EN") {
        auto *dialog = new TranslationDialog({}, {}, nullptr, std::nullopt, "auto", lang);
        dialog->target_language->setCurrentIndex(dialog->target_language->findData(lang));
        return dialog;
    }

    std::unique_ptr<TranslationPopup> make_popup() {
        auto popup = std::make_unique<TranslationPopup>();
        popup->set_target_lang("EN");
        return popup;
    }

    void advance(double seconds) { now_ += seconds; }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        get_tool_settings_manager(settings_);
        QFile file(JIETUBA_TRANSLATION_FIXTURE_PATH);
        QVERIFY(file.open(QIODevice::ReadOnly));
        fixtures_ = QJsonDocument::fromJson(file.readAll()).object();
        QVERIFY(!fixtures_["speech_lcid"].toArray().isEmpty());
    }

    void init() {
        settings_->clear();
        backend_ = std::make_shared<FakeSpeechBackend>();
        SpeechService::set_backend_factory([backend = backend_](QString &) { return backend; });
        now_ = 1000.0;
        SpeechService::set_clock([this] { return now_; });
    }

    void cleanup() {
        SpeechService::reset_instance();
        SpeechService::set_backend_factory(nullptr);
        SpeechService::set_clock(nullptr);
        SpeechService::set_voice_categories({});
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // ---- Voice matching ----

    void voiceChoiceMatchesReference() {
        for (const auto &value : fixtures_["speech_voice_for"].toArray()) {
            const auto item = value.toObject();
            QStringList locales;
            for (const auto &locale : item["voices"].toArray()) locales << locale.toString();
            auto backend = std::make_shared<FakeSpeechBackend>(QStringList{});
            for (const auto &locale : locales) backend->voice_list.push_back({locale, QLocale(locale), locale});
            SpeechService::set_backend_factory([backend](QString &) { return backend; });
            SpeechService service;
            const auto chosen = item["chosen"].toObject();
            for (auto it = chosen.begin(); it != chosen.end(); ++it) {
                const auto voice = service.voice_for(it.key());
                const QString name = voice ? voice->name : QString();
                QVERIFY2(name == it.value().toString(), qPrintable(locales.join(',') + " / " + it.key() + " -> " + name));
            }
        }
    }

    // ---- Chosen voice and style ----

    void chosenVoiceIsUsedForItsLanguage() {
        backend_->add_voice("en_GB");
        get_tool_settings_manager()->set_speech_voices({"fi=fi_FI", "en=en_GB"});
        // The choice is per language, so it outranks a voice of the text's own territory.
        QCOMPARE(service()->voice_for("EN-US")->name, QString("Fake en_GB"));
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_GB"));
        QCOMPARE(service()->voice_for("FI")->name, QString("Fake fi_FI"));
    }

    // ---- Reading state ----

    void ownerIsClearedWhenReadingFinishes() {
        const auto owner = SpeechService::new_owner();
        QList<bool> changes;
        connect(service(), &SpeechService::state_changed, this, [&] { changes << service()->is_speaking(owner); });

        QVERIFY(service()->speak(owner, "hello world", "EN"));
        QVERIFY(service()->is_speaking(owner));
        service()->poll();
        QVERIFY(service()->is_speaking(owner));

        backend_->done = true;
        QTRY_VERIFY_WITH_TIMEOUT(!service()->is_speaking(owner), 3000);
        QCOMPARE(changes, (QList<bool>{true, false}));
        QVERIFY(!service()->polling());
    }

    // ---- Failures ----

    void missingEngineMeansNoVoiceAndNoRetry() {
        int calls = 0;
        SpeechService::set_backend_factory([&calls](QString &error) -> std::shared_ptr<SpeechBackend> {
            ++calls;
            error = "SAPI not registered";
            return nullptr;
        });
        QVERIFY(!service()->can_speak("EN"));
        QVERIFY(!service()->speak(SpeechService::new_owner(), "hello", "EN"));
        service()->stop();
        advance(SpeechService::VOICE_RESCAN_SECONDS);
        QVERIFY(!service()->can_speak("EN"));
        QCOMPARE(calls, 1);
    }

    void startFailureResetsAndSilencesThePreviousReading() {
        const auto first = SpeechService::new_owner(), second = SpeechService::new_owner();
        service()->speak(first, "alpha", "EN");
        backend_->fail_speak = "voice engine missing";
        QSignalSpy changed(service(), &SpeechService::state_changed);

        QVERIFY(!service()->speak(second, "omega", "EN"));
        QCOMPARE(service()->owner(), quint64(0));
        QCOMPARE(backend_->purges, 1);
        QVERIFY(!service()->polling());
        QCOMPARE(changed.count(), 1);
    }

    void shutdownClosesTheEngineForGood() {
        const auto owner = SpeechService::new_owner();
        service()->speak(owner, "alpha", "EN");
        service()->shutdown();
        QVERIFY(backend_->closed);
        QVERIFY(!service()->is_speaking(owner));
        QVERIFY(!service()->speak(owner, "again", "EN"));
        QVERIFY(!service()->polling());
    }

    // ---- Translation window ----

    void readingStopsWhenTheTranslationGoesAway_data() {
        QTest::addColumn<QString>("change");
        for (const char *change : {"loading", "error", "result", "close"}) QTest::newRow(change) << QString(change);
    }

    void readingStopsWhenTheTranslationGoesAway() {
        QFETCH(QString, change);
        QPointer<TranslationDialog> dialog = make_dialog();
        dialog->set_translation_result("alpha");
        dialog->speak_target_button->click();
        QVERIFY(service()->is_speaking(dialog->speech_token()));

        if (change == "loading") dialog->set_loading();
        else if (change == "error") dialog->set_translation_error("boom");
        else if (change == "result") dialog->set_translation_result("new text");
        else dialog->close();

        QCOMPARE(service()->owner(), quint64(0));
        QCOMPARE(backend_->purges, 1);
        delete dialog.data();
    }

    void closedWindowsAreReleased() {
        // The service outlives the windows; a closed window must go away and its
        // connection with it.
        QList<QPointer<TranslationDialog>> dialogs;
        for (int i = 0; i < 20; ++i) {
            auto *dialog = make_dialog();
            dialog->set_translation_result("one two three four");
            dialog->speak_target_button->click();
            dialogs << dialog;
            dialog->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        QCOMPARE(service()->owner(), quint64(0));
        for (const auto &dialog : dialogs) QVERIFY(dialog.isNull());
        // Later state changes reach no deleted window.
        service()->speak(SpeechService::new_owner(), "alpha", "EN");
        service()->stop();
    }

    // ---- Popup ----

    void hidingThePopupStopsReading_data() {
        QTest::addColumn<QString>("button");
        QTest::addColumn<QString>("how");
        for (const char *button : {"source", "result"})
            for (const char *how : {"hide", "close button", "close"}) QTest::newRow(QByteArray(button) + " " + how) << QString(button) << QString(how);
    }

    void hidingThePopupStopsReading() {
        QFETCH(QString, button);
        QFETCH(QString, how);
        auto popup = make_popup();
        popup->show_popup("hello");
        popup->show_result("bonjour");
        (button == "source" ? popup->speak_source_button : popup->speak_result_button)->click();
        QVERIFY(service()->owner() != 0);
        if (how == "hide") popup->hide();
        else if (how == "close button") popup->close_button->click();
        else popup->close();
        QCOMPARE(service()->owner(), quint64(0));
        QCOMPARE(backend_->purges, 1);
    }

    // ---- Real SAPI, synthesised into memory without sound ----

    void sapiReadsMarkupLikeTextAsPlainText() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        QString error;
        auto backend = SapiBackend::create(error);
        if (!backend) QSKIP(qPrintable("SAPI unavailable: " + error));
        std::vector<VoiceInfo> voices;
        QVERIFY2(backend->voices(voices, error), qPrintable(error));
        if (voices.empty()) QSKIP("no SAPI voices installed");
        QVERIFY2(backend->use_memory_output(error), qPrintable(error));

        QVERIFY2(backend->speak(voices.front(), "<pitch middle='x'>1 < 2 & 3", {}, error), qPrintable(error));
        SpeechStatus status;
        // The first synthesis on a freshly started machine loads the voice, which can take far longer than later ones.
        QVERIFY(QTest::qWaitFor([&] { return backend->poll(status, error) && status.done; }, 60000));
        QVERIFY(status.hresult >= 0);
        QVERIFY(backend->memory_output_size() > 0);
        QVERIFY(backend->close(error));
#endif
    }

    // The settings list reads the registry itself; it must name the same voices by the same
    // tokens as SAPI, or a saved choice would never be found when reading.
    void sapiListsTheRegisteredVoices() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        bool has_enumerator = false;
        const auto registered = registered_voices(SpeechService::voice_categories(), &has_enumerator);
        if (has_enumerator) QSKIP("a token enumerator adds voices only SAPI lists");
        QString error;
        auto backend = SapiBackend::create(error);
        if (!backend) QSKIP(qPrintable("SAPI unavailable: " + error));
        std::vector<VoiceInfo> voices;
        QVERIFY(backend->voices(voices, error));
        QStringList from_sapi, from_registry;
        for (const auto &voice : voices) from_sapi << voice.token.toLower() + "|" + voice.name + "|" + voice.locale.name();
        for (const auto &voice : registered) from_registry << voice.token.toLower() + "|" + voice.name + "|" + voice.locale.name();
        from_sapi.sort();
        from_registry.sort();
        QCOMPARE(from_registry, from_sapi);
#endif
    }

    void sapiCallsFailCleanlyAfterClose() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        QString error;
        auto backend = SapiBackend::create(error);
        if (!backend) QSKIP(qPrintable("SAPI unavailable: " + error));
        std::vector<VoiceInfo> voices;
        backend->voices(voices, error);
        // close() purges through the audio output, which CI runners without an audio device cannot open.
        QVERIFY2(backend->use_memory_output(error), qPrintable(error));
        QVERIFY2(backend->close(error), qPrintable(error));
        SpeechStatus status;
        QVERIFY(!backend->poll(status, error));
        QVERIFY(!backend->purge(error));
        if (!voices.empty()) QVERIFY(!backend->speak(voices.front(), "hello", {}, error));
        QVERIFY(!backend->voices(voices, error));
#endif
    }
};

QTEST_MAIN(TranslationSpeechTests)
#include "test_translation_speech.moc"
