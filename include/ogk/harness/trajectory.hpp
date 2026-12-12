#pragma once

#include <ogk/agent/agent_config.hpp>
#include <ogk/agent/agent_observer.hpp>
#include <ogk/harness/evaluation.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ogk::harness {

enum class ToolResultStatus {
    Executed,
    Blocked,
    Failed,
    NotExecuted
};

[[nodiscard]] std::string to_string(ToolResultStatus status);
[[nodiscard]] std::string termination_reason_to_string(ogk::agent::TerminationReason reason);

struct ToolActionRecord {
    std::string tool_name;
    nlohmann::json arguments;
};

struct ToolResultRecord {
    std::string tool_name;
    std::optional<std::string> serialized_result;
    ToolResultStatus status = ToolResultStatus::Failed;
    std::optional<long long> tool_latency_ms;
};

struct StepRecord {
    std::size_t step_id = 0;
    std::string assistant_text;
    std::vector<ToolActionRecord> actions;
    std::vector<ToolResultRecord> tool_results;
    std::optional<int> input_tokens;
    std::optional<int> output_tokens;
    std::optional<long long> llm_latency_ms;
};

struct Trajectory {
    int schema_version = 1;
    std::string task_id;
    std::string model;
    bool success = false;
    std::optional<std::string> termination_reason;
    std::optional<long long> total_tokens;
    std::optional<long long> total_time_ms;
    std::vector<StepRecord> steps;
    std::optional<EvaluationResult> evaluation;
    std::optional<std::string> error;

    [[nodiscard]] nlohmann::json to_json() const;
    [[nodiscard]] std::string to_json_string() const;
    void save_to_file(const std::filesystem::path& output_directory) const;
};

void refresh_trajectory_token_total(Trajectory& trajectory);

class TrajectoryCollector final : public ogk::agent::AgentObserver {
public:
    TrajectoryCollector(std::string task_id, std::string model);

    void on_event(const ogk::agent::AgentEvent& event) override;

    [[nodiscard]] Trajectory trajectory();

    [[nodiscard]] const std::vector<StepRecord>& steps() const noexcept {
        return steps_;
    }

private:
    void finalize_current_step();

    std::string task_id_;
    std::string model_;
    std::vector<StepRecord> steps_;
    std::optional<StepRecord> current_step_;
    std::optional<std::string> termination_reason_;
    std::optional<std::chrono::steady_clock::time_point> tool_started_at_;
};

} // namespace ogk::harness
