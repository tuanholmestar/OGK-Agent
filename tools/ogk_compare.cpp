#include <ogk/harness/comparison.hpp>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void print_usage(std::ostream& out) {
    out << "Usage: ogk_compare <baseline_dir> <candidate_dir> [options]\n"
           "\n"
           "Compare two benchmark run directories (each containing\n"
           "run_manifest.json, batch_summary.json and trajectory_<task_id>.json).\n"
           "\n"
           "Options:\n"
           "  --format <text|json>            Report format on stdout (default: text)\n"
           "  --json-output <path>            Also write the JSON report to <path>\n"
           "                                  (refuses to overwrite an existing file)\n"
           "  --max-task-time-percent <pct>   Tolerated %% increase in average_task_time_ms\n"
           "  --max-llm-latency-percent <pct> Tolerated %% increase in average_llm_latency_ms\n"
           "  --max-token-percent <pct>       Tolerated %% increase in total_tokens\n"
           "  --help                          Show this help\n"
           "\n"
           "All thresholds default to 10 (percent). Delta percent is\n"
           "(candidate - baseline) / baseline * 100; a metric only counts as a\n"
           "regression when that increase is strictly greater than its threshold.\n"
           "\n"
           "Exit codes:\n"
           "  0  Comparison completed, no regression beyond thresholds\n"
           "  1  Regression detected (task status worsened or metric over threshold)\n"
           "  2  Input, configuration or runtime error\n";
}

bool parse_double(std::string_view text, double& value) {
    if (text.empty()) {
        return false;
    }
    try {
        std::size_t consumed = 0;
        value = std::stod(std::string(text), &consumed);
        return consumed == text.size();
    } catch (...) {
        return false;
    }
}

} // namespace

int main(int argc, char* argv[]) {
    std::vector<std::string> positional;
    std::string format = "text";
    std::string json_output;
    ogk::harness::ComparisonThresholds thresholds;

    const auto fail_args = [&]() {
        print_usage(std::cerr);
        return 2;
    };

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        std::string inline_value;
        const auto eq = arg.find('=');
        if (eq != std::string::npos && arg.starts_with("--")) {
            inline_value = arg.substr(eq + 1);
            arg = arg.substr(0, eq);
        }
        const auto take_value = [&](std::string& value) -> bool {
            if (!inline_value.empty() || eq != std::string::npos) {
                value = inline_value;
                return true;
            }
            if (i + 1 >= argc) {
                return false;
            }
            value = argv[++i];
            return true;
        };

        if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        }
        if (arg == "--format") {
            if (!take_value(format)) {
                return fail_args();
            }
        } else if (arg == "--json-output") {
            if (!take_value(json_output)) {
                return fail_args();
            }
        } else if (arg == "--max-task-time-percent") {
            std::string raw;
            if (!take_value(raw) || !parse_double(raw, thresholds.average_task_time_ms_percent)) {
                std::cerr << "Invalid value for --max-task-time-percent: " << raw << '\n';
                return fail_args();
            }
        } else if (arg == "--max-llm-latency-percent") {
            std::string raw;
            if (!take_value(raw) ||
                !parse_double(raw, thresholds.average_llm_latency_ms_percent)) {
                std::cerr << "Invalid value for --max-llm-latency-percent: " << raw << '\n';
                return fail_args();
            }
        } else if (arg == "--max-token-percent") {
            std::string raw;
            if (!take_value(raw) || !parse_double(raw, thresholds.total_tokens_percent)) {
                std::cerr << "Invalid value for --max-token-percent: " << raw << '\n';
                return fail_args();
            }
        } else if (arg.starts_with("-")) {
            std::cerr << "Unknown option: " << arg << '\n';
            return fail_args();
        } else {
            positional.push_back(std::move(arg));
        }
    }

    if (format != "text" && format != "json") {
        std::cerr << "Invalid --format: " << format << " (expected text or json)\n";
        return fail_args();
    }
    if (positional.size() != 2) {
        std::cerr << "Expected exactly two run directories (baseline and candidate)\n";
        return fail_args();
    }

    try {
        const ogk::harness::ComparisonReport report =
            ogk::harness::compare_runs(positional[0], positional[1], thresholds);
        if (!json_output.empty()) {
            ogk::harness::write_comparison_report_json(report, json_output);
        }
        if (format == "json") {
            std::cout << ogk::harness::comparison_report_to_json(report).dump(2) << '\n';
        } else {
            std::cout << ogk::harness::comparison_report_to_text(report);
        }
        return ogk::harness::comparison_exit_code(report);
    } catch (const ogk::harness::ComparisonError& error) {
        std::cerr << "ogk_compare: " << error.what() << '\n';
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "ogk_compare: " << error.what() << '\n';
        return 2;
    }
}
