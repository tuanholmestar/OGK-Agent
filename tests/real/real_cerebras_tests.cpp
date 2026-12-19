// Opt-in live Cerebras (OpenAI-compatible) integration test.
//
// This test is NOT built by default and never runs in normal CI. Build with
// -DOGK_BUILD_REAL_CEREBRAS_TESTS=ON and run only when a live credential and a
// verified endpoint/model are available. It exits 77 (CTest SKIP_RETURN_CODE)
// unless OGK_REAL_CEREBRAS=1 and the required variables are set, so it is a
// no-op/skips by default. It never sends a real request from unit/mock tests.
//
// Environment (all optional except when OGK_REAL_CEREBRAS=1):
//   OGK_REAL_CEREBRAS        must be "1" to actually execute
//   OGK_CEREBRAS_API_KEY     API key (used via StrataClient config)
//   OGK_CEREBRAS_BASE_URL    base URL/prefix (e.g. https://api.cerebras.ai/v1)
//   OGK_CEREBRAS_MODEL       model id (default qwen4-35b-a3b-balanced)

#include <ogk/llm/strata_client.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/llm_errors.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace ogk::llm;

namespace {

int g_failed = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cout << "[FAIL] " << message << '\n';
        ++g_failed;
    } else {
        std::cout << "[ PASS] " << message << '\n';
    }
}

bool env_flag(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && std::string(value) == "1";
}

std::string env_or(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return (value != nullptr && *value != '\0') ? std::string(value) : fallback;
}

} // namespace

int main() {
    if (!env_flag("OGK_REAL_CEREBRAS")) {
        std::cout << "[SKIP] OGK_REAL_CEREBRAS != 1; live Cerebras test not executed.\n";
        return 77; // CTest SKIP_RETURN_CODE
    }

    StrataClientConfig config;
    config.base_url = env_or("OGK_CEREBRAS_BASE_URL", "https://api.cerebras.ai/v1");
    config.model = env_or("OGK_CEREBRAS_MODEL", "qwen4-35b-a3b-balanced");
    config.api_key_env = "OGK_CEREBRAS_API_KEY";
    config.api_key_required = true;
    config.connect_timeout_seconds = 10;
    config.request_timeout_seconds = 120;

    try {
        StrataClient client(config);
        ChatRequest request;
        request.messages.push_back(Message{
            MessageRole::User,
            {TextContent{"Reply with exactly: OK"}},
            {},
            std::nullopt,
            std::nullopt
        });

        // Bound the live attempt with a short wall-clock guard by relying on
        // the client's request timeout rather than an unbounded wait.
        const ChatResponse response = client.chat(request);

        const std::string text = [] (const ChatResponse& r) {
            for (const auto& part : r.message.content) {
                if (const auto* t = std::get_if<TextContent>(&part)) {
                    return t->text;
                }
            }
            return std::string{};
        }(response);

        check(!text.empty(), "live response content is non-empty");
        check(response.finish_reason.has_value(), "live response has finish_reason");
        if (response.usage.has_value()) {
            std::cout << "[ INFO] usage: input="
                      << (response.usage->input_tokens.value_or(-1))
                      << " output=" << (response.usage->output_tokens.value_or(-1))
                      << '\n';
        }
    }
    catch (const InvalidRequestError& error) {
        std::cout << "[FAIL] invalid config/credential: " << error.what() << '\n';
        ++g_failed;
    }
    catch (const ApiError& error) {
        std::cout << "[FAIL] API error " << error.status_code() << ": " << error.what() << '\n';
        ++g_failed;
    }
    catch (const std::exception& error) {
        std::cout << "[FAIL] live request failed: " << error.what() << '\n';
        ++g_failed;
    }

    std::cout << (g_failed == 0 ? "[PASS] live Cerebras smoke test\n"
                              : "[FAIL] live Cerebras smoke test\n");
    return g_failed == 0 ? 0 : 1;
}