#pragma once

#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_call.hpp>

#include <optional>
#include <string>
#include <vector>

namespace ogk::agent {

// ConversationHistory is a sequence of Messages using the existing Phase 2 type.
// Each Agent run owns its own history; not shared between runs.
using ConversationHistory = std::vector<ogk::llm::Message>;

// Creates a System message with text content.
inline ogk::llm::Message make_system_message(const std::string& content) {
    return {
        ogk::llm::MessageRole::System,
        {ogk::llm::TextContent{content}},
        {},
        std::nullopt,
        std::nullopt
    };
}

// Creates a User message with text content.
inline ogk::llm::Message make_user_message(const std::string& content) {
    return {
        ogk::llm::MessageRole::User,
        {ogk::llm::TextContent{content}},
        {},
        std::nullopt,
        std::nullopt
    };
}

// Creates a User message with text and base64-encoded image.
inline ogk::llm::Message make_user_message(const std::string& text, const std::string& base64_image) {
    return {
        ogk::llm::MessageRole::User,
        {ogk::llm::TextContent{text}, ogk::llm::ImageContent{base64_image}},
        {},
        std::nullopt,
        std::nullopt
    };
}

// Creates an Assistant message. Tool calls are optional.
inline ogk::llm::Message make_assistant_message(
    const std::string& content,
    const std::vector<ogk::llm::ToolCall>& tool_calls = {}
) {
    return {
        ogk::llm::MessageRole::Assistant,
        content.empty() ? std::vector<ogk::llm::ContentPart>{}
                        : std::vector<ogk::llm::ContentPart>{ogk::llm::TextContent{content}},
        tool_calls,
        std::nullopt,
        std::nullopt
    };
}

// Creates a Tool message from a ToolCall and its serialized result.
// - role = Tool
// - tool_name = tool_call.name
// - tool_call_id = tool_call.id (if present)
// - content = serialized_result (already serialized by caller using ToolResultSerializer)
inline ogk::llm::Message make_tool_message(
    const ogk::llm::ToolCall& tool_call,
    const std::string& serialized_result
) {
    return {
        ogk::llm::MessageRole::Tool,
        {ogk::llm::TextContent{serialized_result}},
        {},
        tool_call.name,
        tool_call.id
    };
}

} // namespace ogk::agent