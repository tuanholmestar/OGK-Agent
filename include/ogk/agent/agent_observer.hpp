#pragma once

#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_call.hpp>
#include <ogk/agent/agent_config.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace ogk::agent {

enum class AgentEventType {
    LlmResponseReceived,
    ToolExecutionStarted,
    ToolExecutionCompleted,
    LoopWarning,
    RunTerminated
};

struct AgentEvent {
    AgentEventType type = AgentEventType::LlmResponseReceived;
    std::size_t step_index = 0;
    std::size_t tool_call_index = 0;
    std::string assistant_content = {};
    std::optional<ogk::llm::ToolCall> tool_call = std::nullopt;
    std::optional<std::string> serialized_tool_result = std::nullopt;
    std::chrono::milliseconds latency{0};
    std::optional<ogk::llm::Usage> usage = std::nullopt;
    std::optional<TerminationReason> termination_reason = std::nullopt;
};

class AgentObserver {
public:
    virtual ~AgentObserver() = default;

    virtual void on_event(const AgentEvent& event) = 0;
};

} // namespace ogk::agent