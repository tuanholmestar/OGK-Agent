#include <ogk/harness/benchmark_history.hpp>

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace ogk::harness;
using Json = nlohmann::json;

void print_usage(std::ostream& out) {
    out << "Usage: ogk_history <command> [options]\n"
           "\n"
           "Benchmark history database: import runs, query history, trend\n"
           "analysis, and dashboard generation (WP6.5).\n"
           "\n"
           "Commands:\n"
           "  import <run_dir> --database <db> [--format text|json]\n"
           "  list [--database <db>] [--dataset <id>] [--model <name>]\n"
           "       [--from <iso8601>] [--to <iso8601>] [--format text|json]\n"
           "  show <run_id> --database <db> [--format text|json]\n"
           "  trend [--database <db>] [--dataset <id>] [--model <name>]\n"
           "        [--from <iso8601>] [--to <iso8601>] [--format text|json]\n"
           "  overview --database <db> [--format text|json]\n"
           "  dashboard --database <db> --output <html_path>\n"
           "\n"
           "--database defaults to ogk_history.db in the working directory.\n"
           "dashboard refuses (--output) an existing file.\n"
           "JSON output (schema_version 1) goes to stdout only; diagnostics\n"
           "go to stderr.\n"
           "\n"
           "Exit codes:\n"
           "  0  Success\n"
           "  2  Invalid arguments, invalid run data, duplicate run with\n"
           "     different content, or run not found\n"
           "  3  Runtime / database / IO error\n"
           "\n"
           "Run `ogk_history <command> --help` for command help.\n";
}

void print_command_help(std::ostream& out, std::string_view command) {
    if (command == "import") {
        out << "Usage: ogk_history import <run_dir> --database <db> [--format text|json]\n"
               "Import a run directory (run_manifest.json, batch_summary.json,\n"
               "trajectory_<task_id>.json) into the history database.\n"
               "Re-importing identical artifacts is a no-op (exit 0);\n"
               "a run_id stored with different content is rejected (exit 2).\n";
    } else if (command == "list") {
        out << "Usage: ogk_history list [--database <db>] [--dataset <id>] [--model <name>]\n"
               "       [--from <iso8601>] [--to <iso8601>] [--format text|json]\n"
               "List runs chronologically by started_at.\n";
    } else if (command == "show") {
        out << "Usage: ogk_history show <run_id> --database <db> [--format text|json]\n"
               "Show run metadata and task-level results.\n";
    } else if (command == "trend") {
        out << "Usage: ogk_history trend [--database <db>] [--dataset <id>] [--model <name>]\n"
               "       [--from <iso8601>] [--to <iso8601>] [--format text|json]\n"
               "Show chronological points and consecutive-run deltas with\n"
               "comparability warnings (no regression verdict; use ogk_compare).\n";
    } else if (command == "overview") {
        out << "Usage: ogk_history overview --database <db> [--format text|json]\n"
               "Aggregate PASS/FAIL/ERROR, success rate, mean average task\n"
               "time / LLM latency across runs, and total tokens.\n";
    } else if (command == "dashboard") {
        out << "Usage: ogk_history dashboard --database <db> --output <html_path>\n"
               "Write the standalone HTML dashboard. Refuses to overwrite\n"
               "an existing --output file.\n";
    } else {
        print_usage(out);
    }
}

int fail_args() {
    std::cerr << "Run 'ogk_history --help' for usage.\n";
    return 2;
}

int error_exit(const HistoryError& error) {
    std::cerr << "ogk_history: " << error.what() << '\n';
    switch (error.kind()) {
        case HistoryError::Kind::InputError:
        case HistoryError::Kind::ValidationError:
        case HistoryError::Kind::DuplicateRun:
        case HistoryError::Kind::NotFound:
            return 2;
        case HistoryError::Kind::IoError:
        case HistoryError::Kind::DatabaseError:
            return 3;
    }
    return 3;
}

std::string format_double(const std::optional<double>& value) {
    if (!value.has_value()) {
        return "n/a";
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(4) << *value;
    // Trim trailing zeros for readable text output.
    std::string text = out.str();
    while (!text.empty() && text.back() == '0') {
        text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
        text.pop_back();
    }
    return text;
}

std::string format_ll(const std::optional<long long>& value) {
    return value.has_value() ? std::to_string(*value) : std::string("n/a");
}

std::string format_opt(const std::optional<std::string>& value) {
    return value.has_value() ? *value : std::string("(none)");
}

void print_runs_text(const std::vector<RunRecord>& runs) {
    if (runs.empty()) {
        std::cout << "No benchmark runs in history database.\n";
        return;
    }
    for (const RunRecord& run : runs) {
        std::cout << run.run_id << "  " << run.started_at << "  dataset="
                  << format_opt(run.dataset_id) << "/" << format_opt(run.dataset_version)
                  << "  model=" << run.model_configured << "  tasks=" << run.total_tasks
                  << "  pass=" << run.passed << " fail=" << run.failed
                  << " error=" << run.errors
                  << "  success_rate=" << format_double(run.success_rate)
                  << "  avg_task_time_ms=" << format_double(run.average_task_time_ms)
                  << "  avg_llm_latency_ms=" << format_double(run.average_llm_latency_ms)
                  << "  total_tokens=" << format_ll(run.total_tokens) << '\n';
    }
}

void print_detail_text(const RunDetail& detail) {
    const RunRecord& run = detail.run;
    std::cout << "Run " << run.run_id << '\n'
              << "  started_at: " << run.started_at << '\n'
              << "  dataset: " << format_opt(run.dataset_id);
    if (run.dataset_id.has_value()) {
        std::cout << " v" << format_opt(run.dataset_version)
                  << " tasks_hash=" << format_opt(run.tasks_hash);
    }
    std::cout << "\n  model: " << run.model_configured << '\n'
              << "  total_tasks: " << run.total_tasks << "  passed: " << run.passed
              << "  failed: " << run.failed << "  errors: " << run.errors << '\n'
              << "  success_rate: " << format_double(run.success_rate) << '\n'
              << "  average_task_time_ms: " << format_double(run.average_task_time_ms) << '\n'
              << "  average_llm_latency_ms: " << format_double(run.average_llm_latency_ms)
              << '\n'
              << "  total_tokens: " << format_ll(run.total_tokens) << '\n'
              << "  git_commit: " << format_opt(run.git_commit)
              << "  platform: " << format_opt(run.platform_os) << "/"
              << format_opt(run.platform_arch) << '\n'
              << "  imported_at_unix_ms: " << run.imported_at_unix_ms << '\n'
              << "  source_directory: " << run.source_directory << "\nTasks:\n";
    for (const TaskRecord& task : detail.tasks) {
        std::cout << "  " << task.task_id << "  " << to_string(task.status)
                  << "  time_ms=" << format_ll(task.total_time_ms)
                  << "  tokens=" << format_ll(task.total_tokens)
                  << "  termination=" << format_opt(task.termination_reason) << '\n';
    }
}

void print_overview_text(const HistoryOverview& overview) {
    std::cout << "total_runs: " << overview.total_runs << '\n'
              << "total_tasks: " << overview.total_tasks << '\n'
              << "passed: " << overview.passed << "  failed: " << overview.failed
              << "  errors: " << overview.errors << '\n'
              << "success_rate: " << format_double(overview.success_rate) << '\n'
              << "average_task_time_ms: " << format_double(overview.average_task_time_ms)
              << " (over " << overview.runs_with_task_time << " run(s))\n"
              << "average_llm_latency_ms: " << format_double(overview.average_llm_latency_ms)
              << " (over " << overview.runs_with_llm_latency << " run(s))\n"
              << "total_tokens: " << format_ll(overview.total_tokens) << " (over "
              << overview.runs_with_token_usage << " run(s))\n";
}

void print_trend_text(const TrendReport& report) {
    for (const TrendPoint& point : report.points) {
        std::cout << point.started_at << "  " << point.run_id
                  << "  dataset=" << format_opt(point.dataset_id) << "/"
                  << format_opt(point.dataset_version)
                  << "  model=" << point.model_configured
                  << "  tasks=" << point.total_tasks << "  pass=" << point.passed
                  << " fail=" << point.failed << " error=" << point.errors
                  << "  success_rate=" << format_double(point.success_rate)
                  << "  avg_task_time_ms=" << format_double(point.average_task_time_ms)
                  << "  avg_llm_latency_ms=" << format_double(point.average_llm_latency_ms)
                  << "  total_tokens=" << format_ll(point.total_tokens) << '\n';
    }
    for (const TrendTransition& transition : report.transitions) {
        std::cout << "transition " << transition.from_run_id << " -> "
                  << transition.to_run_id
                  << (transition.comparable ? "  [comparable]" : "  [not comparable]")
                  << "  success_rate_delta=" << format_double(transition.success_rate_delta)
                  << "  avg_task_time_delta=" << format_double(transition.average_task_time_ms_delta)
                  << "  avg_llm_latency_delta=" << format_double(transition.average_llm_latency_ms_delta)
                  << "  total_tokens_delta=" << format_double(transition.total_tokens_delta)
                  << '\n';
        for (const std::string& warning : transition.warnings) {
            std::cout << "  warning: " << warning << '\n';
        }
    }
    if (report.points.empty()) {
        std::cout << "No benchmark runs in history database.\n";
    }
}

struct Options {
    std::string command;
    std::vector<std::string> positional;
    std::string database = "ogk_history.db";
    bool database_given = false;
    std::string format = "text";
    std::string output;
    RunFilter filter;
};

bool parse_args(int argc, char* argv[], Options& options) {
    if (argc < 2) {
        return false;
    }
    options.command = argv[1];
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        std::string inline_value;
        bool has_inline = false;
        const auto eq = arg.find('=');
        if (eq != std::string::npos && arg.starts_with("--")) {
            inline_value = arg.substr(eq + 1);
            arg = arg.substr(0, eq);
            has_inline = true;
        }
        const auto take_value = [&](std::string& value) -> bool {
            if (has_inline) {
                value = inline_value;
                return true;
            }
            if (i + 1 >= argc) {
                return false;
            }
            value = argv[++i];
            return true;
        };

        if (arg == "--database") {
            if (!take_value(options.database) || options.database.empty()) {
                return false;
            }
            options.database_given = true;
        } else if (arg == "--format") {
            if (!take_value(options.format)) {
                return false;
            }
        } else if (arg == "--output") {
            if (!take_value(options.output) || options.output.empty()) {
                return false;
            }
        } else if (arg == "--dataset") {
            std::string value;
            if (!take_value(value) || value.empty()) {
                return false;
            }
            options.filter.dataset_id = value;
        } else if (arg == "--dataset-version") {
            std::string value;
            if (!take_value(value) || value.empty()) {
                return false;
            }
            options.filter.dataset_version = value;
        } else if (arg == "--model") {
            std::string value;
            if (!take_value(value) || value.empty()) {
                return false;
            }
            options.filter.model = value;
        } else if (arg == "--from") {
            std::string value;
            if (!take_value(value) || value.empty()) {
                return false;
            }
            options.filter.started_from = value;
        } else if (arg == "--to") {
            std::string value;
            if (!take_value(value) || value.empty()) {
                return false;
            }
            options.filter.started_to = value;
        } else if (arg.starts_with("-")) {
            std::cerr << "Unknown option: " << arg << '\n';
            return false;
        } else {
            options.positional.push_back(std::move(arg));
        }
    }
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc >= 2 && (std::string_view(argv[1]) == "--help" ||
                      std::string_view(argv[1]) == "-h" ||
                      std::string_view(argv[1]) == "help")) {
        print_usage(std::cout);
        return 0;
    }
    if (argc < 2) {
        print_usage(std::cerr);
        return 2;
    }
    const std::string command = argv[1];
    const bool known = command == "import" || command == "list" || command == "show" ||
                       command == "trend" || command == "overview" ||
                       command == "dashboard";
    if (!known) {
        std::cerr << "Unknown command: " << command << '\n';
        print_usage(std::cerr);
        return 2;
    }
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--help" || std::string_view(argv[i]) == "-h") {
            print_command_help(std::cout, command);
            return 0;
        }
    }

    Options options;
    if (!parse_args(argc, argv, options)) {
        std::cerr << "Invalid arguments for command '" << command << "'\n";
        return fail_args();
    }
    if (options.format != "text" && options.format != "json") {
        std::cerr << "Invalid --format: " << options.format << " (expected text or json)\n";
        return fail_args();
    }
    if (command == "dashboard" && options.format == "json") {
        std::cerr << "dashboard does not support --format json\n";
        return fail_args();
    }

    // Positional validation per command.
    if ((command == "import" || command == "show") && options.positional.size() != 1) {
        std::cerr << command << " expects exactly one positional argument\n";
        return fail_args();
    }
    if ((command == "list" || command == "trend" || command == "overview" ||
         command == "dashboard") &&
        !options.positional.empty()) {
        std::cerr << command << " takes no positional arguments\n";
        return fail_args();
    }
    if (command == "dashboard" && options.output.empty()) {
        std::cerr << "dashboard requires --output <html_path>\n";
        return fail_args();
    }
    if (command != "dashboard" && !options.output.empty()) {
        std::cerr << "--output is only valid for dashboard\n";
        return fail_args();
    }
    if ((command == "import" || command == "show" || command == "overview") &&
        (options.filter.dataset_id.has_value() || options.filter.dataset_version.has_value() ||
         options.filter.model.has_value() || options.filter.started_from.has_value() ||
         options.filter.started_to.has_value())) {
        std::cerr << "filter options are only valid for list and trend\n";
        return fail_args();
    }
    if (command == "dashboard" &&
        (options.filter.dataset_id.has_value() || options.filter.dataset_version.has_value() ||
         options.filter.model.has_value() || options.filter.started_from.has_value() ||
         options.filter.started_to.has_value())) {
        std::cerr << "filter options are not valid for dashboard\n";
        return fail_args();
    }

    const bool is_read = command != "import";
    try {
        if (is_read && !history_database_exists(options.database)) {
            std::cerr << "ogk_history: history database not found: '" << options.database
                      << "' (import a run first)\n";
            return 3;
        }
        BenchmarkHistoryStore store(options.database);

        if (command == "import") {
            const ImportResult result = store.import_run(options.positional[0]);
            if (options.format == "json") {
                Json out = Json::object();
                out["schema_version"] = 1;
                out["outcome"] = to_string(result.outcome);
                out["run_id"] = result.run_id;
                out["task_count"] = result.task_count;
                std::cout << out.dump(2) << '\n';
            } else if (result.outcome == ImportOutcome::AlreadyExists) {
                std::cout << "Run " << result.run_id
                          << " already exists in history (identical artifacts); "
                             "nothing imported.\n";
            } else {
                std::cout << "Imported run " << result.run_id << " ("
                          << result.task_count << " task(s)) into "
                          << options.database << '\n';
            }
            return 0;
        }

        if (command == "list") {
            const std::vector<RunRecord> runs = store.list_runs(options.filter);
            if (options.format == "json") {
                Json out = Json::object();
                out["schema_version"] = 1;
                Json array = Json::array();
                for (const RunRecord& run : runs) {
                    array.push_back(run_record_to_json(run));
                }
                out["runs"] = std::move(array);
                std::cout << out.dump(2) << '\n';
            } else {
                print_runs_text(runs);
            }
            return 0;
        }

        if (command == "show") {
            const std::optional<RunDetail> detail = store.get_run(options.positional[0]);
            if (!detail.has_value()) {
                std::cerr << "ogk_history: run '" << options.positional[0]
                          << "' not found in history database\n";
                return 2;
            }
            if (options.format == "json") {
                std::cout << run_detail_to_json(*detail).dump(2) << '\n';
            } else {
                print_detail_text(*detail);
            }
            return 0;
        }

        if (command == "trend") {
            const TrendReport report = store.trend(options.filter);
            if (options.format == "json") {
                std::cout << trend_report_to_json(report).dump(2) << '\n';
            } else {
                print_trend_text(report);
            }
            return 0;
        }

        if (command == "overview") {
            const HistoryOverview overview = store.overview();
            if (options.format == "json") {
                std::cout << history_overview_to_json(overview).dump(2) << '\n';
            } else {
                print_overview_text(overview);
            }
            return 0;
        }

        // dashboard
        store.write_dashboard_html(options.output);
        std::cout << "Dashboard written to " << options.output << '\n';
        return 0;
    } catch (const HistoryError& error) {
        return error_exit(error);
    } catch (const std::exception& error) {
        std::cerr << "ogk_history: " << error.what() << '\n';
        return 3;
    }
}
