
#include "support/fake_environment.hpp"
#include "support/mock_http_client.hpp"

#include <ogk/infrastructure/http_client.hpp>
#include <ogk/llm/llm_errors.hpp>
#include <ogk/llm/ollama_client.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

using namespace ogk::llm;
using namespace ogk::infrastructure;
using namespace ogk::env;
using namespace ogk::env::testing;
using ogk::infrastructure::testing::MockHttpClient;
using namespace std;
using json = nlohmann::json;

static_assert(std::is_base_of_v<std::runtime_error, HttpClientError>);
static_assert(std::is_abstract_v<HttpClient>);
static_assert(std::has_virtual_destructor_v<HttpClient>);
static_assert(noexcept(std::declval<const HttpClientError&>().kind()));
static_assert(std::is_copy_constructible_v<OllamaClient>);


// Kiểm tra một điều kiện.
void check(bool condition, const string& message)
{
    if (!condition)
    {
        throw runtime_error(message);
    }
}


// Kiểm tra một đoạn code có ném InvalidRequestError hay không.
void check_invalid_config(
    const function<void()>& action,
    const string& message
)
{
    bool caught = false;

    try
    {
        action();
    }
    catch (const InvalidRequestError&)
    {
        caught = true;
    }

    check(caught, message);
}


void check_environment_error(
    const function<void()>& action,
    EnvironmentErrorKind expected_kind,
    const string& message
)
{
    bool caught = false;

    try
    {
        action();
    }
    catch (const EnvironmentError& error)
    {
        caught = error.kind() == expected_kind;
    }

    check(caught, message);
}


// Chạy từng test và ghi nhận kết quả.
void run_test(
    const string& name,
    const function<void()>& test,
    int& passed,
    int& failed
)
{
    try
    {
        test();
        cout << "[PASS] " << name << '\n';
        ++passed;
    }
    catch (const exception& error)
    {
        cout << "[FAIL] " << name
             << " - " << error.what() << '\n';
        ++failed;
    }
}

class FakeHttpClient final : public HttpClient {
public:
    HttpResponse send(const HttpRequest& request) override
    {
        return {
            200,
            request.headers,
            request.body
        };
    }
};

OllamaClientConfig make_test_ollama_config()
{
    OllamaClientConfig config;
    config.base_url = "http://ollama.test:11434/";
    config.model = "mock-model";
    config.connect_timeout_seconds = 2;
    config.request_timeout_seconds = 5;
    return config;
}

ChatRequest make_test_chat_request()
{
    ChatRequest request;
    request.messages.push_back({
        MessageRole::User,
        {TextContent{"hello"}},
        {},
        nullopt,
        nullopt
    });
    return request;
}

HttpResponse make_test_ollama_response()
{
    json body;
    body["message"]["role"] = "assistant";
    body["message"]["content"] = "Mock response";
    body["message"]["tool_calls"] = json::array({
        {
            {"function", {
                {"name", "calculator"},
                {"arguments", {{"expression", "1 + 1"}}}
            }}
        }
    });
    body["done_reason"] = "stop";
    body["prompt_eval_count"] = 12;
    body["eval_count"] = 4;

    return {200, {{"Content-Type", "application/json"}}, body.dump()};
}

void check_http_error_mapping(HttpErrorKind kind)
{
    auto mock = make_unique<MockHttpClient>();
    mock->enqueue_error(HttpClientError(kind, "simulated HTTP failure"));

    OllamaClient client(make_test_ollama_config(), std::move(mock));
    const ChatRequest request = make_test_chat_request();
    bool mapped_correctly = false;

    try {
        (void)client.chat(request);
    }
    catch (const InvalidRequestError& error) {
        mapped_correctly =
            kind == HttpErrorKind::InvalidRequest &&
            string(error.what()) == "simulated HTTP failure";
    }
    catch (const ConnectionError& error) {
        mapped_correctly =
            kind == HttpErrorKind::Connection &&
            string(error.what()) == "simulated HTTP failure";
    }
    catch (const TimeoutError& error) {
        const TimeoutKind expected_timeout =
            kind == HttpErrorKind::ConnectTimeout
                ? TimeoutKind::Connect
                : TimeoutKind::Request;
        mapped_correctly =
            (kind == HttpErrorKind::ConnectTimeout ||
             kind == HttpErrorKind::RequestTimeout) &&
            error.kind() == expected_timeout &&
            string(error.what()) == "simulated HTTP failure";
    }
    catch (const LLMError& error) {
        mapped_correctly =
            (kind == HttpErrorKind::Initialization ||
             kind == HttpErrorKind::ResponseTooLarge ||
             kind == HttpErrorKind::Transport) &&
            typeid(error) == typeid(LLMError) &&
            string(error.what()) == "simulated HTTP failure";
    }

    check(mapped_correctly, "HttpClientError mapped to the wrong LLM error");
}


int main()
{
    int passed = 0;
    int failed = 0;

    // Test 1: LLMError.
    run_test("LLMError message", []()
    {
        LLMError error("Test error");

        check(
            string(error.what()) == "Test error",
            "Incorrect error message"
        );
    }, passed, failed);


    // Test 2: TimeoutError - Connect.
    run_test("TimeoutError Connect", []()
    {
        TimeoutError error(
            TimeoutKind::Connect,
            "Connection timeout"
        );

        check(
            error.kind() == TimeoutKind::Connect,
            "Incorrect timeout kind"
        );

        check(
            string(error.what()) == "Connection timeout",
            "Incorrect error message"
        );
    }, passed, failed);


    // Test 3: TimeoutError - Request.
    run_test("TimeoutError Request", []()
    {
        TimeoutError error(
            TimeoutKind::Request,
            "Request timeout"
        );

        check(
            error.kind() == TimeoutKind::Request,
            "Incorrect timeout kind"
        );
    }, passed, failed);


    // Test 4: ApiError basic.
    run_test("ApiError basic", []()
    {
        ApiError error(
            500,
            "Internal Server Error",
            "Server failed"
        );

        check(
            error.status_code() == 500,
            "Incorrect status code"
        );

        check(
            error.response_body() == "Server failed",
            "Incorrect response body"
        );

        check(
            string(error.what()) == "Internal Server Error",
            "Incorrect error message"
        );
    }, passed, failed);


    // Test 5: ApiError body exactly 4096 bytes.
    run_test("ApiError body exactly 4096 bytes", []()
    {
        const string body(4096, 'A');

        ApiError error(500, "Error", body);

        check(
            error.response_body().size() == 4096,
            "Body should remain unchanged"
        );

        check(
            error.response_body() == body,
            "Body content was modified"
        );
    }, passed, failed);


    // Test 6: ApiError body exceeds 4096 bytes.
    run_test("ApiError body exceeds 4096 bytes", []()
    {
        const string body(5000, 'A');

        ApiError error(500, "Error", body);

        const string& result = error.response_body();

        check(
            result.size() == 4096,
            "Body should be truncated to 4096 bytes"
        );

        check(
            result.substr(4085) == "[truncated]",
            "Missing truncation marker"
        );

        check(
            result.substr(0, 4085) == string(4085, 'A'),
            "Incorrect body prefix"
        );
    }, passed, failed);


    // Test 7: ConnectionError.
    run_test("ConnectionError", []()
    {
        ConnectionError error("Connection failed");

        check(
            string(error.what()) == "Connection failed",
            "Incorrect error message"
        );
    }, passed, failed);


    // Test 8: ResponseParseError.
    run_test("ResponseParseError", []()
    {
        ResponseParseError error("Invalid JSON");

        check(
            string(error.what()) == "Invalid JSON",
            "Incorrect error message"
        );
    }, passed, failed);


    // Test 9: InvalidRequestError.
    run_test("InvalidRequestError", []()
    {
        InvalidRequestError error("Empty request");

        check(
            string(error.what()) == "Empty request",
            "Incorrect error message"
        );
    }, passed, failed);


    // Test 10: OllamaClient valid configuration.
    run_test("OllamaClient valid config", []()
    {
        OllamaClientConfig config;

        config.base_url = "http://127.0.0.1:8000";
        config.model = "mock-model";
        config.connect_timeout_seconds = 10;
        config.request_timeout_seconds = 30;

        check(
            config.response_limit_bytes == 16 * 1024 * 1024,
            "Default response limit should be 16 MiB"
        );

        OllamaClient client(config);
    }, passed, failed);


    // Test 11: Empty model.
    run_test("OllamaClient empty model", []()
    {
        OllamaClientConfig config;

        config.model = "";

        check_invalid_config(
            [&]()
            {
                OllamaClient client(config);
            },
            "Empty model should throw InvalidRequestError"
        );
    }, passed, failed);


    // Test 12: Invalid base URL.
    run_test("OllamaClient invalid base URL", []()
    {
        OllamaClientConfig config;

        config.model = "mock-model";
        config.base_url = "ftp://127.0.0.1:8000";

        check_invalid_config(
            [&]()
            {
                OllamaClient client(config);
            },
            "Invalid base URL should throw InvalidRequestError"
        );
    }, passed, failed);


    // Test 13: Invalid connect timeout.
    run_test("OllamaClient invalid connect timeout", []()
    {
        OllamaClientConfig config;

        config.model = "mock-model";
        config.connect_timeout_seconds = 0;

        check_invalid_config(
            [&]()
            {
                OllamaClient client(config);
            },
            "Invalid connect timeout should throw InvalidRequestError"
        );
    }, passed, failed);


    // Test 14: Invalid request timeout.
    run_test("OllamaClient invalid request timeout", []()
    {
        OllamaClientConfig config;

        config.model = "mock-model";
        config.request_timeout_seconds = -1;

        check_invalid_config(
            [&]()
            {
                OllamaClient client(config);
            },
            "Invalid request timeout should throw InvalidRequestError"
        );
    }, passed, failed);


    // Test 15: FakeEnvironment reads an existing text file.
    run_test("FakeEnvironment reads text file", []()
    {
        FakeEnvironment environment;
        environment.add_text_file("notes.txt", "hello");

        check(
            environment.read_text("notes.txt") == "hello",
            "Text file content should match"
        );
    }, passed, failed);


    // Test 16: FakeEnvironment reports a missing text file.
    run_test("FakeEnvironment missing text file", []()
    {
        FakeEnvironment environment;

        check_environment_error(
            [&]()
            {
                (void)environment.read_text("missing.txt");
            },
            EnvironmentErrorKind::NotFound,
            "Missing text file should report NotFound"
        );
    }, passed, failed);


    // Test 17: FakeEnvironment writes a new text file.
    run_test("FakeEnvironment writes new text file", []()
    {
        FakeEnvironment environment;
        environment.write_text("new.txt", "new content", false);

        check(
            environment.get_written_file("new.txt") == "new content",
            "Written text should be stored"
        );
    }, passed, failed);


    // Test 18: FakeEnvironment rejects a disallowed overwrite.
    run_test("FakeEnvironment rejects overwrite", []()
    {
        FakeEnvironment environment;
        environment.add_text_file("existing.txt", "original");

        check_environment_error(
            [&]()
            {
                environment.write_text("existing.txt", "changed", false);
            },
            EnvironmentErrorKind::ExecutionFailed,
            "overwrite=false should report ExecutionFailed"
        );

        check(
            environment.get_written_file("existing.txt") == "original",
            "Rejected overwrite should preserve the original content"
        );
    }, passed, failed);


    // Test 19: FakeEnvironment overwrites an existing text file.
    run_test("FakeEnvironment overwrites text file", []()
    {
        FakeEnvironment environment;
        environment.add_text_file("existing.txt", "original");
        environment.write_text("existing.txt", "replacement", true);

        check(
            environment.get_written_file("existing.txt") == "replacement",
            "overwrite=true should replace existing content"
        );
    }, passed, failed);


    // Test 20: FakeEnvironment reads an existing binary file.
    run_test("FakeEnvironment reads binary file", []()
    {
        FakeEnvironment environment;
        const vector<byte> expected{byte{0x00}, byte{0x41}, byte{0xFF}};
        environment.add_binary_file("image.bin", expected);

        check(
            environment.read_binary("image.bin") == expected,
            "Binary file bytes should match"
        );
    }, passed, failed);


    // Test 21: FakeEnvironment rejects a text write over binary data.
    run_test("FakeEnvironment rejects text write over binary file", []()
    {
        FakeEnvironment environment;
        const vector<byte> original{byte{0x41}};
        environment.add_binary_file("shared.dat", original);

        check_environment_error(
            [&]()
            {
                environment.write_text("shared.dat", "text", false);
            },
            EnvironmentErrorKind::ExecutionFailed,
            "overwrite=false should reject an existing binary path"
        );

        check(
            environment.read_binary("shared.dat") == original,
            "Rejected write should preserve the binary file"
        );
    }, passed, failed);


    // Test 22: FakeEnvironment replaces binary data with a text write.
    run_test("FakeEnvironment overwrites binary file with text", []()
    {
        FakeEnvironment environment;
        environment.add_binary_file("shared.dat", {byte{0x41}});
        environment.write_text("shared.dat", "text", true);

        check(
            environment.get_written_file("shared.dat") == "text",
            "Text content should replace binary data"
        );

        check_environment_error(
            [&]()
            {
                (void)environment.read_binary("shared.dat");
            },
            EnvironmentErrorKind::NotFound,
            "Overwritten binary entry should be removed"
        );
    }, passed, failed);


    // Test 23: FakeEnvironment keeps text and binary paths mutually exclusive.
    run_test("FakeEnvironment shares text and binary path namespace", []()
    {
        FakeEnvironment environment;
        const vector<byte> binary_content{byte{0x42}};
        environment.add_text_file("shared.dat", "text");
        environment.add_binary_file("shared.dat", binary_content);

        check(
            environment.read_binary("shared.dat") == binary_content,
            "Adding binary data should replace text at the same path"
        );

        check_environment_error(
            [&]()
            {
                (void)environment.read_text("shared.dat");
            },
            EnvironmentErrorKind::NotFound,
            "Adding binary data should remove the text entry"
        );

        environment.add_text_file("shared.dat", "replacement");

        check(
            environment.read_text("shared.dat") == "replacement",
            "Adding text should replace binary data at the same path"
        );

        check_environment_error(
            [&]()
            {
                (void)environment.read_binary("shared.dat");
            },
            EnvironmentErrorKind::NotFound,
            "Adding text should remove the binary entry"
        );
    }, passed, failed);


    // Test 24: FakeEnvironment reports a missing binary file.
    run_test("FakeEnvironment missing binary file", []()
    {
        FakeEnvironment environment;

        check_environment_error(
            [&]()
            {
                (void)environment.read_binary("missing.bin");
            },
            EnvironmentErrorKind::NotFound,
            "Missing binary file should report NotFound"
        );
    }, passed, failed);


    // Test 25: FakeEnvironment returns a configured process result.
    run_test("FakeEnvironment configured process result", []()
    {
        FakeEnvironment environment;
        const ProcessResult expected{
            ProcessStopReason::Signaled,
            nullopt,
            9,
            {byte{0x41}},
            {byte{0x42}},
            true
        };
        environment.set_process_result(expected);

        const ProcessResult actual = environment.run_process({
            "ignored-executable",
            {},
            chrono::milliseconds(100),
            128,
            128
        });

        check(
            actual.stop_reason == expected.stop_reason &&
                actual.exit_code == expected.exit_code &&
                actual.signal_number == expected.signal_number &&
                actual.stdout_bytes == expected.stdout_bytes &&
                actual.stderr_bytes == expected.stderr_bytes &&
                actual.truncated == expected.truncated,
            "Configured process result should be returned unchanged"
        );
    }, passed, failed);


    // Test 26: FakeEnvironment throws a configured process error.
    run_test("FakeEnvironment configured process error", []()
    {
        FakeEnvironment environment;
        environment.set_process_error(
            EnvironmentErrorKind::ResourceUnavailable,
            "Configured fake process error"
        );

        check_environment_error(
            [&]()
            {
                (void)environment.run_process({
                    "ignored-executable",
                    {},
                    chrono::milliseconds(100),
                    128,
                    128
                });
            },
            EnvironmentErrorKind::ResourceUnavailable,
            "Configured process error kind should be preserved"
        );
    }, passed, failed);


    // Test 27: FakeEnvironment requires a configured process outcome.
    run_test("FakeEnvironment requires process configuration", []()
    {
        FakeEnvironment environment;
        check_environment_error(
            [&]()
            {
                (void)environment.run_process({
                    "not-a-real-executable",
                    {},
                    chrono::milliseconds(100),
                    128,
                    128
                });
            },
            EnvironmentErrorKind::ExecutionFailed,
            "Unconfigured process should report ExecutionFailed"
        );
    }, passed, failed);


    // Test 28: HttpClientError preserves every error kind and message.
    run_test("HttpClientError kinds and messages", []()
    {
        const array<HttpErrorKind, 7> kinds{
            HttpErrorKind::InvalidRequest,
            HttpErrorKind::Initialization,
            HttpErrorKind::Connection,
            HttpErrorKind::ConnectTimeout,
            HttpErrorKind::RequestTimeout,
            HttpErrorKind::ResponseTooLarge,
            HttpErrorKind::Transport
        };

        for (const HttpErrorKind kind : kinds) {
            HttpClientError error(kind, "HTTP client failure");

            check(
                error.kind() == kind,
                "HttpClientError should preserve its kind"
            );

            check(
                string(error.what()) == "HTTP client failure",
                "HttpClientError should preserve its message"
            );
        }
    }, passed, failed);


    // Test 29: HTTP request and response models preserve their values.
    run_test("HTTP models preserve values", []()
    {
        const HttpRequest request{
            "POST",
            "https://example.test/api",
            {{"Content-Type", "application/json"}},
            "{\"prompt\":\"hello\"}",
            chrono::milliseconds(750),
            chrono::milliseconds(5000),
            16384
        };

        check(request.method == "POST", "Incorrect HTTP method");
        check(
            request.url == "https://example.test/api",
            "Incorrect request URL"
        );
        check(
            request.headers ==
                vector<pair<string, string>>{
                    {"Content-Type", "application/json"}
                },
            "Incorrect request headers"
        );
        check(
            request.body == "{\"prompt\":\"hello\"}",
            "Incorrect request body"
        );
        check(
            request.connect_timeout == chrono::milliseconds(750),
            "Incorrect connect timeout"
        );
        check(
            request.request_timeout == chrono::milliseconds(5000),
            "Incorrect request timeout"
        );
        check(
            request.response_limit_bytes == 16384,
            "Incorrect response limit"
        );

        const HttpResponse response{
            201,
            {{"Content-Type", "application/json"}},
            "{\"accepted\":true}"
        };

        check(response.status_code == 201, "Incorrect response status");
        check(
            response.headers ==
                vector<pair<string, string>>{
                    {"Content-Type", "application/json"}
                },
            "Incorrect response headers"
        );
        check(
            response.body == "{\"accepted\":true}",
            "Incorrect response body"
        );
    }, passed, failed);


    // Test 30: HttpClient can be implemented and called polymorphically.
    run_test("HttpClient fake implementation", []()
    {
        FakeHttpClient fake_client;
        HttpClient& client = fake_client;

        const HttpRequest request{
            "POST",
            "http://localhost/test",
            {{"X-Test", "value"}},
            "request body",
            chrono::milliseconds(100),
            chrono::milliseconds(500),
            1024
        };
        const HttpResponse response = client.send(request);

        check(response.status_code == 200, "Incorrect fake status");
        check(
            response.headers == request.headers,
            "Fake should return request headers"
        );
        check(
            response.body == request.body,
            "Fake should return request body"
        );
    }, passed, failed);

    run_test("MockHttpClient response FIFO", []()
    {
        MockHttpClient client;
        const HttpRequest request{
            "GET",
            "http://example.test/one",
            {},
            "",
            chrono::milliseconds(100),
            chrono::milliseconds(200),
            1024
        };
        client.enqueue_response({201, {}, "first"});
        client.enqueue_response({202, {}, "second"});

        check(
            client.send(request).body == "first",
            "First queued response should be returned first"
        );
        check(
            client.send(request).body == "second",
            "Second queued response should be returned second"
        );
    }, passed, failed);

    run_test("MockHttpClient error FIFO", []()
    {
        MockHttpClient client;
        const HttpRequest request{
            "GET",
            "http://example.test/errors",
            {},
            "",
            chrono::milliseconds(100),
            chrono::milliseconds(200),
            1024
        };
        client.enqueue_error(
            HttpClientError(HttpErrorKind::Connection, "first error")
        );
        client.enqueue_error(
            HttpClientError(HttpErrorKind::Transport, "second error")
        );

        const array<HttpErrorKind, 2> expected_kinds{
            HttpErrorKind::Connection,
            HttpErrorKind::Transport
        };
        const array<string, 2> expected_messages{
            "first error",
            "second error"
        };

        for (size_t i = 0; i < expected_kinds.size(); ++i) {
            bool caught = false;
            try {
                (void)client.send(request);
            }
            catch (const HttpClientError& error) {
                caught = error.kind() == expected_kinds[i] &&
                    string(error.what()) == expected_messages[i];
            }
            check(caught, "Queued error order should be preserved");
        }
    }, passed, failed);

    run_test("MockHttpClient preserves mixed outcome FIFO", []()
    {
        MockHttpClient client;
        const HttpRequest request{
            "POST",
            "http://example.test/mixed",
            {},
            "payload",
            chrono::milliseconds(100),
            chrono::milliseconds(200),
            1024
        };
        client.enqueue_response({200, {}, "before error"});
        client.enqueue_error(
            HttpClientError(HttpErrorKind::RequestTimeout, "middle error")
        );
        client.enqueue_response({201, {}, "after error"});

        check(
            client.send(request).body == "before error",
            "First response should precede the queued error"
        );

        bool caught_expected_error = false;
        try {
            (void)client.send(request);
        }
        catch (const HttpClientError& error) {
            caught_expected_error =
                error.kind() == HttpErrorKind::RequestTimeout &&
                string(error.what()) == "middle error";
        }
        check(caught_expected_error, "Queued error should remain in FIFO order");

        check(
            client.send(request).body == "after error",
            "Response after queued error should remain in FIFO order"
        );
    }, passed, failed);

    run_test("MockHttpClient records complete request history", []()
    {
        MockHttpClient client;
        const HttpRequest first{
            "POST",
            "https://example.test/first",
            {{"Content-Type", "application/json"}, {"X-Test", "one"}},
            "{\"value\":1}",
            chrono::milliseconds(321),
            chrono::milliseconds(654),
            4096
        };
        const HttpRequest second{
            "PUT",
            "http://example.test/second",
            {{"X-Other", "two"}},
            "second body",
            chrono::milliseconds(111),
            chrono::milliseconds(222),
            8192
        };
        client.enqueue_response({200, {}, "first"});
        client.enqueue_response({200, {}, "second"});

        (void)client.send(first);
        (void)client.send(second);

        const auto& history = client.request_history();
        check(history.size() == 2, "Both requests should be recorded");
        check(
            history[0].method == first.method &&
                history[0].url == first.url &&
                history[0].headers == first.headers &&
                history[0].body == first.body &&
                history[0].connect_timeout == first.connect_timeout &&
                history[0].request_timeout == first.request_timeout &&
                history[0].response_limit_bytes == first.response_limit_bytes,
            "First request history should preserve all fields"
        );
        check(
            history[1].method == second.method &&
                history[1].url == second.url &&
                history[1].headers == second.headers &&
                history[1].body == second.body &&
                history[1].connect_timeout == second.connect_timeout &&
                history[1].request_timeout == second.request_timeout &&
                history[1].response_limit_bytes == second.response_limit_bytes,
            "Second request history should preserve all fields"
        );
    }, passed, failed);

    run_test("MockHttpClient empty queue records request and fails", []()
    {
        MockHttpClient client;
        const HttpRequest request{
            "POST",
            "http://example.test/empty",
            {{"X-Test", "empty"}},
            "body",
            chrono::milliseconds(10),
            chrono::milliseconds(20),
            30
        };

        bool caught_expected_error = false;
        try {
            (void)client.send(request);
        }
        catch (const runtime_error& error) {
            caught_expected_error =
                string(error.what()) ==
                "MockHttpClient outcome queue is empty";
        }

        check(caught_expected_error, "Empty queue should fail explicitly");
        check(
            client.request_history().size() == 1 &&
                client.request_history().front().body == request.body,
            "Empty-queue send attempt should still be recorded"
        );
    }, passed, failed);

    run_test("OllamaClient DI rejects null dependency", []()
    {
        const OllamaClientConfig config = make_test_ollama_config();
        unique_ptr<HttpClient> null_client;

        check_invalid_config(
            [&]()
            {
                OllamaClient client(config, std::move(null_client));
            },
            "Null HttpClient dependency should throw InvalidRequestError"
        );
    }, passed, failed);

    run_test("OllamaClient maps HTTP 4xx and 5xx to ApiError", []()
    {
        const ChatRequest request = make_test_chat_request();
        const array<pair<long, string>, 2> responses{{
            {400, "bad request body"},
            {503, "service unavailable body"}
        }};

        for (const auto& [status, body] : responses) {
            auto mock = make_unique<MockHttpClient>();
            mock->enqueue_response({status, {}, body});
            OllamaClient client(make_test_ollama_config(), std::move(mock));

            bool caught_expected_error = false;
            try {
                (void)client.chat(request);
            }
            catch (const ApiError& error) {
                caught_expected_error =
                    error.status_code() == status &&
                    error.response_body() == body;
            }
            check(caught_expected_error, "Non-2xx response should become ApiError");
        }
    }, passed, failed);

    run_test("OllamaClient maps all HttpErrorKind values", []()
    {
        const array<HttpErrorKind, 7> kinds{
            HttpErrorKind::InvalidRequest,
            HttpErrorKind::Initialization,
            HttpErrorKind::Connection,
            HttpErrorKind::ConnectTimeout,
            HttpErrorKind::RequestTimeout,
            HttpErrorKind::ResponseTooLarge,
            HttpErrorKind::Transport
        };

        for (const HttpErrorKind kind : kinds) {
            check_http_error_mapping(kind);
        }
    }, passed, failed);

    run_test("OllamaClient forwards HTTP request and response limit", []()
    {
        OllamaClientConfig config = make_test_ollama_config();
        config.response_limit_bytes = 123456;
        auto mock = make_unique<MockHttpClient>();
        MockHttpClient* mock_view = mock.get();
        mock->enqueue_response(make_test_ollama_response());
        OllamaClient client(config, std::move(mock));

        (void)client.chat(make_test_chat_request());

        const auto& history = mock_view->request_history();
        check(history.size() == 1, "One HTTP request should be sent");
        check(history[0].method == "POST", "Ollama request should use POST");
        check(
            history[0].url == "http://ollama.test:11434/api/chat",
            "Ollama endpoint URL should be preserved"
        );
        check(
            history[0].headers ==
                vector<pair<string, string>>{
                    {"Content-Type", "application/json"}
                },
            "Ollama should send the JSON content type"
        );
        check(
            history[0].connect_timeout == chrono::milliseconds(2000) &&
                history[0].request_timeout == chrono::milliseconds(5000),
            "Timeouts should be converted from seconds to milliseconds"
        );
        check(
            history[0].response_limit_bytes == config.response_limit_bytes,
            "Configured response limit should be forwarded"
        );
    }, passed, failed);

    run_test("OllamaClient request JSON serialization remains unchanged", []()
    {
        auto mock = make_unique<MockHttpClient>();
        MockHttpClient* mock_view = mock.get();
        mock->enqueue_response(make_test_ollama_response());
        OllamaClient client(make_test_ollama_config(), std::move(mock));

        Message user_message{
            MessageRole::User,
            {
                TextContent{"Analyze this image"},
                ImageContent{"dGVzdF9pbWFnZV9iYXNlNjQ="}
            },
            {},
            nullopt,
            nullopt
        };
        Message assistant_message{
            MessageRole::Assistant,
            {},
            {
                ToolCall{
                    nullopt,
                    "calculator",
                    json{{"expression", "1 + 1"}}
                }
            },
            nullopt,
            nullopt
        };
        ToolDefinition tool{
            "calculator",
            "Calculate expressions",
            json{{"type", "object"}, {"properties", json::object()}}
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

        (void)client.chat(request);
        const json serialized =
            json::parse(mock_view->request_history().front().body);

        check(
            serialized["model"] == "mock-model" &&
                serialized["stream"] == false,
            "Model and stream settings should remain serialized"
        );
        check(
            serialized["messages"][0]["content"] == "Analyze this image" &&
                serialized["messages"][0]["images"][0] ==
                    "dGVzdF9pbWFnZV9iYXNlNjQ=",
            "Text and image data should remain serialized"
        );
        check(
            serialized["messages"][1]["tool_calls"][0]
                    ["function"]["name"] == "calculator" &&
                serialized["tools"][0]["function"]["name"] == "calculator",
            "Message and tool definitions should remain serialized"
        );
        check(
            serialized["options"]["temperature"] == 0.7 &&
                serialized["options"]["num_predict"] == 128 &&
                serialized["options"]["num_ctx"] == 2048 &&
                serialized["options"]["top_p"] == 0.9 &&
                serialized["options"]["seed"] == 42 &&
                serialized["options"]["stop"].size() == 2,
            "All configured generation options should remain serialized"
        );
    }, passed, failed);

    run_test("OllamaClient response parsing remains unchanged", []()
    {
        auto mock = make_unique<MockHttpClient>();
        mock->enqueue_response(make_test_ollama_response());
        OllamaClient client(make_test_ollama_config(), std::move(mock));

        const ChatResponse response = client.chat(make_test_chat_request());
        check(
            response.message.role == MessageRole::Assistant &&
                response.message.content.size() == 1 &&
                get<TextContent>(response.message.content.front()).text ==
                    "Mock response",
            "Assistant message content should be parsed"
        );
        check(
            response.message.tool_calls.size() == 1 &&
                response.message.tool_calls[0].name == "calculator" &&
                response.message.tool_calls[0].arguments["expression"] ==
                    "1 + 1",
            "Tool calls should be parsed"
        );
        check(
            response.finish_reason == optional<string>("stop"),
            "Finish reason should be parsed"
        );
        check(
            response.usage.has_value() &&
                response.usage->input_tokens == optional<int>(12) &&
                response.usage->output_tokens == optional<int>(4),
            "Usage counts should be parsed"
        );
    }, passed, failed);

    run_test("OllamaClient copies share the injected HTTP client", []()
    {
        auto mock = make_unique<MockHttpClient>();
        MockHttpClient* mock_view = mock.get();
        mock->enqueue_response(make_test_ollama_response());
        mock->enqueue_response(make_test_ollama_response());

        OllamaClient original(make_test_ollama_config(), std::move(mock));
        OllamaClient copy(original);

        (void)original.chat(make_test_chat_request());
        (void)copy.chat(make_test_chat_request());

        check(
            mock_view->request_history().size() == 2,
            "Both copies should use the same injected HTTP client"
        );
    }, passed, failed);

    run_test("OllamaClient rejects timeout values outside CURL range", []()
    {
        const auto long_max =
            static_cast<uintmax_t>(numeric_limits<long>::max());
        const auto rep_max = static_cast<uintmax_t>(
            numeric_limits<chrono::milliseconds::rep>::max()
        );
        const auto maximum_milliseconds = std::min(long_max, rep_max);
        const auto maximum_seconds = maximum_milliseconds / 1000U;

        if (static_cast<uintmax_t>(numeric_limits<int>::max()) >
            maximum_seconds) {
            OllamaClientConfig config = make_test_ollama_config();
            config.connect_timeout_seconds =
                static_cast<int>(maximum_seconds + 1U);

            check_invalid_config(
                [&]()
                {
                    OllamaClient client(config);
                },
                "Unrepresentable millisecond timeout should be rejected"
            );
        }
    }, passed, failed);

    cout << "\n========== TEST SUMMARY ==========\n";
    cout << "Passed: " << passed << '\n';
    cout << "Failed: " << failed << '\n';
    cout << "Total : " << passed + failed << '\n';
    cout << "==================================\n";

    return failed == 0 ? 0 : 1;
}
