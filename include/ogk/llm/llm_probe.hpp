#pragma once

#include <ogk/llm/runtime_config.hpp>

#include <cstddef>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

namespace ogk::llm {

enum class ProbeStatus {
    Success,
    ConfigurationError,
    ConnectionError,
    AuthenticationError,
    ModelNotFoundError,
    RateLimitedError,
    ApiError,
    TimeoutError,
    InvalidResponseError,
    UnknownError
};

struct ProbeResult {
    ProbeStatus status = ProbeStatus::UnknownError;
    std::string provider;
    std::string model;
    std::string base_url;
    int http_status = 0;
    long long elapsed_ms = 0;
    bool empty_response = false;
    bool api_key_configured = false;
    std::string message;
};

const char* probe_status_name(ProbeStatus status) noexcept;

int probe_exit_code(ProbeStatus status) noexcept;

ProbeResult probe_llm(
    const RuntimeConfig& config,
    std::unique_ptr<infrastructure::HttpClient> http_client = nullptr
);

std::string format_probe_text(const ProbeResult& result);

nlohmann::json to_probe_json(const ProbeResult& result);

} // namespace ogk::llm