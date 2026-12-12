#include <ogk/harness/batch_runner.hpp>

#include <fstream>
#include <new>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace ogk::harness {
namespace {

nlohmann::json optional_double(const std::optional<double>& value) {
    return value.has_value() ? nlohmann::json(*value) : nlohmann::json(nullptr);
}

nlohmann::json optional_long_long(const std::optional<long long>& value) {
    return value.has_value() ? nlohmann::json(*value) : nlohmann::json(nullptr);
}

Trajectory make_error_trajectory(const TaskDefinition& task, const std::string& model,
                                 const std::string& error) {
    Trajectory trajectory;
    trajectory.task_id = task.id;
    trajectory.model = model;
    trajectory.success = false;
    trajectory.termination_reason = "InfrastructureError";
    trajectory.error = error;
    trajectory.evaluation = EvaluationResult{
        EvaluationStatus::Error, "Task failed to run: " + error, std::nullopt};
    return trajectory;
}

} // namespace

BatchSummary compute_batch_summary(const std::vector<Trajectory>& trajectories) {
    BatchSummary summary;
    summary.total_tasks = trajectories.size();

    double task_time_total = 0.0;
    std::size_t task_time_count = 0;
    double llm_latency_total = 0.0;
    std::size_t llm_latency_count = 0;
    long long token_total = 0;
    bool all_have_tokens = !trajectories.empty();

    for (const auto& trajectory : trajectories) {
        if (trajectory.evaluation.has_value()) {
            switch (trajectory.evaluation->status) {
                case EvaluationStatus::Pass:
                    ++summary.passed;
                    break;
                case EvaluationStatus::Fail:
                    ++summary.failed;
                    break;
                case EvaluationStatus::Error:
                    ++summary.errors;
                    break;
            }
        } else {
            ++summary.errors;
        }

        if (trajectory.total_time_ms.has_value()) {
            task_time_total += static_cast<double>(*trajectory.total_time_ms);
            ++task_time_count;
        }
        for (const auto& step : trajectory.steps) {
            if (step.llm_latency_ms.has_value()) {
                llm_latency_total += static_cast<double>(*step.llm_latency_ms);
                ++llm_latency_count;
            }
        }
        if (trajectory.total_tokens.has_value()) {
            token_total += *trajectory.total_tokens;
            ++summary.tasks_with_token_usage;
        } else {
            all_have_tokens = false;
        }
    }

    if (summary.total_tasks > 0) {
        summary.overall_success_rate =
            static_cast<double>(summary.passed) / static_cast<double>(summary.total_tasks) * 100.0;
    }

    const std::size_t evaluable = summary.passed + summary.failed;
    if (evaluable > 0) {
        summary.evaluable_success_rate =
            static_cast<double>(summary.passed) / static_cast<double>(evaluable) * 100.0;
    }

    if (task_time_count > 0) {
        summary.average_task_time_ms = task_time_total / static_cast<double>(task_time_count);
    }
    if (llm_latency_count > 0) {
        summary.average_llm_latency_ms =
            llm_latency_total / static_cast<double>(llm_latency_count);
    }
    if (all_have_tokens) {
        summary.total_tokens = token_total;
    }

    return summary;
}

nlohmann::json batch_summary_to_json(const BatchSummary& summary) {
    nlohmann::json out = nlohmann::json::object();
    out["total_tasks"] = summary.total_tasks;
    out["passed"] = summary.passed;
    out["failed"] = summary.failed;
    out["errors"] = summary.errors;
    out["overall_success_rate"] = optional_double(summary.overall_success_rate);
    out["evaluable_success_rate"] = optional_double(summary.evaluable_success_rate);
    out["average_task_time_ms"] = optional_double(summary.average_task_time_ms);
    out["average_llm_latency_ms"] = optional_double(summary.average_llm_latency_ms);
    out["total_tokens"] = optional_long_long(summary.total_tokens);
    out["tasks_with_token_usage"] = summary.tasks_with_token_usage;
    out["export_failures"] = summary.export_failures;
    return out;
}

BatchRunner::BatchRunner(HarnessRunner& runner) : runner_(runner) {}

BatchResult BatchRunner::run(
    const std::vector<TaskDefinition>& tasks,
    const std::filesystem::path& output_directory
) {
    std::error_code ec;
    std::filesystem::create_directories(output_directory, ec);
    if (ec) {
        throw std::runtime_error("Cannot create batch output directory '" +
                                 output_directory.string() + "': " + ec.message());
    }

    BatchResult result;
    result.trajectories.reserve(tasks.size());

    const std::optional<std::string> saved_run_id = runner_.run_id_override();
    const bool restore_run_id = !saved_run_id.has_value();
    if (restore_run_id) {
        runner_.set_run_id(generate_run_id());
    }

    std::size_t export_failures = 0;
    try {
        for (const auto& task : tasks) {
            Trajectory trajectory;
            try {
                trajectory = runner_.run_task(task);
            } catch (const std::bad_alloc&) {
                throw;
            } catch (const std::exception& error) {
                trajectory = make_error_trajectory(task, runner_.model(), error.what());
            }

            try {
                trajectory.save_to_file(output_directory);
            } catch (const std::bad_alloc&) {
                throw;
            } catch (const std::exception& error) {
                ++export_failures;
                const std::string note = std::string("Export failed: ") + error.what();
                trajectory.error = trajectory.error.has_value()
                    ? *trajectory.error + "; " + note
                    : note;
            }

            result.trajectories.push_back(std::move(trajectory));
        }

        result.summary = compute_batch_summary(result.trajectories);
        result.summary.export_failures = export_failures;

        const std::filesystem::path summary_path = output_directory / "batch_summary.json";
        std::ofstream output(summary_path, std::ios::binary | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("Cannot open batch summary file '" +
                                     summary_path.string() + "'");
        }
        output << batch_summary_to_json(result.summary).dump(
            -1, ' ', false, nlohmann::json::error_handler_t::replace);
        if (!output) {
            throw std::runtime_error("Failed to write batch summary file '" +
                                     summary_path.string() + "'");
        }
    } catch (...) {
        if (restore_run_id) {
            runner_.set_run_id(saved_run_id.value_or(""));
        }
        throw;
    }

    if (restore_run_id) {
        runner_.set_run_id("");
    }

    return result;
}

} // namespace ogk::harness
