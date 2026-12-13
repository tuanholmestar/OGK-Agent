#pragma once

#include <ogk/harness/evaluation.hpp>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ogk::harness {

class ComparisonError final : public std::runtime_error {
public:
    enum class Kind {
        InputError,
        ValidationError,
        IoError
    };

    ComparisonError(Kind kind, const std::string& message)
        : std::runtime_error(message), kind_(kind) {}

    [[nodiscard]] Kind kind() const noexcept {
        return kind_;
    }

private:
    Kind kind_;
};

// Percent increase tolerated before a metric is reported as a performance
// regression. All values must be finite and >= 0.
struct ComparisonThresholds {
    double average_task_time_ms_percent = 10.0;
    double average_llm_latency_ms_percent = 10.0;
    double total_tokens_percent = 10.0;
};

void validate_comparison_thresholds(const ComparisonThresholds& thresholds);

enum class ManifestDiffCategory {
    Metadata,
    Dataset,
    Configuration,
    Environment,
    Provenance
};

[[nodiscard]] std::string to_string(ManifestDiffCategory category);

struct ManifestDifference {
    std::string field;
    ManifestDiffCategory category = ManifestDiffCategory::Metadata;
    nlohmann::json baseline;
    nlohmann::json candidate;
};

enum class TaskCategory {
    Unchanged,
    Regression,
    Improvement,
    Added,
    Removed
};

[[nodiscard]] std::string to_string(TaskCategory category);

struct TrajectorySnapshot {
    std::string task_id;
    std::string model;
    bool success = false;
    std::optional<std::string> termination_reason;
    std::optional<long long> total_tokens;
    std::optional<long long> total_time_ms;
    std::optional<EvaluationStatus> evaluation_status;
    bool has_evaluation = false;
    std::string evaluation_message;
    std::size_t step_count = 0;
    std::size_t tool_action_count = 0;
    std::size_t tool_result_count = 0;
    std::map<std::string, std::size_t> tool_result_status_counts;
    bool has_error = false;
    std::vector<std::string> missing_fields;
};

struct TaskComparison {
    std::string task_id;
    TaskCategory category = TaskCategory::Unchanged;
    std::optional<EvaluationStatus> baseline_status;
    std::optional<EvaluationStatus> candidate_status;
    bool baseline_has_evaluation = false;
    bool candidate_has_evaluation = false;
    std::optional<TrajectorySnapshot> baseline;
    std::optional<TrajectorySnapshot> candidate;
    std::vector<std::string> changes;
};

struct StatusCounts {
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t errors = 0;
};

struct RunInfo {
    std::string directory;
    std::string run_id;
    std::size_t total_tasks = 0;
    StatusCounts counts;
};

struct MetricComparison {
    std::string name;
    std::optional<double> baseline;
    std::optional<double> candidate;
    std::optional<double> delta;
    std::optional<double> delta_percent;
    std::optional<double> threshold_percent;
    bool evaluated = false;
    bool regression = false;
    std::string note;
};

// schema_version 1 comparison report (WP6.4).
struct ComparisonReport {
    int schema_version = 1;
    RunInfo baseline;
    RunInfo candidate;
    ComparisonThresholds thresholds;
    std::vector<ManifestDifference> manifest_differences;
    std::vector<std::string> compatibility_warnings;
    StatusCounts baseline_counts;
    StatusCounts candidate_counts;
    std::size_t pass_to_fail = 0;
    std::size_t pass_to_error = 0;
    std::size_t fail_to_error = 0;
    std::size_t error_to_fail = 0;
    std::size_t improved_to_pass = 0;
    std::size_t unchanged_count = 0;
    std::size_t regression_count = 0;
    std::size_t improvement_count = 0;
    std::vector<TaskComparison> tasks;
    std::vector<std::string> added_tasks;
    std::vector<std::string> removed_tasks;
    // True only when both runs loaded completely and their loaded task_id
    // sets are identical. When false, no aggregate metric is evaluated.
    bool task_sets_comparable = false;
    std::string task_set_comparability_note;
    std::vector<MetricComparison> performance;
    std::vector<std::string> warnings;
    bool has_regression = false;
};

[[nodiscard]] ComparisonReport compare_runs(
    const std::filesystem::path& baseline_directory,
    const std::filesystem::path& candidate_directory,
    const ComparisonThresholds& thresholds = {});

[[nodiscard]] nlohmann::json comparison_report_to_json(const ComparisonReport& report);
[[nodiscard]] std::string comparison_report_to_text(const ComparisonReport& report);

// 0 when no task regression and no metric exceeds its threshold, else 1.
[[nodiscard]] int comparison_exit_code(const ComparisonReport& report);

// Writes the JSON report with exclusive creation: fails without touching
// the file when the output path already exists (atomic, no race window).
void write_comparison_report_json(const ComparisonReport& report,
                                  const std::filesystem::path& output_path);

} // namespace ogk::harness
