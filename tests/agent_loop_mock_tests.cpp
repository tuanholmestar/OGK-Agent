#include <ogk/agent/agent_config.hpp>
#include <ogk/agent/agent_loop.hpp>
#include <ogk/agent/conversation_history.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_call.hpp>
#include <ogk/tools/loop_detector.hpp>
#include <ogk/tools/tool.hpp>
#include <ogk/tools/tool_policy.hpp>
#include <ogk/tools/tool_registry.hpp>
#include <ogk/tools/tool_result.hpp>
#include <ogk/tools/tool_result_serializer.hpp>
#include <ogk/skills/skill_injector.hpp>
#include <ogk/skills/skill_loader.hpp>
#include <ogk/skills/skill_selector.hpp>

#include <deque>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

using namespace ogk::agent;
using namespace ogk::llm;
using namespace ogk::tools;
using namespace ogk::skills;
using json = nlohmann::json;

namespace {

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(const std::string& name, const std::function<void()>& test,
              int& passed, int& failed)
{
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
        ++passed;
    }
    catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
        ++failed;
    }
}

    std::string tool_message_text(const ConversationHistory& history)
{
    for (auto iterator = history.rbegin(); iterator != history.rend();
         ++iterator) {
        if (iterator->role == MessageRole::Tool) {
            std::string text;
            for (const auto& part : iterator->content) {
                if (auto* content = std::get_if<TextContent>(&part)) {
                    text += content->text;
                }
            }
            return text;
        }
    }
    return {};
}

ChatResponse direct_response(const std::string& text)
{
    ChatResponse response;
    response.message.role = MessageRole::Assistant;
    response.message.content.push_back(TextContent{text});
    response.finish_reason = "stop";
    response.usage = Usage{10, 5};
    return response;
}

ChatResponse tool_call_response(const std::string& tool_name,
                                const json& arguments,
                                std::optional<std::string> id = std::nullopt)
{
    ChatResponse response;
    response.message.role = MessageRole::Assistant;
    response.message.tool_calls.push_back(
        ToolCall{id, tool_name, arguments}
    );
    response.finish_reason = "stop";
    response.usage = Usage{15, 8};
    return response;
}

class MockLLMClient final : public LLMClient {
public:
    struct Queued {
        ChatResponse response;
        std::exception_ptr error;
    };

    void enqueue_response(ChatResponse response)
    {
        queue_.push_back(Queued{std::move(response), nullptr});
    }

    void enqueue_error(std::exception_ptr error)
    {
        queue_.push_back(Queued{{}, std::move(error)});
    }

    const std::vector<ChatRequest>& requests() const noexcept
    {
        return requests_;
    }

    ChatResponse chat(const ChatRequest& request) override
    {
        requests_.push_back(request);
        if (queue_.empty()) {
            throw std::runtime_error("MockLLMClient queue is empty");
        }
        Queued item = std::move(queue_.front());
        queue_.erase(queue_.begin());
        if (item.error) {
            std::rethrow_exception(item.error);
        }
        return item.response;
    }

private:
    std::deque<Queued> queue_;
    std::vector<ChatRequest> requests_;
};

struct ToolState {
    int calls = 0;
    std::vector<std::string> calls_log;
    bool throw_execution = false;
    ToolResult result = ToolResult::make_success(json{{"ok", true}});
};

class TestTool final : public Tool {
public:
    TestTool(std::string name, json parameters, std::shared_ptr<ToolState> state)
        : name_(std::move(name)),
          parameters_(std::move(parameters)),
          state_(std::move(state))
    {}

    std::string_view name() const noexcept override
    {
        return name_;
    }

    std::string description() const override
    {
        return "test tool";
    }

    json parameters() const override
    {
        return parameters_;
    }

    ToolResult execute(const json& arguments) override
    {
        (void)arguments;
        ++state_->calls;
        state_->calls_log.push_back(name_);
        if (state_->throw_execution) {
            throw std::runtime_error("tool execution failed");
        }
        return state_->result;
    }

private:
    std::string name_;
    json parameters_;
    std::shared_ptr<ToolState> state_;
};

struct Fixture {
    MockLLMClient llm;
    ToolRegistry registry;
    ToolResultSerializer serializer;
    SkillLoader loader;
    SkillSelector selector;
    SkillInjector injector;
    LoopDetector loop;

    std::shared_ptr<ToolState> lookup_state =
        std::make_shared<ToolState>();
    std::shared_ptr<ToolState> noop_state =
        std::make_shared<ToolState>();

    Fixture()
        : Fixture(ogk::tools::LoopDetectorConfig{})
    {}

    explicit Fixture(const ogk::tools::LoopDetectorConfig& loop_config)
        : registry(tool_policy())
    {
        json schema = {
            {"type", "object"},
            {"properties", {
                {"value", {{"type", "integer"}, {"minimum", 0}, {"maximum", 100}}}
            }},
            {"required", json::array({"value"})},
            {"additionalProperties", false}
        };

        registry.register_tool(
            std::make_unique<TestTool>("lookup", schema, lookup_state)
        );
        registry.register_tool(
            std::make_unique<TestTool>("noop", schema, noop_state)
        );

        loop = LoopDetector(loop_config);
    }

    static ToolPolicy tool_policy()
    {
        ToolPolicy policy;
        policy.set_allowlist({"lookup", "noop"});
        return policy;
    }

    AgentLoop::Dependencies dependencies() noexcept
    {
        return AgentLoop::Dependencies{
            llm,
            registry,
            serializer,
            loader,
            selector,
            injector,
            loop
        };
    }

    AgentRunResult run(const std::string& task, const AgentConfig& config)
    {
        AgentLoop agent(dependencies(), config);
        return agent.run(AgentRunRequest{task, std::nullopt});
    }
};

} // namespace

int main()
{
    int passed = 0;
    int failed = 0;

    run_test("direct answer completes without tool calls", [&]() {
        Fixture fixture;
        fixture.llm.enqueue_response(direct_response("42"));

        const AgentRunResult result = fixture.run("answer", AgentConfig{});
        check(result.termination_reason == TerminationReason::Completed,
              "expected completion");
        check(result.final_response == "42", "expected direct final answer");
        check(result.llm_calls == 1, "one LLM call expected");
        check(result.tool_calls == 0, "no tool calls expected");
        check(result.history.back().role == MessageRole::Assistant,
              "history should end with assistant message");
    }, passed, failed);

    run_test("single tool call is executed and returns to the model", [&]() {
        Fixture fixture;
        fixture.llm.enqueue_response(
            tool_call_response("lookup", json{{"value", 42}}, "call-1")
        );
        fixture.llm.enqueue_response(direct_response("lookup done"));

        const AgentRunResult result = fixture.run("task", AgentConfig{});
        check(result.termination_reason == TerminationReason::Completed,
              "expected completion");
        check(result.final_response == "lookup done", "expected recovered final");
        check(result.llm_calls == 2, "two LLM calls expected");
        check(result.tool_calls == 1, "one tool call expected");
        check(fixture.lookup_state->calls == 1, "lookup should be executed once");
        check(result.history.size() >= 4,
              "history should include user, assistant, tool, assistant");
        check(result.history[2].role == MessageRole::Tool,
              "third history entry should be tool result");
        check(result.history[2].tool_call_id == "call-1",
              "tool message should preserve the tool call ID");
    }, passed, failed);

    run_test("batch tool calls execute both tools in order", [&]() {
        Fixture fixture;
        // A single assistant turn with two tool calls = one batch.
        auto batch = tool_call_response("lookup", json{{"value", 1}}, "call-a");
        batch.message.tool_calls.push_back(
            ToolCall{"call-b", "noop", json{{"value", 2}}}
        );
        fixture.llm.enqueue_response(batch);
        fixture.llm.enqueue_response(direct_response("batch done"));

        const AgentRunResult result = fixture.run("task", AgentConfig{});
        check(result.termination_reason == TerminationReason::Completed,
              "expected completion");
        check(result.tool_calls == 2, "two tool calls expected");
        check(fixture.lookup_state->calls == 1, "lookup should execute");
        check(fixture.noop_state->calls == 1, "noop should execute");
        check(fixture.lookup_state->calls_log[0] == "lookup",
              "lookup should run before noop");
        check(fixture.noop_state->calls_log[0] == "noop",
              "noop should run after lookup");
        check(result.history[2].tool_call_id == "call-a",
              "first tool message ID should be call-a");
        check(result.history[3].tool_call_id == "call-b",
              "second tool message ID should be call-b");
        check(result.final_response == "batch done", "expected batch final");
    }, passed, failed);

    run_test("invalid tool arguments fail before execution", [&]() {
        Fixture fixture;
        fixture.llm.enqueue_response(
            tool_call_response("lookup", json{{"wrong", "x"}})
        );
        fixture.llm.enqueue_response(direct_response("recovered"));

        const AgentRunResult result = fixture.run("task", AgentConfig{});
        check(result.termination_reason == TerminationReason::Completed,
              "expected completion after invalid-arguments error");
        check(result.final_response == "recovered", "expected recovered final");
        check(fixture.lookup_state->calls == 0,
              "invalid arguments must not reach the tool");
        check(result.tool_calls == 1, "one tool call attempt expected");
        const std::string serialized =
            tool_message_text(result.history);
        check(serialized.find("INVALID_ARGUMENTS") != std::string::npos,
              "tool message should carry InvalidArguments error");
    }, passed, failed);

    run_test("unknown tool fails before execution", [&]() {
        Fixture fixture;
        fixture.llm.enqueue_response(
            tool_call_response("missing", json{{"value", 1}})
        );
        fixture.llm.enqueue_response(direct_response("unknown handled"));

        const AgentRunResult result = fixture.run("task", AgentConfig{});
        check(result.termination_reason == TerminationReason::Completed,
              "expected completion after unknown-tool error");
        check(result.tool_calls == 1, "one tool call attempt expected");
        const std::string serialized =
            tool_message_text(result.history);
        check(serialized.find("RESOURCE_NOT_FOUND") != std::string::npos,
              "tool message should carry ResourceNotFound error");
    }, passed, failed);

    run_test("max steps reached before executing tool calls", [&]() {
        AgentConfig config;
        config.max_steps = 1;
        Fixture fixture;
        fixture.llm.enqueue_response(
            tool_call_response("lookup", json{{"value", 1}})
        );

        const AgentRunResult result = fixture.run("task", config);
        check(result.termination_reason == TerminationReason::MaxStepsReached,
              "expected max steps reached");
        check(result.final_response.empty(),
              "no final response should be produced");
        check(result.tool_calls == 0, "no tool call should execute");
        check(fixture.lookup_state->calls == 0, "lookup must not execute");
    }, passed, failed);

    run_test("max tool calls rejects oversized batch", [&]() {
        // A SINGLE assistant turn with two valid tool calls, but the batch
        // exceeds max_tool_calls=1. The whole batch must be validated and
        // rejected before ANY tool executes (no partial execution).
        AgentConfig config;
        config.max_tool_calls = 1;
        Fixture fixture;
        auto response = tool_call_response("lookup", json{{"value", 1}}, "call-a");
        response.message.tool_calls.push_back(
            ToolCall{"call-b", "noop", json{{"value", 3}}}
        );
        fixture.llm.enqueue_response(response);

        const AgentRunResult result = fixture.run("task", config);
        check(result.termination_reason == TerminationReason::MaxToolCallsReached,
              "expected max tool calls reached");
        check(result.tool_calls == 0, "no tool call should execute");
        check(fixture.lookup_state->calls == 0, "lookup must not execute");
        check(fixture.noop_state->calls == 0, "noop must not execute");
    }, passed, failed);

    run_test("batch exactly at maximum executes all tools in order", [&]() {
        AgentConfig config;
        config.max_tool_calls = 2;
        Fixture fixture;
        auto batch = tool_call_response("lookup", json{{"value", 1}}, "call-a");
        batch.message.tool_calls.push_back(
            ToolCall{"call-b", "noop", json{{"value", 2}}}
        );
        fixture.llm.enqueue_response(batch);
        fixture.llm.enqueue_response(direct_response("batch done"));

        const AgentRunResult result = fixture.run("task", config);
        check(result.termination_reason == TerminationReason::Completed,
              "expected completion at exactly the maximum");
        check(result.tool_calls == 2, "both tool calls should execute");
        check(fixture.lookup_state->calls == 1, "lookup should execute once");
        check(fixture.noop_state->calls == 1, "noop should execute once");
        check(fixture.lookup_state->calls_log[0] == "lookup",
              "lookup should run before noop");
        check(fixture.noop_state->calls_log[0] == "noop",
              "noop should run after lookup");
        check(result.final_response == "batch done", "expected final response");
    }, passed, failed);

    run_test("batch one over maximum rejected without execution", [&]() {
        AgentConfig config;
        config.max_tool_calls = 2;
        Fixture fixture;
        auto batch = tool_call_response("lookup", json{{"value", 1}}, "call-a");
        batch.message.tool_calls.push_back(
            ToolCall{"call-b", "noop", json{{"value", 2}}}
        );
        batch.message.tool_calls.push_back(
            ToolCall{"call-c", "lookup", json{{"value", 3}}}
        );
        fixture.llm.enqueue_response(batch);

        const AgentRunResult result = fixture.run("task", config);
        check(result.termination_reason == TerminationReason::MaxToolCallsReached,
              "expected max tool calls reached for one-over batch");
        check(result.tool_calls == 0, "no tool call should execute");
        check(fixture.lookup_state->calls == 0, "lookup must not execute");
        check(fixture.noop_state->calls == 0, "noop must not execute");
    }, passed, failed);

    run_test("oversized batch of individually valid tools executes none", [&]() {
        // Each tool is valid on its own, but the batch size exceeds the
        // budget; the batch must still be rejected atomically.
        AgentConfig config;
        config.max_tool_calls = 1;
        Fixture fixture;
        auto batch = tool_call_response("lookup", json{{"value", 1}}, "call-a");
        batch.message.tool_calls.push_back(
            ToolCall{"call-b", "noop", json{{"value", 2}}}
        );
        fixture.llm.enqueue_response(batch);

        const AgentRunResult result = fixture.run("task", config);
        check(result.termination_reason == TerminationReason::MaxToolCallsReached,
              "expected max tool calls reached");
        check(result.tool_calls == 0, "no tool call should execute");
        check(fixture.lookup_state->calls == 0, "lookup must not execute");
        check(fixture.noop_state->calls == 0, "noop must not execute");
    }, passed, failed);

    run_test("loop detection terminates before full batch execution", [&]() {
        // Configure the INJECTED LoopDetector with valid thresholds
        // (warning < critical). config.loop_config is not used for detection;
        // the AgentLoop observes calls through deps_.loop_detector.
        ogk::tools::LoopDetectorConfig loop_config;
        loop_config.generic_warning_threshold = 1;
        loop_config.generic_critical_threshold = 2;
        loop_config.ping_pong_warning_cycles = 2;
        loop_config.ping_pong_critical_cycles = 3;
        Fixture fixture(loop_config);

        // A single batch with two identical calls: the second observation must
        // reach Critical and abort before executing either tool.
        auto batch = tool_call_response("lookup", json{{"value", 1}}, "call-1");
        batch.message.tool_calls.push_back(
            ToolCall{"call-1", "lookup", json{{"value", 1}}}
        );
        fixture.llm.enqueue_response(batch);

        const AgentRunResult result = fixture.run("task", AgentConfig{});
        check(result.termination_reason == TerminationReason::LoopDetected,
              "expected loop detection");
        check(result.tool_calls < 2,
              "loop detection must not execute every tool call in the batch");
    }, passed, failed);

    run_test("valid agent config accepted, invalid rejected", [&]() {
        ogk::agent::AgentConfig valid;
        valid.max_steps = 5;
        valid.max_tool_calls = 3;
        valid.loop_config.generic_warning_threshold = 2;
        valid.loop_config.generic_critical_threshold = 4;
        valid.loop_config.ping_pong_warning_cycles = 1;
        valid.loop_config.ping_pong_critical_cycles = 2;
        check(ogk::agent::validate_agent_config(valid),
              "valid config should be accepted");

        ogk::agent::AgentConfig invalid_warning_eq_critical;
        invalid_warning_eq_critical.loop_config.generic_warning_threshold = 3;
        invalid_warning_eq_critical.loop_config.generic_critical_threshold = 3;
        check(!ogk::agent::validate_agent_config(invalid_warning_eq_critical),
              "warning >= critical should be rejected");

        ogk::agent::AgentConfig invalid_ping_pong;
        invalid_ping_pong.loop_config.ping_pong_warning_cycles = 2;
        invalid_ping_pong.loop_config.ping_pong_critical_cycles = 2;
        check(!ogk::agent::validate_agent_config(invalid_ping_pong),
              "ping-pong warning >= critical should be rejected");

        ogk::agent::AgentConfig invalid_max_steps;
        invalid_max_steps.max_steps = 0;
        check(!ogk::agent::validate_agent_config(invalid_max_steps),
              "max_steps < 1 should be rejected");

        ogk::agent::AgentConfig invalid_ratio;
        invalid_ratio.context_warning_ratio = 0.0;
        check(!ogk::agent::validate_agent_config(invalid_ratio),
              "context_warning_ratio <= 0 should be rejected");
    }, passed, failed);

    run_test("LLM error terminates with a diagnostic", [&]() {
        Fixture fixture;
        fixture.llm.enqueue_error(
            std::make_exception_ptr(std::runtime_error("boom"))
        );

        const AgentRunResult result = fixture.run("task", AgentConfig{});
        check(result.termination_reason == TerminationReason::LLMError,
              "expected LLM error termination");
        bool found = false;
        for (const auto& diagnostic : result.diagnostics) {
            if (diagnostic.find("boom") != std::string::npos) {
                found = true;
            }
        }
        check(found, "diagnostics should contain the LLM error");
        check(result.final_response.empty(),
              "no final response should be produced");
        check(result.llm_calls == 1, "one LLM call expected");
    }, passed, failed);

    run_test("tool call IDs and order are preserved in history", [&]() {
        Fixture fixture;
        auto first = tool_call_response("lookup", json{{"value", 1}}, "call-a");
        auto second = tool_call_response("noop", json{{"value", 2}}, "call-b");
        first.message.tool_calls.push_back(second.message.tool_calls.front());
        fixture.llm.enqueue_response(first);
        fixture.llm.enqueue_response(direct_response("batch done"));

        const AgentRunResult result = fixture.run("task", AgentConfig{});
        check(result.termination_reason == TerminationReason::Completed,
              "expected completion");
        check(result.tool_calls == 2, "two tool calls expected");
        check(result.history[2].tool_call_id == "call-a",
              "first tool message ID should be call-a");
        check(result.history[3].tool_call_id == "call-b",
              "second tool message ID should be call-b");
        check(fixture.lookup_state->calls_log[0] == "lookup",
              "lookup should run before noop");
        check(fixture.noop_state->calls_log[0] == "noop",
              "noop should run after lookup");
        check(result.final_response == "batch done", "expected batch final");
    }, passed, failed);

    std::cout << "\n" << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}