#include <ogk/harness/comparison.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace ogk::harness;
using json = nlohmann::json;

namespace {

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

bool near(double a, double b) {
    return std::abs(a - b) < 1e-9;
}

void run_test(const std::string& name, const std::function<void()>& test,
              int& passed, int& failed) {
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
        ++passed;
    } catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
        ++failed;
    }
}

struct TempDir final {
    std::filesystem::path path;

    TempDir() {
        static std::atomic<unsigned long long> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("ogk_comparison_tests_" + std::to_string(stamp) + "_" +
                std::to_string(counter.fetch_add(1)));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void write_text(const std::filesystem::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    check(static_cast<bool>(out), "cannot write fixture " + path.string());
    out << content;
    check(static_cast<bool>(out), "failed writing fixture " + path.string());
}

std::string read_file_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    check(static_cast<bool>(in), "cannot read file " + path.string());
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

json make_manifest(std::size_t task_count, const std::string& run_id) {
    return json{
        {"schema_version", 1},
        {"run_id", run_id},
        {"started_at", "2026-12-12T09:00:00.000Z"},
        {"dataset",
         json{{"dataset_id", "ogk-core"},
              {"version", "1.0.0"},
              {"task_count", task_count},
              {"tasks_hash", "fnv1a64:0123456789abcdef"}}},
        {"model", json{{"configured", "fake-model"}}},
        {"agent_config",
         json{{"max_steps", 10},
              {"max_tool_calls", 20},
              {"chat_options", json{{"temperature", 0.0}, {"seed", 42}}},
              {"loop", json{{"generic_warning", 3}}},
              {"context_warning_ratio", 0.8}}},
        {"tools", json{{"allowlist", json::array({"calculator", "write_file"})}}},
        {"skills",
         json{{"directory", "skills"}, {"count", 1}, {"fingerprint", "fnv1a64:aaaa"}}},
        {"git_commit", "abc123"},
        {"platform", json{{"os", "linux"}, {"arch", "x86_64"}}},
    };
}

struct TrajSpec {
    std::string task_id = "task-a";
    std::string status = "PASS";
    bool include_evaluation = true;
    bool null_evaluation = false;
    std::optional<long long> total_time_ms = 100;
    std::optional<long long> total_tokens = 1000;
    std::optional<std::string> termination_reason = "Completed";
    std::string model = "fake-model";
    int step_count = 1;
    int tool_actions = 0;
    std::vector<std::string> tool_result_statuses;
    bool include_total_time_ms = true;
    std::string error;
};

json make_trajectory(const TrajSpec& spec) {
    json steps = json::array();
    for (int i = 0; i < spec.step_count; ++i) {
        json actions = json::array();
        json results = json::array();
        if (i == 0) {
            for (int a = 0; a < spec.tool_actions; ++a) {
                actions.push_back(json{{"tool_name", "calculator"},
                                       {"arguments", json::object()}});
            }
            for (const auto& status : spec.tool_result_statuses) {
                results.push_back(json{{"tool_name", "calculator"},
                                       {"serialized_result", nullptr},
                                       {"status", status},
                                       {"tool_latency_ms", nullptr}});
            }
        }
        steps.push_back(json{{"step_id", i},
                             {"assistant_text", "done"},
                             {"actions", std::move(actions)},
                             {"tool_results", std::move(results)},
                             {"input_tokens", 10},
                             {"output_tokens", 5},
                             {"llm_latency_ms", 50}});
    }
    json out = json::object();
    out["schema_version"] = 1;
    out["task_id"] = spec.task_id;
    out["model"] = spec.model;
    out["success"] = spec.status == "PASS";
    out["termination_reason"] = spec.termination_reason.has_value()
                                     ? json(*spec.termination_reason)
                                     : json(nullptr);
    out["total_tokens"] = spec.total_tokens.has_value() ? json(*spec.total_tokens)
                                                        : json(nullptr);
    if (spec.include_total_time_ms) {
        out["total_time_ms"] = spec.total_time_ms.has_value() ? json(*spec.total_time_ms)
                                                              : json(nullptr);
    }
    out["error"] = spec.error.empty() ? json(nullptr) : json(spec.error);
    out["steps"] = std::move(steps);
    if (spec.include_evaluation) {
        if (spec.null_evaluation) {
            out["evaluation"] = nullptr;
        } else {
            out["evaluation"] = json{{"status", spec.status},
                                     {"message", spec.status},
                                     {"score", nullptr}};
        }
    }
    return out;
}

struct RunSpec {
    json manifest;
    std::vector<json> trajectories;
    std::optional<double> average_task_time_ms = 1000.0;
    std::optional<double> average_llm_latency_ms = 200.0;
    std::optional<long long> total_tokens = 5000;
    std::optional<json> summary_override;
};

void write_run(const std::filesystem::path& dir, const RunSpec& spec) {
    std::filesystem::create_directories(dir);
    if (!spec.summary_override.has_value()) {
        std::size_t passed = 0;
        std::size_t failed = 0;
        std::size_t errors = 0;
        for (const auto& traj : spec.trajectories) {
            const json evaluation = traj.value("evaluation", json(nullptr));
            if (evaluation.is_object()) {
                const std::string status = evaluation.value("status", std::string());
                if (status == "PASS") {
                    ++passed;
                } else if (status == "FAIL") {
                    ++failed;
                } else {
                    ++errors;
                }
            } else {
                ++errors;
            }
        }
        json summary;
        summary["total_tasks"] = spec.trajectories.size();
        summary["passed"] = passed;
        summary["failed"] = failed;
        summary["errors"] = errors;
        summary["overall_success_rate"] = nullptr;
        summary["evaluable_success_rate"] = nullptr;
        summary["average_task_time_ms"] = spec.average_task_time_ms.has_value()
                                              ? json(*spec.average_task_time_ms)
                                              : json(nullptr);
        summary["average_llm_latency_ms"] = spec.average_llm_latency_ms.has_value()
                                                ? json(*spec.average_llm_latency_ms)
                                                : json(nullptr);
        summary["total_tokens"] = spec.total_tokens.has_value() ? json(*spec.total_tokens)
                                                                : json(nullptr);
        summary["tasks_with_token_usage"] = spec.trajectories.size();
        summary["export_failures"] = 0;
        write_text(dir / "batch_summary.json", summary.dump());
    } else {
        write_text(dir / "batch_summary.json", spec.summary_override->dump());
    }
    write_text(dir / "run_manifest.json", spec.manifest.dump());
    for (const auto& traj : spec.trajectories) {
        write_text(dir / ("trajectory_" + traj.value("task_id", std::string("?")) + ".json"),
                   traj.dump());
    }
}

// Writes a baseline/candidate pair under root and returns {baseline, candidate}.
std::pair<std::filesystem::path, std::filesystem::path> make_pair(
    const std::filesystem::path& root, const RunSpec& baseline, const RunSpec& candidate) {
    const auto base_dir = root / "baseline";
    const auto cand_dir = root / "candidate";
    write_run(base_dir, baseline);
    write_run(cand_dir, candidate);
    return {base_dir, cand_dir};
}

RunSpec single_task_run(const std::string& status, const std::string& run_id) {
    TrajSpec spec;
    spec.status = status;
    RunSpec run;
    run.manifest = make_manifest(1, run_id);
    run.trajectories = {make_trajectory(spec)};
    return run;
}

// Two-task run (task-a, task-b) with an explicit summary, for
// export-failure comparability tests. Counts match the loaded
// trajectories unless overridden by the caller.
RunSpec two_task_run(const std::string& run_id, double average_task_time_ms,
                     long long export_failures, bool include_export_field = true,
                     const std::string& second_status = "PASS") {
    RunSpec run;
    run.manifest = make_manifest(2, run_id);
    TrajSpec first;
    first.task_id = "task-a";
    TrajSpec second;
    second.task_id = "task-b";
    second.status = second_status;
    run.trajectories = {make_trajectory(first), make_trajectory(second)};
    json summary = json{{"total_tasks", 2},
                        {"passed", second_status == "PASS" ? 2 : 1},
                        {"failed", second_status == "PASS" ? 0 : 1},
                        {"errors", 0},
                        {"average_task_time_ms", average_task_time_ms},
                        {"average_llm_latency_ms", 200.0},
                        {"total_tokens", 5000}};
    if (include_export_field) {
        summary["export_failures"] = export_failures;
    }
    run.summary_override = std::move(summary);
    return run;
}

void expect_comparison_error(const std::filesystem::path& baseline,
                             const std::filesystem::path& candidate,
                             const ComparisonThresholds& thresholds = {}) {
    bool thrown = false;
    try {
        (void)compare_runs(baseline, candidate, thresholds);
    } catch (const ComparisonError&) {
        thrown = true;
    }
    check(thrown, "expected ComparisonError");
}

bool any_contains(const std::vector<std::string>& values, const std::string& needle) {
    for (const auto& value : values) {
        if (value.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool has_diff_field(const ComparisonReport& report, const std::string& field) {
    for (const auto& diff : report.manifest_differences) {
        if (diff.field == field) {
            return true;
        }
    }
    return false;
}

const MetricComparison& metric_by_name(const ComparisonReport& report,
                                       const std::string& name) {
    for (const auto& metric : report.performance) {
        if (metric.name == name) {
            return metric;
        }
    }
    throw std::runtime_error("metric not found: " + name);
}

ComparisonReport compare_single(const std::string& base_status,
                                const std::string& cand_status) {
    TempDir temp;
    const auto [base, cand] = make_pair(temp.path, single_task_run(base_status, "run-base"),
                                        single_task_run(cand_status, "run-cand"));
    return compare_runs(base, cand);
}

void transition_test(const std::string& base_status, const std::string& cand_status,
                     TaskCategory expected_category) {
    const ComparisonReport report = compare_single(base_status, cand_status);
    check(report.tasks.size() == 1, "expected one task comparison");
    check(report.tasks[0].category == expected_category,
          "unexpected category " + to_string(report.tasks[0].category));
    const bool expect_regression = expected_category == TaskCategory::Regression;
    check(report.has_regression == expect_regression, "has_regression mismatch");
    check(comparison_exit_code(report) == (expect_regression ? 1 : 0), "exit code mismatch");
}

ComparisonReport perf_report(std::optional<double> base_time,
                             std::optional<double> cand_time,
                             const ComparisonThresholds& thresholds = {}) {
    TempDir temp;
    RunSpec baseline = single_task_run("PASS", "run-base");
    baseline.average_task_time_ms = base_time;
    RunSpec candidate = single_task_run("PASS", "run-cand");
    candidate.average_task_time_ms = cand_time;
    const auto [base, cand] = make_pair(temp.path, baseline, candidate);
    return compare_runs(base, cand, thresholds);
}

} // namespace

int main() {
    int passed = 0;
    int failed = 0;

    // ---- A. Input validation ----
    run_test("identical valid runs compare cleanly", []() {
        const ComparisonReport report = compare_single("PASS", "PASS");
        check(report.baseline_counts.passed == 1, "baseline counts");
        check(report.candidate_counts.passed == 1, "candidate counts");
        check(report.unchanged_count == 1, "unchanged");
        check(!report.has_regression, "no regression");
        check(comparison_exit_code(report) == 0, "exit 0");
        check(report.task_sets_comparable, "identical task sets are comparable");
        check(metric_by_name(report, "average_task_time_ms").evaluated,
              "aggregate metrics evaluated for identical task sets");
    }, passed, failed);

    run_test("missing baseline directory is an error", []() {
        TempDir temp;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            single_task_run("PASS", "run-cand"));
        expect_comparison_error(temp.path / "no-such-dir", cand);
        (void)base;
    }, passed, failed);

    run_test("missing manifest is an error", []() {
        TempDir temp;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            single_task_run("PASS", "run-cand"));
        std::filesystem::remove(cand / "run_manifest.json");
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("missing batch summary is an error", []() {
        TempDir temp;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            single_task_run("PASS", "run-cand"));
        std::filesystem::remove(base / "batch_summary.json");
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("missing trajectory file is an error", []() {
        TempDir temp;
        auto baseline = single_task_run("PASS", "run-base");
        baseline.summary_override = json{{"total_tasks", 2},
                                         {"passed", 2},
                                         {"failed", 0},
                                         {"errors", 0},
                                         {"average_task_time_ms", 1000.0},
                                         {"average_llm_latency_ms", 200.0},
                                         {"total_tokens", 5000},
                                         {"export_failures", 0}};
        const auto [base, cand] = make_pair(temp.path, baseline,
                                            single_task_run("PASS", "run-cand"));
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("trajectory shortfall tolerated only with export_failures", []() {
        TempDir temp;
        auto baseline = single_task_run("PASS", "run-base");
        baseline.summary_override = json{{"total_tasks", 2},
                                         {"passed", 2},
                                         {"failed", 0},
                                         {"errors", 0},
                                         {"average_task_time_ms", 1000.0},
                                         {"average_llm_latency_ms", 200.0},
                                         {"total_tokens", 5000},
                                         {"export_failures", 1}};
        // Candidate must also report 2 tasks with 2 trajectories to be valid;
        // simply assert baseline loading proceeds by comparing to itself-shaped run.
        TrajSpec extra;
        extra.task_id = "task-b";
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.trajectories.push_back(make_trajectory(extra));
        candidate.manifest = make_manifest(2, "run-cand");
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(any_contains(report.warnings, "export_failures=1"), "warning recorded");
    }, passed, failed);

    run_test("malformed JSON is an error", []() {
        TempDir temp;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            single_task_run("PASS", "run-cand"));
        write_text(cand / "batch_summary.json", "{not json");
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("unsupported manifest schema version is an error", []() {
        TempDir temp;
        auto candidate = single_task_run("PASS", "run-cand");
        candidate.manifest["schema_version"] = 2;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("unsupported trajectory schema version is an error", []() {
        TempDir temp;
        auto candidate = single_task_run("PASS", "run-cand");
        candidate.trajectories[0]["schema_version"] = 99;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("missing required manifest field is an error", []() {
        TempDir temp;
        auto candidate = single_task_run("PASS", "run-cand");
        candidate.manifest.erase("model");
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("duplicate task_id is an error", []() {
        TempDir temp;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            single_task_run("PASS", "run-cand"));
        write_text(cand / "trajectory_copy.json",
                   make_trajectory(TrajSpec{}).dump());
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("negative summary metric is an error", []() {
        TempDir temp;
        auto candidate = single_task_run("PASS", "run-cand");
        candidate.average_task_time_ms = -5.0;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("negative trajectory metric is an error", []() {
        TempDir temp;
        TrajSpec spec;
        spec.total_tokens = -1;
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.trajectories = {make_trajectory(spec)};
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("unknown evaluation status is an error", []() {
        TempDir temp;
        TrajSpec spec;
        spec.status = "MAYBE";
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.trajectories = {make_trajectory(spec)};
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        expect_comparison_error(base, cand);
    }, passed, failed);

    // ---- B. Manifest comparison ----
    run_test("run_id and started_at differences are metadata only", []() {
        TempDir temp;
        auto candidate = single_task_run("PASS", "run-cand");
        candidate.manifest["started_at"] = "2026-12-13T10:30:00.000Z";
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(has_diff_field(report, "run_id"), "run_id diff");
        check(has_diff_field(report, "started_at"), "started_at diff");
        check(report.manifest_differences.size() == 2, "only metadata diffs");
        check(report.compatibility_warnings.empty(), "no compatibility warnings");
        check(comparison_exit_code(report) == 0, "exit 0");
    }, passed, failed);

    const auto manifest_diff_test = [&](const std::string& name,
                                        const std::function<void(json&)>& mutate,
                                        const std::string& field,
                                        const std::string& warning_needle) {
        run_test(name, [&]() {
            TempDir temp;
            auto candidate = single_task_run("PASS", "run-cand");
            mutate(candidate.manifest);
            const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                                candidate);
            const ComparisonReport report = compare_runs(base, cand);
            check(has_diff_field(report, field), "expected diff for " + field);
            check(any_contains(report.compatibility_warnings, warning_needle),
                  "expected compatibility warning containing " + warning_needle);
            check(comparison_exit_code(report) == 0,
                  "manifest-only differences must not set exit 1");
        }, passed, failed);
    };

    manifest_diff_test("different model warns but does not regress",
                       [](json& m) { m["model"]["configured"] = "other-model"; },
                       "model.configured", "model.configured");
    manifest_diff_test("different dataset version warns",
                       [](json& m) { m["dataset"]["version"] = "2.0.0"; },
                       "dataset.version", "dataset");
    manifest_diff_test("different tasks hash warns",
                       [](json& m) { m["dataset"]["tasks_hash"] = "fnv1a64:ffff"; },
                       "dataset.tasks_hash", "dataset");
    manifest_diff_test("different tool allowlist warns",
                       [](json& m) { m["tools"]["allowlist"] = json::array({"calculator"}); },
                       "tools.allowlist", "tools.allowlist");
    manifest_diff_test("different skills fingerprint warns",
                       [](json& m) { m["skills"]["fingerprint"] = "fnv1a64:bbbb"; },
                       "skills.fingerprint", "skills.fingerprint");
    manifest_diff_test("different git_commit is advisory provenance",
                       [](json& m) { m["git_commit"] = "def456"; },
                       "git_commit", "advisory");
    manifest_diff_test("different platform warns",
                       [](json& m) { m["platform"]["os"] = "windows"; },
                       "platform.os", "Platform");
    manifest_diff_test("different agent_config warns",
                       [](json& m) { m["agent_config"]["max_steps"] = 25; },
                       "agent_config", "agent_config");

    run_test("null dataset metadata warns", []() {
        TempDir temp;
        auto candidate = single_task_run("PASS", "run-cand");
        candidate.manifest["dataset"] = nullptr;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(has_diff_field(report, "dataset.dataset_id"), "dataset diff recorded");
        check(any_contains(report.compatibility_warnings, "missing (null)"),
              "missing dataset warning");
    }, passed, failed);

    // ---- C. Task status comparison ----
    run_test("PASS to PASS is unchanged", []() {
        transition_test("PASS", "PASS", TaskCategory::Unchanged);
    }, passed, failed);
    run_test("PASS to FAIL is a regression", []() {
        const ComparisonReport report = compare_single("PASS", "FAIL");
        check(report.tasks[0].category == TaskCategory::Regression, "category");
        check(report.pass_to_fail == 1, "pass_to_fail");
        check(report.regression_count == 1, "regression_count");
        check(comparison_exit_code(report) == 1, "exit 1");
    }, passed, failed);
    run_test("PASS to ERROR is a regression", []() {
        const ComparisonReport report = compare_single("PASS", "ERROR");
        check(report.tasks[0].category == TaskCategory::Regression, "category");
        check(report.pass_to_error == 1, "pass_to_error");
        check(comparison_exit_code(report) == 1, "exit 1");
    }, passed, failed);
    run_test("FAIL to PASS is an improvement", []() {
        const ComparisonReport report = compare_single("FAIL", "PASS");
        check(report.tasks[0].category == TaskCategory::Improvement, "category");
        check(report.improved_to_pass == 1, "improved_to_pass");
        check(comparison_exit_code(report) == 0, "exit 0");
    }, passed, failed);
    run_test("ERROR to PASS is an improvement", []() {
        transition_test("ERROR", "PASS", TaskCategory::Improvement);
    }, passed, failed);
    run_test("FAIL to ERROR is a regression", []() {
        const ComparisonReport report = compare_single("FAIL", "ERROR");
        check(report.tasks[0].category == TaskCategory::Regression, "category");
        check(report.fail_to_error == 1, "fail_to_error");
    }, passed, failed);
    run_test("ERROR to FAIL is an improvement", []() {
        const ComparisonReport report = compare_single("ERROR", "FAIL");
        check(report.tasks[0].category == TaskCategory::Improvement, "category");
        check(report.error_to_fail == 1, "error_to_fail");
    }, passed, failed);

    run_test("added and removed tasks are reported separately", []() {
        TempDir temp;
        TrajSpec removed;
        removed.task_id = "task-removed";
        TrajSpec added;
        added.task_id = "task-added";
        RunSpec baseline = single_task_run("PASS", "run-base");
        baseline.trajectories.push_back(make_trajectory(removed));
        baseline.manifest = make_manifest(2, "run-base");
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.trajectories.push_back(make_trajectory(added));
        candidate.manifest = make_manifest(2, "run-cand");
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(report.added_tasks.size() == 1 && report.added_tasks[0] == "task-added",
              "added_tasks");
        check(report.removed_tasks.size() == 1 && report.removed_tasks[0] == "task-removed",
              "removed_tasks");
        check(report.unchanged_count == 1, "common task unchanged");
        check(!report.has_regression, "added/removed alone is not a regression");
        check(!report.task_sets_comparable,
              "equal counts with different ids are not comparable");
        for (const auto& metric : report.performance) {
            check(!metric.evaluated && !metric.regression,
                  "no aggregate metric evaluated when task sets differ: " + metric.name);
        }
    }, passed, failed);

    run_test("missing evaluation is treated as ERROR and noted", []() {
        TempDir temp;
        TrajSpec spec;
        spec.null_evaluation = true;
        RunSpec baseline = single_task_run("PASS", "run-base");
        baseline.trajectories = {make_trajectory(spec)};
        const auto [base, cand] = make_pair(temp.path, baseline,
                                            single_task_run("PASS", "run-cand"));
        const ComparisonReport report = compare_runs(base, cand);
        check(report.tasks[0].category == TaskCategory::Improvement, "ERROR->PASS");
        check(!report.tasks[0].baseline_has_evaluation, "baseline not evaluated");
        check(any_contains(report.tasks[0].changes, "treated as ERROR"), "note in changes");
        check(report.baseline_counts.errors == 1, "counted as error");
    }, passed, failed);

    run_test("matching is by task_id not file order", []() {
        TempDir temp;
        TrajSpec first;
        first.task_id = "task-a";
        TrajSpec second;
        second.task_id = "task-b";
        second.status = "FAIL";
        RunSpec baseline;
        baseline.manifest = make_manifest(2, "run-base");
        baseline.trajectories = {make_trajectory(first), make_trajectory(second)};
        RunSpec candidate = baseline;
        candidate.manifest = make_manifest(2, "run-cand");
        candidate.trajectories = {make_trajectory(second), make_trajectory(first)};
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(report.unchanged_count == 2, "both unchanged regardless of order");
        check(report.tasks[0].task_id == "task-a" && report.tasks[1].task_id == "task-b",
              "tasks sorted by id");
        check(report.task_sets_comparable, "order-only difference keeps same task set");
        check(metric_by_name(report, "average_task_time_ms").evaluated,
              "metrics evaluated when only order differs");
    }, passed, failed);

    // ---- D. Trajectory comparison ----
    const auto trajectory_diff_test = [&](const std::string& name,
                                          const TrajSpec& baseline_spec,
                                          const TrajSpec& candidate_spec,
                                          const std::string& needle) {
        run_test(name, [&]() {
            TempDir temp;
            RunSpec baseline = single_task_run("PASS", "run-base");
            baseline.trajectories = {make_trajectory(baseline_spec)};
            RunSpec candidate = single_task_run("PASS", "run-cand");
            candidate.trajectories = {make_trajectory(candidate_spec)};
            const auto [base, cand] = make_pair(temp.path, baseline, candidate);
            const ComparisonReport report = compare_runs(base, cand);
            check(any_contains(report.tasks[0].changes, needle),
                  "expected change containing '" + needle + "'");
        }, passed, failed);
    };

    {
        TrajSpec cand;
        cand.termination_reason = "LoopDetected";
        trajectory_diff_test("termination reason change is reported", TrajSpec{}, cand,
                             "termination_reason");
    }
    {
        TrajSpec cand;
        cand.total_time_ms = 250;
        trajectory_diff_test("total_time_ms change is reported with percent", TrajSpec{},
                             cand, "total_time_ms: 100 -> 250 (+150.0%)");
    }
    {
        TrajSpec cand;
        cand.total_tokens = 2000;
        trajectory_diff_test("total_tokens change is reported", TrajSpec{}, cand,
                             "total_tokens: 1000 -> 2000");
    }
    {
        TrajSpec cand;
        cand.step_count = 3;
        trajectory_diff_test("step count change is reported", TrajSpec{}, cand, "steps: 1 -> 3");
    }
    {
        TrajSpec cand;
        cand.tool_actions = 2;
        cand.tool_result_statuses = {"executed", "failed"};
        trajectory_diff_test("tool action/result count changes are reported", TrajSpec{},
                             cand, "tool_actions: 0 -> 2");
    }
    {
        TrajSpec cand;
        cand.error = "boom";
        trajectory_diff_test("candidate-only error is reported", TrajSpec{}, cand,
                             "error: present in candidate only");
    }
    {
        TrajSpec cand;
        cand.include_total_time_ms = false;
        trajectory_diff_test("missing trajectory field is recorded", TrajSpec{}, cand,
                             "total_time_ms: 100 -> <missing>");
    }

    run_test("empty steps compare without crashing", []() {
        TrajSpec spec;
        spec.step_count = 0;
        TempDir temp;
        RunSpec baseline = single_task_run("PASS", "run-base");
        baseline.trajectories = {make_trajectory(spec)};
        RunSpec candidate = baseline;
        candidate.manifest = make_manifest(1, "run-cand");
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(report.tasks[0].candidate.has_value() &&
                  report.tasks[0].candidate->step_count == 0,
              "zero steps snapshot");
        check(report.unchanged_count == 1, "unchanged");
    }, passed, failed);

    run_test("tool result status counts are captured", []() {
        TrajSpec spec;
        spec.tool_actions = 2;
        spec.tool_result_statuses = {"executed", "blocked"};
        TempDir temp;
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.trajectories = {make_trajectory(spec)};
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            candidate);
        const ComparisonReport report = compare_runs(base, cand);
        const auto& snapshot = *report.tasks[0].candidate;
        check(snapshot.tool_result_count == 2, "result count");
        check(snapshot.tool_result_status_counts.at("executed") == 1, "executed count");
        check(snapshot.tool_result_status_counts.at("blocked") == 1, "blocked count");
    }, passed, failed);

    // ---- E. Performance thresholds ----
    run_test("metric increase below threshold is not a regression", []() {
        const ComparisonReport report = perf_report(1000.0, 1050.0);
        const auto& metric = metric_by_name(report, "average_task_time_ms");
        check(metric.evaluated && !metric.regression, "within threshold");
        check(near(*metric.delta_percent, 5.0), "delta percent 5");
        check(near(*metric.delta, 50.0), "delta 50");
        check(comparison_exit_code(report) == 0, "exit 0");
    }, passed, failed);

    run_test("metric increase exactly at threshold is not a regression", []() {
        const ComparisonReport report = perf_report(1000.0, 1100.0);
        const auto& metric = metric_by_name(report, "average_task_time_ms");
        check(metric.evaluated && !metric.regression, "at threshold passes");
    }, passed, failed);

    run_test("metric increase above threshold is a regression", []() {
        const ComparisonReport report = perf_report(1000.0, 1200.0);
        const auto& metric = metric_by_name(report, "average_task_time_ms");
        check(metric.regression, "over threshold regresses");
        check(near(*metric.delta_percent, 20.0), "delta percent 20");
        check(comparison_exit_code(report) == 1, "exit 1");
    }, passed, failed);

    run_test("metric decrease is not a regression", []() {
        const ComparisonReport report = perf_report(1000.0, 500.0);
        const auto& metric = metric_by_name(report, "average_task_time_ms");
        check(metric.evaluated && !metric.regression, "decrease fine");
        check(near(*metric.delta_percent, -50.0), "delta percent -50");
    }, passed, failed);

    run_test("zero baseline with positive candidate is not evaluated", []() {
        const ComparisonReport report = perf_report(0.0, 100.0);
        const auto& metric = metric_by_name(report, "average_task_time_ms");
        check(!metric.evaluated && !metric.regression, "not evaluated");
        check(!metric.delta_percent.has_value(), "no percent");
        check(metric.note.find("baseline is 0") != std::string::npos, "note");
    }, passed, failed);

    run_test("zero baseline and candidate evaluate to zero percent", []() {
        const ComparisonReport report = perf_report(0.0, 0.0);
        const auto& metric = metric_by_name(report, "average_task_time_ms");
        check(metric.evaluated && near(*metric.delta_percent, 0.0), "0 percent");
    }, passed, failed);

    run_test("null metrics are never treated as zero", []() {
        const ComparisonReport report = perf_report(std::nullopt, 1200.0);
        const auto& metric = metric_by_name(report, "average_task_time_ms");
        check(!metric.evaluated && !metric.regression, "missing baseline not evaluated");
        check(!metric.baseline.has_value(), "baseline stays missing");
        check(!metric.delta.has_value(), "no delta");
    }, passed, failed);

    run_test("one metric missing does not block other metrics", []() {
        TempDir temp;
        RunSpec baseline = single_task_run("PASS", "run-base");
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.average_llm_latency_ms = std::nullopt;
        candidate.average_task_time_ms = 1300.0;
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!metric_by_name(report, "average_llm_latency_ms").evaluated, "llm missing");
        check(metric_by_name(report, "average_task_time_ms").regression,
              "task time still evaluated");
    }, passed, failed);

    run_test("zero threshold flags any increase", []() {
        ComparisonThresholds thresholds;
        thresholds.average_task_time_ms_percent = 0.0;
        const ComparisonReport report = perf_report(1000.0, 1001.0, thresholds);
        check(metric_by_name(report, "average_task_time_ms").regression,
              "any increase regresses at threshold 0");
    }, passed, failed);

    run_test("custom threshold is honored", []() {
        ComparisonThresholds thresholds;
        thresholds.average_task_time_ms_percent = 25.0;
        const ComparisonReport report = perf_report(1000.0, 1200.0, thresholds);
        check(!metric_by_name(report, "average_task_time_ms").regression,
              "20% within custom 25% threshold");
    }, passed, failed);

    run_test("invalid thresholds are rejected", []() {
        ComparisonThresholds negative;
        negative.total_tokens_percent = -1.0;
        bool thrown = false;
        try {
            validate_comparison_thresholds(negative);
        } catch (const ComparisonError&) {
            thrown = true;
        }
        check(thrown, "negative threshold rejected");

        ComparisonThresholds nan_thresholds;
        nan_thresholds.average_task_time_ms_percent =
            std::numeric_limits<double>::quiet_NaN();
        thrown = false;
        try {
            validate_comparison_thresholds(nan_thresholds);
        } catch (const ComparisonError&) {
            thrown = true;
        }
        check(thrown, "NaN threshold rejected");

        TempDir temp;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            single_task_run("PASS", "run-cand"));
        expect_comparison_error(base, cand, negative);
    }, passed, failed);

    run_test("all aggregate metrics are not evaluated when task counts differ", []() {
        TempDir temp;
        RunSpec baseline = single_task_run("PASS", "run-base");
        baseline.total_tokens = 1000;
        TrajSpec extra;
        extra.task_id = "task-b";
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.trajectories.push_back(make_trajectory(extra));
        candidate.manifest = make_manifest(2, "run-cand");
        candidate.total_tokens = 3000;
        candidate.average_task_time_ms = 2000.0;
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!report.task_sets_comparable, "different counts are not comparable");
        for (const auto& metric : report.performance) {
            check(!metric.evaluated && !metric.regression,
                  "metric not evaluated: " + metric.name);
            check(metric.note.find("not comparable") != std::string::npos,
                  "note explains: " + metric.name);
            check(metric.delta.has_value(), "reference delta still reported: " + metric.name);
        }
        check(near(*metric_by_name(report, "average_task_time_ms").delta_percent, 100.0),
              "reference delta percent is visible but not a verdict");
        check(any_contains(report.warnings, "Task-set comparability"), "warning recorded");
        check(comparison_exit_code(report) == 0,
              "non-comparable aggregates alone do not set exit 1");
    }, passed, failed);

    run_test("total_tokens regression is detected with equal task counts", []() {
        TempDir temp;
        RunSpec baseline = single_task_run("PASS", "run-base");
        baseline.total_tokens = 1000;
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.total_tokens = 1200;
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(metric_by_name(report, "total_tokens").regression, "tokens regression");
        check(comparison_exit_code(report) == 1, "exit 1");
    }, passed, failed);

    run_test("equal counts but different task ids are not comparable (A,B,C vs A,B,D)", []() {
        TempDir temp;
        const auto make_run = [](const std::string& run_id, const std::string& third,
                                 double avg_time) {
            RunSpec run;
            run.manifest = make_manifest(3, run_id);
            run.average_task_time_ms = avg_time;
            run.average_llm_latency_ms = 260.0;
            run.total_tokens = 9000;
            for (const std::string& id : {std::string("task-a"), std::string("task-b"), third}) {
                TrajSpec spec;
                spec.task_id = id;
                run.trajectories.push_back(make_trajectory(spec));
            }
            return run;
        };
        // Candidate aggregates are +30% (time), +30% (llm), +80% (tokens):
        // all would regress if the different task sets were compared.
        RunSpec baseline = make_run("run-base", "task-c", 1000.0);
        RunSpec candidate = make_run("run-cand", "task-d", 1300.0);
        candidate.total_tokens = 16200;
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!report.task_sets_comparable, "A,B,C vs A,B,D is not comparable");
        check(report.task_set_comparability_note.find("task sets differ") !=
                  std::string::npos,
              "note names the mismatch");
        check(report.task_set_comparability_note.find("task-d") != std::string::npos,
              "note lists added task");
        check(report.task_set_comparability_note.find("task-c") != std::string::npos,
              "note lists removed task");
        for (const auto& metric : report.performance) {
            check(!metric.evaluated && !metric.regression,
                  "metric must not be evaluated: " + metric.name);
            check(metric.baseline.has_value() && metric.candidate.has_value(),
                  "values still shown: " + metric.name);
            check(metric.delta_percent.has_value(),
                  "reference delta percent still shown: " + metric.name);
        }
        check(near(*metric_by_name(report, "average_task_time_ms").delta_percent, 30.0),
              "reference +30% visible");
        check(!report.has_regression, "no performance verdict across different task sets");
        check(comparison_exit_code(report) == 0, "exit 0 without comparable aggregates");
    }, passed, failed);

    run_test("task status regression is still detected when task sets differ", []() {
        TempDir temp;
        TrajSpec base_task;
        base_task.task_id = "task-a";
        TrajSpec cand_task = base_task;
        cand_task.status = "FAIL";
        TrajSpec removed;
        removed.task_id = "task-c";
        TrajSpec added;
        added.task_id = "task-d";
        RunSpec baseline;
        baseline.manifest = make_manifest(2, "run-base");
        baseline.trajectories = {make_trajectory(base_task), make_trajectory(removed)};
        RunSpec candidate;
        candidate.manifest = make_manifest(2, "run-cand");
        candidate.average_task_time_ms = 5000.0;
        candidate.trajectories = {make_trajectory(cand_task), make_trajectory(added)};
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(report.regression_count == 1 && report.pass_to_fail == 1,
              "common-task regression detected");
        check(report.has_regression, "task regression sets has_regression");
        check(comparison_exit_code(report) == 1, "exit 1 from task regression");
        check(!metric_by_name(report, "average_task_time_ms").regression,
              "aggregate verdict still suppressed");
    }, passed, failed);

    run_test("export failure gap prevents comparability even with equal loaded ids", []() {
        TempDir temp;
        // Baseline summary says 2 tasks but only task-a trajectory exists
        // (export failure). Candidate loaded just task-a. Loaded ids match,
        // yet the baseline's true task set is unknown.
        RunSpec baseline = single_task_run("PASS", "run-base");
        baseline.summary_override = json{{"total_tasks", 2},
                                         {"passed", 2},
                                         {"failed", 0},
                                         {"errors", 0},
                                         {"average_task_time_ms", 1000.0},
                                         {"average_llm_latency_ms", 200.0},
                                         {"total_tokens", 5000},
                                         {"export_failures", 1}};
        RunSpec candidate = single_task_run("PASS", "run-cand");
        candidate.average_task_time_ms = 2000.0;
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!report.task_sets_comparable, "incomplete load is not comparable");
        check(report.task_set_comparability_note.find("cannot be confirmed") !=
                  std::string::npos,
              "note explains unknown task set");
        check(report.task_set_comparability_note.find("export_failures=1") !=
                  std::string::npos,
              "note cites export failures");
        for (const auto& metric : report.performance) {
            check(!metric.evaluated && !metric.regression,
                  "metric not evaluated: " + metric.name);
        }
        check(comparison_exit_code(report) == 0, "no verdict from unknown task set");
    }, passed, failed);

    run_test("equal counts but baseline export failure blocks comparability", []() {
        TempDir temp;
        RunSpec baseline = two_task_run("run-base", 1000.0, 1);
        RunSpec candidate = two_task_run("run-cand", 2000.0, 0);
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!report.task_sets_comparable, "export failure blocks comparability");
        check(report.task_set_comparability_note.find("cannot be confirmed") !=
                  std::string::npos,
              "note explains unconfirmable task set");
        check(report.task_set_comparability_note.find("baseline") != std::string::npos,
              "note identifies baseline");
        check(report.task_set_comparability_note.find("export_failures=1") !=
                  std::string::npos,
              "note includes baseline failure count");
        check(report.task_set_comparability_note.find("candidate") == std::string::npos,
              "candidate not blamed");
        for (const auto& metric : report.performance) {
            check(!metric.evaluated && !metric.regression,
                  "metric not evaluated: " + metric.name);
            check(metric.delta.has_value() && metric.delta_percent.has_value(),
                  "reference delta retained: " + metric.name);
        }
        check(near(*metric_by_name(report, "average_task_time_ms").delta_percent, 100.0),
              "reference +100% visible but not a verdict");
        check(comparison_exit_code(report) == 0, "no performance verdict");
        const json reparsed = json::parse(comparison_report_to_json(report).dump());
        check(reparsed["task_set_comparability"].value("comparable", true) == false,
              "json comparable=false");
        check(reparsed["task_set_comparability"]
                  .value("note", std::string())
                  .find("export_failures=1") != std::string::npos,
              "json note cites export failure");
        const std::string text = comparison_report_to_text(report);
        check(text.find("NOT COMPARABLE") != std::string::npos, "text flags comparability");
        check(text.find("export_failures=1") != std::string::npos, "text cites count");
    }, passed, failed);

    run_test("equal counts but candidate export failure blocks comparability", []() {
        TempDir temp;
        RunSpec baseline = two_task_run("run-base", 1000.0, 0);
        RunSpec candidate = two_task_run("run-cand", 2000.0, 2);
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!report.task_sets_comparable, "candidate export failure blocks");
        check(report.task_set_comparability_note.find("candidate") != std::string::npos,
              "note identifies candidate");
        check(report.task_set_comparability_note.find("export_failures=2") !=
                  std::string::npos,
              "note includes candidate failure count");
        check(report.task_set_comparability_note.find("baseline") == std::string::npos ||
                  report.task_set_comparability_note.find("baseline is") ==
                      std::string::npos,
              "baseline not blamed");
        for (const auto& metric : report.performance) {
            check(!metric.evaluated && !metric.regression,
                  "metric not evaluated: " + metric.name);
        }
    }, passed, failed);

    run_test("export failures on both runs are both reported", []() {
        TempDir temp;
        RunSpec baseline = two_task_run("run-base", 1000.0, 1);
        RunSpec candidate = two_task_run("run-cand", 1000.0, 3);
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!report.task_sets_comparable, "both export failures block");
        check(report.task_set_comparability_note.find("baseline") != std::string::npos &&
                  report.task_set_comparability_note.find("export_failures=1") !=
                      std::string::npos,
              "baseline fragment present");
        check(report.task_set_comparability_note.find("candidate") != std::string::npos &&
                  report.task_set_comparability_note.find("export_failures=3") !=
                      std::string::npos,
              "candidate fragment present");
        for (const auto& metric : report.performance) {
            check(!metric.evaluated, "metric not evaluated: " + metric.name);
        }
    }, passed, failed);

    run_test("task regression still detected when export failure blocks comparability", []() {
        TempDir temp;
        RunSpec baseline = two_task_run("run-base", 1000.0, 1);
        RunSpec candidate = two_task_run("run-cand", 1000.0, 0, true, "FAIL");
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(!report.task_sets_comparable, "non-comparable despite status detection");
        check(report.pass_to_fail == 1 && report.regression_count == 1,
              "loaded task regression detected");
        check(report.has_regression, "has_regression set by task status");
        check(comparison_exit_code(report) == 1, "exit 1 from task regression");
    }, passed, failed);

    run_test("absent export_failures field stays comparable; invalid value errors", []() {
        TempDir temp;
        RunSpec baseline = two_task_run("run-base", 1000.0, 0, false);
        RunSpec candidate = two_task_run("run-cand", 1050.0, 0, false);
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        check(report.task_sets_comparable,
              "missing export_failures field treated as 0 (backward compatible)");
        check(metric_by_name(report, "average_task_time_ms").evaluated,
              "metrics evaluated without export_failures field");
    }, passed, failed);

    run_test("invalid export_failures value is a load error", []() {
        TempDir temp;
        RunSpec baseline = two_task_run("run-base", 1000.0, -1);
        RunSpec candidate = two_task_run("run-cand", 1000.0, 0);
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        expect_comparison_error(base, cand);
    }, passed, failed);

    run_test("reports expose task-set comparability in JSON and text", []() {
        TempDir temp;
        RunSpec baseline = single_task_run("PASS", "run-base");
        TrajSpec extra;
        extra.task_id = "task-b";
        baseline.trajectories.push_back(make_trajectory(extra));
        baseline.manifest = make_manifest(2, "run-base");
        RunSpec candidate = single_task_run("PASS", "run-cand");
        TrajSpec other;
        other.task_id = "task-z";
        candidate.trajectories.push_back(make_trajectory(other));
        candidate.manifest = make_manifest(2, "run-cand");
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const ComparisonReport report = compare_runs(base, cand);
        const json reparsed = json::parse(comparison_report_to_json(report).dump());
        check(reparsed.value("schema_version", 0) == 1, "schema stays version 1");
        const json comparability = reparsed.value("task_set_comparability", json(nullptr));
        check(comparability.is_object(), "comparability object present");
        check(comparability.value("comparable", true) == false, "comparable=false");
        check(comparability.value("note", std::string()).find("task sets differ") !=
                  std::string::npos,
              "json note");
        check(comparability["baseline_task_ids"].size() == 2, "baseline ids listed");
        check(comparability["candidate_task_ids"].size() == 2, "candidate ids listed");
        const std::string text = comparison_report_to_text(report);
        check(text.find("Task set comparability: NOT COMPARABLE") != std::string::npos,
              "text comparability line");
        check(text.find("not evaluated") != std::string::npos, "text metric note");
    }, passed, failed);

    // ---- F. Report output ----
    run_test("JSON report is parseable and carries schema_version", []() {
        const ComparisonReport report = compare_single("PASS", "FAIL");
        const json reparsed = json::parse(comparison_report_to_json(report).dump());
        check(reparsed.value("schema_version", 0) == 1, "schema_version 1");
        check(reparsed.value("overall_result", std::string()) == "regression", "overall");
        check(reparsed["baseline"].value("run_id", std::string()) == "run-base", "baseline id");
        check(reparsed["tasks"].size() == 1, "one task entry");
        check(reparsed["tasks"][0].value("category", std::string()) == "regression",
              "task category");
        check(reparsed["performance"].size() == 3, "three metrics");
        check(reparsed.contains("manifest_differences"), "manifest diffs present");
        check(reparsed.contains("thresholds"), "thresholds present");
    }, passed, failed);

    run_test("text report summarizes regression and performance", []() {
        TempDir temp;
        RunSpec baseline = single_task_run("PASS", "run-base");
        RunSpec candidate = single_task_run("FAIL", "run-cand");
        candidate.average_task_time_ms = 1200.0;
        const auto [base, cand] = make_pair(temp.path, baseline, candidate);
        const std::string text = comparison_report_to_text(compare_runs(base, cand));
        check(text.find("REGRESSION") != std::string::npos, "overall regression line");
        check(text.find("task-a") != std::string::npos, "task listed");
        check(text.find("average_task_time_ms") != std::string::npos, "metric listed");
        check(text.find("PASS->FAIL=1") != std::string::npos, "transition listed");
    }, passed, failed);

    run_test("JSON output file is written once and never overwritten", []() {
        TempDir temp;
        const auto [base, cand] = make_pair(temp.path, single_task_run("PASS", "run-base"),
                                            single_task_run("PASS", "run-cand"));
        const ComparisonReport report = compare_runs(base, cand);
        const auto output_path = temp.path / "report.json";
        write_comparison_report_json(report, output_path);
        const std::string first = read_file_text(output_path);
        const json parsed = json::parse(first);
        check(parsed.value("schema_version", 0) == 1, "written report parses");

        bool thrown = false;
        try {
            write_comparison_report_json(report, output_path);
        } catch (const ComparisonError&) {
            thrown = true;
        }
        check(thrown, "second write must be refused");
        const std::string second = read_file_text(output_path);
        check(first == second, "existing file untouched");
    }, passed, failed);

    run_test("JSON output to invalid path is an error", []() {
        TempDir temp;
        const ComparisonReport report = compare_single("PASS", "PASS");
        const auto blocker = temp.path / "blocker";
        write_text(blocker, "not a directory");
        bool thrown = false;
        try {
            write_comparison_report_json(report, blocker / "report.json");
        } catch (const ComparisonError&) {
            thrown = true;
        }
        check(thrown, "invalid output path rejected");
    }, passed, failed);

    run_test("JSON output creates missing parent directories", []() {
        TempDir temp;
        const ComparisonReport report = compare_single("PASS", "PASS");
        const auto nested = temp.path / "deep" / "dirs" / "report.json";
        write_comparison_report_json(report, nested);
        const json parsed = json::parse(read_file_text(nested));
        check(parsed.value("schema_version", 0) == 1, "nested report written and parseable");
    }, passed, failed);

    run_test("concurrent writers: exactly one exclusive creation succeeds", []() {
        TempDir temp;
        const ComparisonReport report = compare_single("PASS", "PASS");
        const auto output_path = temp.path / "raced.json";
        constexpr int kWriters = 8;
        std::atomic<int> successes{0};
        std::atomic<int> exists_errors{0};
        std::atomic<int> other_errors{0};
        std::atomic<bool> go{false};
        std::vector<std::thread> writers;
        writers.reserve(kWriters);
        for (int i = 0; i < kWriters; ++i) {
            writers.emplace_back([&]() {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                try {
                    write_comparison_report_json(report, output_path);
                    successes.fetch_add(1);
                } catch (const ComparisonError& error) {
                    if (std::string(error.what()).find("already exists") !=
                        std::string::npos) {
                        exists_errors.fetch_add(1);
                    } else {
                        other_errors.fetch_add(1);
                    }
                } catch (...) {
                    other_errors.fetch_add(1);
                }
            });
        }
        go.store(true, std::memory_order_release);
        for (auto& writer : writers) {
            writer.join();
        }
        check(successes.load() == 1, "exactly one writer must succeed");
        check(exists_errors.load() == kWriters - 1,
              "all losers must see the already-exists error");
        check(other_errors.load() == 0, "no unexpected errors");
        const std::string winner_content = read_file_text(output_path);
        const json parsed = json::parse(winner_content);
        check(parsed.value("schema_version", 0) == 1, "winner file is complete valid JSON");
        check(winner_content ==
                  comparison_report_to_json(report).dump(
                      2, ' ', false, json::error_handler_t::replace),
              "winner file content is exactly the serialized report");
        // A later write attempt must fail and leave the winner's bytes intact.
        bool thrown = false;
        try {
            write_comparison_report_json(report, output_path);
        } catch (const ComparisonError&) {
            thrown = true;
        }
        check(thrown, "post-race write refused");
        check(read_file_text(output_path) == winner_content,
              "winner content unchanged after refused writes");
    }, passed, failed);

    run_test("report contains no trajectory assistant text", []() {
        const ComparisonReport report = compare_single("PASS", "FAIL");
        const std::string text = comparison_report_to_text(report);
        check(text.find("\"assistant_text\"") == std::string::npos, "no raw trajectory dump");
        const std::string dumped = comparison_report_to_json(report).dump();
        check(dumped.find("assistant_text") == std::string::npos, "json has no assistant text");
    }, passed, failed);

    std::cout << (failed == 0 ? "ALL TESTS PASSED" : "SOME TESTS FAILED") << " (" << passed
              << " passed, " << failed << " failed)\n";
    return failed == 0 ? 0 : 1;
}
