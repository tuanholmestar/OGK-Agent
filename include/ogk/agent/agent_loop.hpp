#pragma once

#include <ogk/agent/agent_config.hpp>
#include <ogk/agent/agent_observer.hpp>
#include <ogk/agent/conversation_history.hpp>
#include <ogk/agent/tool_mapping.hpp>

#include <ogk/llm/llm_client.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>

#include <ogk/tools/tool_registry.hpp>
#include <ogk/tools/tool_result_serializer.hpp>
#include <ogk/tools/loop_detector.hpp>

#include <ogk/skills/skill_loader.hpp>
#include <ogk/skills/skill_selector.hpp>
#include <ogk/skills/skill_injector.hpp>

#include <memory>
#include <string>
#include <vector>

namespace ogk::agent {

class AgentLoop {
public:
    struct Dependencies {
        ogk::llm::LLMClient& llm_client;
        ogk::tools::ToolRegistry& tool_registry;
        ogk::tools::ToolResultSerializer& tool_result_serializer;
        ogk::skills::SkillLoader& skill_loader;
        ogk::skills::SkillSelector& skill_selector;
        ogk::skills::SkillInjector& skill_injector;
        ogk::tools::LoopDetector& loop_detector;
    };

    explicit AgentLoop(const Dependencies& deps, const AgentConfig& config = {});

    AgentLoop(const AgentLoop&) = delete;
    AgentLoop& operator=(const AgentLoop&) = delete;
    AgentLoop(AgentLoop&&) = delete;
    AgentLoop& operator=(AgentLoop&&) = delete;

    ~AgentLoop() = default;

    AgentRunResult run(const AgentRunRequest& request);

    void add_observer(std::unique_ptr<AgentObserver> observer);

protected:
    virtual ogk::llm::ChatRequest build_request(const RunContext& context);

    virtual ogk::llm::ChatResponse think(const ogk::llm::ChatRequest& request);

    virtual ogk::tools::ToolResult execute_tool_call(
        const ogk::llm::ToolCall& tool_call,
        RunContext& context
    );

    virtual void notify_observers(const AgentEvent& event, AgentRunResult& result);

    virtual bool should_continue_after_llm_response(
        const ogk::llm::ChatResponse& response,
        RunContext& context
    );

    virtual TerminationReason check_step_limit(RunContext& context);

    virtual TerminationReason check_tool_budget(
        const std::vector<ogk::llm::ToolCall>& tool_calls,
        RunContext& context
    );

    virtual void append_assistant_message(
        const ogk::llm::ChatResponse& response,
        RunContext& context
    );

    virtual std::vector<ogk::skills::SkillMatch> select_skills(
        const std::string& task
    );

    virtual std::string build_system_prompt(
        const std::optional<std::string>& base_prompt,
        const std::vector<ogk::skills::SkillMatch>& skill_matches
    );

    virtual ogk::llm::Message create_system_message(
        const std::string& system_prompt
    );

    virtual void emit_context_warning_if_needed(RunContext& context, AgentRunResult& result, const std::optional<ogk::llm::Usage>& usage);

private:
    void run_impl(const AgentRunRequest& request, RunContext& context, AgentRunResult& result);

    void process_tool_calls(
        const std::vector<ogk::llm::ToolCall>& tool_calls,
        RunContext& context,
        AgentRunResult& result
    );

    void handle_llm_error(const std::exception& error, RunContext& context, AgentRunResult& result);
    void handle_request_build_error(const std::exception& error, RunContext& context, AgentRunResult& result);
    void handle_tool_execution_error(const std::exception& error, RunContext& context, AgentRunResult& result);
    void handle_serialization_error(const std::exception& error, RunContext& context, AgentRunResult& result);

    const Dependencies deps_;
    const AgentConfig config_;
    std::vector<std::unique_ptr<AgentObserver>> observers_;
    bool running_ = false;
    std::vector<ogk::skills::Skill> loaded_skills_;
};

} // namespace ogk::agent