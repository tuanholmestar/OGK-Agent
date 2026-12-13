#pragma once

#include <ogk/harness/comparison.hpp>
#include <ogk/harness/evaluation.hpp>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ogk::harness {

// WP6.5 benchmark history: SQLite persistence of benchmark runs, historical
// query / trend analysis, a standalone HTML dashboard, and a machine-readable
// JSON interface for CI/CD (`ogk_history`).
//
// The store imports existing WP6.2 run artifacts (run_manifest.json,
// batch_summary.json, trajectory_<task_id>.json, all schema_version 1) into
// a single SQLite database. Artifact files are read-only inputs and are
// never modified; artifact schemas are not changed. Trend semantics mirror
// WP6.4 (`compare_runs`): missing metrics are null (never 0), aggregate
// trends are only comparable when dataset metadata, task sets and artifact
// completeness match, and no performance-regression verdict is produced
// here (that remains `ogk_compare`'s job).

class HistoryError final : public std::runtime_error {
public:
    enum class Kind {
        InputError,        // missing/unreadable run dir or database file
        ValidationError,   // malformed or inconsistent run artifacts
        DuplicateRun,      // run_id exists with different content
        NotFound,          // queried run_id is not in the database
        IoError,           // dashboard/output write failures
        DatabaseError      // SQLite open/schema/query failures
    };

    HistoryError(Kind kind, const std::string& message)
        : std::runtime_error(message), kind_(kind) {}

    [[nodiscard]] Kind kind() const noexcept {
        return kind_;
    }

private:
    Kind kind_;
};

enum class ImportOutcome {
    Imported,
    AlreadyExists
};

[[nodiscard]] std::string to_string(ImportOutcome outcome);

struct ImportResult {
    ImportOutcome outcome = ImportOutcome::Imported;
    std::string run_id;
    std::size_t task_count = 0; // task_results rows stored for the run
};

struct RunRecord {
    std::string run_id;
    std::string started_at;
    std::optional<std::string> dataset_id;
    std::optional<std::string> dataset_version;
    std::optional<std::size_t> dataset_task_count;
    std::optional<std::string> tasks_hash;
    std::string model_configured;
    int manifest_schema_version = 1;
    std::optional<std::string> git_commit;
    std::optional<std::string> platform_os;
    std::optional<std::string> platform_arch;
    std::optional<std::size_t> skills_count;
    std::optional<std::string> skills_fingerprint;
    std::size_t total_tasks = 0;
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t errors = 0;
    // passed/total_tasks; nullopt when total_tasks == 0 (never 0 by fiat).
    std::optional<double> success_rate;
    std::optional<double> overall_success_rate;   // as stored in batch_summary
    std::optional<double> evaluable_success_rate; // as stored in batch_summary
    std::optional<double> average_task_time_ms;
    std::optional<double> average_llm_latency_ms;
    std::optional<long long> total_tokens;
    std::size_t tasks_with_token_usage = 0;
    std::size_t export_failures = 0;
    std::int64_t imported_at_unix_ms = 0;
    std::string source_directory;
};

struct TaskRecord {
    std::string run_id;
    std::string task_id;
    // Effective status: a trajectory without an evaluation counts as ERROR
    // (same semantics as WP6.4 / compute_batch_summary).
    EvaluationStatus status = EvaluationStatus::Error;
    bool has_evaluation = false;
    std::optional<EvaluationStatus> evaluation_status;
    std::optional<std::string> model;
    std::optional<bool> success;
    std::optional<std::string> termination_reason;
    std::optional<long long> total_tokens;
    std::optional<long long> total_time_ms;
    std::size_t step_count = 0;
    std::size_t tool_action_count = 0;
    std::size_t tool_result_count = 0;
    std::string evaluation_message; // truncated to 200 chars at import
};

struct RunDetail {
    RunRecord run;
    std::vector<TaskRecord> tasks; // ordered by task_id
    nlohmann::json manifest_json;  // sanitized allowlist manifest (never raw:
                                   // credential-shaped keys are dropped at
                                   // import and again on read)
    nlohmann::json summary_json;   // sanitized allowlist batch summary
};

struct RunFilter {
    std::optional<std::string> dataset_id;
    std::optional<std::string> dataset_version;
    std::optional<std::string> model;
    // Inclusive bounds compared lexicographically against started_at
    // (ISO-8601 UTC strings sort chronologically).
    std::optional<std::string> started_from;
    std::optional<std::string> started_to;
};

struct HistoryOverview {
    std::size_t total_runs = 0;
    std::size_t total_tasks = 0; // sum of total_tasks over stored runs
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t errors = 0;
    // passed/total_tasks over all runs; nullopt when total_tasks == 0.
    std::optional<double> success_rate;
    // Unweighted mean across runs that report the metric; nullopt if none do.
    std::optional<double> average_task_time_ms;
    std::optional<double> average_llm_latency_ms;
    std::size_t runs_with_task_time = 0;
    std::size_t runs_with_llm_latency = 0;
    // Sum over runs that report total_tokens; nullopt if none do.
    std::optional<long long> total_tokens;
    std::size_t runs_with_token_usage = 0;
};

struct TrendPoint {
    std::string run_id;
    std::string started_at;
    std::optional<std::string> dataset_id;
    std::optional<std::string> dataset_version;
    std::optional<std::string> tasks_hash;
    std::string model_configured;
    std::size_t total_tasks = 0;
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t errors = 0;
    std::optional<double> success_rate;
    std::optional<double> average_task_time_ms;
    std::optional<double> average_llm_latency_ms;
    std::optional<long long> total_tokens;
    std::size_t export_failures = 0;
    std::size_t loaded_tasks = 0; // task_results rows stored for this run
};

struct TrendTransition {
    std::string from_run_id;
    std::string to_run_id;
    // True only when dataset id/version/tasks_hash match, task sets are
    // identical and both runs are complete (no export failures, loaded
    // task count equals summary total). Mirrors WP6.4 comparability.
    bool comparable = false;
    std::vector<std::string> warnings;
    std::optional<double> success_rate_delta;
    std::optional<double> average_task_time_ms_delta;
    std::optional<double> average_task_time_ms_delta_percent;
    std::optional<double> average_llm_latency_ms_delta;
    std::optional<double> average_llm_latency_ms_delta_percent;
    std::optional<double> total_tokens_delta;
    std::optional<double> total_tokens_delta_percent;
};

struct TrendReport {
    int schema_version = 1;
    std::vector<TrendPoint> points; // chronological: started_at, imported_at, run_id
    std::vector<TrendTransition> transitions;
    std::vector<std::string> warnings;
};

class BenchmarkHistoryStore final {
public:
    // Opens (creating if needed) the SQLite database at `database_path` and
    // applies schema v1. The parent directory must already exist.
    explicit BenchmarkHistoryStore(const std::filesystem::path& database_path);
    ~BenchmarkHistoryStore();

    BenchmarkHistoryStore(const BenchmarkHistoryStore&) = delete;
    BenchmarkHistoryStore& operator=(const BenchmarkHistoryStore&) = delete;

    [[nodiscard]] const std::filesystem::path& database_path() const noexcept;
    [[nodiscard]] int schema_version() const; // PRAGMA user_version

    // Validates and imports one run directory in a single transaction.
    // Re-importing byte-identical artifacts yields AlreadyExists (no-op);
    // a run_id that exists with different content throws
    // HistoryError(Kind::DuplicateRun) and nothing is overwritten.
    [[nodiscard]] ImportResult import_run(const std::filesystem::path& run_directory);

    // All runs matching the filter, chronological order.
    [[nodiscard]] std::vector<RunRecord> list_runs(const RunFilter& filter = {}) const;

    // Nullopt when run_id is unknown. Throws HistoryError otherwise on error.
    [[nodiscard]] std::optional<RunDetail> get_run(const std::string& run_id) const;

    // Throws HistoryError(Kind::NotFound) when run_id is unknown.
    [[nodiscard]] std::vector<TaskRecord> get_task_results(const std::string& run_id) const;

    [[nodiscard]] HistoryOverview overview() const;

    // Chronological points plus per-transition deltas/comparability for the
    // filtered runs. Deltas are reported even when not comparable (marked
    // reference-only via comparable=false); missing metrics stay null.
    [[nodiscard]] TrendReport trend(const RunFilter& filter = {}) const;

    // Writes a standalone HTML dashboard (inline CSS/JS, no network) with
    // exclusive-create semantics: refuses to overwrite an existing file.
    void write_dashboard_html(const std::filesystem::path& output_path) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// JSON serializations (each object carries "schema_version": 1).
[[nodiscard]] nlohmann::json run_record_to_json(const RunRecord& run);
[[nodiscard]] nlohmann::json task_record_to_json(const TaskRecord& task);
[[nodiscard]] nlohmann::json run_detail_to_json(const RunDetail& detail);
[[nodiscard]] nlohmann::json history_overview_to_json(const HistoryOverview& overview);
[[nodiscard]] nlohmann::json trend_report_to_json(const TrendReport& report);

// True when the path exists as a regular file. Read-only CLI commands use
// this so a missing database is an error instead of silently creating an
// empty database.
[[nodiscard]] bool history_database_exists(const std::filesystem::path& database_path);

} // namespace ogk::harness
