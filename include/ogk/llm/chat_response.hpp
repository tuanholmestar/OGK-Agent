#pragma once

#include <ogk/llm/message.hpp>

#include <optional>
#include <string>

namespace ogk::llm {

struct Usage {
    std::optional<int> input_tokens;
    std::optional<int> output_tokens;
};

struct ChatResponse {
    Message message;

    std::optional<std::string> finish_reason;

    std::optional<Usage> usage;

    // HTTP status code of the upstream response that produced this ChatResponse.
    // Populated by the clients on the success path so callers (e.g. the
    // connectivity probe) can report the real status instead of a default.
    long http_status = 200;
};

} // namespace ogk::llm
