#include <ogk/infrastructure/curl_http_client.hpp>
#include <ogk/llm/strata_client.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_definition.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>


using namespace ogk::llm;
using json = nlohmann::json;

namespace {

int total_tests = 0;
int failed_tests = 0;

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(const std::string& name, const std::function<void()>& test)
{
    ++total_tests;
    std::cout << "[ RUN      ] " << name << '\n';
    try {
        test();
        std::cout << "[       OK ] " << name << '\n';
    }
    catch (const std::exception& error) {
        ++failed_tests;
        std::cout << "[  FAILED  ] " << name << '\n';
        std::cout << "             " << error.what() << '\n';
    }
}

StrataClientConfig create_config(const std::string& model)
{
    StrataClientConfig config;
    const char* base_url = std::getenv("OGK_TEST_BASE_URL");
    config.base_url = base_url ? base_url : "http://127.0.0.1:8000";
    config.model = model;
    config.api_key_env = "OGK_TEST_API_KEY";
    config.api_key_required = false; // mock server does not require a key
    config.connect_timeout_seconds = 2;
    config.request_timeout_seconds = 5;
    return config;
}

std::string get_response_text(const ChatResponse& response)
{
    for (const auto& part : response.message.content) {
        if (const auto* text = std::get_if<TextContent>(&part)) {
            return text->text;
        }
    }
    return "";
}

Message user_message(const std::string& text)
{
    return Message{MessageRole::User, {TextContent{text}}, {}, std::nullopt, std::nullopt};
}

// Test 1: Happy path text generation + usage mapping.
void test_happy_path()
{
    StrataClient client(create_config("mock-model"));
    ChatRequest request;
    request.messages.push_back(user_message("Hello mock"));
    const ChatResponse response = client.chat(request);

    check(response.message.role == MessageRole::Assistant, "role should be Assistant");
    check(get_response_text(response) == "Hello from Mock Strata Server!", "unexpected content");
    check(response.finish_reason.has_value() && *response.finish_reason == "stop", "finish_reason should be stop");
    check(response.usage.has_value(), "usage should exist");
    check(response.usage->input_tokens.has_value() && *response.usage->input_tokens == 10, "input tokens should be 10");
    check(response.usage->output_tokens.has_value() && *response.usage->output_tokens == 8, "output tokens should be 8");
}

// Test 2: Request serialization (tools + messages) via echo model.
void test_request_serialization()
{
    StrataClient client(create_config("mock-echo-request"));
    ChatRequest request;
    request.messages.push_back(user_message("hi"));
    request.tools.push_back(ToolDefinition{
        "calculator",
        "Compute an expression",
        json::object({{"type", "object"}, {"properties", json::object()}, {"required", json::array()}})
    });
    request.options.temperature = 0.25;
    request.options.max_tokens = 64;

    const ChatResponse response = client.chat(request);
    const std::string echoed = get_response_text(response);

    json parsed = json::parse(echoed);
    check(parsed.contains("model"), "echoed request should contain model");
    check(parsed.contains("messages"), "echoed request should contain messages");
    check(parsed.contains("tools"), "echoed request should contain tools");
    check(parsed["model"] == "mock-echo-request", "model mismatch in echoed request");
    check(parsed["tools"].is_array() && parsed["tools"].size() == 1, "tools should be serialized");
    check(parsed["tools"][0]["type"] == "function", "tool type should be function");
    check(parsed["tools"][0]["function"]["name"] == "calculator", "tool name mismatch");
    // OpenAI-compatible: sampling/limit fields are top-level, not under "options".
    check(!parsed.contains("options"), "no 'options' wrapper should be emitted");
    check(parsed["temperature"] == 0.25, "temperature should be a top-level field");
    check(parsed["max_tokens"] == 64, "max_tokens should be a top-level field");
}

// Test 3: Tool call parsing (OpenAI tool_calls shape).
void test_tool_call_parsing()
{
    StrataClient client(create_config("mock-tool-call"));
    ChatRequest request;
    request.messages.push_back(user_message("what is 6*7?"));
    const ChatResponse response = client.chat(request);

    check(response.message.tool_calls.size() == 1, "expected one tool call");
    check(response.message.tool_calls[0].name == "calculator", "tool name mismatch");
    check(response.message.tool_calls[0].arguments.is_object(), "arguments should be a JSON object");
    check(response.message.tool_calls[0].arguments["expression"] == "6*7", "arguments expression mismatch");
    check(response.finish_reason.has_value() && *response.finish_reason == "tool_calls", "finish_reason should be tool_calls");
}

// Test 4: HTTP error maps to ApiError with status and body.
void test_http_error()
{
    StrataClient client(create_config("mock-http-error"));
    ChatRequest request;
    request.messages.push_back(user_message("trigger error"));
    bool caught = false;
    try {
        (void)client.chat(request);
    }
    catch (const ApiError& error) {
        caught = true;
        check(error.status_code() == 500, "status code should be 500");
    }
    catch (const std::exception&) {
        // wrong type
    }
    check(caught, "expected ApiError on HTTP 500");
}

// Test 5: Malformed JSON maps to ResponseParseError.
void test_malformed_json()
{
    StrataClient client(create_config("mock-malformed-json"));
    ChatRequest request;
    request.messages.push_back(user_message("trigger malformed"));
    bool caught = false;
    try {
        (void)client.chat(request);
    }
    catch (const ResponseParseError&) {
        caught = true;
    }
    catch (const std::exception&) {
    }
    check(caught, "expected ResponseParseError on malformed JSON");
}

// Test 6: Missing choices maps to ResponseParseError.
void test_missing_choices()
{
    StrataClient client(create_config("mock-no-choices"));
    ChatRequest request;
    request.messages.push_back(user_message("trigger no choices"));
    bool caught = false;
    try {
        (void)client.chat(request);
    }
    catch (const ResponseParseError&) {
        caught = true;
    }
    catch (const std::exception&) {
    }
    check(caught, "expected ResponseParseError when choices missing");
}

// Test 7: Usage-only model still parses content and usage.
void test_usage_mapping()
{
    StrataClient client(create_config("mock-usage-only"));
    ChatRequest request;
    request.messages.push_back(user_message("usage"));
    const ChatResponse response = client.chat(request);
    check(get_response_text(response) == "strata usage response", "unexpected content");
    check(response.usage.has_value(), "usage should exist");
    check(response.usage->input_tokens.has_value() && *response.usage->input_tokens == 3, "input tokens should be 3");
    check(response.usage->output_tokens.has_value() && *response.usage->output_tokens == 4, "output tokens should be 4");
}

// Test 8: Constructor validation.
void test_constructor_validation()
{
    bool threw = false;
    try {
        StrataClientConfig bad;
        bad.base_url = "not a url";
        bad.model = "m";
        (void)StrataClient(bad);
    }
    catch (const InvalidRequestError&) {
        threw = true;
    }
    check(threw, "expected InvalidRequestError for invalid base_url");

    threw = false;
    try {
        StrataClientConfig bad;
        bad.base_url = "http://127.0.0.1:1";
        bad.model = ""; // empty model
        (void)StrataClient(bad);
    }
    catch (const InvalidRequestError&) {
        threw = true;
    }
    check(threw, "expected InvalidRequestError for empty model");
}

// Test 9: Missing API key is enforced when required.
void test_missing_api_key()
{
    bool threw = false;
    try {
        StrataClientConfig config;
        config.base_url = "http://127.0.0.1:1";
        config.model = "m";
        config.api_key_required = true;
        config.api_key_env = "OGK_DEFINITELY_UNSET_KEY_XYZ";
        (void)StrataClient(config);
    }
    catch (const InvalidRequestError&) {
        threw = true;
    }
    check(threw, "expected InvalidRequestError when API key missing");
}

// Test: base URL with a /v1 prefix does not double the /v1 segment, and a
// trailing slash on the origin is tolerated. Uses the echo mock at
// /v1/chat/completions with path /chat/completions and base .../v1/.
void test_base_url_path_no_double_v1()
{
    StrataClientConfig config = create_config("mock-echo-request");
    const char* base = std::getenv("OGK_TEST_BASE_URL");
    std::string origin = base ? base : "http://127.0.0.1:8000";
    config.base_url = origin + "/v1/"; // trailing slash should be trimmed
    config.chat_completions_path = "/chat/completions";
    StrataClient client(config);

    ChatRequest request;
    request.messages.push_back(user_message("hi"));
    const ChatResponse response = client.chat(request);
    const std::string echoed = get_response_text(response);
    check(!echoed.empty(), "expected an echoed response through /v1 prefix");
    json parsed = json::parse(echoed);
    check(parsed["model"] == "mock-echo-request", "model mismatch through /v1 prefix");
}

// Test: empty API key string is rejected when required (no silent empty key).
void test_empty_api_key_rejected()
{
    bool threw = false;
    try {
        StrataClientConfig config;
        config.base_url = "http://127.0.0.1:1";
        config.model = "m";
        config.api_key_required = true;
        config.api_key_env = "OGK_TEST_EMPTY_KEY";
        // Set an empty value portably (MinGW provides putenv via <cstdlib>).
        ::putenv(const_cast<char*>("OGK_TEST_EMPTY_KEY="));
        (void)StrataClient(config);
    }
    catch (const InvalidRequestError&) {
        threw = true;
    }
    check(threw, "expected InvalidRequestError when API key is empty");
}

} // namespace

int main()
{
    run_test("Strata happy path + usage", test_happy_path);
    run_test("Strata request serialization", test_request_serialization);
    run_test("Strata tool call parsing", test_tool_call_parsing);
    run_test("Strata HTTP error -> ApiError", test_http_error);
    run_test("Strata malformed JSON -> ResponseParseError", test_malformed_json);
    run_test("Strata missing choices -> ResponseParseError", test_missing_choices);
    run_test("Strata usage mapping", test_usage_mapping);
    run_test("Strata constructor validation", test_constructor_validation);
    run_test("Strata missing API key", test_missing_api_key);
    run_test("Strata base URL /v1 prefix does not double /v1", test_base_url_path_no_double_v1);
    run_test("Strata empty API key rejected", test_empty_api_key_rejected);

    std::cout << "\n==============================\n";
    std::cout << "Total: " << total_tests << ", Failed: " << failed_tests << '\n';
    return failed_tests == 0 ? 0 : 1;
}