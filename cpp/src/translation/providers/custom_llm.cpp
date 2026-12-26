#include "translation/providers/custom_llm.h"
#include "translation/providers/common.h"
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
RequestPacing custom_pacing() { return RequestPacing{4, 0}; }

OpenAICompatibleProvider::Defaults custom_defaults() {
    OpenAICompatibleProvider::Defaults defaults;
    defaults.temperature = std::nullopt;
    defaults.requires_api_key = false;
    defaults.min_timeout = CustomLLMProvider::DEFAULT_TIMEOUT;
    defaults.pacing = custom_pacing();
    // Reasoning models (e.g. on Ollama) think by default and may exhaust the output
    // budget; the switch is named differently per service, and an unknown field is a 400.
    defaults.thinking_hint = "Turn thinking off in Extra Body: {\"reasoning_effort\": \"none\"} for OpenAI-style services, "
                             "{\"thinking\": {\"type\": \"disabled\"}} for DeepSeek";
    return defaults;
}

// Header lines go out as written, so a name or value that would break the line is refused.
std::optional<HttpHeaders> parse_extra_headers(const QJsonValue &json) {
    if (!json.isObject()) return std::nullopt;
    const auto object = json.toObject();
    HttpHeaders headers;
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        const QString name = it.key().trimmed();
        const QString value = it.value().toString().trimmed();
        const bool name_ok = !name.isEmpty() && std::all_of(name.cbegin(), name.cend(), [](QChar c) { return c > QChar(0x20) && c < QChar(0x7f) && c != QChar(u':'); });
        const bool value_ok = !value.isEmpty() && std::none_of(value.cbegin(), value.cend(), [](QChar c) { return c < QChar(0x20) || c == QChar(0x7f); });
        if (!name_ok || !value_ok) return std::nullopt;
        headers.emplace_back(name, value);
    }
    return headers;
}
}

CustomLLMProvider::CustomLLMProvider(const ProviderConfig &config) : OpenAICompatibleProvider(config, custom_defaults()) {
    name_ = config.value("name").toString().trimmed();
    json_mode_ = config.value("json_mode", true).toBool();
    instructions_ = config.value("instructions").toString().trimmed();
    QStringList errors;

    const auto temperature = config.value("temperature").toString().trimmed();
    if (!temperature.isEmpty()) {
        bool ok = false;
        const double value = temperature.toDouble(&ok);
        if (ok) temperature_ = value;
        else errors << "Temperature must be a number";
    }

    const auto timeout = config.value("timeout").toString().trimmed();
    if (!timeout.isEmpty()) {
        bool ok = false;
        const double value = timeout.toDouble(&ok);
        if (ok && !std::isnan(value)) min_timeout = static_cast<int>(std::clamp<double>(std::trunc(value), TIMEOUT_MIN, TIMEOUT_MAX));
        else errors << "Timeout must be a number of seconds";
    }

    const auto extra = config.value("extra_body").toString().trimmed();
    if (!extra.isEmpty()) {
        const auto parsed = parse_json_body(extra.toUtf8());
        if (parsed && parsed->isObject()) extra_body_ = parsed->toObject();
        else errors << "Extra Body must be a JSON object";
    }

    const auto extra_headers = config.value("extra_headers").toString().trimmed();
    if (!extra_headers.isEmpty()) {
        const auto parsed = parse_json_body(extra_headers.toUtf8());
        const auto headers = parsed ? parse_extra_headers(*parsed) : std::nullopt;
        if (headers) extra_headers_ = *headers;
        else errors << "Extra Headers must be a JSON object like {\"Name\": \"value\"}";
    }
    config_error_ = errors.join("; ");
}

QString CustomLLMProvider::display_label(const QString &translated_name) const {
    if (!name_.isEmpty()) return name_;
    if (!model_.isEmpty()) return translated_name + QString::fromUtf8(" · ") + model_;
    return translated_name;
}

ProviderMetadata CustomLLMProvider::slot_metadata(const QString &prefix, const QString &display_name) {
    ProviderMetadata metadata;
    metadata.provider_id = prefix;
    metadata.display_name = display_name;
    metadata.language_model = true;
    metadata.credentials = {
        ProviderField::text(prefix + "_base_url", "API Base URL", "https://api.openai.com/v1"),
        ProviderField::text(prefix + "_api_key", "API Key", "Optional for local models", true),
        ProviderField::model(prefix + "_model", "Model", "gpt-4o-mini"),
    };
    metadata.options = {
        ProviderField::text(prefix + "_name", "Display Name", "Shown in the translation window").as_advanced(),
        ProviderField::text(prefix + "_temperature", "Temperature", "Server default").as_advanced(),
        ProviderField::text(prefix + "_timeout", "Timeout (s)", QString::number(DEFAULT_TIMEOUT)).as_advanced(),
        ProviderField::text(prefix + "_instructions", "Instructions", "e.g. Keep product names untranslated").as_advanced(),
        ProviderField::text(prefix + "_extra_body", "Extra Body", "{\"reasoning_effort\": \"none\"}").as_advanced(),
        ProviderField::text(prefix + "_extra_headers", "Extra Headers", "{\"User-Agent\": \"Mozilla/5.0\"}").as_advanced(),
        ProviderField::toggle(prefix + "_json_mode", "JSON Mode",
                              "Ask for JSON replies. If the service rejects it, the request is retried without; turn it off to skip that retry")
            .as_advanced(),
    };
    metadata.pacing = pacing_fields(prefix, custom_pacing());
    metadata.notice = "Any OpenAI-compatible service. Ollama: http://localhost:11434/v1, LM Studio: http://localhost:1234/v1";
    return metadata;
}
}
