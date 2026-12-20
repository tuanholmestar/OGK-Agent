#pragma once

#include <ogk/infrastructure/http_client.hpp>
#include <ogk/llm/llm_client.hpp>
#include <ogk/llm/llm_errors.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace ogk::llm {

struct StrataClientConfig {
    std::string base_url;
    std::string chat_completions_path = "/v1/chat/completions";
    std::string model;
    std::string api_key_env = "OGK_CEREBRAS_API_KEY";
    std::optional<std::string> api_key;
    bool api_key_required = true;
    int connect_timeout_seconds = 10;
    int request_timeout_seconds = 300;
    std::size_t response_limit_bytes = 16 * 1024 * 1024;
};

class StrataClient final : public LLMClient {
public:
    explicit StrataClient(const StrataClientConfig& config);

    StrataClient(
        const StrataClientConfig& config,
        std::shared_ptr<infrastructure::HttpClient> http_client
    );

    ChatResponse chat(const ChatRequest& request) override;

private:
    StrataClientConfig config_;
    std::shared_ptr<infrastructure::HttpClient> http_client_;
    std::string api_key_;
};

} // namespace ogk::llm