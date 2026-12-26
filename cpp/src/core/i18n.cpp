#include "core/i18n.h"
#include "core/constants.h"
#include "core/logger.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLocale>
#include <QRegularExpression>
#include <QXmlStreamReader>

namespace jietuba {
namespace {
// The catalogs name the modifiers as Windows keyboards do. Qt's Ctrl is Command on macOS.
void use_system_key_names([[maybe_unused]] QString &text) {
#ifdef Q_OS_MACOS
    if (!text.contains("Ctrl") && !text.contains("Alt")) return;
    static const QRegularExpression with_letter("\\bCtrl\\+(?=[A-Z]\\b)"), ctrl("Ctrl"), alt("\\bAlt\\b");
    text.replace(with_letter, "⌘").replace(ctrl, "⌘").replace(alt, "⌥");
#endif
}
}

bool XmlTranslator::load_from_xml(const QString &xml_path) {
    QFile file(xml_path);
    if (!file.open(QIODevice::ReadOnly)) {
        log_error(T("加载 XML 翻译文件失败: {e}", {{"e", file.errorString()}}), "I18n");
        return false;
    }
    translations_.clear();
    plural_rule_ = PluralRule::OneOther;
    QXmlStreamReader xml(&file);
    QString context, source;
    QStringList forms;
    bool has_source = false, has_translation = false, unfinished = false, in_translation = false;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement()) {
            const auto name = xml.name();
            if (name == QLatin1String("TS")) {
                const auto language = xml.attributes().value("language");
                const auto code = language.left(2);
                if (code == QLatin1String("ru")) plural_rule_ = PluralRule::Russian;
                else if (code == QLatin1String("zh") || code == QLatin1String("ja") || code == QLatin1String("ko"))
                    plural_rule_ = PluralRule::Single;
            }
            else if (name == QLatin1String("context")) { context.clear(); }
            else if (name == QLatin1String("name") && xml.namespaceUri().isEmpty()) { context = xml.readElementText(); translations_[context]; }
            else if (name == QLatin1String("message")) { source.clear(); forms.clear(); has_source = has_translation = unfinished = false; }
            else if (name == QLatin1String("source")) { source = xml.readElementText(); has_source = true; }
            else if (name == QLatin1String("translation")) {
                unfinished = xml.attributes().value("type") == QLatin1String("unfinished");
                has_translation = true;
                in_translation = true;
            }
            else if (name == QLatin1String("numerusform") && in_translation) { forms.append(xml.readElementText()); }
        } else if (xml.isCharacters() && in_translation && !xml.isWhitespace()) {
            // A plain translation is the element's own text; a plural one holds a form per element.
            if (forms.isEmpty()) forms.append(QString());
            forms.last() += xml.text();
        } else if (xml.isEndElement()) {
            if (xml.name() == QLatin1String("translation")) in_translation = false;
            else if (xml.name() == QLatin1String("message") && has_source && has_translation) {
                forms.removeAll(QString());
                // Empty or unfinished translations use the source text.
                if (forms.isEmpty() || unfinished) forms = {source};
                for (auto &form : forms) use_system_key_names(form);
                translations_[context][source] = forms;
            }
        }
    }
    if (xml.hasError()) {
        log_error(T("加载 XML 翻译文件失败: {e}", {{"e", xml.errorString()}}), "I18n");
        return false;
    }
    return true;
}

QString XmlTranslator::translate(const char *context, const char *source_text, const char *, int n) const {
    const auto source = QString::fromUtf8(source_text);
    qsizetype form = 0;
    if (n >= 0 && plural_rule_ == PluralRule::Russian) {
        const int last_digit = n % 10;
        const int last_two = n % 100;
        if (last_digit == 1 && last_two != 11) form = 0;
        else if (last_digit >= 2 && last_digit <= 4 && (last_two < 12 || last_two > 14)) form = 1;
        else form = 2;
    } else if (n >= 0 && plural_rule_ == PluralRule::OneOther && n != 1) {
        form = 1;
    }
    const auto pick = [form](const QStringList &forms) { return forms.value(form, forms.value(0)); };
    if (const auto found = translations_.constFind(QString::fromUtf8(context)); found != translations_.constEnd())
        if (const auto text = found->constFind(source); text != found->constEnd()) return pick(*text);
    // Some translations are shared across contexts.
    for (const auto &table : translations_)
        if (const auto text = table.constFind(source); text != table.constEnd()) return pick(*text);
    return {};
}

I18nManager::I18nManager() : translator_(new XmlTranslator), signals_(new I18nSignals) {}

I18nManager &I18nManager::instance() {
    static I18nManager manager;
    return manager;
}

const QMap<QString, QString> &I18nManager::LANGUAGES() {
    static const QMap<QString, QString> languages = {
        {"ja", QString::fromUtf8("日本語")}, {"en", "English"}, {"ko", QString::fromUtf8("한국어")}, {"zh", QString::fromUtf8("简体中文")},
        {"zh_TW", QString::fromUtf8("繁體中文")}, {"ru", QString::fromUtf8("Русский")},
    };
    return languages;
}

QStringList I18nManager::get_translations_dirs() {
    // The catalogs are embedded; a translations folder of the user's can override them.
    return {QDir(external_files_dir()).filePath("translations"), ":/translations"};
}

bool I18nManager::load_language(const QString &lang_code) {
    if (!LANGUAGES().contains(lang_code)) {
        log_warning(T("不支持的语言: {lang_code}", {{"lang_code", lang_code}}), "I18n");
        return false;
    }
    auto *app = QCoreApplication::instance();
    if (!app) {
        log_warning(T("QApplication 实例不存在"), "I18n");
        return false;
    }
    auto &self = instance();
    if (self.translator_) QCoreApplication::removeTranslator(self.translator_);
    QString xml_file;
    for (const auto &dir : get_translations_dirs()) {
        const auto xml = QDir(dir).filePath(QString("app_%1.xml").arg(lang_code));
        if (QFile::exists(xml)) {
            xml_file = xml;
            break;
        }
    }
    auto *xml_translator = new XmlTranslator;
    delete self.translator_;
    self.translator_ = xml_translator;
    if (!xml_file.isEmpty()) {
        if (xml_translator->load_from_xml(xml_file)) {
            QCoreApplication::installTranslator(self.translator_);
            current_lang_ = lang_code;
            log_info(T("已加载语言 (XML): {lang_name} ({lang_code})", {{"lang_name", LANGUAGES().value(lang_code)}, {"lang_code", lang_code}}), "I18n");
            emit self.signals_->language_changed(lang_code);
            return true;
        }
        log_error(T("加载翻译文件失败: {xml_file}", {{"xml_file", xml_file}}), "I18n");
        return false;
    }
    // Without a catalog the source texts are used.
    current_lang_ = lang_code;
    log_info(T("翻译文件不存在: {xml_file}，使用默认文本", {{"xml_file", QString("app_%1.xml").arg(lang_code)}}), "I18n");
    emit self.signals_->language_changed(lang_code);
    return true;
}

QString I18nManager::get_current_language_name() { return LANGUAGES().value(current_lang_, current_lang_); }

QString I18nManager::get_system_language() {
    switch (QLocale::system().language()) {
    case QLocale::Japanese: return "ja";
    case QLocale::English: return "en";
    case QLocale::Korean: return "ko";
    case QLocale::Russian: return "ru";
    case QLocale::Chinese: {
        // Traditional is what Taiwan, Hong Kong and Macao read, and what a Traditional script asks for.
        const auto locale = QLocale::system();
        const bool traditional = locale.script() == QLocale::TraditionalHanScript || locale.territory() == QLocale::Taiwan
            || locale.territory() == QLocale::HongKong || locale.territory() == QLocale::Macao;
        return traditional ? "zh_TW" : "zh";
    }
    default: return "en";
    }
}

QString i18n_tr(const char *text, const char *context) {
    const auto translated = QCoreApplication::translate(context, text);
    return translated.isEmpty() ? QString::fromUtf8(text) : translated;
}

QString i18n_tr(const QString &text, const char *context) {
    const auto bytes = text.toUtf8();
    return i18n_tr(bytes.constData(), context);
}

std::function<QString(const char *)> make_tr(const char *context) {
    return [context](const char *text) { return i18n_tr(text, context); };
}
}
