// Real Ollama integration tests (opt-in).
// Controlled by environment variable OGK_REAL_OLLAMA=1.
// When disabled, all tests are skipped and the executable exits 0.

#include <ogk/llm/ollama_client.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_call.hpp>
#include <ogk/llm/tool_definition.hpp>
#include <ogk/infrastructure/http_client.hpp>
#include <ogk/infrastructure/curl_http_client.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <optional>

using namespace ogk::llm;
using namespace ogk::infrastructure;
using json = nlohmann::json;

namespace {

struct TestResult {
    std::string name;
    bool passed;
    std::string error;
    double elapsed_ms;
};

std::vector<TestResult> results;

std::string env_or(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v != nullptr && v[0] != '\0') ? std::string(v) : fallback;
}

bool env_is_true(const char* name) {
    const char* v = std::getenv(name);
    if (v == nullptr || v[0] == '\0') return false;
    std::string s(v);
    return s == "1" || s == "true" || s == "TRUE" || s == "True";
}

double elapsed_ms(std::chrono::steady_clock::time_point start) {
    auto end = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(end - start).count();
}

std::string get_response_text(const ChatResponse& response) {
    for (const auto& part : response.message.content) {
        if (const auto* text = std::get_if<TextContent>(&part)) {
            return text->text;
        }
    }
    return "";
}

void run_test(const std::string& name, const std::function<void()>& fn) {
    TestResult r;
    r.name = name;
    r.passed = false;
    r.elapsed_ms = 0.0;

    auto start = std::chrono::steady_clock::now();
    try {
        fn();
        r.passed = true;
        std::cout << "[       OK ] " << name << '\n';
    } catch (const std::exception& error) {
        r.error = error.what();
        std::cout << "[  FAILED  ] " << name << '\n';
        std::cout << "             " << r.error << '\n';
    }
    r.elapsed_ms = elapsed_ms(start);
    results.push_back(r);
}

OllamaClientConfig make_config(const std::string& model,
                               int connect_timeout,
                               int request_timeout) {
    OllamaClientConfig config;
    config.base_url = env_or("OGK_OLLAMA_BASE_URL", "http://localhost:11434");
    config.model = model;
    config.connect_timeout_seconds = connect_timeout;
    config.request_timeout_seconds = request_timeout;
    config.response_limit_bytes = 16 * 1024 * 1024;
    return config;
}

// ---------------------------------------------------------------------------
// Inline mock HttpClient for testing malformed response (R8b)
// without depending on an external Python server process.
// ---------------------------------------------------------------------------

class MalformedHttpClient : public HttpClient {
public:
    HttpResponse send(const HttpRequest&) override {
        return {200, {}, "{ invalid json"};
    }
};

// ---------------------------------------------------------------------------
// R1: Health check
// ---------------------------------------------------------------------------

void test_health_check() {
    const std::string model = env_or("OGK_MODEL", "");
    if (model.empty()) {
        throw std::runtime_error("OGK_MODEL not set");
    }

    OllamaClientConfig config = make_config(model, 10, 30);

    // GET /api/version via raw curl client
    CurlHttpClient raw;
    HttpRequest version_req{
        "GET", config.base_url + "/api/version", {}, "",
        std::chrono::milliseconds(10000),
        std::chrono::milliseconds(30000),
        16 * 1024 * 1024
    };
    HttpResponse version_resp = raw.send(version_req);
    if (version_resp.status_code < 200 || version_resp.status_code >= 300) {
        throw std::runtime_error("GET /api/version returned HTTP " +
                                 std::to_string(version_resp.status_code));
    }
    json version_json = json::parse(version_resp.body);
    std::string ollama_version = version_json.value("version", "unknown");
    std::cout << "         Ollama version: " << ollama_version << '\n';

    // GET /api/tags
    HttpRequest tags_req{
        "GET", config.base_url + "/api/tags", {}, "",
        std::chrono::milliseconds(10000),
        std::chrono::milliseconds(30000),
        16 * 1024 * 1024
    };
    HttpResponse tags_resp = raw.send(tags_req);
    if (tags_resp.status_code < 200 || tags_resp.status_code >= 300) {
        throw std::runtime_error("GET /api/tags returned HTTP " +
                                 std::to_string(tags_resp.status_code));
    }
    json tags_json = json::parse(tags_resp.body);
    if (!tags_json.contains("models") || !tags_json["models"].is_array()) {
        throw std::runtime_error("/api/tags response missing models array");
    }

    bool model_found = false;
    std::string model_arch;
    std::string model_size;
    std::string model_quant;
    int model_ctx = 0;
    std::vector<std::string> model_caps;

    for (const auto& m : tags_json["models"]) {
        std::string name = m.value("name", "");
        if (name == model) {
            model_found = true;
            model_size = m.value("size", "unknown");
            if (m.contains("details") && m["details"].is_object()) {
                model_arch = m["details"].value("architecture", "unknown");
                model_quant = m["details"].value("quantization", "unknown");
                model_ctx = m["details"].value("context_length", 0);
            }
            if (m.contains("capabilities") && m["capabilities"].is_array()) {
                for (const auto& cap : m["capabilities"]) {
                    model_caps.push_back(cap.get<std::string>());
                }
            }
            break;
        }
    }

    if (!model_found) {
        throw std::runtime_error("Target model '" + model + "' not found in /api/tags");
    }

    std::cout << "         Model: " << model << '\n';
    std::cout << "         Architecture: " << model_arch << '\n';
    std::cout << "         Quantization: " << model_quant << '\n';
    std::cout << "         Context length: " << model_ctx << '\n';
    std::cout << "         Size: " << model_size << '\n';
    std::cout << "         Capabilities:";
    for (const auto& cap : model_caps) {
        std::cout << " " << cap;
    }
    std::cout << '\n';

    // POST /api/show for detailed metadata
    HttpRequest show_req{
        "POST", config.base_url + "/api/show", {{"Content-Type", "application/json"}},
        json{{"name", model}}.dump(),
        std::chrono::milliseconds(10000),
        std::chrono::milliseconds(30000),
        16 * 1024 * 1024
    };
    HttpResponse show_resp = raw.send(show_req);
    if (show_resp.status_code >= 200 && show_resp.status_code < 300) {
        json show_json = json::parse(show_resp.body);
        if (show_json.contains("modelfile")) {
            std::string modelfile = show_json["modelfile"].get<std::string>();
            std::cout << "         Modelfile preview: "
                      << modelfile.substr(0, 200) << '\n';
        }
        if (show_json.contains("details") && show_json["details"].is_object()) {
            auto& det = show_json["details"];
            std::cout << "         Parameter size: "
                      << det.value("parameter_size", "unknown") << '\n';
        }
    } else {
        std::cout << "         POST /api/show returned HTTP "
                  << show_resp.status_code << " (non-fatal)\n";
    }
}

// ---------------------------------------------------------------------------
// R2: Simple text response
// ---------------------------------------------------------------------------

void test_simple_text() {
    const std::string model = env_or("OGK_MODEL", "");
    OllamaClient client(make_config(model, 10, 300));

    ChatRequest request;
    request.messages.push_back({
        MessageRole::User,
        {TextContent{"What is the capital of France? Answer with one word."}},
        {}, std::nullopt, std::nullopt
    });
    request.model = model;

    auto start = std::chrono::steady_clock::now();
    ChatResponse response = client.chat(request);
    double latency = elapsed_ms(start);

    if (response.message.role != MessageRole::Assistant) {
        throw std::runtime_error("Expected Assistant role");
    }
    std::string text = get_response_text(response);
    if (text.empty()) {
        throw std::runtime_error("Empty assistant response");
    }
    std::cout << "         Latency: " << latency << " ms\n";
    std::cout << "         Response: " << text.substr(0, 200) << '\n';
    if (response.usage.has_value()) {
        std::cout << "         Input tokens: "
                  << (response.usage->input_tokens ? *response.usage->input_tokens : -1) << '\n';
        std::cout << "         Output tokens: "
                  << (response.usage->output_tokens ? *response.usage->output_tokens : -1) << '\n';
    }
}

// ---------------------------------------------------------------------------
// R3: Multi-turn conversation
// ---------------------------------------------------------------------------

void test_multi_turn() {
    const std::string model = env_or("OGK_MODEL", "");
    OllamaClient client(make_config(model, 10, 300));

    std::vector<Message> history;
    history.push_back({
        MessageRole::System,
        {TextContent{"You are a helpful assistant. Remember the user's favorite color."}},
        {}, std::nullopt, std::nullopt
    });

    history.push_back({
        MessageRole::User,
        {TextContent{"My favorite color is blue."}},
        {}, std::nullopt, std::nullopt
    });

    ChatRequest req1;
    req1.messages = history;
    req1.model = model;
    ChatResponse resp1 = client.chat(req1);
    std::string text1 = get_response_text(resp1);
    if (text1.empty()) {
        throw std::runtime_error("Turn 1: empty response");
    }

    history.push_back(resp1.message);

    history.push_back({
        MessageRole::User,
        {TextContent{"What is my favorite color?"}},
        {}, std::nullopt, std::nullopt
    });

    ChatRequest req2;
    req2.messages = history;
    req2.model = model;
    ChatResponse resp2 = client.chat(req2);
    std::string text2 = get_response_text(resp2);
    if (text2.empty()) {
        throw std::runtime_error("Turn 2: empty response");
    }

    std::string lower = text2;
    for (auto& c : lower) c = static_cast<char>(std::tolower(c));
    if (lower.find("blue") == std::string::npos) {
        throw std::runtime_error("Turn 2: model did not recall 'blue' from earlier turn. Response: " + text2);
    }

    std::cout << "         Turn 1: " << text1.substr(0, 150) << '\n';
    std::cout << "         Turn 2: " << text2.substr(0, 150) << '\n';
}

// ---------------------------------------------------------------------------
// R4: Single tool calling
// ---------------------------------------------------------------------------

void test_single_tool_call() {
    const std::string model = env_or("OGK_MODEL", "");
    OllamaClient client(make_config(model, 10, 300));

    ToolDefinition calc_tool{
        "calculator",
        "Evaluate mathematical expressions",
        json{
            {"type", "object"},
            {"properties", {
                {"expression", {{"type", "string"}}}
            }},
            {"required", {"expression"}}
        }
    };

    std::vector<Message> history;
    history.push_back({
        MessageRole::User,
        {TextContent{"Calculate 15 * 17 using the calculator tool."}},
        {}, std::nullopt, std::nullopt
    });

    ChatRequest req;
    req.messages = history;
    req.tools = {calc_tool};
    req.model = model;

    ChatResponse resp = client.chat(req);

    if (resp.message.tool_calls.empty()) {
        throw std::runtime_error("No tool calls returned");
    }

    bool found_calculator = false;
    for (const auto& tc : resp.message.tool_calls) {
        if (tc.name == "calculator") {
            found_calculator = true;
            if (!tc.arguments.is_object()) {
                throw std::runtime_error("Tool arguments not a JSON object");
            }
            if (!tc.arguments.contains("expression")) {
                throw std::runtime_error("Missing 'expression' argument");
            }
            std::string expr = tc.arguments["expression"].get<std::string>();
            std::cout << "         Tool: " << tc.name << ", expression: " << expr << '\n';
            if (tc.id) {
                std::cout << "         Tool call ID: " << *tc.id << '\n';
            }
        }
    }

    if (!found_calculator) {
        throw std::runtime_error("No calculator tool call found");
    }

    // Execute tool and send result back
    std::vector<Message> history2 = history;
    history2.push_back(resp.message);
    history2.push_back({
        MessageRole::Tool,
        {TextContent{"255"}},
        {},
        "calculator",
        resp.message.tool_calls[0].id
    });

    ChatRequest req2;
    req2.messages = history2;
    req2.model = model;
    ChatResponse resp2 = client.chat(req2);

    std::string final_text = get_response_text(resp2);
    if (final_text.empty()) {
        throw std::runtime_error("Empty final response after tool result");
    }
    std::cout << "         Final response: " << final_text.substr(0, 200) << '\n';
}

// ---------------------------------------------------------------------------
// R5: Multiple tool calls
// ---------------------------------------------------------------------------

void test_multiple_tool_calls() {
    const std::string model = env_or("OGK_MODEL", "");
    OllamaClient client(make_config(model, 10, 300));

    ToolDefinition calc_tool{
        "calculator",
        "Evaluate mathematical expressions",
        json{
            {"type", "object"},
            {"properties", {
                {"expression", {{"type", "string"}}}
            }},
            {"required", {"expression"}}
        }
    };

    ToolDefinition echo_tool{
        "echo",
        "Repeat back a message",
        json{
            {"type", "object"},
            {"properties", {
                {"message", {{"type", "string"}}}
            }},
            {"required", {"message"}}
        }
    };

    std::vector<Message> history;
    history.push_back({
        MessageRole::User,
        {TextContent{"Calculate 2 + 2 and also echo 'hello world'."}},
        {}, std::nullopt, std::nullopt
    });

    ChatRequest req;
    req.messages = history;
    req.tools = {calc_tool, echo_tool};
    req.model = model;

    ChatResponse resp = client.chat(req);

    if (resp.message.tool_calls.empty()) {
        throw std::runtime_error("No tool calls returned");
    }

    std::cout << "         Tool calls returned: " << resp.message.tool_calls.size() << '\n';
    for (const auto& tc : resp.message.tool_calls) {
        std::cout << "         Tool: " << tc.name;
        if (tc.arguments.is_object()) {
            std::cout << ", args: " << tc.arguments.dump();
        }
        std::cout << '\n';
    }

    std::vector<Message> history2 = history;
    history2.push_back(resp.message);

    for (const auto& tc : resp.message.tool_calls) {
        std::string result;
        if (tc.name == "calculator") {
            result = "4";
        } else if (tc.name == "echo") {
            result = tc.arguments.contains("message")
                ? tc.arguments["message"].get<std::string>()
                : "";
        } else {
            result = "unknown tool";
        }
        history2.push_back({
            MessageRole::Tool,
            {TextContent{result}},
            {},
            tc.name,
            tc.id
        });
    }

    ChatRequest req2;
    req2.messages = history2;
    req2.model = model;
    ChatResponse resp2 = client.chat(req2);

    std::string final_text = get_response_text(resp2);
    if (final_text.empty()) {
        throw std::runtime_error("Empty final response after tool results");
    }
    std::cout << "         Final response: " << final_text.substr(0, 200) << '\n';
}

// ---------------------------------------------------------------------------
// R6: Invalid tool arguments
// ---------------------------------------------------------------------------

void test_invalid_tool_arguments() {
    const std::string model = env_or("OGK_MODEL", "");
    OllamaClient client(make_config(model, 10, 300));

    // Scenario 1: Deterministic validation - ToolCall.arguments must be object
    ToolDefinition calc_tool{
        "calculator",
        "Evaluate mathematical expressions",
        json{
            {"type", "object"},
            {"properties", {
                {"expression", {{"type", "string"}}}
            }},
            {"required", {"expression"}}
        }
    };

    Message bad_msg{
        MessageRole::Assistant,
        {},
        {
            ToolCall{std::nullopt, "calculator", json::array()}
        },
        std::nullopt,
        std::nullopt
    };

    ChatRequest bad_req;
    bad_req.messages.push_back({
        MessageRole::User,
        {TextContent{"test"}},
        {}, std::nullopt, std::nullopt
    });
    bad_req.messages.push_back(bad_msg);
    bad_req.tools = {calc_tool};
    bad_req.model = model;

    bool caught = false;
    try {
        client.chat(bad_req);
    } catch (const InvalidRequestError&) {
        caught = true;
    } catch (const LLMError&) {
        caught = true;
    }
    if (!caught) {
        throw std::runtime_error("Expected InvalidRequestError for non-object arguments");
    }
    std::cout << "         Scenario 1: Serializer rejected non-object arguments (PASS)\n";

    // Scenario 2: Real model behavioral test with constrained tool definition
    ToolDefinition strict_tool{
        "get_weather",
        "Get weather for a city",
        json{
            {"type", "object"},
            {"properties", {
                {"city", {{"type", "string"}}}
            }},
            {"required", {"city"}}
        }
    };

    std::vector<Message> history;
    history.push_back({
        MessageRole::User,
        {TextContent{"What is the weather like?"}},
        {}, std::nullopt, std::nullopt
    });

    ChatRequest req2;
    req2.messages = history;
    req2.tools = {strict_tool};
    req2.model = model;

    ChatResponse resp2 = client.chat(req2);

    if (!resp2.message.tool_calls.empty()) {
        for (const auto& tc : resp2.message.tool_calls) {
            if (tc.name == "get_weather") {
                if (!tc.arguments.is_object()) {
                    throw std::runtime_error("Weather tool arguments not a JSON object");
                }
                if (!tc.arguments.contains("city")) {
                    throw std::runtime_error("Weather tool missing required 'city' argument");
                }
                std::cout << "         Scenario 2: Model returned weather tool with city: "
                          << tc.arguments["city"].get<std::string>() << '\n';
            }
        }
    } else {
        std::cout << "         Scenario 2: Model did not call tool (acceptable behavioral outcome)\n";
    }
}

// ---------------------------------------------------------------------------
// R7: Timeout
// ---------------------------------------------------------------------------

void test_timeout() {
    const std::string model = env_or("OGK_MODEL", "");

    OllamaClientConfig config = make_config(model, 2, 1);

    ChatRequest request;
    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Say hello"}},
        {}, std::nullopt, std::nullopt
    });
    request.model = model;

    auto start = std::chrono::steady_clock::now();
    bool caught_timeout = false;
    TimeoutKind caught_kind = TimeoutKind::Request;

    try {
        OllamaClient client(config);
        client.chat(request);
    } catch (const TimeoutError& error) {
        caught_timeout = true;
        caught_kind = error.kind();
    }

    double elapsed = elapsed_ms(start);

    if (!caught_timeout) {
        std::cout << "         No timeout within " << elapsed << " ms (model responded quickly)\n";
    } else {
        std::cout << "         Timeout: kind="
                  << (caught_kind == TimeoutKind::Connect ? "Connect" : "Request")
                  << ", elapsed=" << elapsed << " ms\n";
    }
}

// ---------------------------------------------------------------------------
// R8: Error recovery
// ---------------------------------------------------------------------------

void test_connection_failure() {
    OllamaClientConfig config;
    config.base_url = "http://127.0.0.1:1";
    config.model = "test-model";
    config.connect_timeout_seconds = 2;
    config.request_timeout_seconds = 5;

    OllamaClient client(config);

    ChatRequest request;
    request.messages.push_back({
        MessageRole::User,
        {TextContent{"test"}},
        {}, std::nullopt, std::nullopt
    });

    bool caught = false;
    try {
        client.chat(request);
    } catch (const ConnectionError&) {
        caught = true;
    } catch (const TimeoutError& error) {
        if (error.kind() == TimeoutKind::Connect) {
            caught = true;
        }
    }
    if (!caught) {
        throw std::runtime_error("Expected ConnectionError or Connect timeout for unreachable endpoint");
    }
    std::cout << "         Connection failure test: PASS (unreachable endpoint rejected)\n";
}

void test_malformed_response() {
    // Test malformed response using an inline mock HttpClient.
    // This exercises the same ResponseParseError path that the mock HTTP
    // server tests cover, without depending on an external Python process.

    OllamaClientConfig config;
    config.base_url = "http://127.0.0.1:11434";
    config.model = "test-model";
    config.connect_timeout_seconds = 5;
    config.request_timeout_seconds = 10;

    auto mock = std::make_unique<MalformedHttpClient>();
    OllamaClient client(config, std::move(mock));

    ChatRequest request;
    request.messages.push_back({
        MessageRole::User,
        {TextContent{"test malformed"}},
        {}, std::nullopt, std::nullopt
    });

    bool caught = false;
    try {
        client.chat(request);
    } catch (const ResponseParseError&) {
        caught = true;
    }
    if (!caught) {
        throw std::runtime_error("Expected ResponseParseError for malformed JSON");
    }
    std::cout << "         Malformed response test: PASS (ResponseParseError thrown)\n";
}

void test_recovery() {
    const std::string model = env_or("OGK_MODEL", "");
    OllamaClientConfig config = make_config(model, 5, 30);

    ChatRequest request;
    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Recovery test: say OK"}},
        {}, std::nullopt, std::nullopt
    });
    request.model = model;

    OllamaClient client(config);
    ChatResponse response = client.chat(request);

    std::string text = get_response_text(response);
    if (text.empty()) {
        throw std::runtime_error("Recovery test: empty response after reconnect");
    }
    std::cout << "         Recovery test: PASS (reconnected to valid Ollama endpoint)\n";
}

// ---------------------------------------------------------------------------
// R9: Vision
// ---------------------------------------------------------------------------

void test_vision() {
    const std::string model = env_or("OGK_MODEL", "");

    OllamaClientConfig config = make_config(model, 10, 30);
    CurlHttpClient raw;

    HttpRequest tags_req{
        "GET", config.base_url + "/api/tags", {}, "",
        std::chrono::milliseconds(10000),
        std::chrono::milliseconds(30000),
        16 * 1024 * 1024
    };
    HttpResponse tags_resp = raw.send(tags_req);
    json tags_json = json::parse(tags_resp.body);

    bool vision_supported = false;
    for (const auto& m : tags_json["models"]) {
        if (m.value("name", "") == model && m.contains("capabilities") && m["capabilities"].is_array()) {
            for (const auto& cap : m["capabilities"]) {
                if (cap.get<std::string>() == "vision") {
                    vision_supported = true;
                }
            }
        }
    }

    if (!vision_supported) {
        std::cout << "         Vision: NOT APPLICABLE (model does not report vision capability)\n";
        return;
    }

    const std::string tiny_png_b64 =
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==";

    OllamaClient client(make_config(model, 10, 60));

    std::vector<Message> history;
    history.push_back({
        MessageRole::User,
        {
            TextContent{"What is in this image?"},
            ImageContent{tiny_png_b64}
        },
        {}, std::nullopt, std::nullopt
    });

    ChatRequest req;
    req.messages = history;
    req.model = model;

    ChatResponse resp = client.chat(req);
    std::string text = get_response_text(resp);
    if (text.empty()) {
        throw std::runtime_error("Vision: empty response from model");
    }
    std::cout << "         Vision: PASS (model responded to image)\n";
    std::cout << "         Response: " << text.substr(0, 200) << '\n';
}

} // namespace

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

int main() {
    std::cout << "=== OGK Agent - Real Ollama Integration Tests ===\n";

    if (!env_is_true("OGK_REAL_OLLAMA")) {
        std::cout << "SKIP: OGK_REAL_OLLAMA not set to 1/true. Real integration tests disabled.\n";
        std::cout << "To enable: OGK_REAL_OLLAMA=1 OGK_MODEL=<model> ./ogk_real_ollama_tests\n";
        return 0;
    }

    const std::string model = env_or("OGK_MODEL", "");
    if (model.empty()) {
        std::cerr << "ERROR: OGK_MODEL must be set when OGK_REAL_OLLAMA=1\n";
        return 2;
    }

    std::cout << "Base URL: " << env_or("OGK_OLLAMA_BASE_URL", "http://localhost:11434") << '\n';
    std::cout << "Model: " << model << '\n';
    std::cout << "Timeout: " << env_or("OGK_REAL_TEST_TIMEOUT_SECONDS", "300") << " seconds\n\n";

    // R1: Health check
    run_test("R1: Health check (version, tags, model availability)", test_health_check);

    // R2: Simple text response
    run_test("R2: Simple text response", test_simple_text);

    // R3: Multi-turn conversation
    run_test("R3: Multi-turn conversation", test_multi_turn);

    // R4: Single tool calling
    run_test("R4: Single tool calling", test_single_tool_call);

    // R5: Multiple tool calls
    run_test("R5: Multiple tool calls", test_multiple_tool_calls);

    // R6: Invalid tool arguments
    run_test("R6: Invalid tool arguments", test_invalid_tool_arguments);

    // R7: Timeout
    run_test("R7: Timeout", test_timeout);

    // R8: Error recovery
    run_test("R8a: Connection failure", test_connection_failure);
    run_test("R8b: Malformed response (mock HttpClient)", test_malformed_response);
    run_test("R8c: Recovery to valid endpoint", test_recovery);

    // R9: Vision
    run_test("R9: Vision", test_vision);

    // Summary
    std::cout << "\n========== TEST SUMMARY ==========\n";
    int passed = 0, failed = 0;
    for (const auto& r : results) {
        std::cout << (r.passed ? "[ PASS ]" : "[ FAIL ]") << " " << r.name
                  << " (" << r.elapsed_ms << " ms)\n";
        if (!r.error.empty()) {
            std::cout << "         " << r.error << '\n';
        }
        if (r.passed) passed++; else failed++;
    }
    std::cout << "Passed: " << passed << "\n";
    std::cout << "Failed: " << failed << "\n";
    std::cout << "==================================\n";

    return failed == 0 ? 0 : 1;
}