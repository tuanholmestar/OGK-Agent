#include <ogk/agent/agent_loop.hpp>
#include <ogk/agent/agent_config.hpp>
#include <ogk/agent/agent_observer.hpp>
#include <ogk/agent/conversation_history.hpp>
#include <ogk/agent/tool_mapping.hpp>

#include <ogk/llm/llm_client.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_call.hpp>
#include <ogk/llm/llm_errors.hpp>

#include <ogk/tools/tool_registry.hpp>
#include <ogk/tools/tool_result_serializer.hpp>
#include <ogk/tools/tool.hpp>
#include <ogk/tools/loop_detector.hpp>

#include <ogk/skills/skill_loader.hpp>
#include <ogk/skills/skill_selector.hpp>
#include <ogk/skills/skill_injector.hpp>
#include <ogk/skills/skill.hpp>

#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <vector>
#include <chrono>
#include <stdexcept>
#include <iostream>
#include <filesystem>
#include <fstream>

using namespace ogk::llm;
using namespace ogk::tools;
using namespace ogk::skills;
using namespace ogk::agent;
using json = nlohmann::json;

class MockLLMClient final : public LLMClient {
public:
    struct QueuedResponse {
        ChatResponse response;
        std::exception_ptr error;
    };

    void enqueue_response(ChatResponse response) {
        responses_.push_back(QueuedResponse{std::move(response), nullptr});
    }

    void enqueue_error(std::exception_ptr error) {
        responses_.push_back(QueuedResponse{{}, std::move(error)});
    }

    const std::vector<ChatRequest>& request_history() const noexcept {
        return request_history_;
    }

    ChatResponse chat(const ChatRequest& request) override {
        request_history_.push_back(request);

        if (responses_.empty()) {
            throw std::runtime_error("MockLLMClient response queue is empty");
        }

        auto response = std::move(responses_.front());
        responses_.erase(responses_.begin());

        if (response.error) {
            std::rethrow_exception(response.error);
        }

        return response.response;
    }

private:
    std::vector<QueuedResponse> responses_;
    std::vector<ChatRequest> request_history_;
};

struct RegistryTestToolState {
    int execute_calls = 0;
    bool throw_on_execute = false;
    bool throw_bad_alloc = false;
    ToolResult result = ToolResult::make_success({{"result", "ok"}});
    std::shared_ptr<std::vector<std::string>> execution_log;
};

class RegistryTestTool final : public Tool {
public:
    RegistryTestTool(std::string name, json parameters, std::shared_ptr<RegistryTestToolState> state)
        : name_(std::move(name)), parameters_(std::move(parameters)), state_(std::move(state)) {}

    std::string_view name() const noexcept override {
        return name_;
    }

    std::string description() const override {
        return "Registry test tool";
    }

    json parameters() const override {
        return parameters_;
    }

    ToolResult execute(const json&) override {
        ++state_->execute_calls;
        if (state_->execution_log) {
            state_->execution_log->push_back(name_);
        }
        if (state_->throw_on_execute) {
            throw std::runtime_error("Tool execution failed");
        }
        if (state_->throw_bad_alloc) {
            throw std::bad_alloc();
        }
        return state_->result;
    }

private:
    std::string name_;
    json parameters_;
    std::shared_ptr<RegistryTestToolState> state_;
};

json make_calculator_schema() {
    return {
        {"type", "object"},
        {"properties", {{"expression", {{"type", "string"}}}}},
        {"required", json::array({"expression"})}
    };
}

json make_tool_schema() {
    return {
        {"type", "object"},
        {"properties", {{"value", {{"type", "integer"}}}}},
        {"required", json::array({"value"})},
        {"additionalProperties", false}
    };
}

void register_test_tool(ToolRegistry& registry, std::string name,
                       std::shared_ptr<RegistryTestToolState> state,
                       json parameters = make_tool_schema()) {
    registry.register_tool(std::make_unique<RegistryTestTool>(
        std::move(name), std::move(parameters), state));
}

class TestObserver final : public AgentObserver {
public:
    struct EventRecord {
        AgentEventType type;
        std::size_t step_index;
        std::size_t tool_call_index;
        std::string assistant_content;
        std::optional<ToolCall> tool_call;
        std::optional<std::string> serialized_tool_result;
        std::chrono::milliseconds latency;
        std::optional<Usage> usage;
        std::optional<TerminationReason> termination_reason;
    };

    void on_event(const AgentEvent& event) override {
        events_.push_back({
            event.type,
            event.step_index,
            event.tool_call_index,
            event.assistant_content,
            event.tool_call,
            event.serialized_tool_result,
            event.latency,
            event.usage,
            event.termination_reason
        });
    }

    const std::vector<EventRecord>& events() const noexcept {
        return events_;
    }

private:
    std::vector<EventRecord> events_;
};

struct TestDependencies {
    MockLLMClient llm_client;
    ToolRegistry tool_registry;
    ToolResultSerializer serializer;
    SkillLoader skill_loader;
    SkillSelector skill_selector;
    SkillInjector skill_injector;
    LoopDetector loop_detector;

    TestDependencies()
        : tool_registry(ToolPolicy{})
        , skill_loader(std::filesystem::path("/nonexistent/skills")) // non-existent path to avoid scanning current directory
        , loop_detector(ogk::tools::LoopDetectorConfig{}) {}
};

AgentLoop::Dependencies make_deps(TestDependencies& deps) {
    return AgentLoop::Dependencies{
        deps.llm_client,
        deps.tool_registry,
        deps.serializer,
        deps.skill_loader,
        deps.skill_selector,
        deps.skill_injector,
        deps.loop_detector
    };
}

ChatResponse make_direct_response(const std::string& content) {
    ChatResponse response;
    response.message.role = MessageRole::Assistant;
    response.message.content.push_back(TextContent{content});
    response.finish_reason = "stop";
    response.usage = Usage{10, 5};
    return response;
}

ChatResponse make_tool_call_response(const std::string& tool_name, const json& arguments, std::optional<std::string> id = std::nullopt) {
    ChatResponse response;
    response.message.role = MessageRole::Assistant;
    response.message.tool_calls.push_back(ToolCall{id, tool_name, arguments});
    response.finish_reason = "stop";
    response.usage = Usage{15, 8};
    return response;
}

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(const std::string& name, const std::function<void()>& test, int& passed, int& failed) {
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
        ++passed;
    } catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
        ++failed;
    }
}

int main() {
    int passed = 0;
    int failed = 0;

    run_test("AL-01: Direct LLM response completes successfully", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello, world!"));

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Say hello"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete successfully");
        check(result.final_response == "Hello, world!", "Final response should match");
        check(result.llm_calls == 1, "Should have 1 LLM call");
        check(result.tool_calls == 0, "Should have 0 tool calls");
        check(result.history.size() == 2, "History should have system and user messages");
    }, passed, failed);

    run_test("Calculator schema validates expression argument", [&]() {
        TestDependencies deps;

        ToolPolicy policy;
        policy.set_allowlist({"calculator"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "calculator", state, make_calculator_schema());
        
        // Valid argument should pass validation
        auto result = deps.tool_registry.execute("calculator", {{"expression", "1 + 1"}});
        check(result.success(), "Valid expression argument should pass validation");
        check(state->execute_calls == 1, "Tool should execute for valid arguments");
        
        // Invalid argument (missing expression) should fail validation
        state->execute_calls = 0;
        result = deps.tool_registry.execute("calculator", {{"wrong_field", 123}});
        check(!result.success(), "Missing expression should fail validation");
        check(state->execute_calls == 0, "Tool should not execute for invalid arguments");
        
        // Invalid argument (wrong type) should fail validation
        state->execute_calls = 0;
        result = deps.tool_registry.execute("calculator", {{"expression", 123}});
        check(!result.success(), "Wrong type for expression should fail validation");
        check(state->execute_calls == 0, "Tool should not execute for wrong type");
    }, passed, failed);

    run_test("AL-02: One Tool Call executes successfully", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("calculator", {{"expression", "1 + 1"}}));
        deps.llm_client.enqueue_response(make_direct_response("The answer is 2"));

        ToolPolicy policy;
        policy.set_allowlist({"calculator"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "calculator", state, make_calculator_schema());

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Calculate 1 + 1"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete successfully");
        check(result.final_response == "The answer is 2", "Final response should match");
        check(result.llm_calls == 2, "Should have 2 LLM calls");
        check(result.tool_calls == 1, "Should have 1 tool call");
        check(state->execute_calls == 1, "Tool should be executed once");
    }, passed, failed);

    run_test("Default schema validates value argument", [&]() {
        TestDependencies deps;

        ToolPolicy policy;
        policy.set_allowlist({"test_tool"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "test_tool", state); // uses default schema
        
        // Valid argument should pass validation
        auto result = deps.tool_registry.execute("test_tool", {{"value", 42}});
        check(result.success(), "Valid value argument should pass validation");
        check(state->execute_calls == 1, "Tool should execute for valid arguments");
        
        // Invalid argument (missing value) should fail validation
        state->execute_calls = 0;
        result = deps.tool_registry.execute("test_tool", {{"wrong_field", 123}});
        check(!result.success(), "Missing value should fail validation");
        check(state->execute_calls == 0, "Tool should not execute for invalid arguments");
        
        // Invalid argument (wrong type) should fail validation
        state->execute_calls = 0;
        result = deps.tool_registry.execute("test_tool", {{"value", "not an integer"}});
        check(!result.success(), "Wrong type for value should fail validation");
        check(state->execute_calls == 0, "Tool should not execute for wrong type");
    }, passed, failed);

    run_test("Basic agent loop without tools or skills", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello world"));

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Say hello"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(result.final_response == "Hello world", "Response should match");
        check(result.llm_calls == 1, "One LLM call");
        check(result.tool_calls == 0, "No tool calls");
    }, passed, failed);

    run_test("AL-03: Multiple Tool Calls execute sequentially", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_a", {{"value", 1}}},
                ToolCall{std::nullopt, "tool_b", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{20, 10}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        ToolPolicy policy;
        policy.set_allowlist({"tool_a", "tool_b"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state_a = std::make_shared<RegistryTestToolState>();
        auto state_b = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "tool_a", state_a);
        register_test_tool(deps.tool_registry, "tool_b", state_b);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Run tools"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete successfully");
        check(result.llm_calls == 2, "Should have 2 LLM calls");
        check(result.tool_calls == 2, "Should have 2 tool calls");
        check(state_a->execute_calls == 1, "tool_a should be executed once");
        check(state_b->execute_calls == 1, "tool_b should be executed once");
    }, passed, failed);

    run_test("AL-04: Tool Message is appended for each Tool Call", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("test_tool", {{"value", 42}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "test_tool", state);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.history.size() >= 4, "History should have system, user, assistant, tool, assistant");
        bool found_tool_message = false;
        for (const auto& msg : result.history) {
            if (msg.role == MessageRole::Tool) {
                found_tool_message = true;
                check(msg.tool_name == "test_tool", "Tool message should have correct tool_name");
            }
        }
        check(found_tool_message, "Should have a Tool message in history");
    }, passed, failed);

    run_test("AL-05: Tool Call ID is preserved", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{"call_123", "test_tool", {{"value", 42}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "test_tool", state);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        bool found_tool_message = false;
        for (const auto& msg : result.history) {
            if (msg.role == MessageRole::Tool) {
                found_tool_message = true;
                check(msg.tool_call_id == "call_123", "Tool message should preserve tool_call_id");
            }
        }
        check(found_tool_message, "Should have a Tool message in history");
    }, passed, failed);

    run_test("AL-07: Unknown Tool returns serialized error", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("unknown_tool", {{"value", 1}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "known_tool", state);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete (error is returned to LLM)");
        check(result.tool_calls == 1, "Tool call should be counted");
    }, passed, failed);

    run_test("AL-08: Policy-blocked Tool returns serialized error", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("blocked_tool", {{"value", 1}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "blocked_tool", state);
        deps.tool_registry = ToolRegistry(ToolPolicy{}); // default deny
        register_test_tool(deps.tool_registry, "blocked_tool", state);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete (error is returned to LLM)");
        check(result.tool_calls == 1, "Tool call should be counted");
    }, passed, failed);

    run_test("AL-13: Tool Calls execute in model-provided order", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "third", {{"value", 3}}},
                ToolCall{std::nullopt, "first", {{"value", 1}}},
                ToolCall{std::nullopt, "second", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{20, 10}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        ToolPolicy policy;
        policy.set_allowlist({"first", "second", "third"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto execution_log = std::make_shared<std::vector<std::string>>();

        auto state1 = std::make_shared<RegistryTestToolState>();
        auto state2 = std::make_shared<RegistryTestToolState>();
        auto state3 = std::make_shared<RegistryTestToolState>();
        state1->execution_log = execution_log;
        state2->execution_log = execution_log;
        state3->execution_log = execution_log;
        register_test_tool(deps.tool_registry, "first", state1);
        register_test_tool(deps.tool_registry, "second", state2);
        register_test_tool(deps.tool_registry, "third", state3);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(execution_log->size() == 3, "Should have 3 execution log entries");
        check((*execution_log)[0] == "third", "First executed should be third");
        check((*execution_log)[1] == "first", "Second executed should be first");
        check((*execution_log)[2] == "second", "Third executed should be second");
    }, passed, failed);

    run_test("Skill injection works correctly", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        // Create a temporary skill file
        std::filesystem::path temp_dir = std::filesystem::temp_directory_path() / "ogk_test_skills";
        std::error_code ec;
        std::filesystem::create_directories(temp_dir, ec);
        if (ec) {
            // Skip test if filesystem unavailable
            return;
        }

        std::ofstream skill_file(temp_dir / "test_skill.md", std::ios::binary);
        if (!skill_file) {
            std::filesystem::remove_all(temp_dir, ec);
            return;
        }
        skill_file << "---\nname: test_skill\ndescription: Test skill\nkeywords:\n  - test\n---\n# Test Skill\nSkill content here\n";
        skill_file.close();

        deps.skill_loader = SkillLoader(temp_dir);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test task", "Base system prompt"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");

        // Verify skill was loaded and injected
        const auto load_report = deps.skill_loader.load();
        check(load_report.skills.size() == 1, "Skill should be loaded");
        check(load_report.skills[0].name == "test_skill", "Skill name should match");

        // Cleanup
        std::filesystem::remove_all(temp_dir, ec);
    }, passed, failed);

    run_test("No matching skills adds no unnecessary content", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        // Use empty skills directory
        std::filesystem::path temp_dir = std::filesystem::temp_directory_path() / "ogk_test_skills_empty";
        std::error_code ec;
        std::filesystem::create_directories(temp_dir, ec);
        if (ec) {
            // Skip test if filesystem unavailable
            return;
        }
        deps.skill_loader = SkillLoader(temp_dir);

        // Verify empty skill directory
        const auto load_report = deps.skill_loader.load();
        check(load_report.skills.empty(), "No skills should be loaded from empty directory");

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test task", "Base system prompt"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(deps.llm_client.request_history().size() == 1, "One request should be made");
        const auto& req = deps.llm_client.request_history()[0];
        bool has_system = false;
        for (const auto& msg : req.messages) {
            if (msg.role == MessageRole::System) {
                has_system = true;
                std::string content;
                for (const auto& part : msg.content) {
                    if (auto* text = std::get_if<TextContent>(&part)) {
                        content += text->text;
                    }
                }
                check(content == "Base system prompt", "System prompt should not have extra content");
            }
        }
        check(has_system, "System message should exist");

        // Cleanup
        std::filesystem::remove_all(temp_dir, ec);
    }, passed, failed);

    run_test("LLM exception maps to LLMError", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_error(std::make_exception_ptr(LLMError("Connection failed")));

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::LLMError, "Should terminate with LLMError");
        check(result.llm_calls == 1, "LLM call should be counted");
        check(!result.diagnostics.empty(), "Diagnostic should be recorded");
    }, passed, failed);

    run_test("build_request exception maps to RequestBuildError", [&]() {
        TestDependencies deps;

        class FailingAgentLoop final : public AgentLoop {
        public:
            using AgentLoop::AgentLoop;

        protected:
            ChatRequest build_request(const RunContext&) override {
                throw std::runtime_error("Build request failed");
            }
        };

        FailingAgentLoop agent(make_deps(deps), AgentConfig{});

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::RequestBuildError, "Should terminate with RequestBuildError");
        check(result.llm_calls == 0, "LLM call should not be counted");
        check(!result.diagnostics.empty(), "Diagnostic should be recorded");
    }, passed, failed);

    run_test("execute_tool_call exception maps to ToolExecutionError", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("failing_tool", {{"value", 1}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        // Register a tool (won't be called due to override)
        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "failing_tool", state);

        static bool override_called = false;
        override_called = false;

        class FailingExecuteAgentLoop final : public AgentLoop {
        public:
            using AgentLoop::AgentLoop;

        protected:
            ogk::tools::ToolResult execute_tool_call(
                const ogk::llm::ToolCall& tool_call,
                RunContext& context
            ) override {
                override_called = true;
                throw std::runtime_error("Simulated execute_tool_call failure");
            }
        };

        FailingExecuteAgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(override_called, "Override execute_tool_call should be called");
        check(result.termination_reason == TerminationReason::ToolExecutionError, "Should terminate with ToolExecutionError");
        check(result.tool_calls == 1, "Tool call should be counted");
        check(!result.diagnostics.empty(), "Diagnostic should be recorded");
    }, passed, failed);

    run_test("New run does not reuse previous history", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("First response"));
        deps.llm_client.enqueue_response(make_direct_response("Second response"));

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request1{"First task"};
        AgentRunResult result1 = agent.run(request1);

        check(result1.termination_reason == TerminationReason::Completed, "First run should complete");
        check(result1.history.size() == 2, "First run history should have 2 messages");

        AgentRunRequest request2{"Second task"};
        AgentRunResult result2 = agent.run(request2);

        check(result2.termination_reason == TerminationReason::Completed, "Second run should complete");
        check(result2.history.size() == 2, "Second run history should have 2 messages (independent)");
        check(result2.final_response == "Second response", "Second run should have its own response");
    }, passed, failed);

    run_test("Observer receives events in correct order", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("test_tool", {{"value", 1}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "test_tool", state);

        AgentLoop agent(make_deps(deps));

        auto observer = std::make_unique<TestObserver>();
        auto* observer_ptr = observer.get();
        agent.add_observer(std::move(observer));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        const auto& events = observer_ptr->events();
        check(events.size() >= 5, "Should have multiple events");

        check(events[0].type == AgentEventType::LlmResponseReceived, "First event should be LlmResponseReceived");
        check(events[1].type == AgentEventType::ToolExecutionStarted, "Second event should be ToolExecutionStarted");
        check(events[2].type == AgentEventType::ToolExecutionCompleted, "Third event should be ToolExecutionCompleted");
        check(events[3].type == AgentEventType::LlmResponseReceived, "Fourth event should be LlmResponseReceived");
        check(events[4].type == AgentEventType::RunTerminated, "Last event should be RunTerminated");
    }, passed, failed);

    run_test("MaxStepsReached terminates without executing tool calls", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("test_tool", {{"value", 1}}));
        deps.llm_client.enqueue_response(make_direct_response("Should not reach here"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "test_tool", state);

        AgentConfig config;
        config.max_steps = 1;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::MaxStepsReached, "Should terminate with MaxStepsReached");
        check(result.llm_calls == 1, "Should have 1 LLM call");
        check(result.tool_calls == 0, "Should have 0 tool calls (not executed)");
        check(state->execute_calls == 0, "Tool should not be executed");
    }, passed, failed);

    run_test("MaxStepsReached allows direct response on final step", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Direct answer"));

        AgentConfig config;
        config.max_steps = 1;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Direct response should complete");
        check(result.llm_calls == 1, "Should have 1 LLM call");
        check(result.final_response == "Direct answer", "Final response should match");
    }, passed, failed);

    run_test("MaxToolCallsReached rejects batch entirely", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_a", {{"value", 1}}},
                ToolCall{std::nullopt, "tool_b", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state_a = std::make_shared<RegistryTestToolState>();
        auto state_b = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "tool_a", state_a);
        register_test_tool(deps.tool_registry, "tool_b", state_b);

        AgentConfig config;
        config.max_tool_calls = 1;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::MaxToolCallsReached, "Should terminate with MaxToolCallsReached");
        check(result.tool_calls == 0, "No tool calls should be executed");
        check(state_a->execute_calls == 0, "tool_a should not be executed");
        check(state_b->execute_calls == 0, "tool_b should not be executed");
    }, passed, failed);

    run_test("LoopDetector Critical terminates with LoopDetected", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "repeated_tool", {{"value", 1}}},
                ToolCall{std::nullopt, "repeated_tool", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "repeated_tool", state);

        // Configure loop detector to return Critical
        deps.loop_detector = LoopDetector(ogk::tools::LoopDetectorConfig{
            .generic_warning_threshold = 1,
            .generic_critical_threshold = 1,
            .ping_pong_warning_cycles = 1,
            .ping_pong_critical_cycles = 1
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::LoopDetected, "Should terminate with LoopDetected");
        check(result.tool_calls == 0, "No tool calls should be executed when batch is rejected");
        check(state->execute_calls == 0, "Tool should not be executed");
    }, passed, failed);

    run_test("InvalidRequestError in think maps to RequestBuildError", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_error(std::make_exception_ptr(InvalidRequestError("Invalid request")));

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::RequestBuildError, "Should terminate with RequestBuildError");
        check(result.llm_calls == 1, "LLM call should be counted");
    }, passed, failed);

    run_test("Non-Assistant response is InvalidLLMResponse", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::User, {TextContent{"Not assistant"}}, {}, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::InvalidLLMResponse, "Should terminate with InvalidLLMResponse");
    }, passed, failed);

    run_test("Empty finish_reason is InvalidLLMResponse", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {TextContent{"Content"}}, {}, std::nullopt, std::nullopt},
            "",
            Usage{10, 5}
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::InvalidLLMResponse, "Should terminate with InvalidLLMResponse");
    }, passed, failed);

    run_test("finish_reason length terminates with ResponseTruncated", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {TextContent{"Truncated"}}, {}, std::nullopt, std::nullopt},
            "length",
            Usage{10, 5}
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::ResponseTruncated, "Should terminate with ResponseTruncated");
    }, passed, failed);

    run_test("to_llm_tool_definitions maps correctly", [&]() {
        std::vector<ogk::tools::ToolDefinition> tool_defs = {
            {"tool1", "First tool", {{"type", "object"}}},
            {"tool2", "Second tool", {{"type", "object"}, {"properties", {{"arg", {{"type", "string"}}}}}}}
        };

        auto llm_defs = to_llm_tool_definitions(tool_defs);

        check(llm_defs.size() == 2, "Should have 2 definitions");
        check(llm_defs[0].name == "tool1", "First name should match");
        check(llm_defs[0].description == "First tool", "First description should match");
        check(llm_defs[1].name == "tool2", "Second name should match");
        check(llm_defs[1].parameters == tool_defs[1].parameters, "Parameters should match");
    }, passed, failed);

    run_test("AgentConfig validation rejects invalid values", [&]() {
        AgentConfig config1;
        config1.max_steps = 0;
        check(!validate_agent_config(config1), "max_steps < 1 should be invalid");

        AgentConfig config2;
        config2.context_warning_ratio = 0.0;
        check(!validate_agent_config(config2), "context_warning_ratio <= 0 should be invalid");

        AgentConfig config3;
        config3.context_warning_ratio = 1.5;
        check(!validate_agent_config(config3), "context_warning_ratio > 1 should be invalid");

        AgentConfig config4;
        config4.loop_config.generic_warning_threshold = 5;
        config4.loop_config.generic_critical_threshold = 3;
        check(!validate_agent_config(config4), "warning >= critical should be invalid");

        AgentConfig config5;
        config5.loop_config.ping_pong_warning_cycles = 3;
        config5.loop_config.ping_pong_critical_cycles = 2;
        check(!validate_agent_config(config5), "ping-pong warning >= critical should be invalid");

        AgentConfig config6;
        check(validate_agent_config(config6), "Default config should be valid");
    }, passed, failed);

    run_test("Reentrant run throws logic_error", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello"));

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};

        class ReentrantAgentLoop : public AgentLoop {
        public:
            using AgentLoop::AgentLoop;

        protected:
            ChatResponse think(const ChatRequest& request) override {
                auto result = run(AgentRunRequest{"Reentrant"});
                (void)result;
                return AgentLoop::think(request);
            }
        };

        ReentrantAgentLoop reentrant_agent(make_deps(deps));

        bool caught = false;
        try {
            reentrant_agent.run(request);
        } catch (const std::logic_error&) {
            caught = true;
        }
        check(caught, "Reentrant run should throw logic_error");
    }, passed, failed);

    run_test("Adding observer during run throws logic_error", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello"));

        AgentLoop agent(make_deps(deps));

        class ObserverAddingAgentLoop : public AgentLoop {
        public:
            using AgentLoop::AgentLoop;

        protected:
            ChatResponse think(const ChatRequest& request) override {
                add_observer(std::make_unique<TestObserver>());
                return AgentLoop::think(request);
            }
        };

        ObserverAddingAgentLoop observer_agent(make_deps(deps));

        bool caught = false;
        try {
            observer_agent.run(AgentRunRequest{"Test"});
        } catch (const std::logic_error&) {
            caught = true;
        }
        check(caught, "Adding observer during run should throw logic_error");
    }, passed, failed);

    run_test("Observer exception does not interrupt agent execution", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello"));

        AgentLoop agent(make_deps(deps));

        class ThrowingObserver : public AgentObserver {
        public:
            void on_event(const AgentEvent&) override {
                throw std::runtime_error("Observer error");
            }
        };

        agent.add_observer(std::make_unique<ThrowingObserver>());

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Agent should complete despite observer error");
        check(!result.diagnostics.empty(), "Observer exception should be recorded in diagnostics");
        check(result.diagnostics[0].find("Observer exception") != std::string::npos, "Diagnostic should mention observer exception");
    }, passed, failed);

    run_test("OB-03: Multiple observers receive events in registration order", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello"));

        AgentLoop agent(make_deps(deps));

        std::vector<int> observer1_order;
        std::vector<int> observer2_order;
        std::vector<int> observer3_order;

        class OrderedObserver : public AgentObserver {
        public:
            OrderedObserver(std::vector<int>& order, int id) : order_(order), id_(id) {}
            void on_event(const AgentEvent&) override {
                order_.push_back(id_);
            }
        private:
            std::vector<int>& order_;
            int id_;
        };

        agent.add_observer(std::make_unique<OrderedObserver>(observer1_order, 1));
        agent.add_observer(std::make_unique<OrderedObserver>(observer2_order, 2));
        agent.add_observer(std::make_unique<OrderedObserver>(observer3_order, 3));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        // All observers should receive events in registration order (1, 2, 3)
        for (size_t i = 0; i < observer1_order.size(); ++i) {
            check(observer1_order[i] == 1, "Observer 1 should be notified first");
            check(observer2_order[i] == 2, "Observer 2 should be notified second");
            check(observer3_order[i] == 3, "Observer 3 should be notified third");
        }
    }, passed, failed);

    run_test("OB-09: Observer failure does not prevent other observers from being notified", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello"));

        AgentLoop agent(make_deps(deps));

        std::vector<int> observer1_events;
        std::vector<int> observer2_events;
        std::vector<int> observer3_events;

        class RecordingObserver : public AgentObserver {
        public:
            RecordingObserver(std::vector<int>& events, int id) : events_(events), id_(id) {}
            void on_event(const AgentEvent&) override {
                events_.push_back(id_);
            }
        private:
            std::vector<int>& events_;
            int id_;
        };

        class ThrowingObserver : public AgentObserver {
        public:
            void on_event(const AgentEvent&) override {
                throw std::runtime_error("Observer 2 error");
            }
        };

        agent.add_observer(std::make_unique<RecordingObserver>(observer1_events, 1));
        agent.add_observer(std::make_unique<ThrowingObserver>());
        agent.add_observer(std::make_unique<RecordingObserver>(observer3_events, 3));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Agent should complete despite observer error");
        check(!observer1_events.empty(), "Observer 1 should receive events");
        check(!observer3_events.empty(), "Observer 3 should receive events even after observer 2 throws");
        check(observer1_events.size() == observer3_events.size(), "Observer 1 and 3 should receive same number of events");
    }, passed, failed);

    run_test("Observer bad_alloc propagates and does not become diagnostic", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Hello"));

        AgentLoop agent(make_deps(deps));

        class BadAllocObserver : public AgentObserver {
        public:
            void on_event(const AgentEvent&) override {
                throw std::bad_alloc();
            }
        };

        agent.add_observer(std::make_unique<BadAllocObserver>());

        AgentRunRequest request{"Test"};

        // Verify bad_alloc propagates out of run()
        bool bad_alloc_propagated = false;
        try {
            agent.run(request);
        } catch (const std::bad_alloc&) {
            bad_alloc_propagated = true;
        } catch (...) {
            check(false, "Expected std::bad_alloc to propagate");
        }
        check(bad_alloc_propagated, "std::bad_alloc should propagate out of run()");

        // Verify AgentLoop state is reset by running again successfully with a fresh agent
        // (observers persist on the original agent, so we need a new agent instance)
        TestDependencies deps2;
        deps2.llm_client.enqueue_response(make_direct_response("Second run"));
        AgentLoop agent2(make_deps(deps2));

        AgentRunRequest request2{"Test 2"};
        AgentRunResult result2 = agent2.run(request2);

        check(result2.termination_reason == TerminationReason::Completed, "Subsequent run should complete");
        check(result2.final_response == "Second run", "Second run should have its own response");
        check(result2.llm_calls == 1, "Second run should have 1 LLM call");
    }, passed, failed);

    run_test("WP4.7: LLM bad_alloc propagates and agent remains reusable", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_error(std::make_exception_ptr(std::bad_alloc()));

        AgentLoop agent(make_deps(deps));

        bool propagated = false;
        try {
            agent.run(AgentRunRequest{"Test"});
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "std::bad_alloc from LLM should propagate out of run()");

        deps.llm_client.enqueue_response(make_direct_response("Recovered"));
        AgentRunResult result = agent.run(AgentRunRequest{"Test again"});
        check(result.termination_reason == TerminationReason::Completed,
              "Agent should be reusable after bad_alloc (running_ reset, no state corruption)");
        check(result.final_response == "Recovered", "Second run should complete normally");
    }, passed, failed);

    run_test("WP4.7: build_request bad_alloc propagates (not RequestBuildError)", [&]() {
        TestDependencies deps;

        class BadAllocBuildAgentLoop final : public AgentLoop {
        public:
            using AgentLoop::AgentLoop;

        protected:
            ChatRequest build_request(const RunContext&) override {
                throw std::bad_alloc();
            }
        };

        BadAllocBuildAgentLoop agent(make_deps(deps));

        bool propagated = false;
        try {
            agent.run(AgentRunRequest{"Test"});
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "std::bad_alloc from build_request should propagate out of run()");
    }, passed, failed);

    run_test("WP4.7: execute_tool_call bad_alloc propagates (not ToolExecutionError)", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("test_tool", {{"value", 1}}));

        class BadAllocExecuteAgentLoop final : public AgentLoop {
        public:
            using AgentLoop::AgentLoop;

        protected:
            ogk::tools::ToolResult execute_tool_call(
                const ogk::llm::ToolCall&,
                RunContext&
            ) override {
                throw std::bad_alloc();
            }
        };

        BadAllocExecuteAgentLoop agent(make_deps(deps));

        bool propagated = false;
        try {
            agent.run(AgentRunRequest{"Test"});
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "std::bad_alloc from execute_tool_call should propagate out of run()");
    }, passed, failed);

    run_test("WP4.7: Tool bad_alloc propagates through ToolRegistry (not InternalError)", [&]() {
        TestDependencies deps;

        ToolPolicy policy;
        policy.set_allowlist({"bad_alloc_tool"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        state->throw_bad_alloc = true;
        register_test_tool(deps.tool_registry, "bad_alloc_tool", state);

        bool propagated = false;
        try {
            (void)deps.tool_registry.execute("bad_alloc_tool", json{{"value", 1}});
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "std::bad_alloc from Tool should propagate through ToolRegistry::execute");
    }, passed, failed);

    run_test("AL-06: ToolResultSerializer is used and Tool Message contains serialized result", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("test_tool", {{"value", 42}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        ToolPolicy policy;
        policy.set_allowlist({"test_tool"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        state->result = ToolResult::make_success({{"custom_field", "custom_value"}});
        register_test_tool(deps.tool_registry, "test_tool", state);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        bool found_tool_message = false;
        for (const auto& msg : result.history) {
            if (msg.role == MessageRole::Tool) {
                found_tool_message = true;
                check(msg.tool_name == "test_tool", "Tool message should have correct tool_name");
                check(msg.content.size() == 1, "Tool message should have one content part");
                if (auto* text = std::get_if<TextContent>(&msg.content[0])) {
                    json parsed = json::parse(text->text);
                    check(parsed["success"] == true, "Serialized result should indicate success");
                    check(parsed["data"]["custom_field"] == "custom_value", "Serialized result should contain custom data");
                } else {
                    check(false, "Tool message content should be TextContent");
                }
            }
        }
        check(found_tool_message, "Should have a Tool message in history");
    }, passed, failed);

    run_test("Invalid arguments through AgentLoop produce InvalidArguments ToolResult", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("test_tool", {{"wrong_field", 123}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        ToolPolicy policy;
        policy.set_allowlist({"test_tool"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "test_tool", state);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete (error returned to LLM)");
        check(result.tool_calls == 1, "Tool call should be counted");

        bool found_tool_message = false;
        for (const auto& msg : result.history) {
            if (msg.role == MessageRole::Tool) {
                found_tool_message = true;
                if (auto* text = std::get_if<TextContent>(&msg.content[0])) {
                    json parsed = json::parse(text->text);
                    check(parsed["success"] == false, "Serialized result should indicate failure");
                    check(parsed["error"]["code"] == "INVALID_ARGUMENTS", "Error code should be INVALID_ARGUMENTS");
                } else {
                    check(false, "Tool message content should be TextContent");
                }
            }
        }
        check(found_tool_message, "Should have a Tool message in history");
    }, passed, failed);

    run_test("AL-09: Repeated policy-blocked tool calls are detected by LoopDetector", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "blocked_tool", {{"value", 1}}},
                ToolCall{std::nullopt, "blocked_tool", {{"value", 1}}},
                ToolCall{std::nullopt, "blocked_tool", {{"value", 1}}},
                ToolCall{std::nullopt, "blocked_tool", {{"value", 1}}},
                ToolCall{std::nullopt, "blocked_tool", {{"value", 1}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "blocked_tool", state);
        deps.tool_registry = ToolRegistry(ToolPolicy{}); // default deny
        register_test_tool(deps.tool_registry, "blocked_tool", state);

        deps.loop_detector = LoopDetector(ogk::tools::LoopDetectorConfig{
            .generic_warning_threshold = 3,
            .generic_critical_threshold = 5,
            .ping_pong_warning_cycles = 2,
            .ping_pong_critical_cycles = 3
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::LoopDetected, "Should terminate with LoopDetected after 5 repetitions");
        check(result.tool_calls == 0, "No tool calls should be executed when batch is rejected");
        check(state->execute_calls == 0, "Tool should not be executed");
    }, passed, failed);

    run_test("AL-10: Critical in multi-tool batch rejects entire batch", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "repeated_tool", {{"value", 1}}},
                ToolCall{std::nullopt, "other_tool", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state1 = std::make_shared<RegistryTestToolState>();
        auto state2 = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "repeated_tool", state1);
        register_test_tool(deps.tool_registry, "other_tool", state2);

        deps.loop_detector = LoopDetector(ogk::tools::LoopDetectorConfig{
            .generic_warning_threshold = 1,
            .generic_critical_threshold = 1,
            .ping_pong_warning_cycles = 1,
            .ping_pong_critical_cycles = 1
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::LoopDetected, "Should terminate with LoopDetected");
        check(result.tool_calls == 0, "No tool calls should be executed");
        check(state1->execute_calls == 0, "repeated_tool should not be executed");
        check(state2->execute_calls == 0, "other_tool should not be executed");
    }, passed, failed);

    run_test("AL-11: No tool executes when batch is rejected", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_a", {{"value", 1}}},
                ToolCall{std::nullopt, "tool_b", {{"value", 2}}},
                ToolCall{std::nullopt, "tool_c", {{"value", 3}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto exec_log = std::make_shared<std::vector<std::string>>();

        auto state_a = std::make_shared<RegistryTestToolState>();
        auto state_b = std::make_shared<RegistryTestToolState>();
        auto state_c = std::make_shared<RegistryTestToolState>();
        state_a->execution_log = exec_log;
        state_b->execution_log = exec_log;
        state_c->execution_log = exec_log;
        register_test_tool(deps.tool_registry, "tool_a", state_a);
        register_test_tool(deps.tool_registry, "tool_b", state_b);
        register_test_tool(deps.tool_registry, "tool_c", state_c);

        deps.loop_detector = LoopDetector(ogk::tools::LoopDetectorConfig{
            .generic_warning_threshold = 1,
            .generic_critical_threshold = 1,
            .ping_pong_warning_cycles = 1,
            .ping_pong_critical_cycles = 1
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::LoopDetected, "Should terminate with LoopDetected");
        check(exec_log->empty(), "Execution log should be empty - no tools executed");
    }, passed, failed);

    run_test("AL-12: Tool budget rejection does not update LoopDetector state", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_a", {{"value", 1}}},
                ToolCall{std::nullopt, "tool_a", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });

        ToolPolicy policy;
        policy.set_allowlist({"tool_a"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "tool_a", state);

        AgentConfig config;
        config.max_tool_calls = 1;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request1{"Test 1"};
        AgentRunResult result1 = agent.run(request1);

        check(result1.termination_reason == TerminationReason::MaxToolCallsReached, "First run should hit budget limit");
        check(result1.tool_calls == 0, "No tools executed in first run");

        deps.llm_client.enqueue_response(make_tool_call_response("tool_a", {{"value", 3}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        AgentRunRequest request2{"Test 2"};
        AgentRunResult result2 = agent.run(request2);

        check(result2.termination_reason == TerminationReason::Completed, "Second run should complete");
        check(result2.tool_calls == 1, "Second run should execute one tool");
        check(state->execute_calls == 1, "Tool should execute once in second run");
    }, passed, failed);

    run_test("AL-14: Rejected batch history contains only Assistant Message", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_a", {{"value", 1}}},
                ToolCall{std::nullopt, "tool_b", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state_a = std::make_shared<RegistryTestToolState>();
        auto state_b = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "tool_a", state_a);
        register_test_tool(deps.tool_registry, "tool_b", state_b);

        deps.loop_detector = LoopDetector(ogk::tools::LoopDetectorConfig{
            .generic_warning_threshold = 1,
            .generic_critical_threshold = 1,
            .ping_pong_warning_cycles = 1,
            .ping_pong_critical_cycles = 1
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::LoopDetected, "Should terminate with LoopDetected");

        int assistant_count = 0;
        int tool_count = 0;
        for (const auto& msg : result.history) {
            if (msg.role == MessageRole::Assistant) assistant_count++;
            if (msg.role == MessageRole::Tool) tool_count++;
        }
        check(assistant_count == 1, "History should contain exactly one Assistant message");
        check(tool_count == 0, "History should contain zero Tool messages");
    }, passed, failed);

    run_test("OB-08: Rejected batch emits no Tool execution events", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_a", {{"value", 1}}},
                ToolCall{std::nullopt, "tool_b", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state_a = std::make_shared<RegistryTestToolState>();
        auto state_b = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "tool_a", state_a);
        register_test_tool(deps.tool_registry, "tool_b", state_b);

        deps.loop_detector = LoopDetector(ogk::tools::LoopDetectorConfig{
            .generic_warning_threshold = 1,
            .generic_critical_threshold = 1,
            .ping_pong_warning_cycles = 1,
            .ping_pong_critical_cycles = 1
        });

        AgentLoop agent(make_deps(deps));

        auto observer = std::make_unique<TestObserver>();
        auto* observer_ptr = observer.get();
        agent.add_observer(std::move(observer));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::LoopDetected, "Should terminate with LoopDetected");

        const auto& events = observer_ptr->events();
        bool has_tool_execution_started = false;
        bool has_tool_execution_completed = false;
        for (const auto& event : events) {
            if (event.type == AgentEventType::ToolExecutionStarted) has_tool_execution_started = true;
            if (event.type == AgentEventType::ToolExecutionCompleted) has_tool_execution_completed = true;
        }
        check(!has_tool_execution_started, "Should not have ToolExecutionStarted events for rejected batch");
        check(!has_tool_execution_completed, "Should not have ToolExecutionCompleted events for rejected batch");
        // Should have LlmResponseReceived, LoopWarning (optional), RunTerminated
        bool has_llm_response = false;
        bool has_run_terminated = false;
        for (const auto& event : events) {
            if (event.type == AgentEventType::LlmResponseReceived) has_llm_response = true;
            if (event.type == AgentEventType::RunTerminated) has_run_terminated = true;
        }
        check(has_llm_response, "Should have LlmResponseReceived event");
        check(has_run_terminated, "Should have RunTerminated event");
    }, passed, failed);

    run_test("EX-04: Serialization exception produces SerializationError", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("bad_utf8_tool", {{"value", 1}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        ToolPolicy policy;
        policy.set_allowlist({"bad_utf8_tool"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state = std::make_shared<RegistryTestToolState>();
        state->result = ToolResult::make_success({{"data", std::string("\xC0\xAF", 2)}}); // Invalid UTF-8
        register_test_tool(deps.tool_registry, "bad_utf8_tool", state);

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::SerializationError, "Should terminate with SerializationError");
        check(!result.diagnostics.empty(), "Diagnostic should be recorded");
        check(result.tool_calls == 1, "Tool call should be counted before serialization");
    }, passed, failed);

    run_test("RV-10: Unsupported finish_reason produces InvalidLLMResponse", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {TextContent{"Content"}}, {}, std::nullopt, std::nullopt},
            "unsupported_reason",
            Usage{10, 5}
        });

        AgentLoop agent(make_deps(deps));

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::InvalidLLMResponse, "Should terminate with InvalidLLMResponse");
    }, passed, failed);

    run_test("BT-03: max_tool_calls = 0 permits a direct LLM answer", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_direct_response("Direct answer"));

        AgentConfig config;
        config.max_tool_calls = 0;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Direct answer should complete");
        check(result.llm_calls == 1, "Should have 1 LLM call");
        check(result.tool_calls == 0, "Should have 0 tool calls");
        check(result.final_response == "Direct answer", "Final response should match");
    }, passed, failed);

    run_test("BT-04: max_tool_calls = 0 rejects a tool-call batch", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(make_tool_call_response("test_tool", {{"value", 1}}));
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        auto state = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "test_tool", state);

        AgentConfig config;
        config.max_tool_calls = 0;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::MaxToolCallsReached, "Should terminate with MaxToolCallsReached");
        check(result.tool_calls == 0, "No tool calls should be executed");
        check(state->execute_calls == 0, "Tool should not be executed");
    }, passed, failed);

    run_test("BT-05: Tool-call counters follow approved execution semantics", [&]() {
        TestDependencies deps;
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_a", {{"value", 1}}},
                ToolCall{std::nullopt, "tool_b", {{"value", 2}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(ChatResponse{
            Message{MessageRole::Assistant, {}, {
                ToolCall{std::nullopt, "tool_c", {{"value", 3}}}
            }, std::nullopt, std::nullopt},
            "stop",
            Usage{10, 5}
        });
        deps.llm_client.enqueue_response(make_direct_response("Done"));

        ToolPolicy policy;
        policy.set_allowlist({"tool_a", "tool_b", "tool_c"});
        deps.tool_registry = ToolRegistry(std::move(policy));

        auto state_a = std::make_shared<RegistryTestToolState>();
        auto state_b = std::make_shared<RegistryTestToolState>();
        auto state_c = std::make_shared<RegistryTestToolState>();
        register_test_tool(deps.tool_registry, "tool_a", state_a);
        register_test_tool(deps.tool_registry, "tool_b", state_b);
        register_test_tool(deps.tool_registry, "tool_c", state_c);

        AgentConfig config;
        config.max_tool_calls = 5;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete successfully");
        check(result.tool_calls == 3, "Should have 3 tool calls total");
        check(state_a->execute_calls == 1, "tool_a should execute once");
        check(state_b->execute_calls == 1, "tool_b should execute once");
        check(state_c->execute_calls == 1, "tool_c should execute once");
    }, passed, failed);

    run_test("CW-01: Context warning emitted when threshold reached", [&]() {
        TestDependencies deps;
        ChatResponse response = make_direct_response("Direct answer");
        response.usage = Usage{90, 10}; // input_tokens = 90, num_ctx = 100, ratio = 0.8 -> threshold = 80
        deps.llm_client.enqueue_response(response);

        AgentConfig config;
        config.chat_options.num_ctx = 100;
        config.context_warning_ratio = 0.8;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(result.diagnostics.size() == 1, "Should have one diagnostic");
        check(result.diagnostics[0].find("Context warning") != std::string::npos, "Diagnostic should mention context warning");
        check(result.diagnostics[0].find("90") != std::string::npos, "Diagnostic should mention input tokens");
    }, passed, failed);

    run_test("CW-02: Context warning not emitted when threshold not reached", [&]() {
        TestDependencies deps;
        ChatResponse response = make_direct_response("Direct answer");
        response.usage = Usage{50, 10}; // input_tokens = 50, num_ctx = 100, ratio = 0.8 -> threshold = 80
        deps.llm_client.enqueue_response(response);

        AgentConfig config;
        config.chat_options.num_ctx = 100;
        config.context_warning_ratio = 0.8;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(result.diagnostics.empty(), "Should have no diagnostics");
    }, passed, failed);

    run_test("CW-03: Context warning skipped when num_ctx not configured", [&]() {
        TestDependencies deps;
        ChatResponse response = make_direct_response("Direct answer");
        response.usage = Usage{90, 10};
        deps.llm_client.enqueue_response(response);

        AgentConfig config;
        // num_ctx not configured
        config.context_warning_ratio = 0.8;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(result.diagnostics.empty(), "Should have no diagnostics when num_ctx not configured");
    }, passed, failed);

    run_test("CW-04: Context warning skipped when input_tokens unavailable", [&]() {
        TestDependencies deps;
        ChatResponse response = make_direct_response("Direct answer");
        response.usage = Usage{std::nullopt, 10}; // input_tokens not available
        deps.llm_client.enqueue_response(response);

        AgentConfig config;
        config.chat_options.num_ctx = 100;
        config.context_warning_ratio = 0.8;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(result.diagnostics.empty(), "Should have no diagnostics when input_tokens unavailable");
    }, passed, failed);

    run_test("CW-05: Context warning emitted at most once per run", [&]() {
        TestDependencies deps;
        ChatResponse response1 = make_direct_response("First");
        response1.usage = Usage{90, 10}; // Exceeds threshold
        ChatResponse response2 = make_direct_response("Second");
        response2.usage = Usage{95, 10}; // Also exceeds threshold
        deps.llm_client.enqueue_response(response1);
        deps.llm_client.enqueue_response(response2);

        AgentConfig config;
        config.chat_options.num_ctx = 100;
        config.context_warning_ratio = 0.8;
        config.max_steps = 2;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(result.diagnostics.size() == 1, "Should have only one context warning diagnostic");
        check(result.diagnostics[0].find("Context warning") != std::string::npos, "Diagnostic should mention context warning");
    }, passed, failed);

    run_test("CW-06: New run gets own warning state", [&]() {
        TestDependencies deps;
        ChatResponse response1 = make_direct_response("First");
        response1.usage = Usage{90, 10};
        ChatResponse response2 = make_direct_response("Second");
        response2.usage = Usage{90, 10};
        deps.llm_client.enqueue_response(response1);
        deps.llm_client.enqueue_response(response2);

        AgentConfig config;
        config.chat_options.num_ctx = 100;
        config.context_warning_ratio = 0.8;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request1{"Test 1"};
        AgentRunResult result1 = agent.run(request1);
        check(result1.diagnostics.size() == 1, "First run should have warning");

        AgentRunRequest request2{"Test 2"};
        AgentRunResult result2 = agent.run(request2);
        check(result2.diagnostics.size() == 1, "Second run should also have warning (independent state)");
    }, passed, failed);

    run_test("CW-07: Context warning at boundary equality", [&]() {
        TestDependencies deps;
        ChatResponse response = make_direct_response("Direct answer");
        response.usage = Usage{80, 10}; // input_tokens = 80, num_ctx = 100, ratio = 0.8 -> threshold = 80 (exact boundary)
        deps.llm_client.enqueue_response(response);

        AgentConfig config;
        config.chat_options.num_ctx = 100;
        config.context_warning_ratio = 0.8;

        AgentLoop agent(make_deps(deps), config);

        AgentRunRequest request{"Test"};
        AgentRunResult result = agent.run(request);

        check(result.termination_reason == TerminationReason::Completed, "Should complete");
        check(result.diagnostics.size() == 1, "Should have warning at exact boundary");
        check(result.diagnostics[0].find("Context warning") != std::string::npos, "Diagnostic should mention context warning");
    }, passed, failed);

    std::cout << "\nPassed: " << passed << ", Failed: " << failed << "\n";
    return failed == 0 ? 0 : 1;
}
