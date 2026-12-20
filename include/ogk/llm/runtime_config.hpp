#pragma once

#include <ogk/llm/llm_client.hpp>
#include <ogk/infrastructure/http_client.hpp>

#include <cstddef>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ogk::llm {

enum class LlmProvider {
    Ollama,
    OpenAICompatible,
    Strata
};

class RuntimeConfigError : public std::runtime_error {
public:
    explicit RuntimeConfigError(const std::string& message)
        : std::runtime_error(message) {}
};

struct RuntimeConfig {
    LlmProvider provider = LlmProvider::Ollama;
    std::string base_url = "http://localhost:11434";
    std::string model = "llama3.1";
    std::optional<std::string> api_key;
    bool api_key_required = false;
    int connect_timeout_seconds = 10;
    int request_timeout_seconds = 30;
    std::size_t response_limit_bytes = 16U * 1024U * 1024U;
    std::optional<double> temperature;
    std::optional<int> max_tokens;
    std::optional<int> num_ctx;
};

using EnvironmentGetter =
    std::function<std::optional<std::string>(const char* name)>;

inline EnvironmentGetter process_environment() {
    return [](const char* name) -> std::optional<std::string> {
        const char* value = std::getenv(name);
        if (value == nullptr || *value == '\0') {
            return std::nullopt;
        }
        return std::string(value);
    };
}

std::optional<LlmProvider> parse_provider(std::string_view value);

RuntimeConfig load_runtime_config(const std::string& config_path = {});

RuntimeConfig load_runtime_config(
    const EnvironmentGetter& get_env,
    const std::string& config_path = {}
);

std::unique_ptr<LLMClient> make_llm_client(
    const RuntimeConfig& config,
    std::shared_ptr<infrastructure::HttpClient> http_client = nullptr
);

} // namespace ogk::llm