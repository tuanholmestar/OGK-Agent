
#pragma once

#include <ogk/infrastructure/http_client.hpp>
#include <ogk/llm/llm_client.hpp>
#include <ogk/llm/llm_errors.hpp>

#include <cstddef>
#include <memory>
#include <string>

namespace ogk::llm {

struct OllamaClientConfig {
    std::string base_url = "http://localhost:11434";

    std::string model;

    int connect_timeout_seconds = 10;

    int request_timeout_seconds = 300;

    std::size_t response_limit_bytes = 16 * 1024 * 1024;
};

class OllamaClient : public LLMClient {
public:
    explicit OllamaClient(const OllamaClientConfig& config);

    OllamaClient(
        const OllamaClientConfig& config,
        std::unique_ptr<ogk::infrastructure::HttpClient> http_client
    );

    ChatResponse chat(const ChatRequest& request) override;

private:
    OllamaClientConfig config_;
    std::shared_ptr<ogk::infrastructure::HttpClient> http_client_;
};

} // namespace ogk::llm
