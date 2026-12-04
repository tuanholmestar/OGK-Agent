
#include <ogk/infrastructure/curl_http_client.hpp>
#include <ogk/llm/ollama_client.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/message.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>


using namespace ogk::llm;
using namespace ogk::infrastructure;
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


void run_test(
    const std::string& name,
    const std::function<void()>& test
)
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


OllamaClientConfig create_config(const std::string& model)
{
    OllamaClientConfig config;

   const char* base_url = std::getenv("OGK_TEST_BASE_URL");

config.base_url = base_url
    ? base_url
    : "http://127.0.0.1:8000";
    config.model = model;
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

HttpRequest create_http_request(
    const json& body,
    std::size_t response_limit_bytes = 16 * 1024 * 1024,
    std::chrono::milliseconds request_timeout =
        std::chrono::milliseconds(5000)
)
{
    const char* base_url = std::getenv("OGK_TEST_BASE_URL");

    return {
        "POST",
        std::string(
            base_url ? base_url : "http://127.0.0.1:8000"
        ) + "/api/chat",
        {{"Content-Type", "application/json"}},
        body.dump(),
        std::chrono::milliseconds(2000),
        request_timeout,
        response_limit_bytes
    };
}

void check_http_error(
    const HttpRequest& request,
    HttpErrorKind expected_kind
)
{
    CurlHttpClient client;
    bool caught_error = false;

    try {
        (void)client.send(request);
    }
    catch (const HttpClientError& error) {
        caught_error = true;
        check(
            error.kind() == expected_kind,
            "Unexpected HttpClientError kind"
        );
    }

    check(caught_error, "Expected HttpClientError");
}


// Test 1: Happy path.
void test_happy_path()
{
    OllamaClient client(create_config("mock-model"));

    ChatRequest request;

    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Hello Mock Server"}},
        {},
        std::nullopt,
        std::nullopt
    });

    const ChatResponse response = client.chat(request);

    check(
        response.message.role == MessageRole::Assistant,
        "Response role should be Assistant"
    );

    check(
        response.message.content.size() == 1,
        "Response should contain one content item"
    );

    check(
        get_response_text(response) == "Hello from Mock Ollama Server!",
        "Unexpected response content"
    );

    check(
        response.finish_reason.has_value() &&
        *response.finish_reason == "stop",
        "Finish reason should be stop"
    );

    check(
        response.usage.has_value(),
        "Usage should exist"
    );

    check(
        response.usage->input_tokens.has_value() &&
        *response.usage->input_tokens == 10,
        "Input tokens should be 10"
    );

    check(
        response.usage->output_tokens.has_value() &&
        *response.usage->output_tokens == 8,
        "Output tokens should be 8"
    );
}


// Test 2: Request serialization.
void test_request_serialization()
{
    OllamaClient client(create_config("mock-echo-request"));

    Message user_message{
        MessageRole::User,
        {
            TextContent{"Analyze this image"},
            ImageContent{"dGVzdF9pbWFnZV9iYXNlNjQ="}
        },
        {},
        std::nullopt,
        std::nullopt
    };

    Message assistant_message{
        MessageRole::Assistant,
        {},
        {
            ToolCall{
                std::nullopt,
                "calculator",
                json{{"expression", "1 + 1"}}
            }
        },
        std::nullopt,
        std::nullopt
    };

    ToolDefinition tool{
        "calculator",
        "Calculate mathematical expressions",
        json{
            {"type", "object"},
            {"properties", {
                {"expression", {
                    {"type", "string"}
                }}
            }},
            {"required", {"expression"}}
        }
    };

    ChatRequest request{
        {user_message, assistant_message},
        {tool},
        {}
    };

    request.options.temperature = 0.7;
    request.options.max_tokens = 128;
    request.options.num_ctx = 2048;
    request.options.top_p = 0.9;
    request.options.seed = 42;
    request.options.stop = {"END", "STOP"};

    const ChatResponse response = client.chat(request);

    const std::string response_text = get_response_text(response);

    check(
        !response_text.empty(),
        "Echo response should not be empty"
    );

    const json echoed_request = json::parse(response_text);

    check(
        echoed_request["model"] == "mock-echo-request",
        "Model should be serialized correctly"
    );

    check(
        echoed_request["stream"] == false,
        "Stream should be false"
    );

    check(
        echoed_request["messages"].size() == 2,
        "There should be two serialized messages"
    );

    check(
        echoed_request["messages"][0]["content"] == "Analyze this image",
        "User text content should be serialized correctly"
    );

    check(
        echoed_request["messages"][0]["images"][0] ==
        "dGVzdF9pbWFnZV9iYXNlNjQ=",
        "Image data should be serialized correctly"
    );

    check(
        echoed_request["messages"][1]["tool_calls"][0]
            ["function"]["name"] == "calculator",
        "Tool call name should be serialized correctly"
    );

    check(
        echoed_request["tools"][0]["function"]["name"] == "calculator",
        "Tool definition should be serialized correctly"
    );

    check(
        echoed_request["options"]["temperature"] == 0.7,
        "Temperature should be serialized correctly"
    );

    check(
        echoed_request["options"]["num_predict"] == 128,
        "Max tokens should map to num_predict"
    );

    check(
        echoed_request["options"]["num_ctx"] == 2048,
        "Context size should be serialized correctly"
    );

    check(
        echoed_request["options"]["top_p"] == 0.9,
        "Top P should be serialized correctly"
    );

    check(
        echoed_request["options"]["seed"] == 42,
        "Seed should be serialized correctly"
    );

    check(
        echoed_request["options"]["stop"].size() == 2,
        "Stop sequences should be serialized correctly"
    );
}


// Test 3: HTTP error.
void test_http_error()
{
    OllamaClient client(create_config("mock-http-error"));

    ChatRequest request;

    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Test HTTP error"}},
        {},
        std::nullopt,
        std::nullopt
    });

    bool caught_error = false;

    try {
        client.chat(request);
    }
    catch (const ApiError& error) {
        caught_error = true;

        check(
            error.status_code() == 500,
            "HTTP status code should be 500"
        );
    }

    check(
        caught_error,
        "Should throw ApiError for HTTP 500"
    );
}


// Test 4: Malformed JSON.
void test_malformed_json()
{
    OllamaClient client(create_config("mock-malformed-json"));

    ChatRequest request;

    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Test malformed JSON"}},
        {},
        std::nullopt,
        std::nullopt
    });

    bool caught_error = false;

    try {
        client.chat(request);
    }
    catch (const ResponseParseError&) {
        caught_error = true;
    }

    check(
        caught_error,
        "Should throw ResponseParseError for malformed JSON"
    );
}


// Test 5: Invalid response structure.
void test_invalid_response()
{
    OllamaClient client(create_config("mock-invalid-response"));

    ChatRequest request;

    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Test invalid response"}},
        {},
        std::nullopt,
        std::nullopt
    });

    bool caught_error = false;

    try {
        client.chat(request);
    }
    catch (const ResponseParseError&) {
        caught_error = true;
    }

    check(
        caught_error,
        "Should throw ResponseParseError for invalid response"
    );
}


// Test 6: Connection error.
void test_connection_error()
{
    OllamaClientConfig config;

    config.base_url = "http://127.0.0.1:1";
    config.model = "mock-model";
    config.connect_timeout_seconds = 2;
    config.request_timeout_seconds = 5;

    OllamaClient client(config);

    ChatRequest request;

    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Test connection error"}},
        {},
        std::nullopt,
        std::nullopt
    });

    bool caught_error = false;

    try {
        client.chat(request);
    }
    catch (const ConnectionError&) {
        caught_error = true;
    }

    check(
        caught_error,
        "Should throw ConnectionError when connection fails"
    );
}


// Test 7: Request timeout.
void test_request_timeout()
{
    auto config = create_config("mock-slow-response");

    config.connect_timeout_seconds = 2;
    config.request_timeout_seconds = 1;

    OllamaClient client(config);

    ChatRequest request;

    request.messages.push_back({
        MessageRole::User,
        {TextContent{"Test request timeout"}},
        {},
        std::nullopt,
        std::nullopt
    });

    bool caught_timeout = false;

    try {
        client.chat(request);
    }
    catch (const TimeoutError& error) {
        caught_timeout = true;

        check(
            error.kind() == TimeoutKind::Request,
            "Timeout should be classified as Request"
        );
    }

    check(
        caught_timeout,
        "Should throw TimeoutError when server responds too slowly"
    );
}

void test_curl_http_client_response()
{
    CurlHttpClient client;
    const HttpResponse response = client.send(
        create_http_request({
            {"model", "mock-model"},
            {"messages", json::array()}
        })
    );

    check(response.status_code == 200, "Expected HTTP 200 response");
    check(
        response.body.find("Hello from Mock Ollama Server!") !=
            std::string::npos,
        "Response body should be preserved"
    );

    bool found_content_type = false;
    for (const auto& [name, value] : response.headers) {
        if (name == "Content-Type" && value == "application/json") {
            found_content_type = true;
        }
    }

    check(found_content_type, "Response headers should be captured");
}

void test_curl_http_client_status_errors_are_responses()
{
    CurlHttpClient client;
    const HttpResponse response = client.send(
        create_http_request({
            {"model", "mock-http-error"},
            {"messages", json::array()}
        })
    );

    check(response.status_code == 500, "HTTP 500 should remain a response");
    check(
        response.body.find("Internal Server Error") != std::string::npos,
        "HTTP error response body should be preserved"
    );

    HttpRequest bad_json_request = create_http_request(json::object());
    bad_json_request.body = "not-json";
    const HttpResponse bad_request = client.send(bad_json_request);

    check(bad_request.status_code == 400, "HTTP 400 should remain a response");
}

void test_curl_http_client_preserves_duplicate_headers()
{
    CurlHttpClient client;
    const HttpResponse response = client.send(
        create_http_request({
            {"model", "mock-duplicate-headers"},
            {"messages", json::array()}
        })
    );

    std::vector<std::string> duplicate_values;
    for (const auto& [name, value] : response.headers) {
        if (name == "X-Duplicate") {
            duplicate_values.push_back(value);
        }
    }

    check(
        duplicate_values == std::vector<std::string>{"first", "second"},
        "Duplicate response headers should preserve order and values"
    );
}

void test_curl_http_client_does_not_follow_redirects()
{
    CurlHttpClient client;
    const HttpResponse response = client.send(
        create_http_request({
            {"model", "mock-redirect"},
            {"messages", json::array()}
        })
    );

    check(response.status_code == 302, "Redirect should not be followed");
}

void test_curl_http_client_rejects_invalid_requests()
{
    HttpRequest request = create_http_request(json::object());
    request.url = "ftp://127.0.0.1:8000/api/chat";
    check_http_error(request, HttpErrorKind::InvalidRequest);

    request = create_http_request(json::object());
    request.method.clear();
    check_http_error(request, HttpErrorKind::InvalidRequest);

    request = create_http_request(json::object());
    request.headers = {{"X-Test", "safe\r\nInjected: yes"}};
    check_http_error(request, HttpErrorKind::InvalidRequest);
}

void test_curl_http_client_enforces_response_limit()
{
    CurlHttpClient client;
    const HttpRequest oversized_response_request = create_http_request(
        {
            {"model", "mock-echo-request"},
            {"payload", std::string(8192, 'x')}
        },
        128
    );

    bool caught_error = false;
    try {
        (void)client.send(oversized_response_request);
    }
    catch (const HttpClientError& error) {
        caught_error = true;
        check(
            error.kind() == HttpErrorKind::ResponseTooLarge,
            "Oversized response should report ResponseTooLarge"
        );
    }
    check(caught_error, "Oversized response must not return success");

    const HttpRequest zero_limit_request = create_http_request(
        {
            {"model", "mock-model"},
            {"messages", json::array()}
        },
        0
    );
    check_http_error(zero_limit_request, HttpErrorKind::ResponseTooLarge);
}

void test_curl_http_client_connection_error()
{
    HttpRequest request = create_http_request(json::object());
    request.url = "http://127.0.0.1:1/api/chat";
    request.connect_timeout = std::chrono::milliseconds(500);
    request.request_timeout = std::chrono::milliseconds(1000);

    check_http_error(request, HttpErrorKind::Connection);
}

void test_curl_http_client_request_timeout()
{
    HttpRequest request = create_http_request(
        {
            {"model", "mock-slow-response"},
            {"messages", json::array()}
        },
        1024,
        std::chrono::milliseconds(250)
    );

    check_http_error(request, HttpErrorKind::RequestTimeout);
}

} // namespace


int main()
{
    run_test(
        "OllamaClient HTTP request and response",
        test_happy_path
    );

    run_test(
        "OllamaClient request serialization",
        test_request_serialization
    );

    run_test(
        "OllamaClient HTTP error",
        test_http_error
    );

    run_test(
        "OllamaClient malformed JSON",
        test_malformed_json
    );

    run_test(
        "OllamaClient invalid response",
        test_invalid_response
    );

    run_test(
        "OllamaClient connection error",
        test_connection_error
    );

    run_test(
        "CurlHttpClient response and headers",
        test_curl_http_client_response
    );

    run_test(
        "CurlHttpClient keeps HTTP error statuses",
        test_curl_http_client_status_errors_are_responses
    );

    run_test(
        "CurlHttpClient preserves duplicate headers",
        test_curl_http_client_preserves_duplicate_headers
    );

    run_test(
        "CurlHttpClient does not follow redirects",
        test_curl_http_client_does_not_follow_redirects
    );

    run_test(
        "CurlHttpClient rejects invalid requests",
        test_curl_http_client_rejects_invalid_requests
    );

    run_test(
        "CurlHttpClient enforces response limit",
        test_curl_http_client_enforces_response_limit
    );

    run_test(
        "CurlHttpClient connection error",
        test_curl_http_client_connection_error
    );

    run_test(
        "OllamaClient request timeout",
        test_request_timeout
    );

    run_test(
        "CurlHttpClient request timeout",
        test_curl_http_client_request_timeout
    );

    std::cout << "\n========== TEST SUMMARY ==========\n";
    std::cout << "Total tests: " << total_tests << '\n';
    std::cout << "Passed:      " << total_tests - failed_tests << '\n';
    std::cout << "Failed:      " << failed_tests << '\n';
    std::cout << "==================================\n";

    return failed_tests == 0 ? 0 : 1;
}

