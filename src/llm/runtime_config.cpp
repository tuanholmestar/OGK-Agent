#include <ogk/llm/runtime_config.hpp>

#include <ogk/infrastructure/curl_http_client.hpp>
#include <ogk/llm/ollama_client.hpp>
#include <ogk/llm/strata_client.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>

namespace ogk::llm {
namespace {

using json = nlohmann::json;

constexpr int kMaximumTimeoutSeconds = 24 * 60 * 60;
constexpr std::int64_t kMaximumResponseLimitBytes =
    std::numeric_limits<std::int64_t>::max();

std::string trim(std::string_view value) {
    std::size_t first = 0;
    while (first < value.size() &&
           std::isspace(static_cast<unsigned char>(value[first])) != 0) {
        ++first;
    }
    std::size_t last = value.size();
    while (last > first &&
           std::isspace(static_cast<unsigned char>(value[last - 1])) != 0) {
        --last;
    }
    return std::string(value.substr(first, last - first));
}

std::string lowercase(std::string value) {
    std::transform(
        value.begin(),
        value.end(),
        value.begin(),
        [](unsigned char character) {
            return static_cast<char>(std::tolower(character));
        }
    );
    return value;
}

std::optional<std::string> trimmed_env(
    const EnvironmentGetter& get_env,
    const char* name
) {
    const auto value = get_env(name);
    if (!value || value->empty()) {
        return std::nullopt;
    }
    const std::string trimmed = trim(*value);
    if (trimmed.empty()) {
        return std::nullopt;
    }
    return trimmed;
}

std::optional<std::string> raw_env(
    const EnvironmentGetter& get_env,
    const char* name
) {
    const auto value = get_env(name);
    if (!value || value->empty()) {
        return std::nullopt;
    }
    return value;
}

bool parse_double(std::string_view text, double& output) {
    if (text.empty()) {
        return false;
    }
    const std::string owned(text);
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(owned.c_str(), &end);
    if (errno == ERANGE || end == owned.c_str() || *end != '\0') {
        return false;
    }
    if (!std::isfinite(value)) {
        return false;
    }
    output = value;
    return true;
}

bool parse_integer(std::string_view text, std::int64_t& output) {
    if (text.empty()) {
        return false;
    }
    const std::string owned(text);
    char* end = nullptr;
    errno = 0;
    const long long value = std::strtoll(owned.c_str(), &end, 10);
    if (errno == ERANGE || end == owned.c_str() || *end != '\0') {
        return false;
    }
    output = static_cast<std::int64_t>(value);
    return true;
}

bool parse_unsigned_integer(std::string_view text, std::uint64_t& output) {
    if (text.empty()) {
        return false;
    }
    const std::string owned(text);
    char* end = nullptr;
    errno = 0;
    const unsigned long long value = std::strtoull(owned.c_str(), &end, 10);
    if (errno == ERANGE || end == owned.c_str() || *end != '\0') {
        return false;
    }
    output = static_cast<std::uint64_t>(value);
    return true;
}

bool parse_bool(std::string_view text, bool& output) {
    const std::string normalized = lowercase(trim(text));
    if (normalized == "1" || normalized == "true" || normalized == "yes" ||
        normalized == "on") {
        output = true;
        return true;
    }
    if (normalized == "0" || normalized == "false" || normalized == "no" ||
        normalized == "off") {
        output = false;
        return true;
    }
    return false;
}

std::optional<LlmProvider> parse_provider_value(std::string_view value) {
    const std::string normalized = lowercase(trim(value));
    if (normalized == "ollama") {
        return LlmProvider::Ollama;
    }
    if (normalized == "openai" || normalized == "openai-compatible" ||
        normalized == "openai_compatible" || normalized == "openaicompatible") {
        return LlmProvider::OpenAICompatible;
    }
    if (normalized == "strata" || normalized == "cerebras") {
        return LlmProvider::Strata;
    }
    return std::nullopt;
}

std::string provider_name(LlmProvider provider) {
    switch (provider) {
    case LlmProvider::Ollama:
        return "ollama";
    case LlmProvider::OpenAICompatible:
        return "openai_compatible";
    case LlmProvider::Strata:
        return "strata";
    }
    return "unknown";
}

std::string default_base_url(LlmProvider provider) {
    switch (provider) {
    case LlmProvider::Ollama:
        return "http://localhost:11434";
    case LlmProvider::OpenAICompatible:
        return "https://api.openai.com/v1";
    case LlmProvider::Strata:
        return "https://api.cerebras.ai/v1";
    }
    return "http://localhost:11434";
}

std::string default_model(LlmProvider provider) {
    switch (provider) {
    case LlmProvider::Ollama:
        return "llama3.1";
    case LlmProvider::OpenAICompatible:
        return "gpt-4o-mini";
    case LlmProvider::Strata:
        return "qwen4-35b-a3b-balanced";
    }
    return "llama3.1";
}

bool valid_base_url(const std::string& base_url) {
    if (base_url.empty()) {
        return false;
    }
    if (base_url.rfind("http://", 0) != 0 &&
        base_url.rfind("https://", 0) != 0) {
        return false;
    }
    for (const char character : base_url) {
        const auto code = static_cast<unsigned char>(character);
        if (std::isspace(code) != 0 || code == '\0' || code == '\r' ||
            code == '\n') {
            return false;
        }
    }
    if (base_url.find('?') != std::string::npos ||
        base_url.find('#') != std::string::npos ||
        base_url.find('@') != std::string::npos) {
        return false;
    }
    return true;
}

bool json_integer(const json& value, std::int64_t& output) {
    if (value.is_number_integer()) {
        output = value.get<std::int64_t>();
        return true;
    }
    if (value.is_number_unsigned()) {
        const std::uint64_t unsigned_value = value.get<std::uint64_t>();
        if (unsigned_value >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return false;
        }
        output = static_cast<std::int64_t>(unsigned_value);
        return true;
    }
    return false;
}

bool json_number(const json& value, double& output) {
    if (!value.is_number()) {
        return false;
    }
    output = value.get<double>();
    return std::isfinite(output);
}

struct FileConfig {
    std::optional<LlmProvider> provider;
    std::optional<std::string> base_url;
    std::optional<std::string> model;
    std::optional<double> temperature;
    std::optional<std::int64_t> max_tokens;
    std::optional<std::int64_t> num_ctx;
    std::optional<std::int64_t> connect_timeout_seconds;
    std::optional<std::int64_t> request_timeout_seconds;
    std::optional<std::int64_t> timeout_seconds;
    std::optional<std::int64_t> response_limit_bytes;
    std::optional<bool> api_key_required;
};

FileConfig read_config_file(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        throw RuntimeConfigError("LLM config file could not be opened: " + path);
    }

    json data;
    try {
        input >> data;
    }
    catch (const json::exception& error) {
        throw RuntimeConfigError(
            "Invalid JSON in LLM config file '" + path + "': " + error.what()
        );
    }

    if (!data.is_object()) {
        throw RuntimeConfigError(
            "LLM config file '" + path + "' must contain a JSON object"
        );
    }

    FileConfig config;
    const std::set<std::string> allowed_keys = {
        "provider",
        "base_url",
        "model",
        "temperature",
        "max_tokens",
        "num_ctx",
        "connect_timeout_seconds",
        "request_timeout_seconds",
        "timeout_seconds",
        "response_limit_bytes",
        "api_key_required"
    };

    for (auto iterator = data.begin(); iterator != data.end(); ++iterator) {
        const std::string key = iterator.key();
        if (key == "api_key") {
            throw RuntimeConfigError(
                "API keys must not be stored in the LLM config file; "
                "set OGK_LLM_API_KEY in the environment instead"
            );
        }
        if (allowed_keys.find(key) == allowed_keys.end()) {
            throw RuntimeConfigError(
                "Unknown LLM config key '" + key + "' in '" + path + "'"
            );
        }

        const json& value = iterator.value();

        if (key == "provider") {
            if (!value.is_string()) {
                throw RuntimeConfigError(
                    "LLM config 'provider' must be a string in '" + path + "'"
                );
            }
            const auto parsed = parse_provider(value.get<std::string>());
            if (!parsed.has_value()) {
                throw RuntimeConfigError(
                    "Unknown LLM config provider '" + value.get<std::string>() +
                    "' in '" + path + "'"
                );
            }
            config.provider = *parsed;
        }
        else if (key == "base_url" || key == "model") {
            if (!value.is_string()) {
                throw RuntimeConfigError(
                    "LLM config '" + key + "' must be a string in '" + path + "'"
                );
            }
            const std::string trimmed = trim(value.get<std::string>());
            if (trimmed.empty()) {
                throw RuntimeConfigError(
                    "LLM config '" + key + "' must not be empty in '" + path + "'"
                );
            }
            if (key == "base_url") {
                config.base_url = trimmed;
            }
            else {
                config.model = trimmed;
            }
        }
        else if (key == "temperature") {
            double parsed = 0.0;
            if (!json_number(value, parsed)) {
                throw RuntimeConfigError(
                    "LLM config 'temperature' must be a finite number in '" +
                    path + "'"
                );
            }
            config.temperature = parsed;
        }
        else if (key == "max_tokens" || key == "num_ctx" ||
                 key == "connect_timeout_seconds" ||
                 key == "request_timeout_seconds" ||
                 key == "response_limit_bytes") {
            std::int64_t parsed = 0;
            if (!json_integer(value, parsed)) {
                throw RuntimeConfigError(
                    "LLM config '" + key + "' must be an integer in '" + path + "'"
                );
            }
            if (parsed <= 0) {
                throw RuntimeConfigError(
                    "LLM config '" + key + "' must be greater than zero in '" +
                    path + "'"
                );
            }
            if (key == "max_tokens") {
                if (parsed > std::numeric_limits<int>::max()) {
                    throw RuntimeConfigError(
                        "LLM config 'max_tokens' is too large in '" + path + "'"
                    );
                }
                config.max_tokens = parsed;
            }
            else if (key == "num_ctx") {
                if (parsed > std::numeric_limits<int>::max()) {
                    throw RuntimeConfigError(
                        "LLM config 'num_ctx' is too large in '" + path + "'"
                    );
                }
                config.num_ctx = parsed;
            }
            else if (key == "connect_timeout_seconds") {
                config.connect_timeout_seconds = parsed;
            }
            else if (key == "request_timeout_seconds") {
                config.request_timeout_seconds = parsed;
            }
            else {
                config.response_limit_bytes = parsed;
            }
        }
        else if (key == "timeout_seconds") {
            std::int64_t parsed = 0;
            if (!json_integer(value, parsed)) {
                throw RuntimeConfigError(
                    "LLM config 'timeout_seconds' must be an integer in '" +
                    path + "'"
                );
            }
            if (parsed <= 0) {
                throw RuntimeConfigError(
                    "LLM config 'timeout_seconds' must be greater than zero in '" +
                    path + "'"
                );
            }
            if (!config.request_timeout_seconds.has_value()) {
                config.request_timeout_seconds = parsed;
            }
            config.timeout_seconds = parsed;
        }
        else if (key == "api_key_required") {
            if (!value.is_boolean()) {
                throw RuntimeConfigError(
                    "LLM config 'api_key_required' must be a boolean in '" +
                    path + "'"
                );
            }
            config.api_key_required = value.get<bool>();
        }
    }

    return config;
}

} // namespace

std::optional<LlmProvider> parse_provider(std::string_view value) {
    return parse_provider_value(value);
}

RuntimeConfig load_runtime_config(
    const EnvironmentGetter& get_env,
    const std::string& config_path
) {
    FileConfig file_config;
    std::string effective_config_path = config_path;
    if (effective_config_path.empty()) {
        effective_config_path = trimmed_env(get_env, "OGK_LLM_CONFIG").value_or("");
    }
    if (!effective_config_path.empty()) {
        file_config = read_config_file(effective_config_path);
    }

    const auto env_provider = trimmed_env(get_env, "OGK_LLM_PROVIDER");
    std::optional<LlmProvider> provider;
    if (env_provider.has_value()) {
        provider = parse_provider(*env_provider);
        if (!provider.has_value()) {
            throw RuntimeConfigError(
                "Invalid OGK_LLM_PROVIDER '" + *env_provider +
                "'; expected ollama, openai, openai_compatible, strata, or cerebras"
            );
        }
    }
    else if (file_config.provider.has_value()) {
        provider = file_config.provider;
    }
    else {
        provider = LlmProvider::Ollama;
    }

    std::string base_url;
    if (const auto value = trimmed_env(get_env, "OGK_LLM_BASE_URL")) {
        base_url = *value;
    }
    else if (*provider == LlmProvider::Ollama) {
        if (const auto value = trimmed_env(get_env, "OGK_OLLAMA_BASE_URL")) {
            base_url = *value;
        }
    }
    else if (*provider == LlmProvider::Strata) {
        if (const auto value = trimmed_env(get_env, "OGK_CEREBRAS_BASE_URL")) {
            base_url = *value;
        }
    }
    if (base_url.empty()) {
        base_url = file_config.base_url.value_or(default_base_url(*provider));
    }

    std::string model;
    if (const auto value = trimmed_env(get_env, "OGK_LLM_MODEL")) {
        model = *value;
    }
    else if (*provider == LlmProvider::Ollama) {
        if (const auto value = trimmed_env(get_env, "OGK_MODEL")) {
            model = *value;
        }
    }
    else if (*provider == LlmProvider::Strata) {
        if (const auto value = trimmed_env(get_env, "OGK_CEREBRAS_MODEL")) {
            model = *value;
        }
    }
    if (model.empty()) {
        model = file_config.model.value_or(default_model(*provider));
    }

    std::optional<std::string> api_key;
    if (const auto value = raw_env(get_env, "OGK_LLM_API_KEY")) {
        api_key = *value;
    }
    else if (*provider == LlmProvider::Strata) {
        if (const auto value = raw_env(get_env, "OGK_CEREBRAS_API_KEY")) {
            api_key = *value;
        }
    }
    else if (*provider == LlmProvider::OpenAICompatible) {
        if (const auto value = raw_env(get_env, "OPENAI_API_KEY")) {
            api_key = *value;
        }
    }

    bool api_key_required = false;
    if (const auto value = trimmed_env(get_env, "OGK_LLM_REQUIRE_API_KEY")) {
        if (!parse_bool(*value, api_key_required)) {
            throw RuntimeConfigError(
                "Invalid OGK_LLM_REQUIRE_API_KEY '" + *value +
                "'; expected a boolean (true/false, 1/0, yes/no, on/off)"
            );
        }
    }
    else if (file_config.api_key_required.has_value()) {
        api_key_required = *file_config.api_key_required;
    }
    else {
        api_key_required = *provider != LlmProvider::Ollama;
    }

    if (*provider == LlmProvider::Ollama) {
        api_key.reset();
        api_key_required = false;
    }

    if (api_key_required && !api_key.has_value()) {
        throw RuntimeConfigError(
            "Missing API key for provider '" + provider_name(*provider) +
            "'. Set OGK_LLM_API_KEY in the environment (or the provider-specific "
            "legacy variable OGK_CEREBRAS_API_KEY/OPENAI_API_KEY)."
        );
    }

    RuntimeConfig config;
    config.provider = *provider;
    config.base_url = base_url;
    config.model = model;
    config.api_key = std::move(api_key);
    config.api_key_required = api_key_required;

    std::int64_t connect_timeout = 10;
    if (file_config.connect_timeout_seconds.has_value()) {
        connect_timeout = *file_config.connect_timeout_seconds;
    }
    if (const auto value = trimmed_env(get_env, "OGK_LLM_CONNECT_TIMEOUT_SECONDS")) {
        std::int64_t parsed = 0;
        if (!parse_integer(*value, parsed)) {
            throw RuntimeConfigError(
                "Invalid integer in OGK_LLM_CONNECT_TIMEOUT_SECONDS '" +
                *value + "'"
            );
        }
        connect_timeout = parsed;
    }
    config.connect_timeout_seconds = static_cast<int>(connect_timeout);

    std::int64_t request_timeout = 30;
    if (file_config.request_timeout_seconds.has_value()) {
        request_timeout = *file_config.request_timeout_seconds;
    }
    else if (file_config.timeout_seconds.has_value()) {
        request_timeout = *file_config.timeout_seconds;
    }
    if (const auto value = trimmed_env(get_env, "OGK_LLM_REQUEST_TIMEOUT_SECONDS")) {
        std::int64_t parsed = 0;
        if (!parse_integer(*value, parsed)) {
            throw RuntimeConfigError(
                "Invalid integer in OGK_LLM_REQUEST_TIMEOUT_SECONDS '" +
                *value + "'"
            );
        }
        request_timeout = parsed;
    }
    else if (const auto value = trimmed_env(get_env, "OGK_LLM_TIMEOUT_SECONDS")) {
        std::int64_t parsed = 0;
        if (!parse_integer(*value, parsed)) {
            throw RuntimeConfigError(
                "Invalid integer in OGK_LLM_TIMEOUT_SECONDS '" + *value + "'"
            );
        }
        request_timeout = parsed;
    }
    config.request_timeout_seconds = static_cast<int>(request_timeout);

    if (const auto value = trimmed_env(get_env, "OGK_LLM_TEMPERATURE")) {
        double parsed = 0.0;
        if (!parse_double(*value, parsed)) {
            throw RuntimeConfigError(
                "Invalid OGK_LLM_TEMPERATURE '" + *value + "'"
            );
        }
        config.temperature = parsed;
    }
    else if (file_config.temperature.has_value()) {
        config.temperature = file_config.temperature;
    }

    if (const auto value = trimmed_env(get_env, "OGK_LLM_MAX_TOKENS")) {
        std::int64_t parsed = 0;
        if (!parse_integer(*value, parsed)) {
            throw RuntimeConfigError(
                "Invalid integer in OGK_LLM_MAX_TOKENS '" + *value + "'"
            );
        }
        if (parsed > std::numeric_limits<int>::max()) {
            throw RuntimeConfigError(
                "OGK_LLM_MAX_TOKENS is too large: " + *value
            );
        }
        config.max_tokens = static_cast<int>(parsed);
    }
    else if (file_config.max_tokens.has_value()) {
        if (*file_config.max_tokens > std::numeric_limits<int>::max()) {
            throw RuntimeConfigError("LLM config 'max_tokens' is too large");
        }
        config.max_tokens = static_cast<int>(*file_config.max_tokens);
    }

    if (const auto value = trimmed_env(get_env, "OGK_LLM_NUM_CTX")) {
        std::int64_t parsed = 0;
        if (!parse_integer(*value, parsed)) {
            throw RuntimeConfigError(
                "Invalid integer in OGK_LLM_NUM_CTX '" + *value + "'"
            );
        }
        if (parsed > std::numeric_limits<int>::max()) {
            throw RuntimeConfigError(
                "OGK_LLM_NUM_CTX is too large: " + *value
            );
        }
        config.num_ctx = static_cast<int>(parsed);
    }
    else if (file_config.num_ctx.has_value()) {
        if (*file_config.num_ctx > std::numeric_limits<int>::max()) {
            throw RuntimeConfigError("LLM config 'num_ctx' is too large");
        }
        config.num_ctx = static_cast<int>(*file_config.num_ctx);
    }

    if (const auto value = trimmed_env(get_env, "OGK_LLM_RESPONSE_LIMIT_BYTES")) {
        std::uint64_t parsed = 0;
        if (!parse_unsigned_integer(*value, parsed)) {
            throw RuntimeConfigError(
                "Invalid integer in OGK_LLM_RESPONSE_LIMIT_BYTES '" + *value + "'"
            );
        }
        if (parsed > std::numeric_limits<std::size_t>::max()) {
            throw RuntimeConfigError(
                "OGK_LLM_RESPONSE_LIMIT_BYTES is too large: " + *value
            );
        }
        config.response_limit_bytes = static_cast<std::size_t>(parsed);
    }
    else if (file_config.response_limit_bytes.has_value()) {
        if (*file_config.response_limit_bytes >
            static_cast<std::int64_t>(std::numeric_limits<std::size_t>::max())) {
            throw RuntimeConfigError("LLM config 'response_limit_bytes' is too large");
        }
        config.response_limit_bytes =
            static_cast<std::size_t>(*file_config.response_limit_bytes);
    }

    if (!valid_base_url(config.base_url)) {
        throw RuntimeConfigError(
            "Invalid base_url '" + config.base_url +
            "'; expected an http(s) origin or path prefix without query, "
            "fragment, credentials, or whitespace"
        );
    }
    if (config.model.empty()) {
        throw RuntimeConfigError("Model must not be empty");
    }
    if (config.connect_timeout_seconds < 1 ||
        config.connect_timeout_seconds > kMaximumTimeoutSeconds) {
        throw RuntimeConfigError(
            "connect_timeout_seconds must be between 1 and " +
            std::to_string(kMaximumTimeoutSeconds)
        );
    }
    if (config.request_timeout_seconds < 1 ||
        config.request_timeout_seconds > kMaximumTimeoutSeconds) {
        throw RuntimeConfigError(
            "request_timeout_seconds must be between 1 and " +
            std::to_string(kMaximumTimeoutSeconds)
        );
    }
    if (config.response_limit_bytes == 0 ||
        config.response_limit_bytes >
            static_cast<std::size_t>(kMaximumResponseLimitBytes)) {
        throw RuntimeConfigError("response_limit_bytes must be greater than zero");
    }
    if (config.temperature.has_value() &&
        (*config.temperature < 0.0 || !std::isfinite(*config.temperature))) {
        throw RuntimeConfigError("temperature must be a finite number >= 0");
    }
    if (config.max_tokens.has_value() && *config.max_tokens <= 0) {
        throw RuntimeConfigError("max_tokens must be greater than zero");
    }
    if (config.num_ctx.has_value() && *config.num_ctx <= 0) {
        throw RuntimeConfigError("num_ctx must be greater than zero");
    }

    return config;
}

RuntimeConfig load_runtime_config(const std::string& config_path) {
    return load_runtime_config(process_environment(), config_path);
}

std::unique_ptr<LLMClient> make_llm_client(
    const RuntimeConfig& config,
    std::unique_ptr<infrastructure::HttpClient> http_client
) {
    auto client = std::move(http_client);
    if (!client) {
        client = std::make_unique<infrastructure::CurlHttpClient>();
    }

    switch (config.provider) {
    case LlmProvider::Ollama: {
        OllamaClientConfig ollama_config;
        ollama_config.base_url = config.base_url;
        ollama_config.model = config.model;
        ollama_config.connect_timeout_seconds = config.connect_timeout_seconds;
        ollama_config.request_timeout_seconds = config.request_timeout_seconds;
        ollama_config.response_limit_bytes = config.response_limit_bytes;
        return std::make_unique<OllamaClient>(ollama_config, std::move(client));
    }
    case LlmProvider::OpenAICompatible:
    case LlmProvider::Strata: {
        StrataClientConfig strata_config;
        strata_config.base_url = config.base_url;
        strata_config.model = config.model;
        strata_config.api_key = config.api_key;
        strata_config.api_key_required = config.api_key_required;
        strata_config.connect_timeout_seconds = config.connect_timeout_seconds;
        strata_config.request_timeout_seconds = config.request_timeout_seconds;
        strata_config.response_limit_bytes = config.response_limit_bytes;
        return std::make_unique<StrataClient>(strata_config, std::move(client));
    }
    }

    return nullptr;
}

} // namespace ogk::llm