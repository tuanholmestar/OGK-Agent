// Real Ollama integration tests (opt-in).
// Controlled by environment variable OGK_REAL_OLLAMA=1.
// Exit codes:
//   0  - all executed tests passed
//   1  - at least one executed test failed
//   2  - configuration error (OGK_REAL_OLLAMA=1 but OGK_MODEL missing)
//   77 - real tests intentionally disabled (OGK_REAL_OLLAMA not set)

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
#include <vector>
#include <optional>

using namespace ogk::llm;
using namespace ogk::infrastructure;
using json = nlohmann::json;

namespace {

static constexpr int EXIT_SKIP = 77;

enum class TestStatus {
    PASS,
    FAIL,
    BLOCKED
};

struct BlockedTest : public std::runtime_error {
    explicit BlockedTest(const std::string& what)
        : std::runtime_error(what) {}
};

const char* status_to_string(TestStatus status) {
    switch (status) {
        case TestStatus::PASS:   return "PASS";
        case TestStatus::FAIL:   return "FAIL";
        case TestStatus::BLOCKED:return "BLOCKED";
    }
    return "UNKNOWN";
}

struct TestResult {
    std::string name;
    TestStatus status;
    std::string error;
    double elapsed_ms;
    std::string classification; // "REAL OLLAMA", "MOCK", "HTTP MOCK SERVER"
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

void run_test(const std::string& name, const std::function<void()>& fn,
              const std::string& classification) {
    TestResult r;
    r.name = name;
    r.status = TestStatus::FAIL;
    r.elapsed_ms = 0.0;
    r.classification = classification;

    auto start = std::chrono::steady_clock::now();
    try {
        fn();
        r.status = TestStatus::PASS;
        std::cout << "[       OK ] " << name << " [" << classification << "]\n";
    } catch (const BlockedTest& error) {
        r.status = TestStatus::BLOCKED;
        r.error = error.what();
        std::cout << "[  BLOCKED ] " << name << " [" << classification << "]\n";
        std::cout << "             " << r.error << '\n';
    } catch (const std::exception& error) {
        r.status = TestStatus::FAIL;
        r.error = error.what();
        std::cout << "[  FAILED  ] " << name << " [" << classification << "]\n";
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
// Inline mock HttpClient for R8b (HTTP mock malformed-response test)
// This is NOT real Ollama behavior -- it exercises the OllamaClient parser
// against a controlled malformed response.
// ---------------------------------------------------------------------------

class MalformedHttpClient : public HttpClient {
public:
    HttpResponse send(const HttpRequest&) override {
        return {200, {}, "{ invalid json"};
    }
};

// ---------------------------------------------------------------------------
// CountingHttpClient for R6 deterministic validation.
// Tracks how many times send() is invoked to assert zero HTTP traffic
// when the serializer rejects a request before sending.
// ---------------------------------------------------------------------------

class CountingHttpClient : public HttpClient {
public:
    int send_count = 0;
    std::string last_url;
    std::string last_method;

    HttpResponse send(const HttpRequest& request) override {
        ++send_count;
        last_url = request.url;
        last_method = request.method;
        return {200, {}, "{\"message\":{\"role\":\"assistant\",\"content\":\"ok\"}}"};
    }
};

// ---------------------------------------------------------------------------
// R1: Health check
// Mandatory: reachable server, version, tags, target model availability
// Optional: /api/show metadata (parameter size, modelfile)
// ---------------------------------------------------------------------------

void test_health_check() {
    const std::string model = env_or("OGK_MODEL", "");
    if (model.empty()) {
        throw std::runtime_error("OGK_MODEL not set");
    }

    OllamaClientConfig config = make_config(model, 10, 30);

    // GET /api/version -- mandatory
    CurlHttpClient raw;
    HttpRequest version_req{
        "GET", config.base_url + "/api/version", {}, "",
        std::chrono::milliseconds(10000),
        std::chrono::milliseconds(30000),
        16 * 1024 * 1024
    };
    HttpResponse version_resp = raw.send(version_req);
    if (version_resp.status_code < 200 || version_resp.status_code >= 300) {
        throw std::runtime_error("MANDATORY: GET /api/version returned HTTP " +
                                 std::to_string(version_resp.status_code));
    }
    json version_json = json::parse(version_resp.body);
    std::string ollama_version = version_json.value("version", "unknown");
    std::cout << "         Ollama version: " << ollama_version << '\n';

    // GET /api/tags -- mandatory
    HttpRequest tags_req{
        "GET", config.base_url + "/api/tags", {}, "",
        std::chrono::milliseconds(10000),
        std::chrono::milliseconds(30000),
        16 * 1024 * 1024
    };
    HttpResponse tags_resp = raw.send(tags_req);
    if (tags_resp.status_code < 200 || tags_resp.status_code >= 300) {
        throw std::runtime_error("MANDATORY: GET /api/tags returned HTTP " +
                                 std::to_string(tags_resp.status_code));
    }
    json tags_json = json::parse(tags_resp.body);
    if (!tags_json.contains("models") || !tags_json["models"].is_array()) {
        throw std::runtime_error("MANDATORY: /api/tags response missing models array");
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
        throw std::runtime_error("MANDATORY: Target model '" + model +
                                 "' not found in /api/tags");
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

    // POST /api/show -- optional metadata, never fails the test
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
        if (show_json.contains("details") && show_json["details"].is_object()) {
            auto& det = show_json["details"];
            std::cout << "         [OPTIONAL] Parameter size: "
                      << det.value("parameter_size", "unknown") << '\n';
        }
        if (show_json.contains("modelfile")) {
            std::string modelfile = show_json["modelfile"].get<std::string>();
            std::cout << "         [OPTIONAL] Modelfile preview: "
                      << modelfile.substr(0, 200) << '\n';
        }
    } else {
        std::cout << "         [OPTIONAL] POST /api/show returned HTTP "
                  << show_resp.status_code << " (metadata unavailable, non-fatal)\n";
    }
}

// ---------------------------------------------------------------------------
// R2: Simple text response -- REAL OLLAMA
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
// R3: Multi-turn conversation -- REAL OLLAMA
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
// R4: Single tool calling -- REAL OLLAMA
// Verify calculator tool call, validate arguments, execute tool,
// verify final response reflects correct result (255).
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
                throw std::runtime_error("Calculator tool arguments not a JSON object");
            }
            if (!tc.arguments.contains("expression")) {
                throw std::runtime_error("Calculator tool missing 'expression' argument");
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

    // Execute the tool locally (15 * 17 = 255) and send result back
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

    // Verify final response reflects the correct calculation result
    if (final_text.find("255") == std::string::npos) {
        throw std::runtime_error("Final response does not reflect correct result 255. Response: " + final_text);
    }

    std::cout << "         Final response: " << final_text.substr(0, 200) << '\n';
}

// ---------------------------------------------------------------------------
// R5: Multiple tool calls -- REAL OLLAMA
// Require both calculator and echo tool calls, validate each tool's arguments,
// execute both tools, verify final response uses their results.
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

    bool found_calculator = false;
    bool found_echo = false;

    for (const auto& tc : resp.message.tool_calls) {
        if (tc.name == "calculator") {
            found_calculator = true;
            if (!tc.arguments.is_object()) {
                throw std::runtime_error("Calculator tool arguments not a JSON object");
            }
            if (!tc.arguments.contains("expression")) {
                throw std::runtime_error("Calculator tool missing 'expression' argument");
            }
            std::string expr = tc.arguments["expression"].get<std::string>();
            std::cout << "         Tool: calculator, expression: " << expr << '\n';
        } else if (tc.name == "echo") {
            found_echo = true;
            if (!tc.arguments.is_object()) {
                throw std::runtime_error("Echo tool arguments not a JSON object");
            }
            if (!tc.arguments.contains("message")) {
                throw std::runtime_error("Echo tool missing 'message' argument");
            }
            std::string msg = tc.arguments["message"].get<std::string>();
            std::cout << "         Tool: echo, message: " << msg << '\n';
        }
    }

    if (!found_calculator) {
        throw std::runtime_error("No calculator tool call found");
    }
    if (!found_echo) {
        throw std::runtime_error("No echo tool call found");
    }

    // Execute both tools locally and send results back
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

    // Verify final response references results from both tools
    if (final_text.find("4") == std::string::npos) {
        throw std::runtime_error("Final response does not reference calculator result 4. Response: " + final_text);
    }
    if (final_text.find("hello world") == std::string::npos &&
        final_text.find("hello") == std::string::npos) {
        throw std::runtime_error("Final response does not reference echo result. Response: " + final_text);
    }

    std::cout << "         Final response: " << final_text.substr(0, 200) << '\n';
}

// ---------------------------------------------------------------------------
// R6: Invalid tool arguments -- REAL OLLAMA + deterministic validation
// Scenario 1: Deterministic serializer validation (unit/mock level) --
//   non-object ToolCall.arguments must be rejected before HTTP send.
// Scenario 2: Real model behavioral test with constrained tool definition.
//   Model declining to call a tool is NOT proof of invalid-argument testing.
// ---------------------------------------------------------------------------

void test_invalid_tool_arguments() {
    const std::string model = env_or("OGK_MODEL", "");

    // Scenario 1: Deterministic validation -- serializer rejects non-object
    // ToolCall.arguments before any HTTP request is made.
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

    // Use a counting HttpClient to assert zero HTTP requests are sent
    // when the serializer rejects non-object ToolCall.arguments.
    auto counting = std::make_unique<CountingHttpClient>();
    CountingHttpClient* counting_ptr = counting.get();
    OllamaClient validating_client(make_config(model, 10, 300), std::move(counting));

    bool serializer_rejected = false;
    try {
        validating_client.chat(bad_req);
    } catch (const InvalidRequestError&) {
        serializer_rejected = true;
    }
    if (!serializer_rejected) {
        throw std::runtime_error("Deterministic validation FAILED: serializer did not reject non-object arguments");
    }
    if (counting_ptr->send_count != 0) {
        throw std::runtime_error(
            "Deterministic validation FAILED: HTTP request was sent (" +
            std::to_string(counting_ptr->send_count) + " send(s)) despite serializer rejection");
    }
    std::cout << "         Scenario 1 (deterministic validation): "
              << "Serializer rejected non-object ToolCall.arguments before HTTP send "
              << "(send_count=" << counting_ptr->send_count << ")\n";

    // Scenario 2: Real model behavioral test with constrained tool definition.
    // A model declining to call the tool is an acceptable behavioral outcome
    // and is NOT treated as proof of invalid-argument handling.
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

    // Scenario 2: separate OllamaClient using the real HTTP implementation
    // (not the CountingHttpClient from Scenario 1).
    OllamaClient scenario2_client(make_config(model, 10, 300));

    ChatResponse resp2 = scenario2_client.chat(req2);

    if (!resp2.message.tool_calls.empty()) {
        bool validated_any = false;
        for (const auto& tc : resp2.message.tool_calls) {
            if (tc.name == "get_weather") {
                validated_any = true;
                if (!tc.arguments.is_object()) {
                    throw std::runtime_error("Real model returned weather tool with non-object arguments");
                }
                if (!tc.arguments.contains("city")) {
                    throw std::runtime_error("Real model returned weather tool missing required 'city' argument");
                }
                std::cout << "         Scenario 2 (real model behavioral): "
                          << "Model returned get_weather with city="
                          << tc.arguments["city"].get<std::string>() << '\n';
            }
        }
        if (!validated_any) {
            std::cout << "         Scenario 2 (real model behavioral): "
                      << "Model returned tool calls but none for get_weather\n";
        }
    } else {
        std::cout << "         Scenario 2 (real model behavioral): "
                  << "Model declined to call get_weather (acceptable behavioral outcome, "
                  << "not treated as invalid-argument proof)\n";
    }
}

// ---------------------------------------------------------------------------
// R7: Timeout -- REAL OLLAMA
// A fast model response must NOT count as a timeout PASS. The test asserts
// the expected timeout kind when a timeout occurs. If the real endpoint
// cannot reliably reproduce a timeout (model responds within the short
// window), the test reports the limitation explicitly rather than passing.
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
        // Model responded quickly -- cannot deterministically verify timeout
        // behavior against this endpoint. Report limitation, do not pass.
        throw BlockedTest(
            "Timeout test inconclusive: model responded within " +
            std::to_string(static_cast<int>(elapsed)) +
            " ms (1-second request timeout). Cannot deterministically verify "
            "timeout classification against this real endpoint. Report as "
            "BLOCKED: endpoint too fast to reproduce timeout."
        );
    }

    // R7 verifies request timeout specifically. Only TimeoutKind::Request
    // counts as PASS. An unexpected kind (e.g. Connect) is a functional
    // failure, not a PASS.
    if (caught_kind != TimeoutKind::Request) {
        throw std::runtime_error(
            "Timeout test FAILED: unexpected timeout kind. Expected "
            "TimeoutKind::Request (1-second request timeout) but got "
            + std::string(caught_kind == TimeoutKind::Connect ? "Connect" : "unknown")
            + ". R7 is designed to verify request timeout against a slow "
            "model response, not connection-level timeout."
        );
    }

    std::cout << "         Timeout verified: kind="
              << (caught_kind == TimeoutKind::Connect ? "Connect" : "Request")
              << ", elapsed=" << elapsed << " ms\n";
}

// ---------------------------------------------------------------------------
// R8: Error recovery
// R8a: REAL HTTP TRANSPORT FAILURE (unreachable endpoint, NOT real Ollama)
// R8b: HTTP MOCK malformed-response (inline mock HttpClient, NOT real Ollama)
// R8c: REAL OLLAMA recovery (reconnect to valid endpoint)
// ---------------------------------------------------------------------------

void test_connection_failure() {
    // R8a: REAL HTTP TRANSPORT FAILURE -- connection failure to controlled unreachable endpoint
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
    std::cout << "         R8a (REAL HTTP TRANSPORT FAILURE): PASS\n";
}

void test_malformed_response() {
    // R8b: HTTP MOCK -- malformed response via inline mock HttpClient.
    // This is NOT real Ollama behavior. It exercises the OllamaClient parser
    // against a controlled malformed response to verify ResponseParseError.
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
    std::cout << "         R8b (HTTP MOCK malformed response): PASS\n";
}

void test_recovery() {
    // R8c: REAL OLLAMA -- recovery by reconnecting to a valid Ollama endpoint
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
    std::cout << "         R8c (REAL OLLAMA recovery): PASS\n";
}

// ---------------------------------------------------------------------------
// R9: Vision -- REAL OLLAMA (conditional on model capability)
// Only runs if model reports "vision" capability in /api/tags.
// A 1x1 pixel test image verifies base64 serialization reaches the model,
// but does NOT prove meaningful visual understanding.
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
        std::cout << "         R9 (REAL OLLAMA vision): NOT APPLICABLE "
                  << "(model does not report vision capability)\n";
        return;
    }

    // 1x1 pixel PNG (base64) -- verifies base64 serialization reaches model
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
    std::cout << "         R9 (REAL OLLAMA vision): PASS (model responded to image)\n";
    std::cout << "         Response: " << text.substr(0, 200) << '\n';
    std::cout << "         NOTE: 1x1 test image verifies base64 serialization only;\n";
    std::cout << "         does not prove meaningful visual understanding.\n";
}

} // namespace

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

int main() {
    std::cout << "=== OGK Agent - Real Ollama Integration Tests ===\n";

    if (!env_is_true("OGK_REAL_OLLAMA")) {
        std::cout << "SKIP: OGK_REAL_OLLAMA not set to 1/true. Real integration tests disabled.\n";
        std::cout << "Exit code " << EXIT_SKIP << " (CTest SKIP_RETURN_CODE 77).\n";
        std::cout << "To enable: OGK_REAL_OLLAMA=1 OGK_MODEL=<model> ./ogk_real_ollama_tests\n";
        return EXIT_SKIP;
    }

    const std::string model = env_or("OGK_MODEL", "");
    if (model.empty()) {
        std::cerr << "ERROR: OGK_MODEL must be set when OGK_REAL_OLLAMA=1\n";
        return 2;
    }

    std::cout << "Base URL: " << env_or("OGK_OLLAMA_BASE_URL", "http://localhost:11434") << '\n';
    std::cout << "Model: " << model << '\n';
    std::cout << "Timeout: " << env_or("OGK_REAL_TEST_TIMEOUT_SECONDS", "300") << " seconds\n\n";

    // R1: Health check -- REAL OLLAMA
    run_test("R1: Health check (version, tags, model availability)", test_health_check, "REAL OLLAMA");

    // R2: Simple text response -- REAL OLLAMA
    run_test("R2: Simple text response", test_simple_text, "REAL OLLAMA");

    // R3: Multi-turn conversation -- REAL OLLAMA
    run_test("R3: Multi-turn conversation", test_multi_turn, "REAL OLLAMA");

    // R4: Single tool calling -- REAL OLLAMA
    run_test("R4: Single tool calling", test_single_tool_call, "REAL OLLAMA");

    // R5: Multiple tool calls -- REAL OLLAMA
    run_test("R5: Multiple tool calls", test_multiple_tool_calls, "REAL OLLAMA");

    // R6: Invalid tool arguments -- REAL OLLAMA + deterministic validation
    run_test("R6: Invalid tool arguments", test_invalid_tool_arguments, "REAL OLLAMA + deterministic");

    // R7: Timeout -- REAL OLLAMA (may report BLOCKED if endpoint too fast)
    run_test("R7: Timeout", test_timeout, "REAL OLLAMA");

    // R8a: Connection failure -- REAL HTTP TRANSPORT FAILURE (unreachable endpoint, NOT real Ollama)
    run_test("R8a: Connection failure", test_connection_failure, "REAL HTTP TRANSPORT FAILURE");

    // R8b: Malformed response -- HTTP MOCK (not real Ollama)
    run_test("R8b: Malformed response", test_malformed_response, "HTTP MOCK");

    // R8c: Recovery to valid endpoint -- REAL OLLAMA
    run_test("R8c: Recovery to valid endpoint", test_recovery, "REAL OLLAMA");

    // R9: Vision -- REAL OLLAMA (conditional)
    run_test("R9: Vision", test_vision, "REAL OLLAMA");

    // Summary
    std::cout << "\n========== TEST SUMMARY ==========\n";
    int passed = 0, failed = 0, blocked = 0;
    for (const auto& r : results) {
        std::cout << "[" << status_to_string(r.status) << "] " << r.name
                  << " [" << r.classification << "] (" << r.elapsed_ms << " ms)\n";
        if (!r.error.empty()) {
            std::cout << "         " << r.error << '\n';
        }
        switch (r.status) {
            case TestStatus::PASS:   ++passed; break;
            case TestStatus::FAIL:   ++failed; break;
            case TestStatus::BLOCKED:++blocked; break;
        }
    }
    std::cout << "Passed: " << passed << "\n";
    std::cout << "Failed: " << failed << "\n";
    std::cout << "Blocked: " << blocked << "\n";
    std::cout << "==================================\n";

    return failed == 0 ? 0 : 1;
}