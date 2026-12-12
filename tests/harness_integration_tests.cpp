#include <ogk/harness/batch_runner.hpp>
#include <ogk/harness/harness_runner.hpp>
#include <ogk/llm/ollama_client.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
#include <string>

namespace {

using json = nlohmann::json;

struct TempDir {
    std::filesystem::path path;

    TempDir() {
        static std::atomic<unsigned long long> counter{0};
        std::mt19937 rng{std::random_device{}()};
        path = std::filesystem::temp_directory_path() /
               ("ogk-harness-it-" + std::to_string(counter.fetch_add(1)) + "-" +
                std::to_string(rng()));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void check(bool condition, const char* message, bool& failed) {
    if (!condition) {
        std::cout << "  FAIL: " << message << '\n';
        failed = true;
    }
}

bool near(double a, double b) {
    return std::fabs(a - b) < 1e-9;
}

std::string test_base_url() {
    const char* base_url = std::getenv("OGK_TEST_BASE_URL");
    return base_url != nullptr ? base_url : "http://127.0.0.1:8000";
}

using ogk::harness::EvalType;
using ogk::harness::TaskDefinition;

void run_mixed_batch_test(bool& failed) {
    TempDir temp;
    const auto output = temp.path / "out";

    ogk::llm::OllamaClientConfig client_config;
    client_config.base_url = test_base_url();
    client_config.model = "mock-model";
    ogk::llm::OllamaClient client(client_config);

    ogk::harness::HarnessConfig harness_config;
    harness_config.model = "mock-model";
    harness_config.workspace_root = temp.path / "ws";
    harness_config.skills_directory = temp.path / "no-skills";
    ogk::harness::HarnessRunner runner(client, harness_config);
    ogk::harness::BatchRunner batch(runner);

    const std::vector<TaskDefinition> tasks{
        {"http-pass", "direct answer keyword pass", "Say hello",
         EvalType::Keyword, "Mock Ollama", 3},
        {"http-error", "HTTP 500 infra error", "__mock_http_error__ please fail",
         EvalType::Keyword, "Mock Ollama", 3},
        {"http-fail", "keyword absent fails", "Say hello",
         EvalType::Keyword, "absent-word-xyz", 3},
        {"http-tool", "tool call over HTTP", "__mock_tool_write__ create the file",
         EvalType::Functional, "file_contains(\"result.txt\", \"hello-http\")", 5},
    };

    const auto result = batch.run(tasks, output);
    const auto& trajectories = result.trajectories;

    check(trajectories.size() == 4, "all four tasks ran (batch continues past errors)", failed);
    if (trajectories.size() != 4) {
        return;
    }
    check(trajectories[0].task_id == "http-pass" && trajectories[1].task_id == "http-error" &&
              trajectories[2].task_id == "http-fail" && trajectories[3].task_id == "http-tool",
          "trajectory order matches task order", failed);

    check(trajectories[0].evaluation.has_value() &&
              trajectories[0].evaluation->status == ogk::harness::EvaluationStatus::Pass,
          "http-pass PASS over real HTTP", failed);
    check(trajectories[0].total_tokens.value_or(-1) == 18,
          "http-pass usage 10+8 recorded from HTTP response", failed);

    check(trajectories[1].termination_reason.has_value() &&
              *trajectories[1].termination_reason == "LLMError",
          "http-error terminates as LLMError (HTTP 500)", failed);
    check(!trajectories[1].total_tokens.has_value(),
          "http-error has no token usage", failed);

    check(trajectories[2].evaluation.has_value() &&
              trajectories[2].evaluation->status == ogk::harness::EvaluationStatus::Fail,
          "http-fail FAILs keyword evaluation", failed);

    check(trajectories[3].evaluation.has_value() &&
              trajectories[3].evaluation->status == ogk::harness::EvaluationStatus::Pass,
          "http-tool PASS after HTTP tool call", failed);
    check(trajectories[3].steps.size() == 2, "http-tool recorded two steps", failed);
    if (trajectories[3].steps.size() == 2) {
        const auto& first = trajectories[3].steps[0];
        check(!first.actions.empty() && first.actions[0].tool_name == "write_file",
              "http-tool first step called write_file", failed);
        check(!first.tool_results.empty() &&
                  first.tool_results[0].status == ogk::harness::ToolResultStatus::Executed,
              "http-tool write_file executed", failed);
    }
    check(trajectories[3].total_tokens.value_or(-1) == 36,
          "http-tool usage summed over two HTTP responses", failed);

    const auto& summary = result.summary;
    check(summary.total_tasks == 4, "summary total_tasks", failed);
    check(summary.passed == 2, "summary passed == 2", failed);
    check(summary.failed == 2, "summary failed == 2 (keyword fail + infra error task)", failed);
    check(summary.errors == 0, "summary errors == 0", failed);
    check(summary.export_failures == 0, "summary export_failures == 0", failed);
    check(summary.overall_success_rate.has_value() &&
              near(*summary.overall_success_rate, 50.0),
          "summary overall rate 50", failed);
    check(summary.evaluable_success_rate.has_value() &&
              near(*summary.evaluable_success_rate, 50.0),
          "summary evaluable rate 50", failed);
    check(summary.tasks_with_token_usage == 3, "three tasks report usage", failed);
    check(!summary.total_tokens.has_value(),
          "batch total tokens null while http-error has none", failed);

    for (const auto& task : tasks) {
        const auto file = output / ("trajectory_" + task.id + ".json");
        check(std::filesystem::exists(file), "trajectory file written for task", failed);
        if (std::filesystem::exists(file)) {
            std::ifstream in(file);
            const json doc = json::parse(in);
            check(doc.value("task_id", "") == task.id, "trajectory file task_id matches", failed);
            check(doc.value("schema_version", 0) == 1, "trajectory schema version 1", failed);
        }
    }

    std::ifstream summary_in(output / "batch_summary.json");
    check(summary_in.good(), "batch_summary.json written", failed);
    if (summary_in.good()) {
        const json doc = json::parse(summary_in);
        check(doc["total_tasks"] == 4 && doc["passed"] == 2 && doc["failed"] == 2 &&
                  doc["errors"] == 0 && doc["export_failures"] == 0,
              "batch_summary.json counts match returned summary", failed);
        check(doc["overall_success_rate"].is_number() &&
                  near(doc["overall_success_rate"].get<double>(), 50.0),
              "batch_summary.json overall rate", failed);
        check(doc["total_tokens"].is_null(), "batch_summary.json total_tokens null", failed);
    }
}

} // namespace

int main() {
    bool failed = false;
    try {
        run_mixed_batch_test(failed);
    } catch (const std::exception& error) {
        std::cout << "  FAIL: unexpected exception: " << error.what() << '\n';
        failed = true;
    }
    std::cout << (failed ? "Harness HTTP integration tests: FAILED\n"
                         : "Harness HTTP integration tests: PASSED\n");
    return failed ? 1 : 0;
}
