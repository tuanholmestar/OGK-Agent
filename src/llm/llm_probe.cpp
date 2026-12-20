#include <ogk/llm/llm_probe.hpp>

#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/llm_errors.hpp>
#include <ogk/llm/message.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>
#include <string>
#include <utility>
#include <variant>

namespace ogk::llm {
namespace {

std::string redact(const std::string& text,
                   const std::optional<std::string>& secret)
{
    if (!secret.has_value() || secret->empty()) {
        return text;
    }

    std::string result;
    result.reserve(text.size());
    std::size_t position = 0;
    while (position < text.size()) {
        const std::size_t found = text.find(*secret, position);
        if (found == std::string::npos) {
            result.append(text, position, std::string::npos);
            break;
        }
        result.append(text, position, found - position);
        result.append("***");
        position = found + secret->size();
    }
    return result;
}

std::string uppercase(std::string value) {
    std::transform(
        value.begin(),
        value.end(),
        value.begin(),
        [](unsigned char character) {
            return static_cast<char>(std::toupper(character));
        }
    );
    return value;
}

std::string provider_label(LlmProvider provider) {
    switch (provider) {
    case LlmProvider::Ollama:
        return "ollama";
    case LlmProvider::OpenAICompatible:
        return "openai_compatible";
    case LlmProvider::Strata:
        return "strata";
    }
    return "unknown";
}

std::string status_label(ProbeStatus status) {
    return uppercase(probe_status_name(status));
}

} // namespace

const char* probe_status_name(ProbeStatus status) noexcept {
    switch (status) {
    case ProbeStatus::Success:
        return "success";
    case ProbeStatus::ConfigurationError:
        return "configuration_error";
    case ProbeStatus::ConnectionError:
        return "connection_error";
    case ProbeStatus::AuthenticationError:
        return "authentication_error";
    case ProbeStatus::ModelNotFoundError:
        return "model_not_found";
    case ProbeStatus::RateLimitedError:
        return "rate_limited";
    case ProbeStatus::ApiError:
        return "api_error";
    case ProbeStatus::TimeoutError:
        return "timeout";
    case ProbeStatus::InvalidResponseError:
        return "invalid_response";
    case ProbeStatus::UnknownError:
        return "unknown_error";
    }
    return "unknown_error";
}

int probe_exit_code(ProbeStatus status) noexcept {
    switch (status) {
    case ProbeStatus::Success:
        return 0;
    case ProbeStatus::ConfigurationError:
        return 2;
    case ProbeStatus::ConnectionError:
        return 3;
    case ProbeStatus::AuthenticationError:
        return 4;
    case ProbeStatus::ModelNotFoundError:
        return 5;
    case ProbeStatus::RateLimitedError:
        return 6;
    case ProbeStatus::ApiError:
        return 7;
    case ProbeStatus::TimeoutError:
        return 8;
    case ProbeStatus::InvalidResponseError:
        return 9;
    case ProbeStatus::UnknownError:
        return 10;
    }
    return 10;
}

ProbeResult probe_llm(
    const RuntimeConfig& config,
    std::unique_ptr<infrastructure::HttpClient> http_client
) {
    ProbeResult result;
    result.provider = provider_label(config.provider);
    result.model = config.model;
    result.base_url = config.base_url;
    result.api_key_configured =
        config.api_key.has_value() && !config.api_key->empty();

    const auto start = std::chrono::steady_clock::now();
    auto record_elapsed = [&]() {
        result.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
    };

    try {
        auto client = make_llm_client(config, std::move(http_client));

        ChatRequest request;
        request.messages.push_back(Message{
            MessageRole::System,
            {TextContent{
                "You are a connectivity check. Do not use tools."
            }},
            {},
            std::nullopt,
            std::nullopt
        });
        request.messages.push_back(Message{
            MessageRole::User,
            {TextContent{"Reply with OK."}},
            {},
            std::nullopt,
            std::nullopt
        });
        request.options.temperature = config.temperature;
        request.options.max_tokens = config.max_tokens.value_or(16);
        request.options.num_ctx = config.num_ctx;
        request.model = config.model;

        const ChatResponse response = client->chat(request);
        record_elapsed();

        bool has_text = false;
        for (const auto& part : response.message.content) {
            if (const auto* text = std::get_if<TextContent>(&part)) {
                if (!text->text.empty()) {
                    has_text = true;
                    break;
                }
            }
        }
        const bool has_tool_calls = !response.message.tool_calls.empty();

        if (!has_text && !has_tool_calls) {
            result.status = ProbeStatus::InvalidResponseError;
            result.message =
                "Assistant response contained neither text nor tool calls";
            return result;
        }

        result.status = ProbeStatus::Success;
        result.empty_response = !has_text;
        result.message = has_text
            ? "Connectivity OK"
            : "Connectivity OK (tool-call-only response)";
        return result;
    }
    catch (const ApiError& error) {
        record_elapsed();
        result.http_status = error.status_code();
        result.message = redact(error.what(), config.api_key);
        if (error.status_code() == 401 || error.status_code() == 403) {
            result.status = ProbeStatus::AuthenticationError;
        }
        else if (error.status_code() == 404) {
            result.status = ProbeStatus::ModelNotFoundError;
        }
        else if (error.status_code() == 429) {
            result.status = ProbeStatus::RateLimitedError;
        }
        else {
            result.status = ProbeStatus::ApiError;
        }
        return result;
    }
    catch (const TimeoutError& error) {
        record_elapsed();
        result.message = redact(error.what(), config.api_key);
        result.status = ProbeStatus::TimeoutError;
        return result;
    }
    catch (const ConnectionError& error) {
        record_elapsed();
        result.message = redact(error.what(), config.api_key);
        result.status = ProbeStatus::ConnectionError;
        return result;
    }
    catch (const ResponseParseError& error) {
        record_elapsed();
        result.message = redact(error.what(), config.api_key);
        result.status = ProbeStatus::InvalidResponseError;
        return result;
    }
    catch (const InvalidRequestError& error) {
        record_elapsed();
        result.message = redact(error.what(), config.api_key);
        result.status = ProbeStatus::ConfigurationError;
        return result;
    }
    catch (const std::exception& error) {
        record_elapsed();
        result.message = redact(error.what(), config.api_key);
        result.status = ProbeStatus::UnknownError;
        return result;
    }
    catch (...) {
        record_elapsed();
        result.message = "Unknown connectivity error";
        result.status = ProbeStatus::UnknownError;
        return result;
    }
}

std::string format_probe_text(const ProbeResult& result) {
    std::ostringstream output;
    output << "LLM connectivity probe\n";
    output << "Status: " << status_label(result.status)
           << " (exit " << probe_exit_code(result.status) << ")\n";
    output << "Provider: " << result.provider << '\n';
    output << "Model: " << result.model << '\n';
    output << "Base URL: " << result.base_url << '\n';
    output << "HTTP status: " << result.http_status << '\n';
    output << "Elapsed: " << result.elapsed_ms << " ms\n";
    output << "API key configured: "
           << (result.api_key_configured ? "yes" : "no") << '\n';
    output << "Result: " << result.message << '\n';
    return output.str();
}

nlohmann::json to_probe_json(const ProbeResult& result) {
    nlohmann::json output;
    output["status"] = probe_status_name(result.status);
    output["success"] = result.status == ProbeStatus::Success;
    output["exit_code"] = probe_exit_code(result.status);
    output["provider"] = result.provider;
    output["model"] = result.model;
    output["base_url"] = result.base_url;
    output["http_status"] = result.http_status;
    output["elapsed_ms"] = result.elapsed_ms;
    output["empty_response"] = result.empty_response;
    output["api_key_configured"] = result.api_key_configured;
    output["message"] = result.message;
    return output;
}

} // namespace ogk::llm