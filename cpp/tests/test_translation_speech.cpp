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
    void remove_voice(const QString &locale_name) {
        voice_list.erase(std::remove_if(voice_list.begin(), voice_list.end(), [&](const VoiceInfo &voice) { return voice.token == locale_name; }), voice_list.end());
    }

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

// An SPERR_* style failure code.
constexpr qint32 SPEECH_FAILURE = -2147200925;

QString spoken_text(const FakeSpeechBackend &backend) { return backend.spoken.empty() ? QString() : backend.spoken.back().second; }

QString spoken_voice(const FakeSpeechBackend &backend) { return backend.spoken.empty() ? QString() : backend.spoken.back().first; }

#ifdef Q_OS_WIN
// Voice tokens written under HKEY_CURRENT_USER for one test and removed afterwards.
class RegistryVoices {
public:
    RegistryVoices() : name_(QString("speech_%1").arg(QCoreApplication::applicationPid())), root_(QString(PARENT) + "\\" + name_) {}
    ~RegistryVoices() { QSettings(PARENT, QSettings::NativeFormat).remove(name_); }
    QString category(const QString &name) const { return root_ + "\\" + name; }
    void add(const QString &category, const QString &key, const QVariantMap &values) {
        QSettings registry(this->category(category), QSettings::NativeFormat);
        for (auto it = values.begin(); it != values.end(); ++it) registry.setValue("Tokens/" + key + "/" + it.key(), it.value());
    }
    void add_enumerator(const QString &category) { QSettings(this->category(category), QSettings::NativeFormat).setValue("TokenEnums/Extra/CLSID", "{0}"); }
private:
    static constexpr const char *PARENT = "HKEY_CURRENT_USER\\Software\\jietuba_tests";
    QString name_, root_;
};
#endif

// Types at the end of the box the way a user edit arrives.
void append_text(QTextEdit *edit, const QString &text) {
    edit->moveCursor(QTextCursor::End);
    edit->insertPlainText(text);
}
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

    void systemVoicesAreRankedForTheAutomaticChoice() {
        const auto found = rank_system_voices({
            {"Bells", "en-US", "com.apple.speech.synthesis.voice.Bells", 1, true, false},
            {"Eddy", "en-US", "com.apple.eloquence.en-US.Eddy", 1, false, false},
            {"Eddy", "en-GB", "com.apple.eloquence.en-GB.Eddy", 1, false, false},
            {"Zoe", "en-US", "com.apple.voice.premium.en-US.Zoe", 3, false, false},
            {"Alex", "en-US", "com.apple.voice.compact.en-US.Alex", 1, false, false},
            {"Samantha", "en-US", "com.apple.voice.compact.en-US.Samantha", 1, false, true},
            {"Tingting", "zh-CN", "com.apple.voice.compact.zh-CN.Tingting", 1, false, true},
        });
        QStringList names;
        for (const auto &voice : found) names << voice.name;
        // Defaults first, then by quality, the robotic set last; the joke voice is gone and a name
        // used in two regions says which.
        QCOMPARE(names, QStringList({"Samantha", "Tingting", "Zoe", "Alex", "Eddy (en-GB)", "Eddy (en-US)"}));
        QCOMPARE(found[1].locale, QLocale("zh_CN"));
        QCOMPARE(found[1].token, QString("com.apple.voice.compact.zh-CN.Tingting"));
    }

    void theSystemRateFollowsTheSapiSteps() {
        QCOMPARE(av_speech_rate(0), 0.5f);
        for (int rate = -10; rate < 10; ++rate) QVERIFY(av_speech_rate(rate) < av_speech_rate(rate + 1));
        QVERIFY(av_speech_rate(-10) > 0.0f);
        QVERIFY(av_speech_rate(10) < 1.0f);
        QCOMPARE(av_speech_rate(-50), av_speech_rate(-10));
        QCOMPARE(av_speech_rate(50), av_speech_rate(10));
    }

    void lcidAttributesMatchReference() {
#ifndef Q_OS_WIN
        QSKIP("LCIDs are how Windows voices name their language");
#else
        for (const auto &value : fixtures_["speech_lcid"].toArray()) {
            const auto item = value.toObject();
            const auto locale = locale_from_lcid(item["input"].toString());
            const QString name = locale ? locale->name() : QString();
            QVERIFY2(name == item["expected"].toString(), qPrintable(item["input"].toString() + " -> " + name));
            QCOMPARE(locale.has_value(), !item["expected"].isNull());
        }
#endif
    }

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

    void voiceMustMatchTheLanguage() {
        QCOMPARE(service()->voice_for("EN")->locale.language(), QLocale::English);
        QVERIFY(service()->voice_for("FI"));
        // Without a Chinese voice another language must not read it.
        QVERIFY(!service()->voice_for("ZH"));
        QVERIFY(!service()->can_speak(""));
    }

    void sameTerritoryIsPreferred() {
        backend_->voice_list.insert(backend_->voice_list.begin(), {"UK", QLocale("en_GB"), "uk"});
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_US"));
    }

    void newlyInstalledVoiceIsFoundAfterRescan() {
        QVERIFY(!service()->can_speak("ZH"));
        backend_->add_voice("zh_CN");
        advance(1);
        QVERIFY(!service()->can_speak("ZH"));  // not re-enumerated on every refresh
        advance(SpeechService::VOICE_RESCAN_SECONDS);
        QVERIFY(service()->can_speak("ZH"));
    }

    void languageKeys_data() {
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("key");
        QTest::newRow("upper") << "ZH" << "zh";
        QTest::newRow("script") << "ZH-HANT" << "zh";
        QTest::newRow("territory") << "EN-US" << "en";
        QTest::newRow("underscore") << "ja_JP" << "ja";
        QTest::newRow("empty") << "" << "";
    }

    void languageKeys() {
        QFETCH(QString, code);
        QFETCH(QString, key);
        QCOMPARE(voice_language_key(code), key);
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

    void missingOrForeignChoiceFallsBack() {
        get_tool_settings_manager()->set_speech_voices({"en=uninstalled"});
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_US"));
        // A token of another language's voice never reads this one.
        get_tool_settings_manager()->set_speech_voices({"en=fi_FI"});
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_US"));
        get_tool_settings_manager()->set_speech_voices({"zh=fi_FI"});
        QVERIFY(!service()->can_speak("ZH"));
    }

    void choiceInstalledLaterIsFoundAfterRescan() {
        get_tool_settings_manager()->set_speech_voices({"en=en_GB"});
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_US"));
        backend_->add_voice("en_GB");
        advance(1);
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_US"));
        advance(SpeechService::VOICE_RESCAN_SECONDS);
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_GB"));
    }

    void uninstalledVoiceFallsBackAfterRelisting() {
        backend_->add_voice("en_GB");
        get_tool_settings_manager()->set_speech_voices({"en=en_GB"});
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_GB"));
        backend_->remove_voice("en_GB");
        QSignalSpy changed(service(), &SpeechService::state_changed);
        QVERIFY(service()->speak(SpeechService::new_owner(), "hello", "EN"));
        QCOMPARE(spoken_voice(*backend_), QString("Fake en_US"));
        QVERIFY(!changed.isEmpty());
        service()->stop();
        // A previewed choice that is gone reads nothing rather than another voice.
        QVERIFY(!service()->preview(SpeechService::new_owner(), "hello", "EN", "en_GB", {}));
        // With the whole language gone nothing reads it, and the speak buttons turn off.
        backend_->remove_voice("en_US");
        QVERIFY(service()->can_speak("EN"));
        QVERIFY(!service()->speak(SpeechService::new_owner(), "hello", "EN"));
        QVERIFY(!service()->can_speak("EN"));
    }

    void savedStyleReachesTheEngine() {
        QVERIFY(service()->speak(SpeechService::new_owner(), "hello", "EN"));
        QCOMPARE(backend_->styles.back().rate, 0);
        QCOMPARE(backend_->styles.back().volume, 100);
        get_tool_settings_manager()->set_speech_rate(4);
        get_tool_settings_manager()->set_speech_volume(60);
        QVERIFY(service()->speak(SpeechService::new_owner(), "hello", "EN"));
        QCOMPARE(backend_->styles.back().rate, 4);
        QCOMPARE(backend_->styles.back().volume, 60);
    }

    void previewUsesTheGivenVoiceAndStyle() {
        backend_->add_voice("en_GB");
        get_tool_settings_manager()->set_speech_voices({"en=en_GB"});
        get_tool_settings_manager()->set_speech_rate(4);
        const auto owner = SpeechService::new_owner();
        // An empty token is the automatic choice, whatever is saved.
        QVERIFY(service()->preview(owner, " hi ", "EN", "", {-3, 40}));
        QCOMPARE(spoken_voice(*backend_), QString("Fake en_US"));
        QCOMPARE(spoken_text(*backend_), QString("hi"));
        QCOMPARE(backend_->styles.back().rate, -3);
        QCOMPARE(backend_->styles.back().volume, 40);
        QVERIFY(service()->is_speaking(owner));
        QVERIFY(service()->preview(owner, "hi", "EN", "fi_FI", {}));
        QCOMPARE(spoken_voice(*backend_), QString("Fake fi_FI"));
        QVERIFY(!service()->preview(owner, "hi", "EN", "uninstalled", {}));
        QVERIFY(!service()->preview(owner, "  ", "EN", "", {}));
    }

    // ---- Voices listed for the settings ----

    void registryListingMatchesWhatSapiReads() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        RegistryVoices registry;
        const QString ui_value = QString::number(GetUserDefaultUILanguage(), 16);
        registry.add("Classic", "A", {{"Default", "Voice A - Chinese"}, {"Attributes/Language", "804"}});
        // The name in the interface language wins over the default value.
        registry.add("Classic", "B", {{"Default", "Default B"}, {ui_value, "Voice B"}, {"Attributes/Language", "409;9"}});
        registry.add("Classic", "NoLanguage", {{"Default", "Broken"}});
        registry.add("Classic", "NoName", {{"Attributes/Language", "409"}});
        registry.add("Modern", "A2", {{"Default", "Voice A - Chinese"}, {"Attributes/Language", "804"}});
        registry.add("Modern", "C", {{"Default", "Voice C"}, {"Attributes/Language", "411"}});
        QStringList listed;
        for (const auto &voice : installed_speech_voices({registry.category("Classic"), registry.category("Modern")}))
            listed << voice.name + "|" + voice.locale.name() + "|" + voice.token;
        listed.sort();
        QCOMPARE(listed, QStringList({"Voice A - Chinese|zh_CN|" + registry.category("Classic") + "\\Tokens\\A",
                                      "Voice B|en_US|" + registry.category("Classic") + "\\Tokens\\B",
                                      "Voice C|ja_JP|" + registry.category("Modern") + "\\Tokens\\C"}));
#endif
    }

    void settingsEnumerationUsesAnIndependentSapiBackend() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        RegistryVoices registry;
        registry.add_enumerator("Classic");
        QString error;
        auto backend = SapiBackend::create(error);
        if (!backend) QSKIP(qPrintable("SAPI unavailable: " + error));
        std::vector<VoiceInfo> expected;
        QVERIFY(backend->voices(expected, error));
        const auto found = installed_speech_voices({registry.category("Classic")});
        QStringList actual_tokens, expected_tokens;
        for (const auto &voice : found) actual_tokens << voice.token;
        for (const auto &voice : expected) expected_tokens << voice.token;
        QCOMPARE(actual_tokens, expected_tokens);
        QCOMPARE(service()->voice_for("EN")->name, QString("Fake en_US"));
#endif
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

    void newRequestReplacesTheOldOne() {
        const auto first = SpeechService::new_owner(), second = SpeechService::new_owner();
        service()->speak(first, "alpha", "EN");
        service()->speak(second, "omega", "EN");
        QVERIFY(service()->is_speaking(second));
        QVERIFY(!service()->is_speaking(first));
        QCOMPARE(backend_->spoken.size(), size_t(2));
        QCOMPARE(backend_->spoken[0].second, QString("alpha"));
        QCOMPARE(backend_->spoken[1].second, QString("omega"));
    }

    void stopIgnoresOtherOwners() {
        const auto owner = SpeechService::new_owner(), other = SpeechService::new_owner();
        service()->speak(owner, "one two", "EN");
        service()->stop(other);
        QVERIFY(service()->is_speaking(owner));
        QCOMPARE(backend_->purges, 0);

        service()->stop(owner);
        QVERIFY(!service()->is_speaking(owner));
        QCOMPARE(backend_->purges, 1);
    }

    void toggleStartsThenStops() {
        const auto owner = SpeechService::new_owner();
        service()->toggle(owner, "one two", "EN");
        QVERIFY(service()->is_speaking(owner));
        service()->toggle(owner, "one two", "EN");
        QVERIFY(!service()->is_speaking(owner));
    }

    void unspeakableRequestsDoNothing() {
        const auto owner = SpeechService::new_owner();
        QVERIFY(!service()->speak(owner, "   ", "EN"));
        // U+3000 counts as whitespace when stripping.
        QVERIFY(!service()->speak(owner, QString::fromUtf8("　\n"), "EN"));
        QVERIFY(!service()->speak(owner, QString::fromUtf8("你好"), "ZH"));
        QVERIFY(!service()->is_speaking(owner));
        QVERIFY(backend_->spoken.empty());
        QVERIFY(!service()->is_speaking(0));
    }

    void textIsStrippedBeforeReading() {
        service()->speak(SpeechService::new_owner(), "\n  hello \t", "EN");
        QCOMPARE(spoken_text(*backend_), QString("hello"));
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

    void voiceEnumerationFailureIsNoVoice() {
        backend_->fail_voices = "registry broken";
        QVERIFY(!service()->can_speak("EN"));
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

    void statusFailureResets() {
        const auto owner = SpeechService::new_owner();
        service()->speak(owner, "alpha", "EN");
        backend_->fail_poll = "RPC server unavailable";
        service()->poll();
        QVERIFY(!service()->is_speaking(owner));
        QCOMPARE(backend_->purges, 1);
    }

    void stopFailureStillResets() {
        const auto owner = SpeechService::new_owner();
        service()->speak(owner, "alpha", "EN");
        backend_->fail_purge = "busy";
        service()->stop(owner);
        QVERIFY(!service()->is_speaking(owner));
        QVERIFY(!service()->polling());
    }

    void streamEndingWithAnErrorResets() {
        const auto owner = SpeechService::new_owner();
        service()->speak(owner, "alpha", "EN");
        backend_->done = true;
        backend_->hresult = SPEECH_FAILURE;
        service()->poll();
        QVERIFY(!service()->is_speaking(owner));
    }

    void staleErrorCodeDoesNotCutARunningReading() {
        const auto owner = SpeechService::new_owner();
        service()->speak(owner, "alpha", "EN");
        backend_->hresult = SPEECH_FAILURE;
        service()->poll();
        QVERIFY(service()->is_speaking(owner));
    }

    void stalledReadingGivesUp() {
        const auto owner = SpeechService::new_owner();
        service()->speak(owner, "alpha beta gamma", "EN");

        advance(SpeechService::STALL_SECONDS - 1);
        backend_->position = 6;
        service()->poll();  // still moving, the timer restarts
        advance(SpeechService::STALL_SECONDS - 1);
        service()->poll();
        QVERIFY(service()->is_speaking(owner));

        advance(2);
        service()->poll();
        QVERIFY(!service()->is_speaking(owner));
        QCOMPARE(backend_->purges, 1);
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

    void buttonFollowsTheTargetState() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        auto *button = dialog->speak_target_button;
        QVERIFY(!button->isEnabled());  // no translation yet

        dialog->set_loading();
        QVERIFY(!button->isEnabled());

        dialog->set_translation_result("hello world");
        QVERIFY(button->isEnabled());

        dialog->set_translation_error("boom");
        QVERIFY(!button->isEnabled());
    }

    void buttonIsDisabledWithoutAVoice() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog("ZH"));
        dialog->set_translation_result(QString::fromUtf8("你好"));
        QVERIFY(!dialog->speak_target_button->isEnabled());
        QVERIFY(dialog->speak_target_button->toolTip().contains(ON_MAC ? "System Settings" : "Windows"));
    }

    void clickShowsStopUntilReadingEnds() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        auto *button = dialog->speak_target_button;
        dialog->set_translation_result("one two three");
        button->click();
        QCOMPARE(button->icon_name(), QString("stop"));
        QCOMPARE(spoken_text(*backend_), QString("one two three"));

        backend_->done = true;
        QTRY_COMPARE_WITH_TIMEOUT(button->icon_name(), QString("speak"), 3000);
        QVERIFY(button->isEnabled());
    }

    void twoWindowsNeverBothShowStop() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        std::unique_ptr<TranslationDialog> other(make_dialog());
        dialog->set_translation_result("alpha");
        other->set_translation_result("beta");
        dialog->speak_target_button->click();
        other->speak_target_button->click();
        QCOMPARE(dialog->speak_target_button->icon_name(), QString("speak"));
        QCOMPARE(other->speak_target_button->icon_name(), QString("stop"));
    }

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

    void swappedTextIsReadInItsOwnLanguage() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog("ZH"));
        dialog->source_language->setCurrentIndex(dialog->source_language->findData("EN"));
        dialog->source_edit->setPlainText("good day");
        dialog->set_translation_result(QString::fromUtf8("你好"));
        QVERIFY(!dialog->speak_target_button->isEnabled());

        dialog->swap_button->click();

        QCOMPARE(dialog->target_edit->toPlainText(), QString("good day"));
        QCOMPARE(dialog->target_text_lang(), QString("EN"));
        QVERIFY(dialog->speak_target_button->isEnabled());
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

    // ---- Source text language ----

    void guessTextLanguage_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("expected");
        const std::pair<const char *, const char *> cases[] = {
            {"", ""},
            {"123 !? ...", ""},
            {"\xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac", ""},  // Greek is not covered
            {"hello world", "EN"},
            {"Gr\xc3\xbc\xc3\x9f" "e", "EN"},
            {"\xec\x95\x88\xeb\x85\x95\xed\x95\x98\xec\x84\xb8\xec\x9a\x94", "KO"},
            {"\xec\x95\x88\xeb\x85\x95 \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae", "KO"},  // Hangul wins over kana and Han
            {"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe6\x96\x87", "JA"},
            {"\xe3\x82\xab\xe3\x82\xbf\xe3\x82\xab\xe3\x83\x8a", "JA"},
            {"\xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf \xe4\xbd\xa0\xe5\xa5\xbd", "JA"},
            {"\xe4\xbd\xa0\xe5\xa5\xbd", "ZH"},
            {"\xe4\xbd\xa0\xe5\xa5\xbd hello", "ZH"},
            {"\xf0\xa0\x80\x80", "ZH"},  // U+20000, outside the BMP
            {"\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82", "RU"},
            {"hello \xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82", "RU"},
            {"\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd1\x96\xd1\x82", "UK"},  // і
            {"\xd0\x87\xd0\xb6\xd0\xb0\xd0\xba", "UK"},  // Ї
            {"\xd1\x94", "UK"},  // є
            {"\xd2\x91\xd0\xb0\xd0\xbd\xd0\xbe\xd0\xba", "UK"},  // ґ
            {"\xe0\xb8\xaa\xe0\xb8\xa7\xe0\xb8\xb1\xe0\xb8\xaa\xe0\xb8\x94\xe0\xb8\xb5 abc", "TH"},
            {"\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7", "AR"},
            {"\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 hello", "AR"},
        };
        for (const auto &[text, expected] : cases) QTest::newRow(text) << QString::fromUtf8(text) << QString(expected);
    }

    void guessTextLanguage() {
        QFETCH(QString, text);
        QFETCH(QString, expected);
        QCOMPARE(guess_text_language(text), expected);
    }

    void sourceReadsInTheSelectedLanguage() {
        backend_->add_voice("de_DE");
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        dialog->source_language->setCurrentIndex(dialog->source_language->findData("DE"));
        dialog->source_edit->setPlainText("guten Tag");
        dialog->speak_source_button->click();
        QCOMPARE(spoken_voice(*backend_), QString("Fake de_DE"));
        QCOMPARE(spoken_text(*backend_), QString("guten Tag"));
    }

    void sourceUsesTheDetectedLanguageUntilEdited() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        dialog->source_edit->setPlainText("hyvaa paivaa");
        // "fi" is not a combo entry, so the combo stays on automatic.
        dialog->set_translation_result("good day", "fi");
        QCOMPARE(dialog->get_source_lang(), QString("auto"));
        QCOMPARE(dialog->source_text_lang(), QString("fi"));
        dialog->speak_source_button->click();
        QCOMPARE(spoken_voice(*backend_), QString("Fake fi_FI"));

        dialog->source_edit->setPlainText("hyvaa paivaa!");
        QCOMPARE(dialog->source_text_lang(), QString("EN"));
    }

    void sourceButtonFollowsTheTextAndVoices() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        auto *button = dialog->speak_source_button;
        QVERIFY(!button->isEnabled());
        dialog->source_edit->setPlainText("hello");
        QVERIFY(button->isEnabled());
        dialog->source_edit->setPlainText(QString::fromUtf8("你好"));
        QVERIFY(!button->isEnabled());
        QVERIFY(button->toolTip().contains(ON_MAC ? "System Settings" : "Windows"));
        dialog->source_edit->setPlainText("   ");
        QVERIFY(!button->isEnabled());
    }

    void sourceAndTargetButtonsReplaceEachOther() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        dialog->source_edit->setPlainText("hello");
        dialog->set_translation_result("bonjour tout le monde");
        dialog->speak_source_button->click();
        QCOMPARE(dialog->speak_source_button->icon_name(), QString("stop"));
        QCOMPARE(dialog->speak_target_button->icon_name(), QString("speak"));

        dialog->speak_target_button->click();
        QCOMPARE(dialog->speak_source_button->icon_name(), QString("speak"));
        QCOMPARE(dialog->speak_target_button->icon_name(), QString("stop"));
        QVERIFY(service()->is_speaking(dialog->speech_token()));

        dialog->speak_source_button->click();
        QVERIFY(service()->is_speaking(dialog->source_speech_token()));
        QCOMPARE(dialog->speak_target_button->icon_name(), QString("speak"));
        QCOMPARE(spoken_text(*backend_), QString("hello"));
    }

    void editingTheSourceStopsOnlyItsReading() {
        std::unique_ptr<TranslationDialog> dialog(make_dialog());
        dialog->source_edit->setPlainText("hello");
        dialog->speak_source_button->click();
        dialog->source_edit->insertPlainText(" world");
        QCOMPARE(service()->owner(), quint64(0));
        QCOMPARE(backend_->purges, 1);
        QCOMPARE(dialog->speak_source_button->icon_name(), QString("speak"));

        dialog->set_translation_result("bonjour");
        dialog->speak_target_button->click();
        dialog->source_edit->insertPlainText("!");
        QVERIFY(service()->is_speaking(dialog->speech_token()));
    }

    void closingStopsTheSourceReading() {
        QPointer<TranslationDialog> dialog = make_dialog();
        dialog->source_edit->setPlainText("hello");
        dialog->speak_source_button->click();
        dialog->close();
        QCOMPARE(service()->owner(), quint64(0));
        delete dialog.data();
    }

    // ---- Popup ----

    void popupButtonsFollowTheText() {
        auto popup = make_popup();
        popup->show_popup("hello world");
        QVERIFY(popup->speak_source_button->isEnabled());
        QVERIFY(!popup->speak_result_button->isHidden());
        QVERIFY(!popup->speak_result_button->isEnabled());  // still translating

        popup->show_result("bonjour");
        QVERIFY(popup->speak_result_button->isEnabled());
        popup->show_error("boom");
        QVERIFY(!popup->speak_result_button->isEnabled());

        // A translation into a language without a voice.
        popup->set_target_lang("ZH");
        popup->show_result(QString::fromUtf8("你好"));
        QVERIFY(!popup->speak_result_button->isEnabled());
        QVERIFY(popup->speak_result_button->toolTip().contains(ON_MAC ? "System Settings" : "Windows"));

        popup->show_popup();
        QVERIFY(popup->speak_result_button->isHidden());
        QVERIFY(!popup->speak_source_button->isEnabled());
    }

    void popupReadsTheTranslationInItsTargetLanguage() {
        backend_->add_voice("de_DE");
        auto popup = make_popup();
        popup->show_popup("good day");
        popup->set_target_lang("DE");
        popup->show_result("guten Tag", "en");
        popup->speak_result_button->click();
        QCOMPARE(spoken_voice(*backend_), QString("Fake de_DE"));
        QCOMPARE(spoken_text(*backend_), QString("guten Tag"));
        // The source uses the detected language while it is unchanged.
        QCOMPARE(popup->source_text_lang(), QString("en"));
    }

    void popupSourceUsesDetectedLanguageUntilEdited() {
        auto popup = make_popup();
        popup->show_popup("hyvaa paivaa");
        popup->show_result("good day", "fi");
        popup->speak_source_button->click();
        QCOMPARE(spoken_voice(*backend_), QString("Fake fi_FI"));
        append_text(popup->source_edit, "!");
        QCOMPARE(popup->source_text_lang(), QString("EN"));
        QCOMPARE(service()->owner(), quint64(0));
    }

    void popupButtonsReplaceEachOther() {
        auto popup = make_popup();
        popup->show_popup("hello");
        popup->show_result("bonjour");
        popup->speak_source_button->click();
        popup->speak_result_button->click();
        QCOMPARE(popup->speak_source_button->icon_name(), QString("speak"));
        QCOMPARE(popup->speak_result_button->icon_name(), QString("stop"));
        popup->speak_source_button->click();
        QCOMPARE(popup->speak_source_button->icon_name(), QString("stop"));
        QCOMPARE(popup->speak_result_button->icon_name(), QString("speak"));
    }

    void popupStopsTheTranslationReading_data() {
        QTest::addColumn<QString>("change");
        for (const char *change : {"loading", "error", "result", "new popup"}) QTest::newRow(change) << QString(change);
    }

    void popupStopsTheTranslationReading() {
        QFETCH(QString, change);
        auto popup = make_popup();
        popup->show_popup("hello");
        popup->show_result("bonjour");
        popup->speak_result_button->click();
        QVERIFY(service()->is_speaking(popup->result_speech_token()));

        if (change == "loading") {
            // Typing retranslates after a pause; the reading goes on until the request starts.
            append_text(popup->source_edit, " there");
            QVERIFY(service()->is_speaking(popup->result_speech_token()));
            QTRY_COMPARE_WITH_TIMEOUT(service()->owner(), quint64(0), 3000);
        } else if (change == "error") popup->show_error("boom");
        else if (change == "result") popup->show_result("salut");
        else popup->show_popup("other text");

        QCOMPARE(service()->owner(), quint64(0));
        QCOMPARE(popup->speak_result_button->icon_name(), QString("speak"));
    }

    void popupEditStopsOnlyTheSourceReading() {
        auto popup = make_popup();
        popup->show_popup("hello");
        popup->show_result("bonjour");
        popup->speak_source_button->click();
        append_text(popup->source_edit, "x");
        QCOMPARE(service()->owner(), quint64(0));
        QCOMPARE(popup->speak_source_button->icon_name(), QString("speak"));
    }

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

    void sapiPurgeEndsALongReading() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        QString error;
        auto backend = SapiBackend::create(error);
        if (!backend) QSKIP(qPrintable("SAPI unavailable: " + error));
        std::vector<VoiceInfo> voices;
        backend->voices(voices, error);
        if (voices.empty()) QSKIP("no SAPI voices installed");
        QVERIFY2(backend->use_memory_output(error), qPrintable(error));

        QVERIFY(backend->speak(voices.front(), QString("one two three four five six seven eight nine ten ").repeated(50), {}, error));
        SpeechStatus status;
        QVERIFY(backend->poll(status, error));
        QVERIFY(!status.done);
        QVERIFY(backend->purge(error));
        QVERIFY(QTest::qWaitFor([&] { return backend->poll(status, error) && status.done; }, 10000));
#endif
    }

    void sapiVoicesHaveLocales() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        QString error;
        auto backend = SapiBackend::create(error);
        if (!backend) QSKIP(qPrintable("SAPI unavailable: " + error));
        std::vector<VoiceInfo> voices;
        QVERIFY(backend->voices(voices, error));
        if (voices.empty()) QSKIP("no SAPI voices installed");
        QStringList names;
        for (const auto &voice : voices) {
            QVERIFY(voice.locale.language() != QLocale::C);
            names << voice.name;
        }
        QCOMPARE(QSet<QString>(names.begin(), names.end()).size(), names.size());
        qInfo() << "SAPI voices:" << names;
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

    void sapiAppliesTheStyle() {
#ifndef Q_OS_WIN
        QSKIP("SAPI is the Windows speech engine");
#else
        QString error;
        auto backend = SapiBackend::create(error);
        if (!backend) QSKIP(qPrintable("SAPI unavailable: " + error));
        std::vector<VoiceInfo> voices;
        backend->voices(voices, error);
        if (voices.empty()) QSKIP("no SAPI voices installed");
        QVERIFY2(backend->use_memory_output(error), qPrintable(error));
        // Out-of-range values are clamped rather than rejected.
        QVERIFY2(backend->speak(voices.front(), "one two three", {25, 250}, error), qPrintable(error));
        SpeechStatus status;
        QVERIFY(QTest::qWaitFor([&] { return backend->poll(status, error) && status.done; }, 60000));
        const qint64 fast = backend->memory_output_size();
        QVERIFY2(backend->use_memory_output(error), qPrintable(error));
        QVERIFY2(backend->speak(voices.front(), "one two three", {-10, 50}, error), qPrintable(error));
        QVERIFY(QTest::qWaitFor([&] { return backend->poll(status, error) && status.done; }, 60000));
        // Slower speech is longer audio.
        QVERIFY2(backend->memory_output_size() > fast, qPrintable(QString("%1 vs %2").arg(backend->memory_output_size()).arg(fast)));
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
