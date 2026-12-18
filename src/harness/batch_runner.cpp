#include <ogk/harness/batch_runner.hpp>

#include <ogk/agent/agent_config.hpp>
#include <ogk/skills/skill_loader.hpp>
#include <ogk/tools/loop_detector.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <new>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ogk::harness {
namespace {

constexpr uint64_t FNV1A_64_OFFSET = 0xcbf29ce484222325ULL;
constexpr uint64_t FNV1A_64_PRIME = 0x100000001b3ULL;

uint64_t fnv1a_64(std::string_view data) {
    uint64_t hash = FNV1A_64_OFFSET;
    for (unsigned char c : data) {
        hash ^= c;
        hash *= FNV1A_64_PRIME;
    }
    return hash;
}

std::string fnv1a_64_to_hex(uint64_t hash) {
    std::ostringstream out;
    out << "fnv1a64:" << std::hex << std::setw(16) << std::setfill('0') << hash;
    return out.str();
}

nlohmann::json optional_double(const std::optional<double>& value) {
    return value.transform([](double v) { return nlohmann::json(v); })
                .value_or(nlohmann::json(nullptr));
}

nlohmann::json optional_long_long(const std::optional<long long>& value) {
    return value.transform([](long long v) { return nlohmann::json(v); })
                .value_or(nlohmann::json(nullptr));
}

nlohmann::json optional_string(const std::optional<std::string>& value) {
    return value.transform([](const std::string& v) { return nlohmann::json(v); })
                .value_or(nlohmann::json(nullptr));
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

std::string current_utc_iso8601() {
    const auto now = std::chrono::system_clock::now();
    const auto time_t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) % 1000;
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &time_t);
#else
    gmtime_r(&time_t, &tm);
#endif
    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%S") << '.' << std::setw(3) << std::setfill('0') << ms.count() << 'Z';
    return out.str();
}

std::string platform_os() {
#if defined(_WIN32)
    return "windows";
#elif defined(__linux__)
    return "linux";
#elif defined(__APPLE__)
    return "macos";
#else
    return "unknown";
#endif
}

std::string platform_arch() {
#if defined(_WIN64) || defined(__x86_64__) || defined(__LP64__)
    return "x86_64";
#elif defined(_WIN32) || defined(__i386__)
    return "x86";
#elif defined(__aarch64__)
    return "arm64";
#elif defined(__arm__)
    return "arm";
#else
    return "unknown";
#endif
}

std::string git_commit_from_define() {
#ifdef OGK_GIT_COMMIT
    return OGK_GIT_COMMIT;
#else
    return "";
#endif
}

std::vector<std::filesystem::path> list_skill_files(const std::filesystem::path& skills_directory) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    const std::filesystem::directory_iterator begin(skills_directory, ec);
    if (ec) {
        return files;
    }
    for (auto it = begin; it != std::filesystem::directory_iterator{}; it.increment(ec)) {
        if (ec) {
            break;
        }
        std::error_code entry_ec;
        if (it->is_regular_file(entry_ec) && it->path().extension() == ".md") {
            files.push_back(it->path());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::string skills_fingerprint(const std::filesystem::path& skills_directory) {
    std::vector<std::pair<std::string, std::string>> skills;
    for (const auto& file : list_skill_files(skills_directory)) {
        std::ifstream input(file, std::ios::binary);
        if (input) {
            std::string content((std::istreambuf_iterator<char>(input)),
                                std::istreambuf_iterator<char>());
            skills.emplace_back(file.filename().string(), content);
        }
    }
    std::sort(skills.begin(), skills.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string combined;
    for (const auto& [name, content] : skills) {
        combined += name;
        combined += '\0';
        combined += content;
        combined += '\0';
    }
    return fnv1a_64_to_hex(fnv1a_64(combined));
}

std::size_t skills_count(const std::filesystem::path& skills_directory) {
    return list_skill_files(skills_directory).size();
}

std::string tasks_hash(const std::vector<TaskDefinition>& tasks) {
    std::string combined;
    for (const auto& task : tasks) {
        combined += task.to_json().dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        combined += '\0';
    }
    return fnv1a_64_to_hex(fnv1a_64(combined));
}

std::vector<std::string> get_tool_allowlist(const HarnessConfig& config) {
    if (config.tool_allowlist.empty()) {
        return {"calculator", "write_file", "read_file", "memory_save", "memory_search"};
    }
    return config.tool_allowlist;
}

nlohmann::json chat_options_to_json(const ogk::llm::ChatOptions& opts) {
    nlohmann::json out = nlohmann::json::object();
    out["temperature"] = opts.temperature.has_value() ? nlohmann::json(*opts.temperature) : nlohmann::json(nullptr);
    out["max_tokens"] = opts.max_tokens.has_value() ? nlohmann::json(*opts.max_tokens) : nlohmann::json(nullptr);
    out["num_ctx"] = opts.num_ctx.has_value() ? nlohmann::json(*opts.num_ctx) : nlohmann::json(nullptr);
    out["top_p"] = opts.top_p.has_value() ? nlohmann::json(*opts.top_p) : nlohmann::json(nullptr);
    out["seed"] = opts.seed.has_value() ? nlohmann::json(*opts.seed) : nlohmann::json(nullptr);
    out["stop"] = opts.stop;
    return out;
}

nlohmann::json loop_config_to_json(const ogk::agent::LoopDetectorConfig& loop) {
    nlohmann::json out = nlohmann::json::object();
    out["generic_warning"] = loop.generic_warning_threshold;
    out["generic_critical"] = loop.generic_critical_threshold;
    out["ping_pong_warning_cycles"] = loop.ping_pong_warning_cycles;
    out["ping_pong_critical_cycles"] = loop.ping_pong_critical_cycles;
    return out;
}

// Returns true when the directory was created. Returns false when the path
// already exists (the caller reports the collision). Throws runtime_error
// for other filesystem failures, preserving the error_code message.
// Creating the final directory with create_directory() keeps this race-safe:
// exactly one concurrent caller can succeed for a given path.
bool try_create_output_directory(const std::filesystem::path& output_directory) {
    std::error_code ec;
    const std::filesystem::path parent = output_directory.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            throw std::runtime_error("Cannot create parent directory '" + parent.string() +
                                     "': " + ec.message());
        }
    }
    if (std::filesystem::create_directory(output_directory, ec)) {
        return true;
    }
    // create_directory() may return false without setting ec on some
    // platforms when the path already exists, so probe for existence
    // instead of relying on a specific error code.
    std::error_code exists_ec;
    if (std::filesystem::exists(output_directory, exists_ec)) {
        return false;
    }
    throw std::runtime_error("Cannot create output directory '" + output_directory.string() +
                             "': " + (ec ? ec.message() : std::string("unknown error")));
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
                case EvaluationStatus::Blocked:
                    ++summary.blocked;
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
    out["blocked"] = summary.blocked;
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

void BatchRunner::set_dataset_info(DatasetInfo info) {
    dataset_info_ = std::move(info);
}

BatchResult BatchRunner::run(
    const std::vector<TaskDefinition>& tasks,
    const std::filesystem::path& output_directory
) {
    if (!try_create_output_directory(output_directory)) {
        throw std::runtime_error("Output directory '" + output_directory.string() +
                                 "' already exists. "
                                 "Choose a new output directory to avoid overwriting previous run artifacts.");
    }

    const std::string run_id = runner_.has_explicit_run_id()
                                   ? *runner_.run_id_override()
                                   : generate_run_id();
    const std::string started_at = current_utc_iso8601();

    BatchResult result;
    result.trajectories.reserve(tasks.size());

    const std::optional<std::string> saved_run_id = runner_.run_id_override();
    const bool restore_run_id = !saved_run_id.has_value();
    if (!saved_run_id.has_value() || *saved_run_id != run_id) {
        runner_.set_run_id(run_id);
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

        nlohmann::json manifest = nlohmann::json::object();
        manifest["schema_version"] = 1;
        manifest["run_id"] = run_id;
        manifest["started_at"] = started_at;

        if (dataset_info_.has_value()) {
            manifest["dataset"] = nlohmann::json::object();
            manifest["dataset"]["dataset_id"] = dataset_info_->dataset_id;
            manifest["dataset"]["version"] = dataset_info_->version;
            manifest["dataset"]["task_count"] = tasks.size();
            manifest["dataset"]["tasks_hash"] = tasks_hash(tasks);
        } else {
            manifest["dataset"] = nullptr;
        }

        manifest["model"] = nlohmann::json::object();
        manifest["model"]["configured"] = runner_.model();

        manifest["agent_config"] = nlohmann::json::object();
        const auto& agent_config = runner_.config().agent_config;
        manifest["agent_config"]["max_steps"] = agent_config.max_steps;
        manifest["agent_config"]["max_tool_calls"] = agent_config.max_tool_calls;
        manifest["agent_config"]["chat_options"] = chat_options_to_json(agent_config.chat_options);
        manifest["agent_config"]["loop"] = loop_config_to_json(agent_config.loop_config);
        manifest["agent_config"]["context_warning_ratio"] = agent_config.context_warning_ratio;

        manifest["tools"] = nlohmann::json::object();
        manifest["tools"]["allowlist"] = get_tool_allowlist(runner_.config());

        manifest["skills"] = nlohmann::json::object();
        manifest["skills"]["directory"] = runner_.config().skills_directory.string();
        manifest["skills"]["count"] = skills_count(runner_.config().skills_directory);
        manifest["skills"]["fingerprint"] = skills_fingerprint(runner_.config().skills_directory);

        const std::string git_commit = git_commit_from_define();
        manifest["git_commit"] = git_commit.empty() ? nlohmann::json(nullptr) : nlohmann::json(git_commit);

        manifest["platform"] = nlohmann::json::object();
        manifest["platform"]["os"] = platform_os();
        manifest["platform"]["arch"] = platform_arch();

        const std::filesystem::path manifest_path = output_directory / "run_manifest.json";
        std::ofstream manifest_output(manifest_path, std::ios::binary | std::ios::trunc);
        if (!manifest_output) {
            throw std::runtime_error("Cannot open run manifest file '" +
                                     manifest_path.string() + "'");
        }
        manifest_output << manifest.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        if (!manifest_output) {
            throw std::runtime_error("Failed to write run manifest file '" +
                                     manifest_path.string() + "'");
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