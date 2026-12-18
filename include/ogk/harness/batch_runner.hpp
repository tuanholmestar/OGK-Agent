#pragma once

#include <ogk/harness/harness_runner.hpp>
#include <ogk/harness/trajectory.hpp>
#include <ogk/harness/task_definition.hpp>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ogk::harness {

struct BatchSummary {
    std::size_t total_tasks = 0;
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t errors = 0;
    std::size_t blocked = 0;
    std::optional<double> overall_success_rate;
    std::optional<double> evaluable_success_rate;
    std::optional<double> average_task_time_ms;
    std::optional<double> average_llm_latency_ms;
    std::optional<long long> total_tokens;
    std::size_t tasks_with_token_usage = 0;
    std::size_t export_failures = 0;
};

struct BatchResult {
    std::vector<Trajectory> trajectories;
    BatchSummary summary;
};

struct DatasetInfo {
    std::string dataset_id;
    std::string version;
};

[[nodiscard]] BatchSummary compute_batch_summary(const std::vector<Trajectory>& trajectories);
[[nodiscard]] nlohmann::json batch_summary_to_json(const BatchSummary& summary);

class BatchRunner final {
public:
    explicit BatchRunner(HarnessRunner& runner);

    void set_dataset_info(DatasetInfo info);

    [[nodiscard]] BatchResult run(
        const std::vector<TaskDefinition>& tasks,
        const std::filesystem::path& output_directory
    );

private:
    HarnessRunner& runner_;
    std::optional<DatasetInfo> dataset_info_;
};

} // namespace ogk::harness
