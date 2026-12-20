#pragma once

#include <ogk/llm/chat_options.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/tools/loop_detector.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace ogk::tools {
class ToolResultSerializer;
} // namespace ogk::tools

namespace ogk::skills {
class SkillLoader;
class SkillSelector;
class SkillInjector;
struct SkillMatch;
} // namespace ogk::skills

namespace ogk::agent {

using ConversationHistory = std::vector<ogk::llm::Message>;

struct AgentRunRequest {
    std::string task;
    std::optional<std::string> system_prompt = std::nullopt;
};

enum class TerminationReason {
    Completed,
    MaxStepsReached,
    MaxToolCallsReached,
    LoopDetected,
    LLMError,
    RequestBuildError,
    InvalidLLMResponse,
    ResponseTruncated,
    ToolExecutionError,
    SerializationError
};

struct RunContext {
    AgentRunRequest request;
    ConversationHistory history;
    ogk::llm::Message system_message;

    std::size_t llm_calls = 0;
    std::size_t tool_calls = 0;

    bool context_warning_emitted = false;
};

struct AgentRunResult {
    ConversationHistory history;
    TerminationReason termination_reason = TerminationReason::Completed;
    std::string final_response;
    std::size_t llm_calls = 0;
    std::size_t tool_calls = 0;
    std::vector<std::string> diagnostics;
};

struct LoopDetectorConfig {
    std::size_t generic_warning_threshold = 3;
    std::size_t generic_critical_threshold = 5;

    std::size_t ping_pong_warning_cycles = 2;
    std::size_t ping_pong_critical_cycles = 3;
};

struct AgentConfig {
    std::size_t max_steps = 10;
    std::size_t max_tool_calls = 20;

    LoopDetectorConfig loop_config{};

    ogk::llm::ChatOptions chat_options{};

    double context_warning_ratio = 0.8;
};

[[nodiscard]] bool validate_agent_config(const AgentConfig& config);

} // namespace ogk::agent