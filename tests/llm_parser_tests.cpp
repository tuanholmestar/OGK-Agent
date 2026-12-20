#include "support/mock_http_client.hpp"

#include <ogk/infrastructure/http_client.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/llm_errors.hpp>
#include <ogk/llm/ollama_client.hpp>
#include <ogk/llm/strata_client.hpp>

#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include <nlohmann/json.hpp>

using namespace ogk::llm;
using json = nlohmann::json;

namespace {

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

std::shared_ptr<StrataClient> make_strata(
    std::shared_ptr<ogk::infrastructure::testing::MockHttpClient> mock
)
{
    StrataClientConfig config;
    config.base_url = "https://example.test/v1";
    config.model = "test-model";
    config.api_key = "test-key";
    config.api_key_required = false;
    config.connect_timeout_seconds = 1;
    config.request_timeout_seconds = 2;
    config.response_limit_bytes = 1024 * 1024;
    return std::make_shared<StrataClient>(config, mock);
}

std::shared_ptr<OllamaClient> make_ollama(
    std::shared_ptr<ogk::infrastructure::testing::MockHttpClient> mock
)
{
    OllamaClientConfig config;
    config.base_url = "http://localhost:11434";
    config.model = "test-model";
    config.connect_timeout_seconds = 1;
    config.request_timeout_seconds = 2;
    config.response_limit_bytes = 1024 * 1024;
    return std::make_shared<OllamaClient>(config, mock);
}

ChatRequest request()
{
    ChatRequest request;
    request.model = "test-model";
    request.messages.push_back(Message{
        MessageRole::User,
        {TextContent{"Return a tool call"}},
        {},
        std::nullopt,
        std::nullopt
    });
    return request;
}

ChatResponse valid_strata_tool_call()
{
    json body = {
        {"model", "test-model"},
        {"choices", json::array({
            {
                {"message", {
                    {"role", "assistant"},
                    {"content", nullptr},
                    {"tool_calls", json::array({
                        {
                            {"id", "call-1"},
                            {"function", {
                                {"name", "calculator"},
                                {"arguments", json{{"expression", "1 + 1"}}}
                            }}
                        }
                    })}
                }},
                {"finish_reason", "tool_calls"}
            }
        })}
    };
    return make_strata(mock_with(body))->chat(request());
}

void expect_parse_error(
    const std::function<ChatResponse()>& call,
    const std::string& expected_message
)
{
    bool caught = false;
    std::string message;
    try {
        (void)call();
    }
    catch (const ResponseParseError& error) {
        caught = true;
        message = error.what();
    }
    check(caught, "Expected ResponseParseError");
    check(message.find(expected_message) != std::string::npos,
          "Expected error to contain: " + expected_message + " (got: " + message + ")");
}

} // namespace

int main()
{
    int passed = 0;
    int failed = 0;

    run_test("Strata parses object arguments and preserves the tool call ID", [&]() {
        const ChatResponse response = valid_strata_tool_call();
        check(response.message.tool_calls.size() == 1, "expected one tool call");
        check(response.message.tool_calls.front().id.has_value() &&
              *response.message.tool_calls.front().id == "call-1",
              "tool call ID should be preserved");
        check(response.message.tool_calls.front().name == "calculator",
              "tool name should be parsed");
        check(response.message.tool_calls.front().arguments["expression"] == "1 + 1",
              "object arguments should be parsed directly");
        check(response.finish_reason == "tool_calls", "finish reason should be preserved");
    }, passed, failed);

    run_test("Strata rejects empty content with no tool calls", [&]() {
        json body = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {{"role", "assistant"}, {"content", ""}}},
                    {"finish_reason", "stop"}
                }
            })}
        };
        expect_parse_error(
            [body]() {
                return make_strata(mock_with(body))->chat(request());
            },
            "empty content and no tool calls"
        );
    }, passed, failed);

    run_test("Strata accepts empty content when tool calls are present", [&]() {
        json body = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", nullptr},
                        {"tool_calls", json::array({
                            {
                                {"id", "call-1"},
                                {"function", {
                                    {"name", "calculator"},
                                    {"arguments", json{{"expression", "2 + 2"}}}
                                }}
                            }
                        })}
                    }},
                    {"finish_reason", "tool_calls"}
                }
            })}
        };
        const ChatResponse response = make_strata(mock_with(body))->chat(request());
        check(response.message.content.empty(), "content should remain empty");
        check(response.message.tool_calls.size() == 1,
              "tool call should still be parsed");
    }, passed, failed);

    run_test("Strata accepts explicit null content when tool calls are present", [&]() {
        json body = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", nullptr},
                        {"tool_calls", json::array({
                            {
                                {"id", "call-null"},
                                {"function", {
                                    {"name", "calculator"},
                                    {"arguments", json{{"expression", "3 + 3"}}}
                                }}
                            }
                        })}
                    }},
                    {"finish_reason", "tool_calls"}
                }
            })}
        };
        const ChatResponse response = make_strata(mock_with(body))->chat(request());
        check(response.message.content.empty(), "null content should remain empty");
        check(response.message.tool_calls.size() == 1,
              "tool call should be parsed with null content");
        check(response.message.tool_calls.front().id.has_value() &&
              *response.message.tool_calls.front().id == "call-null",
              "tool call ID should be preserved with null content");
        check(response.message.tool_calls.front().arguments["expression"] == "3 + 3",
              "object arguments should parse with null content");
    }, passed, failed);

    run_test("Strata parses multiple tool calls and preserves all IDs/names", [&]() {
        json body = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", nullptr},
                        {"tool_calls", json::array({
                            {
                                {"id", "call-a"},
                                {"function", {
                                    {"name", "calculator"},
                                    {"arguments", json{{"expression", "1 + 1"}}}
                                }}
                            },
                            {
                                {"id", "call-b"},
                                {"function", {
                                    {"name", "read_file"},
                                    {"arguments", json{{"path", "x.txt"}}}
                                }}
                            },
                            {
                                {"id", "call-c"},
                                {"function", {
                                    {"name", "calculator"},
                                    {"arguments", "{\"expression\":\"2 + 2\"}"}
                                }}
                            }
                        })}
                    }},
                    {"finish_reason", "tool_calls"}
                }
            })}
        };
        const ChatResponse response = make_strata(mock_with(body))->chat(request());
        check(response.message.tool_calls.size() == 3,
              "expected three tool calls");
        const auto& calls = response.message.tool_calls;
        check(calls[0].id.has_value() && *calls[0].id == "call-a" &&
              calls[0].name == "calculator" && calls[0].arguments["expression"] == "1 + 1",
              "first tool call ID/name/arguments preserved");
        check(calls[1].id.has_value() && *calls[1].id == "call-b" &&
              calls[1].name == "read_file" && calls[1].arguments["path"] == "x.txt",
              "second tool call ID/name/arguments preserved");
        check(calls[2].id.has_value() && *calls[2].id == "call-c" &&
              calls[2].name == "calculator" && calls[2].arguments["expression"] == "2 + 2",
              "third tool call (JSON-string arguments) ID/name/arguments preserved");
    }, passed, failed);

    run_test("Strata rejects malformed tool call arguments (missing/invalid)", [&]() {
        json missing_args = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", "call"},
                        {"tool_calls", json::array({
                            {
                                {"id", "call-1"},
                                {"function", {{"name", "calculator"}}}
                            }
                        })}
                    }},
                    {"finish_reason", "tool_calls"}
                }
            })}
        };
        expect_parse_error(
            [missing_args]() {
                return make_strata(mock_with(missing_args))->chat(request());
            },
            "Missing tool call arguments"
        );

        json invalid_json = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", "call"},
                        {"tool_calls", json::array({
                            {
                                {"id", "call-1"},
                                {"function", {
                                    {"name", "calculator"},
                                    {"arguments", "{not valid json"}
                                }}
                            }
                        })}
                    }},
                    {"finish_reason", "tool_calls"}
                }
            })}
        };
        expect_parse_error(
            [invalid_json]() {
                return make_strata(mock_with(invalid_json))->chat(request());
            },
            "truncated"
        );
    }, passed, failed);

    run_test("Strata rejects a missing/invalid message object", [&]() {
        json no_message = {
            {"model", "test-model"},
            {"choices", json::array({
                {{"finish_reason", "stop"}}
            })}
        };
        expect_parse_error(
            [no_message]() {
                return make_strata(mock_with(no_message))->chat(request());
            },
            "missing a valid message"
        );

        json message_not_object = {
            {"model", "test-model"},
            {"choices", json::array({
                {{"message", "not-an-object"}, {"finish_reason", "stop"}}
            })}
        };
        expect_parse_error(
            [message_not_object]() {
                return make_strata(mock_with(message_not_object))->chat(request());
            },
            "missing a valid message"
        );

        json missing_role = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {{"content", "x"}}},
                    {"finish_reason", "stop"}
                }
            })}
        };
        expect_parse_error(
            [missing_role]() {
                return make_strata(mock_with(missing_role))->chat(request());
            },
            "Missing or invalid message role"
        );
    }, passed, failed);

    run_test("Strata rejects an empty tool name", [&]() {
        json body = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", "call"},
                        {"tool_calls", json::array({
                            {
                                {"id", "call-1"},
                                {"function", {
                                    {"name", ""},
                                    {"arguments", json{{"expression", "1 + 1"}}}
                                }}
                            }
                        })}
                    }},
                    {"finish_reason", "tool_calls"}
                }
            })}
        };
        expect_parse_error(
            [body]() {
                return make_strata(mock_with(body))->chat(request());
            },
            "Tool call name must not be empty"
        );
    }, passed, failed);

    run_test("Strata rejects truncated tool argument JSON with a clear error", [&]() {
        json body = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", "call"},
                        {"tool_calls", json::array({
                            {
                                {"id", "call-1"},
                                {"function", {
                                    {"name", "calculator"},
                                    {"arguments", "{\"expression\":\"1 + 1"}
                                }}
                            }
                        })}
                    }},
                    {"finish_reason", "tool_calls"}
                }
            })}
        };
        expect_parse_error(
            [body]() {
                return make_strata(mock_with(body))->chat(request());
            },
            "truncated"
        );
    }, passed, failed);

    run_test("Strata ignores reasoning_content and parses the final answer", [&]() {
        json body = {
            {"model", "test-model"},
            {"choices", json::array({
                {
                    {"message", {
                        {"role", "assistant"},
                        {"content", "42"},
                        {"reasoning_content", "private reasoning should be ignored"}
                    }},
                    {"finish_reason", "stop"}
                }
            })}
        };
        const ChatResponse response = make_strata(mock_with(body))->chat(request());
        check(response.message.content.size() == 1, "one content part expected");
        check(std::get<ogk::llm::TextContent>(response.message.content.front()).text == "42",
              "final content should be parsed");
        check(response.message.tool_calls.empty(), "no tool calls expected");
    }, passed, failed);

    run_test("Strata rejects a truncated HTTP response body", [&]() {
        expect_parse_error(
            [body = std::string("{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"x\"}")]() {
                return make_strata(mock_with_raw(body))->chat(request());
            },
            "parse"
        );
    }, passed, failed);

    run_test("Strata maps HTTP 401/404/429/500 to ApiError with status", [&]() {
        auto mock = std::make_shared<
            ogk::infrastructure::testing::MockHttpClient>();
        mock->enqueue_response(json_response(401, {{"error", "unauthorized"}}));
        mock->enqueue_response(json_response(404, {{"error", "model not found"}}));
        mock->enqueue_response(json_response(429, {{"error", "rate limited"}}));
        mock->enqueue_response(json_response(500, {{"error", "server error"}}));

        auto client = make_strata(mock);
        const int statuses[] = {401, 404, 429, 500};
        for (const int status : statuses) {
            bool caught = false;
            try {
                (void)client->chat(request());
            }
            catch (const ApiError& error) {
                caught = true;
                const std::string message = error.what();
                check(error.status_code() == status,
                      "unexpected HTTP status in ApiError");
                check(!error.response_body().empty(), "ApiError should retain a body");
            }
            check(caught, "Expected ApiError for HTTP " + std::to_string(status));
        }
    }, passed, failed);

    run_test("Ollama parses string arguments and preserves IDs", [&]() {
        json body = {
            {"message", {
                {"role", "assistant"},
                {"content", ""},
                {"tool_calls", json::array({
                    {
                        {"id", "call-2"},
                        {"function", {
                            {"name", "calculator"},
                            {"arguments", "{\"expression\":\"2 + 2\"}"}
                        }}
                    }
                })}
            }},
            {"done", true},
            {"done_reason", "tool_calls"}
        };
        const ChatResponse response = make_ollama(mock_with(body))->chat(request());
        check(response.message.tool_calls.size() == 1, "expected one tool call");
        check(response.message.tool_calls.front().id.has_value() &&
              *response.message.tool_calls.front().id == "call-2",
              "tool call ID should be preserved");
        check(response.message.tool_calls.front().arguments["expression"] == "2 + 2",
              "string arguments should be parsed");
        check(response.finish_reason == "tool_calls", "done_reason should map");
    }, passed, failed);

    run_test("Ollama ignores reasoning_content and parses the final answer", [&]() {
        json body = {
            {"message", {
                {"role", "assistant"},
                {"content", "hello"},
                {"reasoning_content", "hidden reasoning"}
            }},
            {"done", true},
            {"done_reason", "stop"}
        };
        const ChatResponse response = make_ollama(mock_with(body))->chat(request());
        check(response.message.content.size() == 1, "one content part expected");
        check(std::get<ogk::llm::TextContent>(response.message.content.front()).text == "hello",
              "final content should be parsed");
    }, passed, failed);

    run_test("Ollama rejects truncated tool argument JSON", [&]() {
        json body = {
            {"message", {
                {"role", "assistant"},
                {"content", "call"},
                {"tool_calls", json::array({
                    {
                        {"id", "call-3"},
                        {"function", {
                            {"name", "calculator"},
                            {"arguments", "{\"expression\":\"1 + 1"}
                        }}
                    }
                })}
            }},
            {"done", true},
            {"done_reason", "tool_calls"}
        };
        expect_parse_error(
            [body]() {
                return make_ollama(mock_with(body))->chat(request());
            },
            "truncated"
        );
    }, passed, failed);

    run_test("Ollama rejects empty content with no tool calls", [&]() {
        json body = {
            {"message", {{"role", "assistant"}, {"content", ""}}},
            {"done", true},
            {"done_reason", "stop"}
        };
        expect_parse_error(
            [body]() {
                return make_ollama(mock_with(body))->chat(request());
            },
            "empty content and no tool calls"
        );
    }, passed, failed);

    run_test("Ollama HTTP errors include status and response body", [&]() {
        auto client = make_ollama(mock_with_raw(R"({"error":"boom"})", 500));
        bool caught = false;
        try {
            (void)client->chat(request());
        }
        catch (const ApiError& error) {
            caught = true;
            const std::string message = error.what();
            check(error.status_code() == 500, "unexpected HTTP status");
            check(message.find("HTTP 500") != std::string::npos,
                  "error message should include the HTTP status");
            check(message.find("boom") != std::string::npos,
                  "error message should include the response body");
        }
        check(caught, "Expected ApiError for HTTP 500");
    }, passed, failed);

    std::cout << "\n" << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}