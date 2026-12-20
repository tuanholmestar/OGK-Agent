
#include <ogk/llm/ollama_client.hpp>

#include <ogk/infrastructure/curl_http_client.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>

namespace ogk::llm {
namespace {

using json = nlohmann::json;

std::chrono::milliseconds timeout_from_seconds(
    int seconds,
    const char* name
)
{
    if (seconds <= 0) {
        throw InvalidRequestError(
            std::string("Ollama ") + name +
            " must be greater than zero"
        );
    }

    using MillisecondsRep = std::chrono::milliseconds::rep;
    std::uintmax_t maximum_milliseconds =
        static_cast<std::uintmax_t>(std::numeric_limits<long>::max());
    const auto maximum_rep_milliseconds =
        static_cast<std::uintmax_t>(
            std::numeric_limits<MillisecondsRep>::max()
        );

    if (maximum_rep_milliseconds < maximum_milliseconds) {
        maximum_milliseconds = maximum_rep_milliseconds;
    }

    const auto seconds_value = static_cast<std::uintmax_t>(seconds);
    if (seconds_value > maximum_milliseconds / 1000U) {
        throw InvalidRequestError(
            std::string("Ollama ") + name +
            " exceeds the supported millisecond timeout range"
        );
    }

    return std::chrono::milliseconds(
        static_cast<MillisecondsRep>(seconds_value * 1000U)
    );
}

std::string make_url(const std::string& base_url)
{
    std::string url = base_url;

    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }

    return url + "/api/chat";
}

const char* role_to_string(MessageRole role)
{
    switch (role) {
    case MessageRole::System:
        return "system";

    case MessageRole::User:
        return "user";

    case MessageRole::Assistant:
        return "assistant";

    case MessageRole::Tool:
        return "tool";
    }

    throw InvalidRequestError("Unsupported message role");
}

json serialize_message(const Message& message)
{
    json result;

    result["role"] = role_to_string(message.role);

    std::string content;
    json images = json::array();

    for (const auto& part : message.content) {
        std::visit(
            [&](const auto& item) {
                using T = std::decay_t<decltype(item)>;

                if constexpr (std::is_same_v<T, TextContent>) {
                    content += item.text;
                }
                else if constexpr (std::is_same_v<T, ImageContent>) {
                    images.push_back(item.base64_data);
                }
            },
            part
        );
    }

    result["content"] = content;

    if (!images.empty()) {
        result["images"] = std::move(images);
    }

    if (message.role == MessageRole::Tool) {
        if (message.tool_name) {
            result["tool_name"] = *message.tool_name;
        }
        if (message.tool_call_id) {
            result["tool_call_id"] = *message.tool_call_id;
        }
    }

    if (message.role == MessageRole::Assistant &&
        !message.tool_calls.empty()) {

        json calls = json::array();

        for (const auto& tool_call : message.tool_calls) {
            json call_obj = {
                {"type", "function"},
                {"function", {
                    {"name", tool_call.name},
                    {"arguments", tool_call.arguments}
                }}
            };
            if (tool_call.id) {
                call_obj["id"] = *tool_call.id;
            }
            calls.push_back(std::move(call_obj));
        }

        result["tool_calls"] = std::move(calls);
    }

    return result;
}

json serialize_request(
    const ChatRequest& request,
    const OllamaClientConfig& config
)
{
    json body;

    body["model"] = request.model.value_or(config.model);
    body["stream"] = false;

    body["messages"] = json::array();

    for (const auto& message : request.messages) {
        body["messages"].push_back(serialize_message(message));
    }

    if (!request.tools.empty()) {
        body["tools"] = json::array();

        for (const auto& tool : request.tools) {
            body["tools"].push_back({
                {"type", "function"},
                {"function", {
                    {"name", tool.name},
                    {"description", tool.description},
                    {"parameters", tool.parameters}
                }}
            });
        }
    }

    json options = json::object();

    if (request.options.temperature) {
        options["temperature"] = *request.options.temperature;
    }

    if (request.options.max_tokens) {
        options["num_predict"] = *request.options.max_tokens;
    }

    if (request.options.num_ctx) {
        options["num_ctx"] = *request.options.num_ctx;
    }

    if (request.options.top_p) {
        options["top_p"] = *request.options.top_p;
    }

    if (request.options.seed) {
        options["seed"] = *request.options.seed;
    }

    if (!request.options.stop.empty()) {
        options["stop"] = request.options.stop;
    }

    if (!options.empty()) {
        body["options"] = std::move(options);
    }

    return body;
}

MessageRole role_from_string(const std::string& role)
{
    if (role == "system") {
        return MessageRole::System;
    }

    if (role == "user") {
        return MessageRole::User;
    }

    if (role == "assistant") {
        return MessageRole::Assistant;
    }

    if (role == "tool") {
        return MessageRole::Tool;
    }

    throw ResponseParseError("Unknown message role: " + role);
}

ChatResponse parse_response(const json& body)
{
    if (!body.is_object() ||
        !body.contains("message") ||
        !body["message"].is_object()) {

        throw ResponseParseError(
            "Ollama response does not contain a valid message"
        );
    }

    const auto& message_json = body["message"];

    if (!message_json.contains("role") ||
        !message_json["role"].is_string()) {

        throw ResponseParseError("Missing or invalid message role");
    }

    Message message{
        role_from_string(message_json["role"].get<std::string>()),
        {},
        {},
        std::nullopt,
        std::nullopt
    };

    if (message_json.contains("content")) {
        if (!message_json["content"].is_string()) {
            throw ResponseParseError("Invalid message content");
        }

        const std::string content =
            message_json["content"].get<std::string>();

        if (!content.empty()) {
            message.content.push_back(TextContent{content});
        }
    }

    if (message_json.contains("tool_calls")) {
        if (!message_json["tool_calls"].is_array()) {
            throw ResponseParseError("Invalid tool_calls format");
        }

        for (const auto& call : message_json["tool_calls"]) {
            if (!call.contains("function") ||
                !call["function"].is_object()) {

                throw ResponseParseError("Invalid tool call");
            }

            const auto& function = call["function"];

            if (!function.contains("name") ||
                !function["name"].is_string()) {

                throw ResponseParseError("Missing tool call name");
            }

            const std::string tool_name = function["name"].get<std::string>();
            if (tool_name.empty()) {
                throw ResponseParseError("Tool call name must not be empty");
            }

            if (!function.contains("arguments")) {
                throw ResponseParseError("Missing tool call arguments");
            }

            const auto& raw_arguments = function["arguments"];

            nlohmann::json arguments;
            if (raw_arguments.is_object()) {
                arguments = raw_arguments;
            }
            else if (raw_arguments.is_string()) {
                try {
                    arguments = nlohmann::json::parse(raw_arguments.get<std::string>());
                }
                catch (const nlohmann::json::parse_error&) {
                    throw ResponseParseError(
                        "Invalid or truncated tool call arguments JSON string"
                    );
                }
                if (!arguments.is_object()) {
                    throw ResponseParseError("Tool call arguments string must contain a JSON object");
                }
            }
            else {
                throw ResponseParseError("Missing or invalid tool call arguments");
            }

            std::optional<std::string> tool_call_id = std::nullopt;
            if (call.contains("id") && call["id"].is_string()) {
                tool_call_id = call["id"].get<std::string>();
            }
            else if (call.contains("id") && !call["id"].is_string()) {
                throw ResponseParseError("Tool call id must be a string");
            }

            message.tool_calls.push_back({
                tool_call_id,
                tool_name,
                std::move(arguments)
            });
        }
    }

    ChatResponse response{
        std::move(message),
        std::nullopt,
        std::nullopt
    };

    bool has_text = false;
    for (const auto& part : response.message.content) {
        if (const auto* text = std::get_if<TextContent>(&part)) {
            if (!text->text.empty()) {
                has_text = true;
                break;
            }
        }
    }
    if (!has_text && response.message.tool_calls.empty()) {
        throw ResponseParseError(
            "Assistant response has empty content and no tool calls"
        );
    }

    if (body.contains("done_reason") &&
        body["done_reason"].is_string()) {

        response.finish_reason =
            body["done_reason"].get<std::string>();
    }

    if (body.contains("prompt_eval_count") ||
        body.contains("eval_count")) {

        Usage usage;

        if (body.contains("prompt_eval_count") &&
            body["prompt_eval_count"].is_number_integer()) {

            usage.input_tokens =
                body["prompt_eval_count"].get<int>();
        }

        if (body.contains("eval_count") &&
            body["eval_count"].is_number_integer()) {

            usage.output_tokens =
                body["eval_count"].get<int>();
        }

        response.usage = usage;
    }

    return response;
}

[[noreturn]] void throw_llm_error(
    const ogk::infrastructure::HttpClientError& error
)
{
    using ogk::infrastructure::HttpErrorKind;

    switch (error.kind()) {
    case HttpErrorKind::InvalidRequest:
        throw InvalidRequestError(error.what());

    case HttpErrorKind::Initialization:
        throw LLMError(error.what());

    case HttpErrorKind::Connection:
        throw ConnectionError(error.what());

    case HttpErrorKind::ConnectTimeout:
        throw TimeoutError(TimeoutKind::Connect, error.what());

    case HttpErrorKind::RequestTimeout:
        throw TimeoutError(TimeoutKind::Request, error.what());

    case HttpErrorKind::ResponseTooLarge:
        throw LLMError(error.what());

    case HttpErrorKind::Transport:
        throw LLMError(error.what());
    }

    throw LLMError(error.what());
}

} // namespace

OllamaClient::OllamaClient(const OllamaClientConfig& config)
    : OllamaClient(
config,

          std::make_shared<ogk::infrastructure::CurlHttpClient>()
      )
{}
OllamaClient::OllamaClient(
    const OllamaClientConfig& config,
    std::shared_ptr<ogk::infrastructure::HttpClient> http_client
) : config_(config),
    http_client_(std::move(http_client))
{
    if (config_.model.empty()) {
        throw InvalidRequestError(
            "Ollama model must not be empty"
        );
    }

    if (config_.base_url.empty() ||
        (config_.base_url.rfind("http://", 0) != 0 &&
         config_.base_url.rfind("https://", 0) != 0)) {
        throw InvalidRequestError(
            "Ollama base_url must use HTTP or HTTPS"
        );
    }

    if (config_.connect_timeout_seconds <= 0) {
        throw InvalidRequestError(
            "Ollama connect_timeout_seconds must be greater than zero"
        );
    }

    if (config_.request_timeout_seconds <= 0) {
        throw InvalidRequestError(
            "Ollama request_timeout_seconds must be greater than zero"
        );
    }

    (void)timeout_from_seconds(
        config_.connect_timeout_seconds,
        "connect_timeout_seconds"
    );
    (void)timeout_from_seconds(
        config_.request_timeout_seconds,
        "request_timeout_seconds"
    );

    if (!http_client_) {
        throw InvalidRequestError(
            "Ollama HttpClient dependency must not be null"
        );
    }
}

ChatResponse OllamaClient::chat(const ChatRequest& request)
{
    if (request.messages.empty()) {
        throw InvalidRequestError(
            "ChatRequest must contain at least one message"
        );
    }

    const std::string url = make_url(config_.base_url);
    const std::string request_body =
        serialize_request(request, config_).dump();

    ogk::infrastructure::HttpRequest http_request{
        "POST",
        url,
        {{"Content-Type", "application/json"}},
        request_body,
        timeout_from_seconds(
            config_.connect_timeout_seconds,
            "connect_timeout_seconds"
        ),
        timeout_from_seconds(
            config_.request_timeout_seconds,
            "request_timeout_seconds"
        ),
        config_.response_limit_bytes
    };

    ogk::infrastructure::HttpResponse http_response;
    try {
        http_response = http_client_->send(http_request);
    }
    catch (const ogk::infrastructure::HttpClientError& error) {
        throw_llm_error(error);
    }

    if (http_response.status_code < 200 ||
        http_response.status_code >= 300) {
        const std::string body =
            http_response.body.size() > 1024
                ? http_response.body.substr(0, 1024) + "..."
                : http_response.body;
        throw ApiError(
            static_cast<int>(http_response.status_code),
            "Ollama API returned HTTP " +
                std::to_string(http_response.status_code) + ": " + body,
            http_response.body
        );
    }

    try {
        const json body = json::parse(http_response.body);

        ChatResponse response = parse_response(body);
        response.http_status = http_response.status_code;
        return response;
    }
    catch (const nlohmann::json::exception& error) {
        throw ResponseParseError(
            std::string("Failed to parse Ollama response: ") +
            error.what()
        );
    }
}

} // namespace ogk::llm
