#include "clipboard/ui/resources/emoji_data.h"
#include "core/resource_manager.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace jietuba::clipboard {
std::pair<QStringList, QHash<QString, QStringList>> get_emoji_groups() {
    static QStringList cached_order;
    static QHash<QString, QStringList> cached_groups;
    if (!cached_groups.isEmpty()) return {cached_order, cached_groups};

    QFile file(ResourceManager::get_resource_path("svg/emoji_groups.json"));
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto data = QJsonDocument::fromJson(file.readAll()).object();
    for (const auto &name : data.value("order").toArray()) cached_order.append(name.toString());
    const auto groups = data.value("groups").toObject();
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        QStringList emojis;
        for (const auto &emoji : it.value().toArray()) emojis.append(emoji.toString());
        cached_groups.insert(it.key(), emojis);
    }
    return {cached_order, cached_groups};
}

QString get_group_icon(const QString &group_name) {
    static const QHash<QString, QString> icons{
        {"Smileys & Emotion", QString::fromUtf8("😀")}, {"People & Body", QString::fromUtf8("👋")}, {"Animals & Nature", QString::fromUtf8("🐱")},
        {"Food & Drink", QString::fromUtf8("🍎")},      {"Travel & Places", QString::fromUtf8("✈️")}, {"Activities", QString::fromUtf8("⚽")},
        {"Objects", QString::fromUtf8("💡")},           {"Symbols", QString::fromUtf8("❤️")},
    };
    return icons.value(group_name, QString::fromUtf8("📁"));
}

const QHash<QString, QString> &emoji_names(const QString &language) {
    static QHash<QString, QHash<QString, QString>> cache;
    auto it = cache.find(language);
    if (it != cache.end()) return *it;
    QHash<QString, QString> names;
    QFile file(ResourceManager::get_resource_path(QString("svg/emoji_names/%1.json").arg(language)));
    if (file.open(QIODevice::ReadOnly)) {
        const auto entries = QJsonDocument::fromJson(file.readAll()).object().value("names").toObject();
        names.reserve(entries.size());
        for (auto entry = entries.begin(); entry != entries.end(); ++entry) names.insert(entry.key(), entry.value().toString());
    }
    return *cache.insert(language, std::move(names));
}

QString emoji_name(const QHash<QString, QString> &names, const QString &emoji) { return names.value(emoji).section(QLatin1Char('|'), 0, 0); }

namespace {
// Words of scripts written with spaces match from the start of a word, so "cat" leaves out "education";
// Chinese and Japanese run words together and match anywhere.
bool matches_word(const QString &text, const QString &word) {
    const QChar first = word.front();
    const bool from_word_start = first.isDigit() || first.script() == QChar::Script_Latin || first.script() == QChar::Script_Hangul ||
                                 first.script() == QChar::Script_Cyrillic;
    for (qsizetype at = text.indexOf(word, 0, Qt::CaseInsensitive); at >= 0; at = text.indexOf(word, at + 1, Qt::CaseInsensitive))
        if (!from_word_start || at == 0 || !text.at(at - 1).isLetterOrNumber()) return true;
    return false;
}
}

QStringList filter_emoji(const QStringList &emojis, const QString &query, const QList<const QHash<QString, QString> *> &tables) {
    static const QRegularExpression spaces("\\s+");
    const QStringList words = query.split(spaces, Qt::SkipEmptyParts);
    if (words.isEmpty()) return {};
    QStringList found;
    for (const QString &emoji : emojis) {
        QString text = emoji;
        for (const auto *table : tables) text += QLatin1Char('|') + table->value(emoji);
        bool all = true;
        for (const QString &word : words) all = all && matches_word(text, word);
        if (all) found.append(emoji);
    }
    return found;
}
}
