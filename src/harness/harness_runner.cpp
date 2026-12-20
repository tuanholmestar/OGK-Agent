#include <ogk/harness/harness_runner.hpp>

#include <ogk/agent/agent_loop.hpp>
#include <ogk/agent/agent_observer.hpp>
#include <ogk/env/native_environment.hpp>
#include <ogk/harness/evaluator.hpp>
#include <ogk/infrastructure/memory_store.hpp>
#include <ogk/skills/skill_injector.hpp>
#include <ogk/skills/skill_loader.hpp>
#include <ogk/skills/skill_selector.hpp>
#include <ogk/tools/calculator_tool.hpp>
#include <ogk/tools/datetime_tool.hpp>
#include <ogk/tools/exec_tool.hpp>
#include <ogk/tools/loop_detector.hpp>
#include <ogk/tools/memory_tool.hpp>
#include <ogk/tools/read_file_tool.hpp>
#include <ogk/tools/tool_policy.hpp>
#include <ogk/tools/tool_registry.hpp>
#include <ogk/tools/tool_result_serializer.hpp>
#include <ogk/tools/write_file_tool.hpp>

#include <atomic>
#include <chrono>
#include <iomanip>
#include <memory>
#include <new>
#include <random>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace ogk::harness {
namespace {

class TimingLLMClient final : public ogk::llm::LLMClient {
public:
    TimingLLMClient(ogk::llm::LLMClient& inner, std::vector<long long>& latencies_ms)
        : inner_(inner), latencies_ms_(latencies_ms) {}

    ogk::llm::ChatResponse chat(const ogk::llm::ChatRequest& request) override {
        const auto start = std::chrono::steady_clock::now();
        try {
            auto response = inner_.chat(request);
            latencies_ms_.push_back(elapsed_since(start));
            return response;
        } catch (...) {
            latencies_ms_.push_back(elapsed_since(start));
            throw;
        }
    }

private:
    static long long elapsed_since(std::chrono::steady_clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - start)
            .count();
    }

    ogk::llm::LLMClient& inner_;
    std::vector<long long>& latencies_ms_;
};

class SharedTrajectoryObserver final : public ogk::agent::AgentObserver {
public:
    explicit SharedTrajectoryObserver(std::shared_ptr<TrajectoryCollector> collector)
        : collector_(std::move(collector)) {}

    void on_event(const ogk::agent::AgentEvent& event) override {
        collector_->on_event(event);
    }

private:
    std::shared_ptr<TrajectoryCollector> collector_;
};

void validate_task_run_id(const std::string& task_id) {
    if (!is_valid_workspace_id(task_id)) {
        throw std::invalid_argument("Invalid task id for workspace: '" + task_id + "'");
    }
}

void validate_run_id_value(const std::string& run_id) {
    if (!is_valid_workspace_id(run_id)) {
        throw std::invalid_argument("Invalid run id for workspace: '" + run_id + "'");
    }
}

} // namespace

std::string generate_run_id() {
    static std::atomic<unsigned long long> counter{0};
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    thread_local std::mt19937 random_engine{std::random_device{}()};
    std::ostringstream out;
    out << "run-" << milliseconds << '-' << counter.fetch_add(1) << '-'
        << std::hex << std::setw(8) << std::setfill('0') << random_engine();
    return out.str();
}

HarnessRunner::HarnessRunner(ogk::llm::LLMClient& llm_client, HarnessConfig config)
    : llm_client_(llm_client), config_(std::move(config)) {
    if (!config_.run_id.empty()) {
        validate_run_id_value(config_.run_id);
        run_id_override_ = config_.run_id;
    }
}

void HarnessRunner::set_run_id(std::string run_id) {
    if (run_id.empty()) {
        run_id_override_.reset();
        return;
    }
    validate_run_id_value(run_id);
    run_id_override_ = std::move(run_id);
}

bool HarnessRunner::has_explicit_run_id() const noexcept {
    return run_id_override_.has_value();
}

const std::optional<std::string>& HarnessRunner::run_id_override() const noexcept {
    return run_id_override_;
}

Trajectory HarnessRunner::run_task(const TaskDefinition& task) {
    validate_task_run_id(task.id);

    const std::string effective_run_id =
        run_id_override_.has_value() ? *run_id_override_ : generate_run_id();
    const std::filesystem::path workspace =
        config_.workspace_root / effective_run_id / task.id;
    std::error_code ec;
    std::filesystem::create_directories(workspace, ec);
    if (ec) {
        throw std::runtime_error("Cannot create task workspace '" + workspace.string() +
                                 "': " + ec.message());
    }

    const auto task_start = std::chrono::steady_clock::now();
    Trajectory trajectory;
    trajectory.task_id = task.id;
    trajectory.model = config_.model;

    std::optional<ogk::agent::AgentRunResult> run_result;
    std::optional<EvaluationResult> evaluation;
    std::string run_error;
    std::vector<long long> llm_latencies_ms;

    try {
        ogk::env::NativeEnvironment environment(
            workspace,
            config_.executable_allowlist,
            config_.environment_variable_allowlist
        );
        ogk::infrastructure::SQLiteMemoryStore memory_store(workspace / "memory.db");

        ogk::tools::ToolPolicy tool_policy;
        // ToolPolicy denies every tool unless it is on the allowlist, so an
        // empty config allowlist means "allow the tools registered below".
        tool_policy.set_allowlist(config_.tool_allowlist.empty()
                                      ? std::vector<std::string>{"calculator", "get_time",
                                                                 "write_file",
                                                                 "read_file", "memory_save",
                                                                 "memory_search"}
                                      : config_.tool_allowlist);
        ogk::tools::ToolRegistry tool_registry(std::move(tool_policy));
        tool_registry.register_tool(std::make_unique<ogk::tools::CalculatorTool>());
        tool_registry.register_tool(std::make_unique<ogk::tools::DateTimeTool>());
        tool_registry.register_tool(std::make_unique<ogk::tools::WriteFileTool>(environment));
        tool_registry.register_tool(std::make_unique<ogk::tools::ReadFileTool>(environment));
        // Registered like every other tool; whether "exec" is usable is
        // decided by ToolPolicy above (not in the default allowlist) and
        // by the Environment executable allowlist (empty by default).
        tool_registry.register_tool(
            std::make_unique<ogk::tools::ExecTool>(environment, config_.exec_config));
        tool_registry.register_tool(std::make_unique<ogk::tools::MemorySaveTool>(memory_store));
        tool_registry.register_tool(std::make_unique<ogk::tools::MemorySearchTool>(memory_store));

        ogk::skills::SkillLoader skill_loader(config_.skills_directory);
        ogk::skills::SkillSelector skill_selector;
        ogk::skills::SkillInjector skill_injector;

        ogk::tools::LoopDetectorConfig loop_config;
        loop_config.generic_warning_threshold =
            config_.agent_config.loop_config.generic_warning_threshold;
        loop_config.generic_critical_threshold =
            config_.agent_config.loop_config.generic_critical_threshold;
        loop_config.ping_pong_warning_cycles =
            config_.agent_config.loop_config.ping_pong_warning_cycles;
        loop_config.ping_pong_critical_cycles =
            config_.agent_config.loop_config.ping_pong_critical_cycles;
        ogk::tools::LoopDetector loop_detector(loop_config);

        ogk::tools::ToolResultSerializer serializer;
        TimingLLMClient timing_client(llm_client_, llm_latencies_ms);

        ogk::agent::AgentConfig agent_config = config_.agent_config;
        agent_config.max_steps = static_cast<std::size_t>(task.max_steps);

        ogk::agent::AgentLoop agent(
            ogk::agent::AgentLoop::Dependencies{
                timing_client,
                tool_registry,
                serializer,
                skill_loader,
                skill_selector,
                skill_injector,
                loop_detector},
            agent_config);

        auto collector = std::make_shared<TrajectoryCollector>(task.id, config_.model);
        agent.add_observer(std::make_unique<SharedTrajectoryObserver>(collector));

        run_result = agent.run(ogk::agent::AgentRunRequest{task.instruction, std::nullopt});
        trajectory = collector->trajectory();

        try {
            const auto evaluator = make_evaluator(task.eval_type);
            EvaluationContext context;
            context.final_response = run_result->final_response;
            context.environment = &environment;
            context.trajectory = &trajectory;
            evaluation = evaluator->evaluate(task, context);
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& error) {
            evaluation = EvaluationResult{EvaluationStatus::Error,
                                          std::string("Evaluator failed: ") + error.what(),
                                          std::nullopt};
        }
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& error) {
        run_error = error.what();
        if (trajectory.steps.empty()) {
            trajectory.task_id = task.id;
            trajectory.model = config_.model;
        }
    }

    trajectory.total_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - task_start)
                                   .count();

    for (std::size_t i = 0; i < trajectory.steps.size() && i < llm_latencies_ms.size(); ++i) {
        trajectory.steps[i].llm_latency_ms = llm_latencies_ms[i];
    }

    if (run_result.has_value()) {
        if (!trajectory.termination_reason.has_value()) {
            trajectory.termination_reason =
                termination_reason_to_string(run_result->termination_reason);
        }
        trajectory.success = evaluation.has_value() &&
                             evaluation->status == EvaluationStatus::Pass;
    } else {
        trajectory.success = false;
        trajectory.error = run_error;
        trajectory.evaluation = EvaluationResult{
            EvaluationStatus::Error,
            "Agent run failed: " + run_error,
            std::nullopt};
        if (!trajectory.termination_reason.has_value()) {
            trajectory.termination_reason = "InfrastructureError";
        }
    }

    if (evaluation.has_value() && run_result.has_value()) {
        trajectory.evaluation = evaluation;
    }

    refresh_trajectory_token_total(trajectory);
    return trajectory;
}

} // namespace ogk::harness
