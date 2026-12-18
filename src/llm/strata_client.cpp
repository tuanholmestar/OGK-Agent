#include <ogk/llm/strata_client.hpp>

#include <ogk/infrastructure/curl_http_client.hpp>

#include <nlohmann/json.hpp>

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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
            std::string("Strata ") + name +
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
            std::string("Strata ") + name +
            " exceeds the supported millisecond timeout range"
        );
    }

    return std::chrono::milliseconds(
        static_cast<MillisecondsRep>(seconds_value * 1000U)
    );
}

std::string trim_trailing_slashes(std::string value) {
    while (!value.empty() && value.back() == '/') {
        value.pop_back();
    }
    return value;
}

std::string normalize_origin(const std::string& base_url) {
    if (base_url.empty()) {
        return {};
    }

    const bool https = base_url.rfind("https://", 0) == 0;
    const bool http = base_url.rfind("http://", 0) == 0;
    if (!https && !http) {
        return {};
    }

    const std::string scheme = https ? "https://" : "http://";
    std::string authority = base_url.substr(scheme.size());
    authority = trim_trailing_slashes(authority);

    if (authority.empty() ||
        authority.find('/') != std::string::npos ||
        authority.find('?') != std::string::npos ||
        authority.find('#') != std::string::npos ||
        authority.find('@') != std::string::npos) {
        return {};
    }

    for (const char ch : authority) {
        const auto code = static_cast<unsigned char>(ch);
        if (std::isspace(code) || ch == '\0' || ch == '\r' || ch == '\n') {
            return {};
        }
    }

    return scheme + authority;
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

    json content = json::array();
    bool has_text = false;
    std::string plain_text;

    for (const auto& part : message.content) {
        std::visit(
            [&](const auto& item) {
                using T = std::decay_t<decltype(item)>;

                if constexpr (std::is_same_v<T, TextContent>) {
                    content.push_back({{"type", "text"}, {"text", item.text}});
                    plain_text += item.text;
                    has_text = true;
                }
                else if constexpr (std::is_same_v<T, ImageContent>) {
                    content.push_back({
                        {"type", "image_url"},
                        {"image_url", {{"url", item.base64_data}}}
                    });
                }
            },
            part
        );
    }

    if (!has_text && content.empty()) {
        result["content"] = "";
    }
    else if (content.size() == 1 && has_text &&
             message.content.size() == 1 &&
             std::holds_alternative<TextContent>(message.content.front())) {
        // Single text part: keep the compact string form that most
        // OpenAI-compatible servers expect for plain text turns.
        result["content"] = plain_text;
    }
    else {
        result["content"] = std::move(content);
    }

    if (message.role == MessageRole::Tool) {
        if (message.tool_name) {
            result["name"] = *message.tool_name;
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
                {"id", tool_call.id.value_or("")},
                {"type", "function"},
                {"function", {
                    {"name", tool_call.name},
                    {"arguments", tool_call.arguments.dump()}
                }}
            };
            calls.push_back(std::move(call_obj));
        }

        result["tool_calls"] = std::move(calls);
    }

    return result;
}

json serialize_request(
    const ChatRequest& request,
    const StrataClientConfig& config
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
        json tools = json::array();
        for (const auto& tool : request.tools) {
            tools.push_back({
                {"type", "function"},
                {"function", {
                    {"name", tool.name},
                    {"description", tool.description},
                    {"parameters", tool.parameters}
                }}
            });
        }
        body["tools"] = std::move(tools);
        body["tool_choice"] = "auto";
    }

    json options = json::object();
    if (request.options.temperature) {
        options["temperature"] = *request.options.temperature;
    }
    if (request.options.max_tokens) {
        options["max_tokens"] = *request.options.max_tokens;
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
    // num_ctx and seed-style Ollama-only options have no OpenAI equivalent;
    // they are intentionally omitted rather than mis-mapped.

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
    if (role == "function") {
        return MessageRole::Tool;
    }

    throw ResponseParseError("Unknown message role: " + role);
}

nlohmann::json parse_arguments(const json& raw_arguments)
{
    if (raw_arguments.is_object()) {
        return raw_arguments;
    }
    if (raw_arguments.is_string()) {
        try {
            const auto parsed = nlohmann::json::parse(raw_arguments.get<std::string>());
            if (!parsed.is_object()) {
                throw ResponseParseError(
                    "Tool call arguments string must contain a JSON object"
                );
            }
            return parsed;
        }
        catch (const nlohmann::json::parse_error&) {
            throw ResponseParseError("Invalid tool call arguments JSON string");
        }
    }
    if (raw_arguments.is_null()) {
        return json::object();
    }

    throw ResponseParseError("Missing or invalid tool call arguments");
}

ChatResponse parse_response(const json& body)
{
    if (!body.is_object() ||
        !body.contains("choices") ||
        !body["choices"].is_array() ||
        body["choices"].empty()) {

        throw ResponseParseError(
            "Strata response does not contain a non-empty choices array"
        );
    }

    const auto& choice = body["choices"].at(0);
    if (!choice.is_object() ||
        !choice.contains("message") ||
        !choice["message"].is_object()) {

        throw ResponseParseError("Strata choice is missing a valid message");
    }

    const auto& message_json = choice["message"];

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
        const auto& content = message_json["content"];
        if (content.is_string()) {
            const std::string text = content.get<std::string>();
            if (!text.empty()) {
                message.content.push_back(TextContent{text});
            }
        }
        else if (content.is_array()) {
            for (const auto& part : content) {
                if (!part.is_object() || !part.contains("type")) {
                    throw ResponseParseError("Invalid content part");
                }
                const auto type = part["type"].get<std::string>();
                if (type == "text" && part.contains("text") &&
                    part["text"].is_string()) {
                    message.content.push_back(
                        TextContent{part["text"].get<std::string>()}
                    );
                }
                else if (type == "image_url" && part.contains("image_url") &&
                         part["image_url"].is_object() &&
                         part["image_url"].contains("url") &&
                         part["image_url"]["url"].is_string()) {
                    message.content.push_back(ImageContent{
                        part["image_url"]["url"].get<std::string>()
                    });
                }
                else {
                    throw ResponseParseError("Unsupported content part type");
                }
            }
        }
        else if (!content.is_null()) {
            throw ResponseParseError("Invalid message content");
        }
    }

    if (message_json.contains("tool_calls")) {
        if (!message_json["tool_calls"].is_array()) {
            throw ResponseParseError("Invalid tool_calls format");
        }

        for (const auto& call : message_json["tool_calls"]) {
            if (!call.is_object() || !call.contains("function") ||
                !call["function"].is_object()) {

                throw ResponseParseError("Invalid tool call");
            }

            const auto& function = call["function"];

            if (!function.contains("name") ||
                !function["name"].is_string()) {

                throw ResponseParseError("Missing tool call name");
            }

            if (!function.contains("arguments")) {
                throw ResponseParseError("Missing tool call arguments");
            }

            const auto arguments = parse_arguments(function["arguments"]);

            std::optional<std::string> tool_call_id = std::nullopt;
            if (call.contains("id")) {
                if (!call["id"].is_string()) {
                    throw ResponseParseError("Tool call id must be a string");
                }
                tool_call_id = call["id"].get<std::string>();
            }

            message.tool_calls.push_back({
                std::move(tool_call_id),
                function["name"].get<std::string>(),
                arguments
            });
        }
    }

    ChatResponse response{std::move(message), std::nullopt, std::nullopt};

    if (choice.contains("finish_reason") &&
        choice["finish_reason"].is_string()) {

        response.finish_reason = choice["finish_reason"].get<std::string>();
    }

    if (body.contains("usage") && body["usage"].is_object()) {
        Usage usage;
        const auto& usage_json = body["usage"];
        if (usage_json.contains("prompt_tokens") &&
            usage_json["prompt_tokens"].is_number_integer()) {
            usage.input_tokens =
                usage_json["prompt_tokens"].get<int>();
        }
        if (usage_json.contains("completion_tokens") &&
            usage_json["completion_tokens"].is_number_integer()) {
            usage.output_tokens =
                usage_json["completion_tokens"].get<int>();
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

std::string error_message_from_body(const std::string& body)
{
    try {
        const json parsed = nlohmann::json::parse(body);
        if (parsed.is_object() && parsed.contains("error") &&
            parsed["error"].is_object() &&
            parsed["error"].contains("message") &&
            parsed["error"]["message"].is_string()) {

            return parsed["error"]["message"].get<std::string>();
        }
    }
    catch (const nlohmann::json::exception&) {
        // Fall through to the raw body.
    }
    return body;
}

} // namespace

StrataClient::StrataClient(const StrataClientConfig& config)
    : StrataClient(
          config,
          std::make_unique<infrastructure::CurlHttpClient>()
      ) {}

StrataClient::StrataClient(
    const StrataClientConfig& config,
    std::unique_ptr<infrastructure::HttpClient> http_client
) : config_(config),
    http_client_(std::move(http_client))
{
    if (config_.model.empty()) {
        throw InvalidRequestError("Strata model must not be empty");
    }

    config_.base_url = normalize_origin(config_.base_url);
    if (config_.base_url.empty()) {
        throw InvalidRequestError(
            "Strata base_url must be an origin (http://host[:port] or "
            "https://host[:port]) without path, query, fragment, or credentials"
        );
    }

    if (config_.chat_completions_path.empty() ||
        config_.chat_completions_path.front() != '/') {
        throw InvalidRequestError(
            "Strata chat_completions_path must start with '/'"
        );
    }

    if (config_.chat_completions_path.find('?') != std::string::npos ||
        config_.chat_completions_path.find('#') != std::string::npos) {
        throw InvalidRequestError(
            "Strata chat_completions_path must not contain query or fragment"
        );
    }

    if (config_.connect_timeout_seconds <= 0) {
        throw InvalidRequestError(
            "Strata connect_timeout_seconds must be greater than zero"
        );
    }

    if (config_.request_timeout_seconds <= 0) {
        throw InvalidRequestError(
            "Strata request_timeout_seconds must be greater than zero"
        );
    }

    if (config_.response_limit_bytes == 0) {
        throw InvalidRequestError(
            "Strata response_limit_bytes must be greater than zero"
        );
    }

    if (config_.api_key_env.empty()) {
        throw InvalidRequestError("Strata api_key_env must not be empty");
    }

    if (config_.api_key_required) {
        const char* key = std::getenv(config_.api_key_env.c_str());
        if (key == nullptr || *key == '\0') {
            throw InvalidRequestError(
                "Missing Strata API key in environment variable: " +
                config_.api_key_env
            );
        }
        api_key_ = key;
    }

    if (!http_client_) {
        throw InvalidRequestError(
            "Strata HttpClient dependency must not be null"
        );
    }
}

ChatResponse StrataClient::chat(const ChatRequest& request)
{
    if (request.messages.empty()) {
        throw InvalidRequestError(
            "ChatRequest must contain at least one message"
        );
    }

    const std::string url =
        config_.base_url + config_.chat_completions_path;

    const std::string request_body =
        serialize_request(request, config_).dump();

    json headers = json::object();
    headers["Content-Type"] = "application/json";
    headers["Accept"] = "application/json";
    if (config_.api_key_required && !api_key_.empty()) {
        headers["Authorization"] = "Bearer " + api_key_;
    }

    std::vector<std::pair<std::string, std::string>> header_pairs;
    for (auto it = headers.begin(); it != headers.end(); ++it) {
        header_pairs.emplace_back(it.key(), it.value().get<std::string>());
    }

    const auto connect_timeout = timeout_from_seconds(
        config_.connect_timeout_seconds,
        "connect_timeout_seconds"
    );
    const auto request_timeout = timeout_from_seconds(
        config_.request_timeout_seconds,
        "request_timeout_seconds"
    );

    ogk::infrastructure::HttpRequest http_request{
        "POST",
        url,
        std::move(header_pairs),
        request_body,
        connect_timeout,
        request_timeout,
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

        throw ApiError(
            static_cast<int>(http_response.status_code),
            "Strata API returned HTTP error: " +
                error_message_from_body(http_response.body),
            http_response.body
        );
    }

    try {
        const json body = json::parse(http_response.body);
        return parse_response(body);
    }
    catch (const nlohmann::json::exception& error) {
        throw ResponseParseError(
            std::string("Failed to parse Strata response: ") + error.what()
        );
    }
}

} // namespace ogk::llm