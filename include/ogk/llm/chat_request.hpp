#pragma once

#include <ogk/llm/chat_options.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_definition.hpp>

#include <optional>
#include <string>
#include <vector>

namespace ogk::llm {

struct ChatRequest {
    std::vector<Message> messages;

    std::vector<ToolDefinition> tools;

    ChatOptions options;

    std::optional<std::string> model = std::nullopt;
};

} // namespace ogk::llm
