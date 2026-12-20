#include <ogk/agent/agent_loop.hpp>

#include <ogk/agent/agent_config.hpp>
#include <ogk/agent/conversation_history.hpp>
#include <ogk/agent/tool_mapping.hpp>

#include <ogk/llm/chat_options.hpp>
#include <ogk/llm/llm_errors.hpp>

#include <ogk/skills/skill_loader.hpp>
#include <ogk/skills/skill_selector.hpp>
#include <ogk/skills/skill_injector.hpp>

#include <ogk/tools/loop_detector.hpp>
#include <ogk/tools/tool_result_serializer.hpp>

#include <algorithm>
#include <chrono>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>

namespace ogk::agent {

AgentLoop::AgentLoop(const Dependencies& deps, const AgentConfig& config)
    : deps_(deps), config_(config) {
    if (!validate_agent_config(config_)) {
        throw std::invalid_argument("Invalid AgentConfig");
    }
}

AgentRunResult AgentLoop::run(const AgentRunRequest& request) {
    if (running_) {
        throw std::logic_error("AgentLoop is already running");
    }

    running_ = true;

    RunContext context;
    context.request = request;

    AgentRunResult result;

    try {
        run_impl(request, context, result);
    } catch (...) {
        running_ = false;
        throw;
    }

    running_ = false;

    result.history = std::move(context.history);
    result.llm_calls = context.llm_calls;
    result.tool_calls = context.tool_calls;

    return result;
}

void AgentLoop::add_observer(std::unique_ptr<AgentObserver> observer) {
    if (running_) {
        throw std::logic_error("Cannot add observer while AgentLoop is running");
    }
    observers_.push_back(std::move(observer));
}

ogk::llm::ChatRequest AgentLoop::build_request(const RunContext& context) {
    ogk::llm::ChatRequest request;

    request.messages = context.history;

    const auto tool_defs = deps_.tool_registry.get_definitions();
    request.tools = to_llm_tool_definitions(tool_defs);

    request.options = config_.chat_options;

    return request;
}

ogk::llm::ChatResponse AgentLoop::think(const ogk::llm::ChatRequest& request) {
    return deps_.llm_client.chat(request);
}

ogk::tools::ToolResult AgentLoop::execute_tool_call(
    const ogk::llm::ToolCall& tool_call,
    RunContext& context
) {
    (void)context;
    return deps_.tool_registry.execute(tool_call.name, tool_call.arguments);
}

void AgentLoop::notify_observers(const AgentEvent& event, AgentRunResult& result) {
    for (auto& observer : observers_) {
        try {
            observer->on_event(event);
        }
        catch (const std::bad_alloc&) {
            throw;
        }
        catch (const std::exception& error) {
            result.diagnostics.push_back(std::string("Observer exception: ") + error.what());
        }
        catch (...) {
            result.diagnostics.push_back("Observer exception: unknown");
        }
    }
}

bool AgentLoop::should_continue_after_llm_response(
    const ogk::llm::ChatResponse& response,
    RunContext& context
) {
    (void)context;
    if (response.message.role != ogk::llm::MessageRole::Assistant) {
        return false;
    }

    const auto& finish_reason = response.finish_reason;
    if (!finish_reason.has_value() || finish_reason->empty()) {
        return false;
    }

    if (*finish_reason == "length") {
        return false;
    }

    if (*finish_reason != "stop") {
        return false;
    }

    if (response.message.tool_calls.empty()) {
        return false;
    }

    return true;
}

TerminationReason AgentLoop::check_step_limit(RunContext& context) {
    if (context.llm_calls >= config_.max_steps) {
        return TerminationReason::MaxStepsReached;
    }
    return TerminationReason::Completed;
}

TerminationReason AgentLoop::check_tool_budget(
    const std::vector<ogk::llm::ToolCall>& tool_calls,
    RunContext& context
) {
    const std::size_t remaining = config_.max_tool_calls > context.tool_calls
        ? config_.max_tool_calls - context.tool_calls
        : 0;

    if (tool_calls.size() > remaining) {
        return TerminationReason::MaxToolCallsReached;
    }
    return TerminationReason::Completed;
}

void AgentLoop::append_assistant_message(
    const ogk::llm::ChatResponse& response,
    RunContext& context
) {
    context.history.push_back(response.message);
}

std::vector<ogk::skills::SkillMatch> AgentLoop::select_skills(const std::string& task) {
    const auto load_report = deps_.skill_loader.load();
    loaded_skills_ = std::move(load_report.skills);
    return deps_.skill_selector.select(task, loaded_skills_);
}

std::string AgentLoop::build_system_prompt(
    const std::optional<std::string>& base_prompt,
    const std::vector<ogk::skills::SkillMatch>& skill_matches
) {
    std::string system_prompt;

    if (base_prompt.has_value()) {
        system_prompt = *base_prompt;
    }

    if (!skill_matches.empty()) {
        const auto injection_result = deps_.skill_injector.inject(skill_matches);
        if (!injection_result.content.empty()) {
            if (!system_prompt.empty()) {
                system_prompt += "\n\n";
            }
            system_prompt += injection_result.content;
        }
    }

    return system_prompt;
}

ogk::llm::Message AgentLoop::create_system_message(const std::string& system_prompt) {
    return make_system_message(system_prompt);
}

void AgentLoop::emit_context_warning_if_needed(RunContext& context, AgentRunResult& result, const std::optional<ogk::llm::Usage>& usage) {
    if (context.context_warning_emitted) {
        return;
    }

    if (!config_.chat_options.num_ctx.has_value()) {
        return;
    }

    const auto num_ctx = *config_.chat_options.num_ctx;
    if (num_ctx == 0) {
        return;
    }

    if (!usage.has_value() || !usage->input_tokens.has_value()) {
        return;
    }

    const double threshold = static_cast<double>(num_ctx) * config_.context_warning_ratio;
    const double input_tokens = static_cast<double>(*usage->input_tokens);

    if (input_tokens >= threshold) {
        context.context_warning_emitted = true;
        result.diagnostics.push_back(
            "Context warning: input tokens (" + std::to_string(*usage->input_tokens) +
            ") exceeded " + std::to_string(config_.context_warning_ratio * 100) + "% of context window (" +
            std::to_string(num_ctx) + ")"
        );
    }
}

void AgentLoop::run_impl(const AgentRunRequest& request, RunContext& context, AgentRunResult& result) {
    deps_.loop_detector.reset();

    auto skill_matches = select_skills(request.task);
    std::string system_prompt = build_system_prompt(request.system_prompt, skill_matches);
    context.system_message = create_system_message(system_prompt);

    if (!system_prompt.empty()) {
        context.history.push_back(context.system_message);
    }

    context.history.push_back(make_user_message(request.task));

    while (true) {
        ogk::llm::ChatRequest chat_request;
        try {
            chat_request = build_request(context);
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& error) {
            handle_request_build_error(error, context, result);
            return;
        } catch (...) {
            handle_request_build_error(std::runtime_error("Unknown error in build_request"), context, result);
            return;
        }

        context.llm_calls++;

        ogk::llm::ChatResponse response;
        try {
            response = think(chat_request);
        } catch (const ogk::llm::InvalidRequestError& error) {
            handle_request_build_error(error, context, result);
            return;
        } catch (const std::logic_error&) {
            // Reentrancy violation (std::logic_error from run() or add_observer())
            // must propagate out, not be converted to LLMError
            throw;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& error) {
            handle_llm_error(error, context, result);
            return;
        } catch (...) {
            handle_llm_error(std::runtime_error("Unknown error in think"), context, result);
            return;
        }

        notify_observers(AgentEvent{
            .type = AgentEventType::LlmResponseReceived,
            .step_index = context.llm_calls,
            .assistant_content = [&]() {
                std::string content;
                for (const auto& part : response.message.content) {
                    if (auto* text = std::get_if<ogk::llm::TextContent>(&part)) {
                        content += text->text;
                    }
                }
                return content;
            }(),
            .usage = response.usage
        }, result);

        emit_context_warning_if_needed(context, result, response.usage);

        if (response.message.role != ogk::llm::MessageRole::Assistant) {
            result.termination_reason = TerminationReason::InvalidLLMResponse;
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }

        const auto& finish_reason = response.finish_reason;
        if (!finish_reason.has_value() || finish_reason->empty()) {
            result.termination_reason = TerminationReason::InvalidLLMResponse;
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }

        if (*finish_reason == "length") {
            result.termination_reason = TerminationReason::ResponseTruncated;
            append_assistant_message(response, context);
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }

        if (*finish_reason != "stop") {
            result.termination_reason = TerminationReason::InvalidLLMResponse;
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }

        append_assistant_message(response, context);

        // Check max_steps after receiving response
        // The Nth LLM call is allowed; if it has tool calls, terminate with MaxStepsReached
        if (context.llm_calls >= config_.max_steps && !response.message.tool_calls.empty()) {
            result.termination_reason = TerminationReason::MaxStepsReached;
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }

        if (response.message.tool_calls.empty()) {
            std::string final_content;
            for (const auto& part : response.message.content) {
                if (auto* text = std::get_if<ogk::llm::TextContent>(&part)) {
                    final_content += text->text;
                }
            }
            if (final_content.empty()) {
                result.termination_reason = TerminationReason::InvalidLLMResponse;
                notify_observers(AgentEvent{
                    .type = AgentEventType::RunTerminated,
                    .step_index = context.llm_calls,
                    .termination_reason = result.termination_reason
                }, result);
                return;
            }
            result.termination_reason = TerminationReason::Completed;
            result.final_response = std::move(final_content);
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }

        const auto budget_reason = check_tool_budget(response.message.tool_calls, context);
        if (budget_reason != TerminationReason::Completed) {
            result.termination_reason = budget_reason;
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }

        process_tool_calls(response.message.tool_calls, context, result);

        if (result.termination_reason != TerminationReason::Completed) {
            notify_observers(AgentEvent{
                .type = AgentEventType::RunTerminated,
                .step_index = context.llm_calls,
                .termination_reason = result.termination_reason
            }, result);
            return;
        }
    }
}

void AgentLoop::process_tool_calls(
    const std::vector<ogk::llm::ToolCall>& tool_calls,
    RunContext& context,
    AgentRunResult& result
) {
    for (std::size_t i = 0; i < tool_calls.size(); ++i) {
        const auto& tool_call = tool_calls[i];

        const auto severity = deps_.loop_detector.observe(tool_call);
        if (severity == ogk::tools::LoopSeverity::Critical) {
            result.termination_reason = TerminationReason::LoopDetected;
            return;
        }

        if (severity == ogk::tools::LoopSeverity::Warning) {
            notify_observers(AgentEvent{
                .type = AgentEventType::LoopWarning,
                .step_index = context.llm_calls,
                .tool_call_index = i,
                .tool_call = tool_call
            }, result);
        }
    }

    for (std::size_t i = 0; i < tool_calls.size(); ++i) {
        const auto& tool_call = tool_calls[i];

        notify_observers(AgentEvent{
            .type = AgentEventType::ToolExecutionStarted,
            .step_index = context.llm_calls,
            .tool_call_index = i,
            .tool_call = tool_call
        }, result);

        context.tool_calls++;

        ogk::tools::ToolResult tool_result = ogk::tools::ToolResult::make_success(nlohmann::json::object());
        try {
            tool_result = execute_tool_call(tool_call, context);
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& error) {
            handle_tool_execution_error(error, context, result);
            return;
        } catch (...) {
            handle_tool_execution_error(std::runtime_error("Unknown error in execute_tool_call"), context, result);
            return;
        }

        std::string serialized_result;
        try {
            serialized_result = deps_.tool_result_serializer.serialize(tool_result);
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& error) {
            handle_serialization_error(error, context, result);
            return;
        } catch (...) {
            handle_serialization_error(std::runtime_error("Unknown error in serialization"), context, result);
            return;
        }

        auto tool_message = make_tool_message(tool_call, serialized_result);
        context.history.push_back(std::move(tool_message));

        notify_observers(AgentEvent{
            .type = AgentEventType::ToolExecutionCompleted,
            .step_index = context.llm_calls,
            .tool_call_index = i,
            .tool_call = tool_call,
            .serialized_tool_result = serialized_result
        }, result);
    }
}

void AgentLoop::handle_llm_error(
    const std::exception& error,
    RunContext& context,
    AgentRunResult& result
) {
    (void)context;
    result.termination_reason = TerminationReason::LLMError;
    result.diagnostics.push_back(std::string("LLMError: ") + error.what());
}

void AgentLoop::handle_request_build_error(
    const std::exception& error,
    RunContext& context,
    AgentRunResult& result
) {
    (void)context;
    result.termination_reason = TerminationReason::RequestBuildError;
    result.diagnostics.push_back(std::string("RequestBuildError: ") + error.what());
}

void AgentLoop::handle_tool_execution_error(
    const std::exception& error,
    RunContext& context,
    AgentRunResult& result
) {
    (void)context;
    result.termination_reason = TerminationReason::ToolExecutionError;
    result.diagnostics.push_back(std::string("ToolExecutionError: ") + error.what());
}

void AgentLoop::handle_serialization_error(
    const std::exception& error,
    RunContext& context,
    AgentRunResult& result
) {
    (void)context;
    result.termination_reason = TerminationReason::SerializationError;
    result.diagnostics.push_back(std::string("SerializationError: ") + error.what());
}

} // namespace ogk::agent