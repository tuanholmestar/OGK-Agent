#include <ogk/harness/comparison.hpp>

#include <ogk/harness/task_definition.hpp>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ogk::harness {
namespace {

using Json = nlohmann::json;
using ErrorKind = ComparisonError::Kind;

[[noreturn]] void fail(ErrorKind kind, const std::string& message) {
    throw ComparisonError(kind, message);
}

std::string status_label(std::optional<EvaluationStatus> status) {
    if (!status.has_value()) {
        return "<absent>";
    }
    return to_string(*status);
}

std::string status_label_or_error(const TrajectorySnapshot& snapshot) {
    return snapshot.has_evaluation ? to_string(*snapshot.evaluation_status)
                                   : std::string("ERROR");
}

int status_rank(EvaluationStatus status) {
    switch (status) {
        case EvaluationStatus::Pass:
            return 0;
        case EvaluationStatus::Fail:
            return 1;
        case EvaluationStatus::Error:
            return 2;
        case EvaluationStatus::Blocked:
            return 3;
    }
    return 2;
}

EvaluationStatus effective_status(const TrajectorySnapshot& snapshot) {
    return snapshot.has_evaluation ? *snapshot.evaluation_status
                                   : EvaluationStatus::Error;
}

std::string truncate(const std::string& value, std::size_t limit) {
    if (value.size() <= limit) {
        return value;
    }
    return value.substr(0, limit) + "...";
}

std::string json_brief(const Json& value) {
    return truncate(value.dump(-1, ' ', false, Json::error_handler_t::replace), 120);
}

std::string opt_string(const std::optional<std::string>& value) {
    return value.has_value() ? *value : std::string("<null>");
}

std::string opt_ll(const std::optional<long long>& value) {
    return value.has_value() ? std::to_string(*value) : std::string("<missing>");
}

std::string format_percent(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << value << '%';
    return out.str();
}

std::string delta_suffix(const std::optional<long long>& baseline,
                         const std::optional<long long>& candidate) {
    if (!baseline.has_value() || !candidate.has_value() || *baseline == 0) {
        return {};
    }
    const double pct =
        (static_cast<double>(*candidate) - static_cast<double>(*baseline)) /
        static_cast<double>(*baseline) * 100.0;
    std::ostringstream out;
    out << " (" << (pct >= 0 ? "+" : "") << format_percent(pct) << ')';
    return out.str();
}

Json read_json_file(const std::filesystem::path& path, const std::string& what) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        fail(ErrorKind::InputError, "Cannot open " + what + " '" + path.string() + "'");
    }
    std::string content((std::istreambuf_iterator<char>(input)),
                        std::istreambuf_iterator<char>());
    if (input.bad()) {
        fail(ErrorKind::IoError, "Cannot read " + what + " '" + path.string() + "'");
    }
    try {
        return Json::parse(content);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& error) {
        fail(ErrorKind::InputError,
             "Malformed JSON in " + what + " '" + path.string() + "': " + error.what());
    }
}

const Json& require_field(const Json& object, const char* field, const std::string& ctx) {
    const auto it = object.find(field);
    if (it == object.end()) {
        fail(ErrorKind::ValidationError, ctx + " is missing required field '" + field + "'");
    }
    return *it;
}

void require_object(const Json& value, const std::string& ctx) {
    if (!value.is_object()) {
        fail(ErrorKind::ValidationError, ctx + " must be a JSON object");
    }
}

std::string require_string(const Json& value, const std::string& ctx) {
    if (!value.is_string()) {
        fail(ErrorKind::ValidationError, ctx + " must be a string");
    }
    return value.get<std::string>();
}

bool is_nonnegative_integer(const Json& value) {
    if (value.is_number_unsigned()) {
        return value.get<std::uint64_t>() <=
               static_cast<std::uint64_t>(std::numeric_limits<long long>::max());
    }
    return value.is_number_integer() && value.get<long long>() >= 0;
}

std::size_t require_nonnegative_count(const Json& value, const std::string& ctx) {
    if (!is_nonnegative_integer(value)) {
        fail(ErrorKind::ValidationError, ctx + " must be a non-negative integer");
    }
    return static_cast<std::size_t>(value.get<long long>());
}

int require_schema_version(const Json& object, const std::string& ctx) {
    const Json& version = require_field(object, "schema_version", ctx);
    if (!version.is_number_integer() && !version.is_number_unsigned()) {
        fail(ErrorKind::ValidationError, ctx + " 'schema_version' must be an integer");
    }
    const long long parsed = version.get<long long>();
    if (parsed != 1) {
        fail(ErrorKind::ValidationError,
             ctx + " has unsupported schema_version " + std::to_string(parsed) +
                 " (supported: 1)");
    }
    return 1;
}

std::optional<double> optional_metric(const Json& object, const char* field,
                                      const std::string& ctx) {
    const Json& value = require_field(object, field, ctx);
    if (value.is_null()) {
        return std::nullopt;
    }
    if (!value.is_number()) {
        fail(ErrorKind::ValidationError,
             ctx + " '" + field + "' must be a number or null");
    }
    const double parsed = value.get<double>();
    if (!std::isfinite(parsed) || parsed < 0.0) {
        fail(ErrorKind::ValidationError,
             ctx + " '" + field + "' must be a finite, non-negative number");
    }
    return parsed;
}

std::optional<long long> optional_count_metric(const Json& object, const char* field,
                                               const std::string& ctx) {
    const Json& value = require_field(object, field, ctx);
    if (value.is_null()) {
        return std::nullopt;
    }
    if (!is_nonnegative_integer(value)) {
        fail(ErrorKind::ValidationError,
             ctx + " '" + field + "' must be a non-negative integer or null");
    }
    return value.get<long long>();
}

std::optional<long long> trajectory_number(const Json& object, const char* field,
                                           const std::string& ctx,
                                           std::vector<std::string>& missing) {
    const auto it = object.find(field);
    if (it == object.end()) {
        missing.emplace_back(field);
        return std::nullopt;
    }
    const Json& value = *it;
    if (value.is_null()) {
        return std::nullopt;
    }
    if (value.is_number_unsigned()) {
        const auto parsed = value.get<std::uint64_t>();
        if (parsed > static_cast<std::uint64_t>(std::numeric_limits<long long>::max())) {
            fail(ErrorKind::ValidationError, ctx + " '" + field + "' is out of range");
        }
        return static_cast<long long>(parsed);
    }
    if (value.is_number_integer()) {
        const long long parsed = value.get<long long>();
        if (parsed < 0) {
            fail(ErrorKind::ValidationError,
                 ctx + " '" + field + "' must not be negative");
        }
        return parsed;
    }
    if (value.is_number_float()) {
        const double parsed = value.get<double>();
        if (!std::isfinite(parsed) || parsed < 0.0 ||
            std::floor(parsed) != parsed ||
            parsed > static_cast<double>(std::numeric_limits<long long>::max())) {
            fail(ErrorKind::ValidationError,
                 ctx + " '" + field + "' must be a non-negative integer");
        }
        return static_cast<long long>(parsed);
    }
    fail(ErrorKind::ValidationError, ctx + " '" + field + "' must be a number or null");
}

struct LoadedRun {
    std::filesystem::path directory;
    Json manifest;
    std::size_t summary_total_tasks = 0;
    std::size_t summary_passed = 0;
    std::size_t summary_failed = 0;
    std::size_t summary_errors = 0;
    std::optional<double> average_task_time_ms;
    std::optional<double> average_llm_latency_ms;
    std::optional<long long> total_tokens;
    std::size_t export_failures = 0;
    std::map<std::string, TrajectorySnapshot> trajectories;
    std::vector<std::string> warnings;
};

void validate_manifest(const Json& manifest, const std::string& ctx) {
    require_object(manifest, ctx);
    (void)require_schema_version(manifest, ctx);
    if (require_string(require_field(manifest, "run_id", ctx), ctx + " 'run_id'").empty()) {
        fail(ErrorKind::ValidationError, ctx + " 'run_id' must not be empty");
    }
    (void)require_string(require_field(manifest, "started_at", ctx), ctx + " 'started_at'");

    const Json& dataset = require_field(manifest, "dataset", ctx);
    if (!dataset.is_null()) {
        require_object(dataset, ctx + " 'dataset'");
        (void)require_string(require_field(dataset, "dataset_id", ctx + " 'dataset'"),
                             ctx + " 'dataset.dataset_id'");
        (void)require_string(require_field(dataset, "version", ctx + " 'dataset'"),
                             ctx + " 'dataset.version'");
        (void)require_nonnegative_count(require_field(dataset, "task_count", ctx + " 'dataset'"),
                                        ctx + " 'dataset.task_count'");
        (void)require_string(require_field(dataset, "tasks_hash", ctx + " 'dataset'"),
                             ctx + " 'dataset.tasks_hash'");
    }

    const Json& model = require_field(manifest, "model", ctx);
    require_object(model, ctx + " 'model'");
    (void)require_string(require_field(model, "configured", ctx + " 'model'"),
                         ctx + " 'model.configured'");

    require_object(require_field(manifest, "agent_config", ctx), ctx + " 'agent_config'");

    const Json& tools = require_field(manifest, "tools", ctx);
    require_object(tools, ctx + " 'tools'");
    const Json allowlist = require_field(tools, "allowlist", ctx + " 'tools'");
    if (!allowlist.is_array()) {
        fail(ErrorKind::ValidationError, ctx + " 'tools.allowlist' must be an array");
    }
    for (const auto& tool : allowlist) {
        (void)require_string(tool, ctx + " 'tools.allowlist' entry");
    }

    const Json& skills = require_field(manifest, "skills", ctx);
    require_object(skills, ctx + " 'skills'");
    (void)require_nonnegative_count(require_field(skills, "count", ctx + " 'skills'"),
                                    ctx + " 'skills.count'");
    (void)require_string(require_field(skills, "fingerprint", ctx + " 'skills'"),
                         ctx + " 'skills.fingerprint'");

    const Json& git_commit = require_field(manifest, "git_commit", ctx);
    if (!git_commit.is_null()) {
        (void)require_string(git_commit, ctx + " 'git_commit'");
    }

    const Json& platform = require_field(manifest, "platform", ctx);
    require_object(platform, ctx + " 'platform'");
    (void)require_string(require_field(platform, "os", ctx + " 'platform'"),
                         ctx + " 'platform.os'");
    (void)require_string(require_field(platform, "arch", ctx + " 'platform'"),
                         ctx + " 'platform.arch'");
}

EvaluationStatus parse_evaluation_status(const std::string& text, const std::string& ctx) {
    if (text == "PASS") {
        return EvaluationStatus::Pass;
    }
    if (text == "FAIL") {
        return EvaluationStatus::Fail;
    }
    if (text == "ERROR") {
        return EvaluationStatus::Error;
    }
    fail(ErrorKind::ValidationError,
         ctx + " has unsupported evaluation status '" + text + "' (expected PASS, FAIL or ERROR)");
}

TrajectorySnapshot parse_trajectory(const Json& value, const std::filesystem::path& path,
                                    std::vector<std::string>& warnings) {
    const std::string ctx = "Trajectory file '" + path.filename().string() + "'";
    require_object(value, ctx);
    (void)require_schema_version(value, ctx);

    TrajectorySnapshot snapshot;
    snapshot.task_id = require_string(require_field(value, "task_id", ctx), ctx + " 'task_id'");
    if (!is_valid_workspace_id(snapshot.task_id)) {
        fail(ErrorKind::ValidationError,
             ctx + " has invalid task_id '" + snapshot.task_id + "'");
    }
    const std::string expected_name = "trajectory_" + snapshot.task_id + ".json";
    if (path.filename().string() != expected_name) {
        warnings.push_back("Trajectory file '" + path.filename().string() +
                           "' contains task_id '" + snapshot.task_id +
                           "'; the task_id is used for matching");
    }

    const auto model_it = value.find("model");
    if (model_it == value.end()) {
        snapshot.missing_fields.emplace_back("model");
    } else {
        snapshot.model = require_string(*model_it, ctx + " 'model'");
    }

    const auto success_it = value.find("success");
    if (success_it == value.end()) {
        snapshot.missing_fields.emplace_back("success");
    } else if (!success_it->is_boolean()) {
        fail(ErrorKind::ValidationError, ctx + " 'success' must be a boolean");
    } else {
        snapshot.success = success_it->get<bool>();
    }

    const auto reason_it = value.find("termination_reason");
    if (reason_it == value.end()) {
        snapshot.missing_fields.emplace_back("termination_reason");
    } else if (!reason_it->is_null()) {
        snapshot.termination_reason =
            require_string(*reason_it, ctx + " 'termination_reason'");
    }

    snapshot.total_tokens = trajectory_number(value, "total_tokens", ctx, snapshot.missing_fields);
    snapshot.total_time_ms =
        trajectory_number(value, "total_time_ms", ctx, snapshot.missing_fields);

    const auto error_it = value.find("error");
    if (error_it == value.end()) {
        snapshot.missing_fields.emplace_back("error");
    } else if (!error_it->is_null()) {
        snapshot.has_error = !require_string(*error_it, ctx + " 'error'").empty();
    }

    const auto steps_it = value.find("steps");
    if (steps_it == value.end()) {
        snapshot.missing_fields.emplace_back("steps");
    } else {
        if (!steps_it->is_array()) {
            fail(ErrorKind::ValidationError, ctx + " 'steps' must be an array");
        }
        snapshot.step_count = steps_it->size();
        for (const auto& step : *steps_it) {
            require_object(step, ctx + " step");
            const auto actions_it = step.find("actions");
            if (actions_it != step.end()) {
                if (!actions_it->is_array()) {
                    fail(ErrorKind::ValidationError, ctx + " step 'actions' must be an array");
                }
                snapshot.tool_action_count += actions_it->size();
            }
            const auto results_it = step.find("tool_results");
            if (results_it != step.end()) {
                if (!results_it->is_array()) {
                    fail(ErrorKind::ValidationError,
                         ctx + " step 'tool_results' must be an array");
                }
                snapshot.tool_result_count += results_it->size();
                for (const auto& result : *results_it) {
                    require_object(result, ctx + " tool result");
                    const auto status_it = result.find("status");
                    const std::string label =
                        (status_it != result.end() && status_it->is_string())
                            ? status_it->get<std::string>()
                            : std::string("unknown");
                    ++snapshot.tool_result_status_counts[label];
                }
            }
        }
    }

    const auto eval_it = value.find("evaluation");
    if (eval_it == value.end()) {
        snapshot.missing_fields.emplace_back("evaluation");
    } else if (!eval_it->is_null()) {
        require_object(*eval_it, ctx + " 'evaluation'");
        snapshot.evaluation_status = parse_evaluation_status(
            require_string(require_field(*eval_it, "status", ctx + " 'evaluation'"),
                           ctx + " 'evaluation.status'"),
            ctx);
        snapshot.has_evaluation = true;
        const auto message_it = eval_it->find("message");
        if (message_it != eval_it->end()) {
            snapshot.evaluation_message =
                require_string(*message_it, ctx + " 'evaluation.message'");
        }
    }
    return snapshot;
}

LoadedRun load_run(const std::filesystem::path& directory, const std::string& label) {
    const std::string ctx = label + " run '" + directory.string() + "'";
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) {
        fail(ErrorKind::InputError, "Run directory does not exist or is not a directory: '" +
                                        directory.string() + "' (" + label + " run)");
    }

    LoadedRun run;
    run.directory = directory;

    const std::filesystem::path manifest_path = directory / "run_manifest.json";
    if (!std::filesystem::is_regular_file(manifest_path, ec)) {
        fail(ErrorKind::InputError, ctx + " is missing 'run_manifest.json'");
    }
    run.manifest = read_json_file(manifest_path, label + " manifest");
    validate_manifest(run.manifest, label + " manifest '" + manifest_path.string() + "'");

    const std::filesystem::path summary_path = directory / "batch_summary.json";
    if (!std::filesystem::is_regular_file(summary_path, ec)) {
        fail(ErrorKind::InputError, ctx + " is missing 'batch_summary.json'");
    }
    const Json summary = read_json_file(summary_path, label + " batch summary");
    const std::string summary_ctx = label + " batch summary '" + summary_path.string() + "'";
    require_object(summary, summary_ctx);
    run.summary_total_tasks = require_nonnegative_count(
        require_field(summary, "total_tasks", summary_ctx), summary_ctx + " 'total_tasks'");
    run.summary_passed = require_nonnegative_count(
        require_field(summary, "passed", summary_ctx), summary_ctx + " 'passed'");
    run.summary_failed = require_nonnegative_count(
        require_field(summary, "failed", summary_ctx), summary_ctx + " 'failed'");
    run.summary_errors = require_nonnegative_count(
        require_field(summary, "errors", summary_ctx), summary_ctx + " 'errors'");
    run.average_task_time_ms = optional_metric(summary, "average_task_time_ms", summary_ctx);
    run.average_llm_latency_ms = optional_metric(summary, "average_llm_latency_ms", summary_ctx);
    run.total_tokens = optional_count_metric(summary, "total_tokens", summary_ctx);
    const auto export_it = summary.find("export_failures");
    if (export_it != summary.end()) {
        run.export_failures = require_nonnegative_count(*export_it, summary_ctx + " 'export_failures'");
    }

    std::vector<std::filesystem::path> trajectory_files;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (ec) {
            break;
        }
        std::error_code entry_ec;
        if (!entry.is_regular_file(entry_ec)) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (name.starts_with("trajectory_") && name.ends_with(".json")) {
            trajectory_files.push_back(entry.path());
        }
    }
    if (ec) {
        fail(ErrorKind::IoError, "Cannot list " + ctx + ": " + ec.message());
    }
    std::sort(trajectory_files.begin(), trajectory_files.end());

    for (const auto& file : trajectory_files) {
        TrajectorySnapshot snapshot =
            parse_trajectory(read_json_file(file, label + " trajectory"), file, run.warnings);
        const std::string task_id = snapshot.task_id;
        if (!run.trajectories.emplace(task_id, std::move(snapshot)).second) {
            fail(ErrorKind::ValidationError,
                 ctx + " contains duplicate trajectories for task_id '" + task_id + "'");
        }
    }

    if (run.trajectories.size() != run.summary_total_tasks) {
        const std::string message =
            label + " run summary reports " + std::to_string(run.summary_total_tasks) +
            " task(s) but " + std::to_string(run.trajectories.size()) +
            " trajectory file(s) were found";
        if (run.export_failures == 0) {
            fail(ErrorKind::InputError, message);
        }
        run.warnings.push_back(message + " (export_failures=" +
                               std::to_string(run.export_failures) + ")");
    }
    if (run.summary_passed + run.summary_failed + run.summary_errors !=
        run.summary_total_tasks) {
        run.warnings.push_back(
            label + " batch summary counts do not add up to total_tasks");
    }
    return run;
}

Json manifest_field(const Json& manifest, const std::string& field) {
    if (field == "schema_version" || field == "run_id" || field == "started_at" ||
        field == "git_commit") {
        return manifest.value(field, Json(nullptr));
    }
    if (field == "agent_config") {
        return manifest.value("agent_config", Json(nullptr));
    }
    if (field.starts_with("dataset.")) {
        const Json dataset = manifest.value("dataset", Json(nullptr));
        if (dataset.is_null()) {
            return Json(nullptr);
        }
        return dataset.value(field.substr(std::string("dataset.").size()), Json(nullptr));
    }
    if (field.starts_with("model.")) {
        return manifest["model"].value(field.substr(std::string("model.").size()),
                                       Json(nullptr));
    }
    if (field.starts_with("tools.")) {
        return manifest["tools"].value(field.substr(std::string("tools.").size()),
                                       Json(nullptr));
    }
    if (field.starts_with("skills.")) {
        return manifest["skills"].value(field.substr(std::string("skills.").size()),
                                        Json(nullptr));
    }
    if (field.starts_with("platform.")) {
        return manifest["platform"].value(field.substr(std::string("platform.").size()),
                                          Json(nullptr));
    }
    return Json(nullptr);
}

std::vector<std::string> task_changes(const TrajectorySnapshot& base,
                                      const TrajectorySnapshot& cand) {
    std::vector<std::string> changes;
    if (base.has_evaluation != cand.has_evaluation ||
        (base.has_evaluation && cand.has_evaluation &&
         *base.evaluation_status != *cand.evaluation_status)) {
        changes.push_back("evaluation_status: " + status_label_or_error(base) + " -> " +
                          status_label_or_error(cand));
    }
    if (!base.has_evaluation) {
        changes.push_back("baseline evaluation missing; treated as ERROR");
    }
    if (!cand.has_evaluation) {
        changes.push_back("candidate evaluation missing; treated as ERROR");
    }
    if (base.model != cand.model) {
        changes.push_back("model: " + base.model + " -> " + cand.model);
    }
    if (base.success != cand.success) {
        changes.push_back(std::string("success: ") + (base.success ? "true" : "false") +
                          " -> " + (cand.success ? "true" : "false"));
    }
    if (base.termination_reason != cand.termination_reason) {
        changes.push_back("termination_reason: " + opt_string(base.termination_reason) +
                          " -> " + opt_string(cand.termination_reason));
    }
    if (base.total_time_ms != cand.total_time_ms) {
        changes.push_back("total_time_ms: " + opt_ll(base.total_time_ms) + " -> " +
                          opt_ll(cand.total_time_ms) +
                          delta_suffix(base.total_time_ms, cand.total_time_ms));
    }
    if (base.total_tokens != cand.total_tokens) {
        changes.push_back("total_tokens: " + opt_ll(base.total_tokens) + " -> " +
                          opt_ll(cand.total_tokens) +
                          delta_suffix(base.total_tokens, cand.total_tokens));
    }
    if (base.step_count != cand.step_count) {
        changes.push_back("steps: " + std::to_string(base.step_count) + " -> " +
                          std::to_string(cand.step_count));
    }
    if (base.tool_action_count != cand.tool_action_count) {
        changes.push_back("tool_actions: " + std::to_string(base.tool_action_count) +
                          " -> " + std::to_string(cand.tool_action_count));
    }
    if (base.tool_result_count != cand.tool_result_count) {
        changes.push_back("tool_results: " + std::to_string(base.tool_result_count) +
                          " -> " + std::to_string(cand.tool_result_count));
    }
    if (base.tool_result_status_counts != cand.tool_result_status_counts) {
        changes.push_back("tool_result_statuses changed");
    }
    if (base.has_error != cand.has_error) {
        changes.push_back(cand.has_error ? "error: present in candidate only"
                                         : "error: present in baseline only");
    }
    if (base.has_evaluation && cand.has_evaluation &&
        base.evaluation_message != cand.evaluation_message) {
        changes.push_back("evaluation_message changed");
    }
    return changes;
}

MetricComparison build_metric(const std::string& name, std::optional<double> baseline,
                              std::optional<double> candidate, double threshold_percent,
                              const std::string& not_comparable_reason) {
    MetricComparison metric;
    metric.name = name;
    metric.baseline = baseline;
    metric.candidate = candidate;
    metric.threshold_percent = threshold_percent;

    if (!baseline.has_value() || !candidate.has_value()) {
        metric.note = !baseline.has_value() && !candidate.has_value()
                          ? "missing in both runs; not evaluated"
                          : (!baseline.has_value() ? "missing in baseline; not evaluated"
                                                   : "missing in candidate; not evaluated");
        return metric;
    }
    // Delta values are always reported when computable, even when the
    // metric is not comparable across runs; they are reference-only then
    // and must not be read as a regression verdict.
    metric.delta = *candidate - *baseline;
    if (*baseline == 0.0) {
        if (*candidate == 0.0) {
            metric.delta_percent = 0.0;
        }
        if (!not_comparable_reason.empty()) {
            metric.note = not_comparable_reason;
        } else if (*candidate == 0.0) {
            metric.evaluated = true;
            metric.note = "both values are 0";
        } else {
            metric.note = "baseline is 0; percent change undefined, not evaluated";
        }
        return metric;
    }
    metric.delta_percent = (*candidate - *baseline) / *baseline * 100.0;
    if (!not_comparable_reason.empty()) {
        metric.note = not_comparable_reason;
        return metric;
    }
    metric.evaluated = true;
    metric.regression = *metric.delta_percent > threshold_percent;
    if (metric.regression) {
        metric.note = "increase exceeds threshold";
    } else if (*metric.delta_percent <= 0.0) {
        metric.note = "no increase";
    } else {
        metric.note = "increase within threshold";
    }
    return metric;
}

Json opt_double_json(const std::optional<double>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

Json opt_ll_json(const std::optional<long long>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

Json opt_string_json(const std::optional<std::string>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

Json opt_status_json(const std::optional<EvaluationStatus>& value, bool has_evaluation) {
    if (!has_evaluation || !value.has_value()) {
        return Json(nullptr);
    }
    return Json(to_string(*value));
}

Json snapshot_to_json(const TrajectorySnapshot& snapshot) {
    Json out = Json::object();
    out["task_id"] = snapshot.task_id;
    out["model"] = snapshot.model;
    out["success"] = snapshot.success;
    out["termination_reason"] = opt_string_json(snapshot.termination_reason);
    out["total_tokens"] = opt_ll_json(snapshot.total_tokens);
    out["total_time_ms"] = opt_ll_json(snapshot.total_time_ms);
    out["evaluation_status"] = opt_status_json(snapshot.evaluation_status, snapshot.has_evaluation);
    out["has_evaluation"] = snapshot.has_evaluation;
    out["evaluation_message"] = truncate(snapshot.evaluation_message, 200);
    out["step_count"] = snapshot.step_count;
    out["tool_action_count"] = snapshot.tool_action_count;
    out["tool_result_count"] = snapshot.tool_result_count;
    Json statuses = Json::object();
    for (const auto& [status, count] : snapshot.tool_result_status_counts) {
        statuses[status] = count;
    }
    out["tool_result_status_counts"] = std::move(statuses);
    out["has_error"] = snapshot.has_error;
    out["missing_fields"] = snapshot.missing_fields;
    return out;
}

std::string format_metric_value(const MetricComparison& metric,
                                const std::optional<double>& value) {
    if (!value.has_value()) {
        return "<missing>";
    }
    const bool integral =
        std::floor(*value) == *value &&
        std::abs(*value) <= static_cast<double>(std::numeric_limits<long long>::max());
    std::ostringstream out;
    if (integral) {
        out << static_cast<long long>(*value);
    } else {
        out << std::fixed << std::setprecision(2) << *value;
    }
    (void)metric;
    return out.str();
}

#if defined(_WIN32)
using ExclusiveHandle = HANDLE;
inline ExclusiveHandle invalid_exclusive_handle() {
    return INVALID_HANDLE_VALUE;
}
#else
using ExclusiveHandle = int;
constexpr ExclusiveHandle kInvalidExclusiveHandle = -1;
inline ExclusiveHandle invalid_exclusive_handle() {
    return kInvalidExclusiveHandle;
}
#endif

// RAII owner of a file created with exclusive-create semantics
// (CREATE_NEW on Windows, O_CREAT|O_EXCL on POSIX): creation either
// produces a brand-new file owned by this process or fails without
// touching any existing file, so there is no check-then-open race.
// On any write/close failure the partially written file created by
// this process is removed before the error is reported.
class ExclusiveOutputFile final {
public:
    ExclusiveOutputFile(ExclusiveHandle handle, std::filesystem::path path)
        : handle_(handle), path_(std::move(path)) {}
    ~ExclusiveOutputFile() {
        close_quietly();
    }
    ExclusiveOutputFile(const ExclusiveOutputFile&) = delete;
    ExclusiveOutputFile& operator=(const ExclusiveOutputFile&) = delete;

    void write_all(std::string_view data) {
#if defined(_WIN32)
        std::size_t offset = 0;
        while (offset < data.size()) {
            const DWORD chunk = static_cast<DWORD>(
                std::min<std::size_t>(data.size() - offset, 1u << 20));
            DWORD written = 0;
            if (!::WriteFile(handle_, data.data() + offset, chunk, &written, nullptr) ||
                written == 0) {
                const DWORD error = ::GetLastError();
                fail_and_remove("Failed to write output file '" + path_.string() + "': " +
                                std::error_code(static_cast<int>(error),
                                                std::system_category())
                                    .message());
            }
            offset += written;
        }
#else
        std::size_t offset = 0;
        while (offset < data.size()) {
            const ssize_t written = ::write(handle_, data.data() + offset, data.size() - offset);
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written <= 0) {
                const int error = errno;
                fail_and_remove("Failed to write output file '" + path_.string() + "': " +
                                std::error_code(error, std::system_category()).message());
            }
            offset += static_cast<std::size_t>(written);
        }
#endif
    }

    void commit() {
#if defined(_WIN32)
        const bool ok = ::CloseHandle(handle_) != 0;
        const DWORD error = ok ? ERROR_SUCCESS : ::GetLastError();
#else
        const bool ok = ::close(handle_) == 0;
        const int error = ok ? 0 : errno;
#endif
        handle_ = invalid_exclusive_handle();
        if (!ok) {
            std::error_code remove_ec;
            std::filesystem::remove(path_, remove_ec);
            fail(ErrorKind::IoError, "Failed to close output file '" + path_.string() +
                                         "': " +
                                         std::error_code(error, std::system_category())
                                             .message());
        }
    }

private:
    void close_quietly() {
        if (handle_ != invalid_exclusive_handle()) {
#if defined(_WIN32)
            ::CloseHandle(handle_);
#else
            ::close(handle_);
#endif
            handle_ = invalid_exclusive_handle();
        }
    }

    [[noreturn]] void fail_and_remove(const std::string& message) {
        close_quietly();
        std::error_code remove_ec;
        std::filesystem::remove(path_, remove_ec);
        fail(ErrorKind::IoError, message);
    }

    ExclusiveHandle handle_;
    std::filesystem::path path_;
};

ExclusiveOutputFile create_exclusive_output_file(const std::filesystem::path& output_path) {
#if defined(_WIN32)
    const HANDLE handle = ::CreateFileW(output_path.wstring().c_str(), GENERIC_WRITE, 0,
                                        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = ::GetLastError();
        if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) {
            fail(ErrorKind::IoError,
                 "Output file already exists and will not be overwritten: '" +
                     output_path.string() + "'");
        }
        fail(ErrorKind::IoError,
             "Cannot create output file '" + output_path.string() + "': " +
                 std::error_code(static_cast<int>(error), std::system_category()).message());
    }
    return ExclusiveOutputFile(handle, output_path);
#else
    const int handle = ::open(output_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (handle < 0) {
        if (errno == EEXIST) {
            fail(ErrorKind::IoError,
                 "Output file already exists and will not be overwritten: '" +
                     output_path.string() + "'");
        }
        fail(ErrorKind::IoError,
             "Cannot create output file '" + output_path.string() + "': " +
                 std::error_code(errno, std::system_category()).message());
    }
    return ExclusiveOutputFile(handle, output_path);
#endif
}

// Joins task ids for comparability notes, e.g. "task-c, task-d".
std::string join_task_ids(const std::vector<std::string>& task_ids) {
    std::string joined;
    for (const auto& task_id : task_ids) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += task_id;
    }
    return joined;
}

} // namespace

std::string to_string(ManifestDiffCategory category) {
    switch (category) {
        case ManifestDiffCategory::Metadata:
            return "metadata";
        case ManifestDiffCategory::Dataset:
            return "dataset";
        case ManifestDiffCategory::Configuration:
            return "configuration";
        case ManifestDiffCategory::Environment:
            return "environment";
        case ManifestDiffCategory::Provenance:
            return "provenance";
    }
    return "metadata";
}

std::string to_string(TaskCategory category) {
    switch (category) {
        case TaskCategory::Unchanged:
            return "unchanged";
        case TaskCategory::Regression:
            return "regression";
        case TaskCategory::Improvement:
            return "improvement";
        case TaskCategory::Added:
            return "added";
        case TaskCategory::Removed:
            return "removed";
    }
    return "unchanged";
}

void validate_comparison_thresholds(const ComparisonThresholds& thresholds) {
    const std::pair<const char*, double> entries[] = {
        {"average_task_time_ms_percent", thresholds.average_task_time_ms_percent},
        {"average_llm_latency_ms_percent", thresholds.average_llm_latency_ms_percent},
        {"total_tokens_percent", thresholds.total_tokens_percent},
    };
    for (const auto& [name, value] : entries) {
        if (!std::isfinite(value) || value < 0.0) {
            fail(ErrorKind::ValidationError,
                 std::string("Invalid threshold '") + name +
                     "': must be a finite, non-negative percent");
        }
    }
}

ComparisonReport compare_runs(const std::filesystem::path& baseline_directory,
                              const std::filesystem::path& candidate_directory,
                              const ComparisonThresholds& thresholds) {
    validate_comparison_thresholds(thresholds);
    const LoadedRun baseline = load_run(baseline_directory, "baseline");
    const LoadedRun candidate = load_run(candidate_directory, "candidate");

    ComparisonReport report;
    report.thresholds = thresholds;
    report.baseline.directory = baseline.directory.string();
    report.candidate.directory = candidate.directory.string();
    report.baseline.run_id = baseline.manifest.value("run_id", std::string());
    report.candidate.run_id = candidate.manifest.value("run_id", std::string());
    report.baseline.total_tasks = baseline.summary_total_tasks;
    report.candidate.total_tasks = candidate.summary_total_tasks;
    report.baseline_counts = {baseline.summary_passed, baseline.summary_failed,
                              baseline.summary_errors};
    report.candidate_counts = {candidate.summary_passed, candidate.summary_failed,
                               candidate.summary_errors};
    report.baseline.counts = report.baseline_counts;
    report.candidate.counts = report.candidate_counts;

    for (const auto& warning : baseline.warnings) {
        report.warnings.push_back("baseline: " + warning);
    }
    for (const auto& warning : candidate.warnings) {
        report.warnings.push_back("candidate: " + warning);
    }

    const std::pair<const char*, ManifestDiffCategory> diff_fields[] = {
        {"schema_version", ManifestDiffCategory::Metadata},
        {"run_id", ManifestDiffCategory::Metadata},
        {"started_at", ManifestDiffCategory::Metadata},
        {"dataset.dataset_id", ManifestDiffCategory::Dataset},
        {"dataset.version", ManifestDiffCategory::Dataset},
        {"dataset.task_count", ManifestDiffCategory::Dataset},
        {"dataset.tasks_hash", ManifestDiffCategory::Dataset},
        {"model.configured", ManifestDiffCategory::Configuration},
        {"agent_config", ManifestDiffCategory::Configuration},
        {"tools.allowlist", ManifestDiffCategory::Configuration},
        {"skills.count", ManifestDiffCategory::Configuration},
        {"skills.fingerprint", ManifestDiffCategory::Configuration},
        {"git_commit", ManifestDiffCategory::Provenance},
        {"platform.os", ManifestDiffCategory::Environment},
        {"platform.arch", ManifestDiffCategory::Environment},
    };
    for (const auto& [field, category] : diff_fields) {
        Json base_value = manifest_field(baseline.manifest, field);
        Json cand_value = manifest_field(candidate.manifest, field);
        if (base_value != cand_value) {
            report.manifest_differences.push_back(
                {field, category, base_value, cand_value});
            if (category == ManifestDiffCategory::Metadata) {
                continue;
            }
            const std::string detail = std::string(field) + ": " + json_brief(base_value) +
                                       " -> " + json_brief(cand_value);
            switch (category) {
                case ManifestDiffCategory::Dataset:
                    report.compatibility_warnings.push_back(
                        "Dataset differs (" + detail +
                        "); the two runs may not be directly comparable");
                    break;
                case ManifestDiffCategory::Configuration:
                    report.compatibility_warnings.push_back(
                        "Configuration differs (" + detail +
                        "); differences may not reflect code changes alone");
                    break;
                case ManifestDiffCategory::Environment:
                    report.compatibility_warnings.push_back(
                        "Platform differs (" + detail +
                        "); performance numbers may not be comparable");
                    break;
                case ManifestDiffCategory::Provenance:
                    report.compatibility_warnings.push_back(
                        "git_commit differs (" + detail +
                        "); advisory provenance only, not proof of runtime code");
                    break;
                case ManifestDiffCategory::Metadata:
                    break;
            }
        }
    }
    const bool baseline_dataset_null = baseline.manifest.value("dataset", Json(nullptr)).is_null();
    const bool candidate_dataset_null = candidate.manifest.value("dataset", Json(nullptr)).is_null();
    if (baseline_dataset_null && !candidate_dataset_null) {
        report.compatibility_warnings.push_back(
            "Dataset metadata is missing (null) in the baseline manifest");
    }
    if (candidate_dataset_null && !baseline_dataset_null) {
        report.compatibility_warnings.push_back(
            "Dataset metadata is missing (null) in the candidate manifest");
    }
    if (baseline_dataset_null && candidate_dataset_null) {
        report.compatibility_warnings.push_back(
            "Dataset metadata is missing (null) in both manifests");
    }

    std::set<std::string> all_task_ids;
    for (const auto& [task_id, snapshot] : baseline.trajectories) {
        (void)snapshot;
        all_task_ids.insert(task_id);
    }
    for (const auto& [task_id, snapshot] : candidate.trajectories) {
        (void)snapshot;
        all_task_ids.insert(task_id);
    }

    for (const std::string& task_id : all_task_ids) {
        const auto base_it = baseline.trajectories.find(task_id);
        const auto cand_it = candidate.trajectories.find(task_id);
        TaskComparison comparison;
        comparison.task_id = task_id;
        if (base_it != baseline.trajectories.end() && cand_it != candidate.trajectories.end()) {
            comparison.baseline = base_it->second;
            comparison.candidate = cand_it->second;
            comparison.baseline_status = effective_status(base_it->second);
            comparison.candidate_status = effective_status(cand_it->second);
            comparison.baseline_has_evaluation = base_it->second.has_evaluation;
            comparison.candidate_has_evaluation = cand_it->second.has_evaluation;
            const int base_rank = status_rank(*comparison.baseline_status);
            const int cand_rank = status_rank(*comparison.candidate_status);
            if (cand_rank > base_rank) {
                comparison.category = TaskCategory::Regression;
                ++report.regression_count;
            } else if (cand_rank < base_rank) {
                comparison.category = TaskCategory::Improvement;
                ++report.improvement_count;
            } else {
                comparison.category = TaskCategory::Unchanged;
                ++report.unchanged_count;
            }
            if (*comparison.baseline_status == EvaluationStatus::Pass &&
                *comparison.candidate_status == EvaluationStatus::Fail) {
                ++report.pass_to_fail;
            } else if (*comparison.baseline_status == EvaluationStatus::Pass &&
                       *comparison.candidate_status == EvaluationStatus::Error) {
                ++report.pass_to_error;
            } else if (*comparison.baseline_status == EvaluationStatus::Fail &&
                       *comparison.candidate_status == EvaluationStatus::Error) {
                ++report.fail_to_error;
            } else if (*comparison.baseline_status == EvaluationStatus::Error &&
                       *comparison.candidate_status == EvaluationStatus::Fail) {
                ++report.error_to_fail;
            }
            if (*comparison.baseline_status != EvaluationStatus::Pass &&
                *comparison.candidate_status == EvaluationStatus::Pass) {
                ++report.improved_to_pass;
            }
            comparison.changes = task_changes(base_it->second, cand_it->second);
        } else if (cand_it != candidate.trajectories.end()) {
            comparison.category = TaskCategory::Added;
            comparison.candidate = cand_it->second;
            comparison.candidate_status = effective_status(cand_it->second);
            comparison.candidate_has_evaluation = cand_it->second.has_evaluation;
            comparison.changes = {"task present only in candidate run"};
            report.added_tasks.push_back(task_id);
        } else {
            comparison.category = TaskCategory::Removed;
            comparison.baseline = base_it->second;
            comparison.baseline_status = effective_status(base_it->second);
            comparison.baseline_has_evaluation = base_it->second.has_evaluation;
            comparison.changes = {"task present only in baseline run"};
            report.removed_tasks.push_back(task_id);
        }
        report.tasks.push_back(std::move(comparison));
    }

    // Aggregate metrics are comparable only when both runs loaded every
    // trajectory their summary reports, neither run reports export
    // failures (an export failure makes artifact completeness untrusted
    // even when loaded counts happen to match the summary total), and
    // the loaded task_id sets are identical. Equal task counts with
    // different task ids, and any export failure, both make aggregates
    // non-comparable: deltas stay visible for reference but no metric is
    // evaluated and none can produce a performance regression verdict.
    const bool baseline_complete =
        baseline.trajectories.size() == baseline.summary_total_tasks &&
        baseline.export_failures == 0;
    const bool candidate_complete =
        candidate.trajectories.size() == candidate.summary_total_tasks &&
        candidate.export_failures == 0;
    const bool loaded_sets_equal =
        report.added_tasks.empty() && report.removed_tasks.empty();
    const std::string all_metrics_note =
        "aggregate metrics are not comparable and were not evaluated";
    if (baseline_complete && candidate_complete && loaded_sets_equal) {
        report.task_sets_comparable = true;
        report.task_set_comparability_note =
            "task sets are identical (" +
            std::to_string(baseline.trajectories.size()) +
            " tasks, fully loaded in both runs)";
    } else {
        std::string reason;
        const auto incomplete_fragment = [](const char* label, const LoadedRun& run) {
            const long long diff = static_cast<long long>(run.summary_total_tasks) -
                                   static_cast<long long>(run.trajectories.size());
            std::string fragment = label;
            const auto add_part = [&fragment, label](const std::string& part) {
                fragment += (fragment == label ? " " : ", ") + part;
            };
            if (diff > 0) {
                add_part("is missing " + std::to_string(diff) +
                         (diff == 1 ? " trajectory" : " trajectories"));
            } else if (diff < 0) {
                add_part("has " + std::to_string(-diff) +
                         std::string(diff == -1 ? " extra trajectory" : " extra trajectories") +
                         " vs its summary");
            }
            if (run.export_failures > 0) {
                add_part("export_failures=" + std::to_string(run.export_failures));
            }
            if (fragment == label) {
                add_part("is incomplete");
            }
            return fragment;
        };
        if (!baseline_complete || !candidate_complete) {
            reason = "task set cannot be confirmed";
            if (!baseline_complete) {
                reason += " (" + incomplete_fragment("baseline", baseline);
            }
            if (!candidate_complete) {
                reason += std::string(baseline_complete ? " (" : "; ") +
                          incomplete_fragment("candidate", candidate);
            }
            reason += "); " + all_metrics_note;
        } else {
            reason = "task sets differ";
            if (!report.added_tasks.empty()) {
                reason += " (added in candidate: " + join_task_ids(report.added_tasks) + ")";
            }
            if (!report.removed_tasks.empty()) {
                reason += std::string(report.added_tasks.empty() ? " (" : ", ") +
                          "removed from baseline: " + join_task_ids(report.removed_tasks) +
                          ")";
            }
            reason += "; " + all_metrics_note;
        }
        report.task_sets_comparable = false;
        report.task_set_comparability_note = reason;
        report.warnings.push_back("Task-set comparability: " + reason +
                                  " (baseline " +
                                  std::to_string(baseline.summary_total_tasks) +
                                  " task(s), candidate " +
                                  std::to_string(candidate.summary_total_tasks) +
                                  " task(s))");
    }

    const auto tokens_as_double = [](const std::optional<long long>& value) {
        return value.has_value() ? std::optional<double>(static_cast<double>(*value))
                                 : std::nullopt;
    };
    const std::string metric_block_reason =
        report.task_sets_comparable ? std::string() : report.task_set_comparability_note;
    report.performance.push_back(build_metric(
        "average_task_time_ms", baseline.average_task_time_ms,
        candidate.average_task_time_ms, thresholds.average_task_time_ms_percent,
        metric_block_reason));
    report.performance.push_back(build_metric(
        "average_llm_latency_ms", baseline.average_llm_latency_ms,
        candidate.average_llm_latency_ms, thresholds.average_llm_latency_ms_percent,
        metric_block_reason));
    report.performance.push_back(build_metric(
        "total_tokens", tokens_as_double(baseline.total_tokens),
        tokens_as_double(candidate.total_tokens), thresholds.total_tokens_percent,
        metric_block_reason));

    report.has_regression = report.regression_count > 0;
    for (const auto& metric : report.performance) {
        if (metric.regression) {
            report.has_regression = true;
        }
    }
    return report;
}

nlohmann::json comparison_report_to_json(const ComparisonReport& report) {
    const auto run_json = [](const RunInfo& info) {
        Json out = Json::object();
        out["directory"] = info.directory;
        out["run_id"] = info.run_id;
        out["total_tasks"] = info.total_tasks;
        out["passed"] = info.counts.passed;
        out["failed"] = info.counts.failed;
        out["errors"] = info.counts.errors;
        return out;
    };

    Json out = Json::object();
    out["schema_version"] = report.schema_version;
    out["baseline"] = run_json(report.baseline);
    out["candidate"] = run_json(report.candidate);
    out["thresholds"] = Json::object({
        {"average_task_time_ms_percent", report.thresholds.average_task_time_ms_percent},
        {"average_llm_latency_ms_percent", report.thresholds.average_llm_latency_ms_percent},
        {"total_tokens_percent", report.thresholds.total_tokens_percent},
    });

    Json diffs = Json::array();
    for (const auto& diff : report.manifest_differences) {
        diffs.push_back(Json::object({
            {"field", diff.field},
            {"category", to_string(diff.category)},
            {"baseline", diff.baseline},
            {"candidate", diff.candidate},
        }));
    }
    out["manifest_differences"] = std::move(diffs);
    out["compatibility_warnings"] = report.compatibility_warnings;

    out["status_summary"] = Json::object({
        {"baseline", Json::object({{"passed", report.baseline_counts.passed},
                                   {"failed", report.baseline_counts.failed},
                                   {"errors", report.baseline_counts.errors}})},
        {"candidate", Json::object({{"passed", report.candidate_counts.passed},
                                    {"failed", report.candidate_counts.failed},
                                    {"errors", report.candidate_counts.errors}})},
        {"pass_to_fail", report.pass_to_fail},
        {"pass_to_error", report.pass_to_error},
        {"fail_to_error", report.fail_to_error},
        {"error_to_fail", report.error_to_fail},
        {"improved_to_pass", report.improved_to_pass},
        {"unchanged", report.unchanged_count},
        {"regression_count", report.regression_count},
        {"improvement_count", report.improvement_count},
        {"added_count", report.added_tasks.size()},
        {"removed_count", report.removed_tasks.size()},
    });

    Json task_array = Json::array();
    for (const auto& task : report.tasks) {
        Json entry = Json::object();
        entry["task_id"] = task.task_id;
        entry["category"] = to_string(task.category);
        entry["baseline_status"] = task.baseline.has_value()
                                       ? opt_status_json(task.baseline_status,
                                                         task.baseline_has_evaluation)
                                       : Json(nullptr);
        entry["candidate_status"] = task.candidate.has_value()
                                        ? opt_status_json(task.candidate_status,
                                                          task.candidate_has_evaluation)
                                        : Json(nullptr);
        entry["baseline_has_evaluation"] = task.baseline_has_evaluation;
        entry["candidate_has_evaluation"] = task.candidate_has_evaluation;
        entry["changes"] = task.changes;
        entry["baseline"] = task.baseline.has_value()
                                ? snapshot_to_json(*task.baseline)
                                : Json(nullptr);
        entry["candidate"] = task.candidate.has_value()
                                 ? snapshot_to_json(*task.candidate)
                                 : Json(nullptr);
        task_array.push_back(std::move(entry));
    }
    out["tasks"] = std::move(task_array);
    out["added_tasks"] = report.added_tasks;
    out["removed_tasks"] = report.removed_tasks;
    {
        const auto loaded_ids = [](const std::vector<TaskComparison>& tasks, bool baseline) {
            std::vector<std::string> ids;
            for (const auto& task : tasks) {
                if (baseline ? task.baseline.has_value() : task.candidate.has_value()) {
                    ids.push_back(task.task_id);
                }
            }
            return ids;
        };
        out["task_set_comparability"] = Json::object({
            {"comparable", report.task_sets_comparable},
            {"note", report.task_set_comparability_note},
            {"baseline_task_ids", loaded_ids(report.tasks, true)},
            {"candidate_task_ids", loaded_ids(report.tasks, false)},
            {"added_tasks", report.added_tasks},
            {"removed_tasks", report.removed_tasks},
        });
    }

    Json performance = Json::array();
    for (const auto& metric : report.performance) {
        performance.push_back(Json::object({
            {"name", metric.name},
            {"baseline", opt_double_json(metric.baseline)},
            {"candidate", opt_double_json(metric.candidate)},
            {"delta", opt_double_json(metric.delta)},
            {"delta_percent", opt_double_json(metric.delta_percent)},
            {"threshold_percent", opt_double_json(metric.threshold_percent)},
            {"evaluated", metric.evaluated},
            {"regression", metric.regression},
            {"note", metric.note},
        }));
    }
    out["performance"] = std::move(performance);
    out["warnings"] = report.warnings;
    out["overall_result"] = report.has_regression ? "regression" : "no_regression";
    out["has_regression"] = report.has_regression;
    return out;
}

std::string comparison_report_to_text(const ComparisonReport& report) {
    std::ostringstream out;
    out << "OGK Regression Comparison (schema_version " << report.schema_version << ")\n";
    out << "Baseline:  " << report.baseline.directory << " (run " << report.baseline.run_id
        << ")\n";
    out << "Candidate: " << report.candidate.directory << " (run " << report.candidate.run_id
        << ")\n";
    out << "Overall result: " << (report.has_regression ? "REGRESSION" : "no regression")
        << "\n\n";

    out << "Manifest differences (" << report.manifest_differences.size() << "):\n";
    if (report.manifest_differences.empty()) {
        out << "  (none)\n";
    }
    for (const auto& diff : report.manifest_differences) {
        out << "  [" << to_string(diff.category) << "] " << diff.field << ": "
            << json_brief(diff.baseline) << " -> " << json_brief(diff.candidate) << '\n';
    }
    out << "Compatibility warnings (" << report.compatibility_warnings.size() << "):\n";
    if (report.compatibility_warnings.empty()) {
        out << "  (none)\n";
    }
    for (const auto& warning : report.compatibility_warnings) {
        out << "  WARNING: " << warning << '\n';
    }

    out << "\nStatus summary:\n";
    out << "  Baseline:  PASS=" << report.baseline_counts.passed
        << " FAIL=" << report.baseline_counts.failed
        << " ERROR=" << report.baseline_counts.errors << '\n';
    out << "  Candidate: PASS=" << report.candidate_counts.passed
        << " FAIL=" << report.candidate_counts.failed
        << " ERROR=" << report.candidate_counts.errors << '\n';
    out << "  PASS->FAIL=" << report.pass_to_fail
        << " PASS->ERROR=" << report.pass_to_error
        << " FAIL->ERROR=" << report.fail_to_error
        << " ERROR->FAIL=" << report.error_to_fail
        << " improved-to-pass=" << report.improved_to_pass
        << " unchanged=" << report.unchanged_count
        << " regressions=" << report.regression_count
        << " improvements=" << report.improvement_count << '\n';

    out << "\nTask set comparability: "
        << (report.task_sets_comparable ? "comparable" : "NOT COMPARABLE") << " - "
        << report.task_set_comparability_note << '\n';

    out << "\nTask comparison:\n";
    for (const auto& task : report.tasks) {
        out << "  [" << to_string(task.category) << "] " << task.task_id;
        if (task.baseline.has_value() || task.candidate.has_value()) {
            out << " (" << status_label(task.baseline_status) << " -> "
                << status_label(task.candidate_status) << ')';
        }
        out << '\n';
        for (const auto& change : task.changes) {
            out << "      - " << change << '\n';
        }
    }
    if (!report.added_tasks.empty()) {
        out << "  Added tasks:";
        for (const auto& task_id : report.added_tasks) {
            out << ' ' << task_id;
        }
        out << '\n';
    }
    if (!report.removed_tasks.empty()) {
        out << "  Removed tasks:";
        for (const auto& task_id : report.removed_tasks) {
            out << ' ' << task_id;
        }
        out << '\n';
    }

    out << "\nPerformance (increase is worse; threshold is the tolerated % increase):\n";
    for (const auto& metric : report.performance) {
        out << "  " << metric.name << ": "
            << format_metric_value(metric, metric.baseline) << " -> "
            << format_metric_value(metric, metric.candidate);
        if (metric.delta.has_value()) {
            out << " (delta " << format_metric_value(metric, metric.delta);
            if (metric.delta_percent.has_value()) {
                out << std::fixed << std::setprecision(2) << " ("
                    << (metric.delta_percent >= 0 ? "+" : "") << *metric.delta_percent
                    << "%)";
                out.unsetf(std::ios::floatfield);
            }
            out << ')';
        }
        if (metric.threshold_percent.has_value()) {
            out << " threshold +" << std::fixed << std::setprecision(2)
                << *metric.threshold_percent << '%';
            out.unsetf(std::ios::floatfield);
        }
        out << " [" << (metric.regression ? "REGRESSION"
                                           : (metric.evaluated ? "within threshold"
                                                               : "not evaluated"))
            << ']';
        if (!metric.note.empty()) {
            out << " (" << metric.note << ')';
        }
        out << '\n';
    }

    if (!report.warnings.empty()) {
        out << "\nWarnings (" << report.warnings.size() << "):\n";
        for (const auto& warning : report.warnings) {
            out << "  WARNING: " << warning << '\n';
        }
    }
    return out.str();
}

int comparison_exit_code(const ComparisonReport& report) {
    return report.has_regression ? 1 : 0;
}

void write_comparison_report_json(const ComparisonReport& report,
                                  const std::filesystem::path& output_path) {
    // Serialize first: a serialization failure must not create any file.
    const std::string serialized = comparison_report_to_json(report).dump(
        2, ' ', false, Json::error_handler_t::replace);

    std::error_code ec;
    const std::filesystem::path parent = output_path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            // create_directories also reports an error when the path
            // exists as a non-directory; surface it as an IO error.
            fail(ErrorKind::IoError, "Cannot create output directory '" + parent.string() +
                                         "': " + ec.message());
        }
    }
    // Exclusive creation is atomic: if the path already exists (including
    // a file created by a concurrent process after any checks), creation
    // fails and the existing file is left untouched.
    ExclusiveOutputFile output = create_exclusive_output_file(output_path);
    output.write_all(serialized);
    output.commit();
}

} // namespace ogk::harness
