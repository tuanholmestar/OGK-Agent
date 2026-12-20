#include "support/mock_http_client.hpp"

#include <ogk/infrastructure/http_client.hpp>
#include <ogk/llm/llm_errors.hpp>
#include <ogk/llm/llm_probe.hpp>
#include <ogk/llm/ollama_client.hpp>
#include <ogk/llm/runtime_config.hpp>
#include <ogk/llm/strata_client.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

using namespace ogk::llm;
using json = nlohmann::json;

namespace {

using Environment = std::map<std::string, std::string>;

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(const std::string& name, const std::function<void()>& test,
              int& passed, int& failed)
{
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
        ++passed;
    }
    catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
        ++failed;
    }
}

EnvironmentGetter getter_for(const Environment& environment)
{
    return [&environment](const char* name) -> std::optional<std::string> {
        const auto iterator = environment.find(name);
        if (iterator == environment.end() || iterator->second.empty()) {
            return std::nullopt;
        }
        return iterator->second;
    };
}

RuntimeConfig load(const Environment& environment, const std::string& path = {})
{
    return load_runtime_config(getter_for(environment), path);
}

class TempJsonFile {
public:
    explicit TempJsonFile(const json& data)
    {
        static std::atomic<unsigned long long> counter{0};
        const auto suffix = std::to_string(counter.fetch_add(1));
        std::filesystem::path path =
            std::filesystem::temp_directory_path() /
            ("ogk_runtime_config_" + suffix + ".json");
        path_string_ = path.string();
        std::ofstream output(path_string_);
        if (!output) {
            throw std::runtime_error("Could not create temporary config file");
        }
        output << data.dump();
        if (!output) {
            throw std::runtime_error("Could not write temporary config file");
        }
    }

    ~TempJsonFile()
    {
        std::error_code error;
        std::filesystem::remove(path_string_, error);
    }

    TempJsonFile(const TempJsonFile&) = delete;
    TempJsonFile& operator=(const TempJsonFile&) = delete;

    const std::string& path() const noexcept
    {
        return path_string_;
    }

private:
    std::string path_string_;
};

ogk::infrastructure::HttpResponse json_response(long status, const json& body)
{
    ogk::infrastructure::HttpResponse response;
    response.status_code = status;
    response.headers.emplace_back("Content-Type", "application/json");
    response.body = body.dump();
    return response;
}

ogk::infrastructure::HttpResponse raw_response(long status, const std::string& body)
{
    ogk::infrastructure::HttpResponse response;
    response.status_code = status;
    response.headers.emplace_back("Content-Type", "application/json");
    response.body = body;
    return response;
}

std::shared_ptr<ogk::infrastructure::testing::MockHttpClient>
mock_with(const json& body, long status = 200)
{
    auto mock = std::make_shared<
        ogk::infrastructure::testing::MockHttpClient>();
    mock->enqueue_response(json_response(status, body));
    return mock;
}

std::shared_ptr<ogk::infrastructure::testing::MockHttpClient>
mock_with_raw(const std::string& body, long status = 200)
{
    auto mock = std::make_shared<
        ogk::infrastructure::testing::MockHttpClient>();
    mock->enqueue_response(raw_response(status, body));
    return mock;
}

Environment environment_for(const std::string& config_path)
{
    return {
        {"OGK_LLM_API_KEY", "config-file-key"},
        {"OGK_LLM_CONFIG", config_path}
    };
}

RuntimeConfig valid_config();

ProbeResult probe_status(long status, const json& error_body)
{
    auto mock = mock_with(error_body, status);
    return probe_llm(valid_config(), std::move(mock));
}

RuntimeConfig valid_config()
{
    RuntimeConfig config;
    config.provider = LlmProvider::Strata;
    config.base_url = "https://example.test/v1";
    config.model = "probe-model";
    config.api_key = "probe-secret";
    config.api_key_required = true;
    config.connect_timeout_seconds = 2;
    config.request_timeout_seconds = 5;
    config.response_limit_bytes = 1024 * 1024;
    config.temperature = 0.0;
    config.max_tokens = 32;
    return config;
}

json success_body(const std::string& content = "OK")
{
    return {
        {"model", "probe-model"},
        {"choices", json::array({
            {
                {"message", {{"role", "assistant"}, {"content", content}}},
                {"finish_reason", "stop"}
            }
        })}
    };
}

void expect_config_error(const Environment& environment, const std::string& needle)
{
    bool caught = false;
    std::string message;
    try {
        (void)load(environment);
    }
    catch (const RuntimeConfigError& error) {
        caught = true;
        message = error.what();
    }
    check(caught, "Expected RuntimeConfigError");
    check(message.find(needle) != std::string::npos,
          "Expected config error to contain: " + needle + " (got: " + message + ")");
}

} // namespace

int main()
{
    int passed = 0;
    int failed = 0;

    run_test("Runtime config resolves environment values and builds the provider", [&]() {
        const Environment environment = {
            {"OGK_LLM_PROVIDER", "OPENAI_COMPATIBLE"},
            {"OGK_LLM_BASE_URL", "https://api.example.test/v1"},
            {"OGK_LLM_MODEL", "model-x"},
            {"OGK_LLM_API_KEY", "secret-value"},
            {"OGK_LLM_TEMPERATURE", "0.25"},
            {"OGK_LLM_MAX_TOKENS", "128"},
            {"OGK_LLM_TIMEOUT_SECONDS", "42"},
            {"OGK_LLM_CONNECT_TIMEOUT_SECONDS", "7"}
        };
        const RuntimeConfig config = load(environment);

        check(config.provider == LlmProvider::OpenAICompatible,
              "provider alias should resolve to OpenAICompatible");
        check(config.base_url == "https://api.example.test/v1",
              "base URL should resolve from environment");
        check(config.model == "model-x", "model should resolve from environment");
        check(config.api_key.has_value() && *config.api_key == "secret-value",
              "API key should resolve from OGK_LLM_API_KEY");
        check(config.api_key_required, "remote provider should require a key by default");
        check(config.temperature.has_value() && *config.temperature == 0.25,
              "temperature should resolve from environment");
        check(config.max_tokens.has_value() && *config.max_tokens == 128,
              "max_tokens should resolve from environment");
        check(config.request_timeout_seconds == 42,
              "OGK_LLM_TIMEOUT_SECONDS should apply to request timeout");
        check(config.connect_timeout_seconds == 7,
              "connect timeout should resolve from environment");

        auto client = make_llm_client(config);
        check(dynamic_cast<StrataClient*>(client.get()) != nullptr,
              "OpenAI-compatible config should build a StrataClient");
    }, passed, failed);

    run_test("Runtime config loads a file and lets environment override it", [&]() {
        TempJsonFile file(json{
            {"provider", "strata"},
            {"base_url", "https://config.test/v1"},
            {"model", "config-model"},
            {"temperature", 0.5},
            {"max_tokens", 64},
            {"request_timeout_seconds", 33},
            {"api_key_required", true}
        });

        const Environment environment = {
            {"OGK_LLM_API_KEY", "file-key"},
            {"OGK_LLM_BASE_URL", "https://env.test/v1"},
            {"OGK_LLM_MODEL", "env-model"}
        };
        const RuntimeConfig config = load(environment, file.path());

        check(config.provider == LlmProvider::Strata, "provider should come from config");
        check(config.base_url == "https://env.test/v1",
              "environment base URL should override config");
        check(config.model == "env-model",
              "environment model should override config");
        check(config.temperature.has_value() && *config.temperature == 0.5,
              "config temperature should be used");
        check(config.max_tokens.has_value() && *config.max_tokens == 64,
              "config max_tokens should be used");
        check(config.request_timeout_seconds == 33,
              "config request timeout should be used");
        check(config.api_key.has_value() && *config.api_key == "file-key",
              "API key should resolve from environment");
        check(config.api_key_required, "config api_key_required should be used");
    }, passed, failed);

    run_test("Missing remote API key fails with a safe message", [&]() {
        const Environment environment = {
            {"OGK_LLM_PROVIDER", "strata"},
            {"OGK_LLM_BASE_URL", "https://example.test/v1"},
            {"OGK_LLM_MODEL", "model-x"}
        };
        expect_config_error(environment, "Missing API key");
    }, passed, failed);

    run_test("Ollama works without an API key", [&]() {
        const Environment environment = {
            {"OGK_LLM_PROVIDER", "ollama"},
            {"OGK_OLLAMA_BASE_URL", "http://localhost:11434"},
            {"OGK_MODEL", "llama3.2"}
        };
        const RuntimeConfig config = load(environment);
        check(config.provider == LlmProvider::Ollama, "provider should be Ollama");
        check(config.base_url == "http://localhost:11434", "Ollama base URL should resolve");
        check(config.model == "llama3.2", "OGK_MODEL should resolve for Ollama");
        check(!config.api_key.has_value(), "Ollama should not use an API key");
        check(!config.api_key_required, "Ollama should not require an API key");
    }, passed, failed);

    run_test("Remote API key can be explicitly not required", [&]() {
        const Environment environment = {
            {"OGK_LLM_PROVIDER", "strata"},
            {"OGK_LLM_BASE_URL", "https://example.test/v1"},
            {"OGK_LLM_MODEL", "model-x"},
            {"OGK_LLM_REQUIRE_API_KEY", "0"}
        };
        const RuntimeConfig config = load(environment);
        check(!config.api_key.has_value(), "no key should be present");
        check(!config.api_key_required, "key requirement should be disabled");
    }, passed, failed);

    run_test("Provider aliases and defaults resolve correctly", [&]() {
        const Environment openai = {
            {"OGK_LLM_PROVIDER", "OPENAI_COMPATIBLE"},
            {"OGK_LLM_API_KEY", "key"}
        };
        const auto openai_config = load(openai);
        check(openai_config.provider == LlmProvider::OpenAICompatible,
              "OPENAI_COMPATIBLE alias should resolve");
        check(openai_config.base_url == "https://api.openai.com/v1",
              "OpenAI-compatible default base URL should apply");
        check(openai_config.model == "gpt-4o-mini",
              "OpenAI-compatible default model should apply");

        const Environment strata = {
            {"OGK_LLM_PROVIDER", "cerebras"},
            {"OGK_LLM_API_KEY", "key"},
            {"OGK_CEREBRAS_MODEL", "custom-model"}
        };
        const auto strata_config = load(strata);
        check(strata_config.provider == LlmProvider::Strata, "cerebras alias should resolve");
        check(strata_config.base_url == "https://api.cerebras.ai/v1",
              "Strata default base URL should apply");
        check(strata_config.model == "custom-model",
              "OGK_CEREBRAS_MODEL should resolve for Strata");

        const Environment ollama = {
            {"OGK_LLM_PROVIDER", "ollama"},
            {"OGK_OLLAMA_BASE_URL", "http://ollama.test:11434"},
            {"OGK_MODEL", "llama3.1"}
        };
        const auto ollama_config = load(ollama);
        check(ollama_config.provider == LlmProvider::Ollama,
              "ollama provider should resolve");
        check(ollama_config.base_url == "http://ollama.test:11434",
              "OGK_OLLAMA_BASE_URL should resolve");
        check(ollama_config.model == "llama3.1",
              "OGK_MODEL should resolve for Ollama");
    }, passed, failed);

    run_test("Runtime config rejects API keys and unknown config keys", [&]() {
        TempJsonFile api_key_file(json{{"api_key", "secret"}});
        expect_config_error(environment_for(api_key_file.path()),
                            "must not be stored in the LLM config file");

        TempJsonFile unknown_file(json{{"unknown_key", 1}});
        expect_config_error(environment_for(unknown_file.path()),
                            "Unknown LLM config key");
    }, passed, failed);

    run_test("Runtime config rejects invalid values and base URLs", [&]() {
        TempJsonFile bad_temperature(json{{"provider", "strata"}, {"temperature", -1}});
        expect_config_error(environment_for(bad_temperature.path()),
                            "temperature");

        TempJsonFile bad_timeout(json{{"provider", "strata"}, {"timeout_seconds", 0}});
        expect_config_error(environment_for(bad_timeout.path()),
                            "timeout_seconds");

        TempJsonFile bad_base(json{{"provider", "strata"}, {"base_url", "https://x/v1?x=1"}});
        expect_config_error(environment_for(bad_base.path()),
                            "Invalid base_url");

        TempJsonFile bad_provider(json{{"provider", "not-a-provider"}});
        expect_config_error(environment_for(bad_provider.path()),
                            "Unknown LLM config provider");
    }, passed, failed);

    run_test("Probe sends a minimal request and reports success", [&]() {
        auto mock = mock_with(success_body("OK"));
        auto* raw_mock = mock.get();
        const ProbeResult result =
            probe_llm(valid_config(), mock);

        check(result.status == ProbeStatus::Success, "probe should succeed");
        check(result.http_status == 200, "probe should report HTTP 200");
        check(result.provider == "strata", "probe should report provider");
        check(result.model == "probe-model", "probe should report model");
        check(result.api_key_configured, "probe should report key presence");
        check(result.message == "Connectivity OK", "probe message should be success");

        const auto& requests = raw_mock->request_history();
        check(requests.size() == 1, "probe should send one request");
        check(requests.front().url == "https://example.test/v1/chat/completions",
              "probe should use the configured base URL and chat path");
        const json body = json::parse(requests.front().body);
        check(body.contains("model") && body["model"] == "probe-model",
              "request should include the model");
        check(body.contains("temperature") && body["temperature"] == 0.0,
              "request should include temperature");
        check(body.contains("max_tokens") && body["max_tokens"] == 32,
              "request should include max_tokens");
        check(!body.contains("tools"), "probe should not send tools");
    }, passed, failed);

    run_test("Probe regression: caller-owned mock stays valid after probe", [&]() {
        // Regression for use-after-move: probe_llm must not destroy a caller
        //-owned mock that the test inspects afterwards. Passing the shared_ptr
        // by value keeps the mock alive while the probe sends the request.
        auto mock = mock_with(success_body("OK"));
        auto* raw_mock = mock.get();
        const ProbeResult result =
            probe_llm(valid_config(), mock);

        check(result.status == ProbeStatus::Success,
              "probe should succeed with caller-owned mock");
        check(mock != nullptr, "caller-owned mock must not be null");
        check(raw_mock != nullptr, "raw mock pointer must remain valid");
        const auto& requests = raw_mock->request_history();
        check(requests.size() == 1, "mock must still own its request history");
        check(requests.front().url.find("/chat/completions") != std::string::npos,
              "request history must be intact after probe_llm returns");
        check(!mock->request_history().empty(),
              "mock request history must not be empty after probe");
    }, passed, failed);

    run_test("Probe classifies authentication, model, rate-limit, and API errors", [&]() {
        const auto authenticate = probe_status(401, {{"error", "unauthorized"}});
        check(authenticate.status == ProbeStatus::AuthenticationError,
              "401 should be authentication error");

        const auto not_found = probe_status(404, {{"error", "model not found"}});
        check(not_found.status == ProbeStatus::ModelNotFoundError,
              "404 should be model-not-found error");

        const auto rate_limited = probe_status(429, {{"error", "slow down"}});
        check(rate_limited.status == ProbeStatus::RateLimitedError,
              "429 should be rate-limited error");

        const auto api_error = probe_status(500, {{"error", "server error"}});
        check(api_error.status == ProbeStatus::ApiError,
              "500 should be generic API error");
    }, passed, failed);

    run_test("Probe rejects malformed and empty assistant responses", [&]() {
        auto malformed = mock_with_raw("{bad json");
        const auto malformed_result =
            probe_llm(valid_config(), malformed);
        check(malformed_result.status == ProbeStatus::InvalidResponseError,
              "malformed JSON should be an invalid response");

        auto empty = mock_with(success_body(""));
        const auto empty_result = probe_llm(valid_config(), empty);
        check(empty_result.status == ProbeStatus::InvalidResponseError,
              "empty content should be an invalid response");
    }, passed, failed);

    run_test("Probe maps connection and transport errors", [&]() {
        auto connection = std::make_shared<
            ogk::infrastructure::testing::MockHttpClient>();
        connection->enqueue_error(ogk::infrastructure::HttpClientError{
            ogk::infrastructure::HttpErrorKind::Connection,
            "connection refused"
        });
        const auto connection_result =
            probe_llm(valid_config(), connection);
        check(connection_result.status == ProbeStatus::ConnectionError,
              "connection error should map to ConnectionError");
        check(connection_result.message.find("connection refused") != std::string::npos,
              "connection message should be preserved");

        auto timeout = std::make_shared<
            ogk::infrastructure::testing::MockHttpClient>();
        timeout->enqueue_error(ogk::infrastructure::HttpClientError{
            ogk::infrastructure::HttpErrorKind::RequestTimeout,
            "request timed out"
        });
        const auto timeout_result =
            probe_llm(valid_config(), timeout);
        check(timeout_result.status == ProbeStatus::TimeoutError,
              "timeout should map to TimeoutError");
    }, passed, failed);

    run_test("Probe returns configuration error without sending a request", [&]() {
        RuntimeConfig config = valid_config();
        config.api_key.reset();
        config.api_key_required = true;

        auto mock = std::make_shared<
            ogk::infrastructure::testing::MockHttpClient>();
        const ProbeResult result =
            probe_llm(config, mock);

        check(result.status == ProbeStatus::ConfigurationError,
              "missing key should be a configuration error");
        check(mock->request_history().empty(),
              "configuration error should not send a request");
    }, passed, failed);

    run_test("Probe redacts secrets from errors and JSON output", [&]() {
        // The secret embedded in the response body must be the configured API
        // key so redaction is exercised against the real credential; the body
        // must not leak it and the message must show a redaction marker.
        RuntimeConfig config = valid_config();
        config.api_key = "super-secret";
        auto mock = mock_with(
            json{{"error", "request failed for super-secret"}},
            500
        );
        const ProbeResult result = probe_llm(config, mock);
        check(result.status == ProbeStatus::ApiError, "expected API error");
        check(result.message.find("super-secret") == std::string::npos,
              "secret must not appear in the probe message");
        check(result.message.find("***") != std::string::npos,
              "secret should be redacted");

        const json output = to_probe_json(result);
        check(output.dump().find("super-secret") == std::string::npos,
              "secret must not appear in probe JSON");
        check(!output.contains("api_key"), "probe JSON must not include api_key");
    }, passed, failed);

    run_test("Probe regression: redacts secret in an error message", [&]() {
        auto mock = mock_with(
            json{{"error", "upstream failed for probe-secret"}},
            500
        );
        const ProbeResult result = probe_llm(valid_config(), mock);
        check(result.status == ProbeStatus::ApiError, "expected API error");
        check(result.message.find("probe-secret") == std::string::npos,
              "secret must not appear in the error message");
        check(result.message.find("***") != std::string::npos,
              "secret should be redacted in the error message");
    }, passed, failed);

    run_test("Probe regression: redacts secret in a raw HTTP response body", [&]() {
        // Non-JSON body so the raw body is embedded verbatim in the error.
        auto mock = mock_with_raw("connection rejected for probe-secret", 500);
        const ProbeResult result = probe_llm(valid_config(), mock);
        check(result.status == ProbeStatus::ApiError, "expected API error");
        check(result.message.find("probe-secret") == std::string::npos,
              "secret must not appear in the raw body message");
        check(result.message.find("***") != std::string::npos,
              "secret should be redacted from the raw body");
    }, passed, failed);

    run_test("Probe regression: redacts secret in a nested transport exception", [&]() {
        auto mock = std::make_shared<
            ogk::infrastructure::testing::MockHttpClient>();
        mock->enqueue_error(ogk::infrastructure::HttpClientError{
            ogk::infrastructure::HttpErrorKind::Connection,
            "connection failed for probe-secret"
        });
        const ProbeResult result = probe_llm(valid_config(), mock);
        check(result.status == ProbeStatus::ConnectionError,
              "expected connection error");
        check(result.message.find("probe-secret") == std::string::npos,
              "secret must not appear in the nested exception message");
        check(result.message.find("***") != std::string::npos,
              "secret should be redacted in the nested exception");
    }, passed, failed);

    run_test("Probe regression: JSON and text output redact secrets", [&]() {
        auto mock = mock_with(
            json{{"error", "bad request for probe-secret"}},
            500
        );
        const ProbeResult result = probe_llm(valid_config(), mock);
        check(result.status == ProbeStatus::ApiError, "expected API error");

        const json output = to_probe_json(result);
        check(output.dump().find("probe-secret") == std::string::npos,
              "secret must not appear in JSON output");
        check(output.dump().find("***") != std::string::npos,
              "JSON output should show the redaction");

        const std::string text = format_probe_text(result);
        check(text.find("probe-secret") == std::string::npos,
              "secret must not appear in text output");
        check(text.find("***") != std::string::npos,
              "text output should show the redaction");
    }, passed, failed);

    run_test("Probe works with Ollama and sends the chat endpoint", [&]() {
        json body = {
            {"message", {{"role", "assistant"}, {"content", "pong"}}},
            {"done", true},
            {"done_reason", "stop"}
        };
        auto mock = mock_with(body);
        RuntimeConfig config = valid_config();
        config.provider = LlmProvider::Ollama;
        config.api_key.reset();
        config.api_key_required = false;
        config.base_url = "http://localhost:11434";
        config.model = "llama3.2";

        const ProbeResult result =
            probe_llm(config, mock);
        check(result.status == ProbeStatus::Success, "Ollama probe should succeed");
        check(!result.api_key_configured, "Ollama should report no API key");
        check(mock->request_history().size() == 1,
              "Ollama probe should send one request");
        check(mock->request_history().front().url.find("/api/chat") != std::string::npos,
              "Ollama probe should use /api/chat");
        const json request = json::parse(mock->request_history().front().body);
        check(request["model"] == "llama3.2", "Ollama request should include the model");
    }, passed, failed);

    std::cout << "\n" << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}