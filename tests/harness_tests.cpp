#include <ogk/harness/batch_runner.hpp>
#include <ogk/harness/evaluator.hpp>
#include <ogk/harness/harness_runner.hpp>
#include <ogk/harness/task_definition.hpp>
#include <ogk/harness/trajectory.hpp>

#include <ogk/env/environment.hpp>
#include <ogk/llm/chat_request.hpp>
#include <ogk/llm/chat_response.hpp>
#include <ogk/llm/llm_client.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/llm/tool_call.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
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
               ("ogk_harness_tests_" + std::to_string(stamp) + "_" +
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

class FakeEnvironment final : public ogk::env::Environment {
public:
    std::map<std::string, std::string> files;
    bool deny_reads = false;

    [[nodiscard]] std::string read_text(std::string_view path) override {
        if (deny_reads) {
            throw ogk::env::EnvironmentError(
                ogk::env::EnvironmentErrorKind::PermissionDenied, "denied");
        }
        const auto it = files.find(std::string(path));
        if (it == files.end()) {
            throw ogk::env::EnvironmentError(
                ogk::env::EnvironmentErrorKind::NotFound, "not found");
        }
        return it->second;
    }

    void write_text(std::string_view path, std::string_view content, bool) override {
        files[std::string(path)] = std::string(content);
    }

    [[nodiscard]] std::vector<std::byte> read_binary(std::string_view path) override {
        const std::string text = read_text(path);
        std::vector<std::byte> bytes;
        bytes.reserve(text.size());
        for (const char ch : text) {
            bytes.push_back(static_cast<std::byte>(ch));
        }
        return bytes;
    }

    [[nodiscard]] ogk::env::ProcessResult run_process(const ogk::env::ProcessRequest&) override {
        throw ogk::env::EnvironmentError(
            ogk::env::EnvironmentErrorKind::ExecutionFailed, "not supported in fake");
    }
};

class FakeLLMClient final : public ogk::llm::LLMClient {
public:
    struct Queued {
        ogk::llm::ChatResponse response;
        std::exception_ptr error;
    };

    void enqueue_response(ogk::llm::ChatResponse response) {
        queue_.push_back(Queued{std::move(response), nullptr});
    }

    void enqueue_error(std::exception_ptr error) {
        queue_.push_back(Queued{{}, std::move(error)});
    }

    ogk::llm::ChatResponse chat(const ogk::llm::ChatRequest&) override {
        if (queue_.empty()) {
            throw std::runtime_error("FakeLLMClient queue is empty");
        }
        auto item = std::move(queue_.front());
        queue_.erase(queue_.begin());
        if (item.error) {
            std::rethrow_exception(item.error);
        }
        return item.response;
    }

private:
    std::vector<Queued> queue_;
};

ogk::llm::ChatResponse make_direct(const std::string& text,
                                   std::optional<ogk::llm::Usage> usage = ogk::llm::Usage{10, 5}) {
    ogk::llm::ChatResponse response;
    response.message.role = ogk::llm::MessageRole::Assistant;
    response.message.content.push_back(ogk::llm::TextContent{text});
    response.finish_reason = "stop";
    response.usage = usage;
    return response;
}

ogk::llm::ChatResponse make_tool_call(const std::string& tool, const json& arguments) {
    ogk::llm::ChatResponse response;
    response.message.role = ogk::llm::MessageRole::Assistant;
    response.message.tool_calls.push_back(ogk::llm::ToolCall{std::nullopt, tool, arguments});
    response.finish_reason = "stop";
    response.usage = ogk::llm::Usage{15, 8};
    return response;
}

TaskDefinition make_task(const std::string& id, EvalType type,
                         const std::string& script, int max_steps = 10) {
    TaskDefinition task;
    task.id = id;
    task.description = "test task";
    task.instruction = "do the thing";
    task.eval_type = type;
    task.eval_script = script;
    task.max_steps = max_steps;
    return task;
}

json task_json(const std::string& id) {
    return {
        {"id", id},
        {"description", "desc"},
        {"instruction", "do it"},
        {"eval_type", "functional"},
        {"eval_script", "file_exists(\"result.txt\")"},
        {"max_steps", 5},
    };
}

HarnessConfig make_config(const std::filesystem::path& root) {
    HarnessConfig config;
    config.model = "fake-model";
    config.workspace_root = root;
    config.skills_directory = root / "no-skills";
    return config;
}

void expect_task_load_error(const json& value, TaskLoadError::Kind kind) {
    bool thrown = false;
    try {
        (void)TaskLoader::load_from_json(value);
    } catch (const TaskLoadError& error) {
        thrown = true;
        check(error.kind() == kind, "Unexpected TaskLoadError kind");
    }
    check(thrown, "Expected TaskLoadError");
}

} // namespace

int main() {
    int passed = 0;
    int failed = 0;

    // ---- WP5.2 TaskLoader ----
    run_test("TaskLoader parses valid array", []() {
        const auto tasks = TaskLoader::load_from_json(json::array({task_json("task_1"), task_json("task_2")}));
        check(tasks.size() == 2, "expected 2 tasks");
        check(tasks[0].id == "task_1" && tasks[0].max_steps == 5, "field mismatch");
        check(tasks[0].eval_type == EvalType::Functional, "eval_type mismatch");
    }, passed, failed);

    run_test("TaskLoader parses single object and tasks wrapper", []() {
        check(TaskLoader::load_from_json(task_json("solo")).size() == 1, "single object");
        const json wrapped = {{"tasks", json::array({task_json("w1")})}};
        check(TaskLoader::load_from_json(wrapped).size() == 1, "wrapper object");
    }, passed, failed);

    run_test("TaskLoader rejects missing field", []() {
        auto value = task_json("t1");
        value.erase("instruction");
        expect_task_load_error(value, TaskLoadError::Kind::ValidationError);
    }, passed, failed);

    run_test("TaskLoader rejects wrong types", []() {
        auto value = task_json("t1");
        value["max_steps"] = "ten";
        expect_task_load_error(value, TaskLoadError::Kind::ValidationError);
        auto value2 = task_json("t1");
        value2["id"] = 42;
        expect_task_load_error(value2, TaskLoadError::Kind::ValidationError);
    }, passed, failed);

    run_test("TaskLoader rejects empty and escaping ids", []() {
        expect_task_load_error(task_json(""), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("../evil"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("a/b"), TaskLoadError::Kind::ValidationError);
    }, passed, failed);

    run_test("TaskLoader rejects duplicate ids", []() {
        expect_task_load_error(json::array({task_json("dup"), task_json("dup")}),
                               TaskLoadError::Kind::DuplicateId);
    }, passed, failed);

    run_test("TaskLoader rejects invalid max_steps and eval_type", []() {
        auto zero = task_json("t1");
        zero["max_steps"] = 0;
        expect_task_load_error(zero, TaskLoadError::Kind::ValidationError);
        auto bad_type = task_json("t1");
        bad_type["eval_type"] = "shell";
        expect_task_load_error(bad_type, TaskLoadError::Kind::ValidationError);
    }, passed, failed);

    run_test("TaskLoader distinguishes parse error and missing file", []() {
        TempDir temp;
        const auto bad_file = temp.path / "bad.json";
        {
            std::ofstream out(bad_file);
            out << "{not json";
        }
        bool parse_seen = false;
        try {
            (void)TaskLoader::load_from_file(bad_file);
        } catch (const TaskLoadError& error) {
            parse_seen = error.kind() == TaskLoadError::Kind::ParseError;
        }
        check(parse_seen, "expected ParseError kind");

        bool io_seen = false;
        try {
            (void)TaskLoader::load_from_file(temp.path / "missing.json");
        } catch (const TaskLoadError& error) {
            io_seen = error.kind() == TaskLoadError::Kind::IoError;
        }
        check(io_seen, "expected IoError kind");
    }, passed, failed);

    run_test("TaskLoader loads valid file", []() {
        TempDir temp;
        const auto file = temp.path / "tasks.json";
        {
            std::ofstream out(file);
            out << json::array({task_json("from_file")}).dump();
        }
        const auto tasks = TaskLoader::load_from_file(file);
        check(tasks.size() == 1 && tasks[0].id == "from_file", "file load mismatch");
    }, passed, failed);

    // ---- WP5.3 Trajectory ----
    run_test("Trajectory serializes null tokens and saves file", []() {
        TempDir temp;
        Trajectory trajectory;
        trajectory.task_id = "task_1";
        trajectory.model = "fake-model";
        trajectory.termination_reason = "Completed";
        StepRecord step;
        step.step_id = 1;
        step.assistant_text = "hello";
        trajectory.steps.push_back(step);
        refresh_trajectory_token_total(trajectory);

        const json parsed = json::parse(trajectory.to_json_string());
        check(parsed["schema_version"] == 1, "schema_version");
        check(parsed["task_id"] == "task_1", "task_id");
        check(parsed["total_tokens"].is_null(), "total_tokens must be null");
        check(parsed["steps"][0]["input_tokens"].is_null(), "input_tokens must be null");
        check(parsed["steps"][0]["llm_latency_ms"].is_null(), "latency must be null");
        check(parsed["evaluation"].is_null(), "evaluation must be null");

        trajectory.save_to_file(temp.path);
        const auto saved = temp.path / "trajectory_task_1.json";
        check(std::filesystem::exists(saved), "trajectory file must exist");
        std::ifstream in(saved);
        const json reparsed = json::parse(in);
        check(reparsed["task_id"] == "task_1", "roundtrip task_id");
    }, passed, failed);

    run_test("Trajectory represents multi-tool step and statuses", []() {
        Trajectory trajectory;
        trajectory.task_id = "multi";
        StepRecord step;
        step.step_id = 1;
        step.actions.push_back(ToolActionRecord{"write_file", {{"path", "a.txt"}}});
        step.actions.push_back(ToolActionRecord{"calculator", {{"expression", "1+1"}}});
        ToolResultRecord r1;
        r1.tool_name = "write_file";
        r1.serialized_result = "{\"success\":true}";
        r1.status = ToolResultStatus::Executed;
        ToolResultRecord r2;
        r2.tool_name = "calculator";
        r2.serialized_result = "{\"success\":false,\"error\":{\"code\":\"PermissionDenied\"}}";
        r2.status = ToolResultStatus::Blocked;
        step.tool_results = {r1, r2};
        step.input_tokens = 10;
        step.output_tokens = 5;
        trajectory.steps.push_back(step);
        refresh_trajectory_token_total(trajectory);

        const json parsed = trajectory.to_json();
        check(parsed["steps"][0]["actions"].size() == 2, "two actions in one step");
        check(parsed["steps"][0]["tool_results"][0]["status"] == "executed", "executed status");
        check(parsed["steps"][0]["tool_results"][1]["status"] == "blocked", "blocked status");
        check(parsed["total_tokens"] == 15, "token total");
    }, passed, failed);

    run_test("Trajectory JSON is UTF-8 safe and contains no NaN/Infinity", []() {
        Trajectory trajectory;
        trajectory.task_id = "utf8";
        StepRecord step;
        step.step_id = 1;
        step.assistant_text = "Ket qua tieng Viet: 255";
        trajectory.steps.push_back(step);
        trajectory.evaluation = EvaluationResult{
            EvaluationStatus::Pass, "ok", std::numeric_limits<double>::infinity()};

        const std::string text = trajectory.to_json_string();
        check(text.find("Ket qua tieng Viet") != std::string::npos, "utf8 text survives");
        check(text.find("Infinity") == std::string::npos, "no Infinity token");
        check(text.find("NaN") == std::string::npos, "no NaN token");
        const json parsed = json::parse(text);
        check(parsed["evaluation"]["score"].is_null(), "non-finite score becomes null");
    }, passed, failed);

    run_test("Collector records steps, tools and termination", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_tool_call("write_file",
            {{"path", "result.txt"}, {"content", "255"}, {"overwrite", true}}));
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        auto trajectory = runner.run_task(
            make_task("collect_task", EvalType::Keyword, "done"));
        check(trajectory.steps.size() == 2, "expected 2 steps (tool round + final)");
        check(trajectory.steps[0].actions.size() == 1, "first step has one action");
        check(trajectory.steps[0].tool_results.size() == 1, "first step has one result");
        check(trajectory.steps[0].tool_results[0].status == ToolResultStatus::Executed,
              "write_file executed");
        check(trajectory.termination_reason.value_or("") == "Completed", "termination");
    }, passed, failed);

    // ---- WP5.4 KeywordEvaluator ----
    run_test("KeywordEvaluator pass/fail and case sensitivity", []() {
        const auto task = make_task("k1", EvalType::Keyword, "World");
        EvaluationContext ctx;
        ctx.final_response = "hello world";
        check(KeywordEvaluator(false).evaluate(task, ctx).status == EvaluationStatus::Pass,
              "case-insensitive pass");
        check(KeywordEvaluator(true).evaluate(task, ctx).status == EvaluationStatus::Fail,
              "case-sensitive fail");
        ctx.final_response = "hello";
        check(KeywordEvaluator(false).evaluate(task, ctx).status == EvaluationStatus::Fail,
              "missing keyword fails");
    }, passed, failed);

    run_test("KeywordEvaluator empty keyword is ERROR", []() {
        const auto task = make_task("k2", EvalType::Keyword, "  ");
        EvaluationContext ctx;
        ctx.final_response = "anything";
        check(KeywordEvaluator().evaluate(task, ctx).status == EvaluationStatus::Error,
              "empty keyword must be Error");
    }, passed, failed);

    // ---- WP5.4 FunctionalEvaluator ----
    run_test("FunctionalEvaluator file checks", []() {
        FakeEnvironment env;
        env.files["result.txt"] = "255";
        EvaluationContext ctx;
        ctx.environment = &env;

        auto eval = [&](const std::string& script) {
            return FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, script), ctx).status;
        };
        check(eval("file_exists(\"result.txt\")") == EvaluationStatus::Pass, "exists pass");
        check(eval("file_not_exists(\"result.txt\")") == EvaluationStatus::Fail, "not-exists fail");
        check(eval("file_contains(\"result.txt\", \"255\")") == EvaluationStatus::Pass, "contains pass");
        check(eval("file_contains(\"result.txt\", \"256\")") == EvaluationStatus::Fail, "contains fail");
        check(eval("file_equals(\"result.txt\", \"255\")") == EvaluationStatus::Pass, "equals pass");
        check(eval("file_equals(\"result.txt\", \"255 \")") == EvaluationStatus::Fail, "equals fail");
        check(eval("file_contains(\"missing.txt\", \"x\")") == EvaluationStatus::Fail,
              "missing file contains is Fail");
        check(eval("file_exists(\"result.txt\") || file_exists(\"nope.txt\")") ==
                  EvaluationStatus::Pass, "or pass");
        check(eval("!file_not_exists(\"result.txt\")") == EvaluationStatus::Pass, "not pass");
        check(eval("file_exists(\"result.txt\") && file_contains(\"result.txt\", \"25\")") ==
                  EvaluationStatus::Pass, "and pass");
    }, passed, failed);

    run_test("FunctionalEvaluator rejects invalid/unsupported/path-escaping DSL", []() {
        FakeEnvironment env;
        env.files["result.txt"] = "255";
        EvaluationContext ctx;
        ctx.environment = &env;
        auto eval = [&](const std::string& script) {
            return FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, script), ctx).status;
        };
        check(eval("file_exists(") == EvaluationStatus::Error, "syntax error");
        check(eval("delete_file(\"result.txt\")") == EvaluationStatus::Error, "unsupported fn");
        check(eval("file_exists(\"result.txt\") garbage") == EvaluationStatus::Error, "trailing garbage");
        check(eval("file_exists(\"../secret.txt\")") == EvaluationStatus::Error, "dotdot escape");
        check(eval("file_exists(\"/etc/passwd\")") == EvaluationStatus::Error, "absolute path");
        check(eval("") == EvaluationStatus::Error, "empty script");
    }, passed, failed);

    run_test("FunctionalEvaluator unreadable file and missing environment are ERROR", []() {
        FakeEnvironment env;
        env.files["result.txt"] = "255";
        env.deny_reads = true;
        EvaluationContext ctx;
        ctx.environment = &env;
        const auto denied = FunctionalEvaluator().evaluate(
            make_task("f", EvalType::Functional, "file_exists(\"result.txt\")"), ctx);
        check(denied.status == EvaluationStatus::Error, "unreadable must be Error");

        EvaluationContext no_env;
        const auto missing = FunctionalEvaluator().evaluate(
            make_task("f", EvalType::Functional, "file_exists(\"result.txt\")"), no_env);
        check(missing.status == EvaluationStatus::Error, "no environment must be Error");
    }, passed, failed);

    // ---- WP5.5 HarnessRunner ----
    run_test("HarnessRunner single keyword task passes with metadata", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("The answer is 255"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.run_id = "run-fixed";
        HarnessRunner runner(llm, config);

        auto trajectory = runner.run_task(make_task("task_001", EvalType::Keyword, "255"));
        check(trajectory.success, "trajectory success");
        check(trajectory.model == "fake-model", "model metadata");
        check(trajectory.task_id == "task_001", "task id");
        check(trajectory.evaluation.has_value() &&
                  trajectory.evaluation->status == EvaluationStatus::Pass,
              "evaluation pass");
        check(trajectory.total_time_ms.has_value(), "total time recorded");
        check(trajectory.steps.size() == 1, "one step");
        check(std::filesystem::exists(temp.path / "ws" / "run-fixed" / "task_001"),
              "workspace created under run id");
    }, passed, failed);

    run_test("HarnessRunner functional task via write_file tool", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_tool_call("write_file",
            {{"path", "result.txt"}, {"content", "255"}, {"overwrite", true}}));
        llm.enqueue_response(make_direct("done", ogk::llm::Usage{10, 5}));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        auto trajectory = runner.run_task(make_task(
            "task_func", EvalType::Functional, "file_contains(\"result.txt\", \"255\")"));
        check(trajectory.evaluation.has_value() &&
                  trajectory.evaluation->status == EvaluationStatus::Pass,
              "functional evaluation pass");
        check(trajectory.total_tokens.value_or(-1) == 38, "token total 23+15");
        check(trajectory.steps[0].llm_latency_ms.has_value(), "llm latency recorded");
    }, passed, failed);

    run_test("HarnessRunner workspace isolation between tasks", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_tool_call("write_file",
            {{"path", "result.txt"}, {"content", "255"}, {"overwrite", true}}));
        llm.enqueue_response(make_direct("done"));
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        auto first = runner.run_task(make_task(
            "iso_a", EvalType::Functional, "file_exists(\"result.txt\")"));
        check(first.evaluation->status == EvaluationStatus::Pass, "first task passes");

        auto second = runner.run_task(make_task(
            "iso_b", EvalType::Functional, "file_exists(\"result.txt\")"));
        check(second.evaluation->status == EvaluationStatus::Fail,
              "second task must not see first task file");
        check(second.steps.size() == 1, "observer state must not accumulate across tasks");
    }, passed, failed);

    run_test("HarnessRunner tool_allowlist excluding write_file blocks the tool", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_tool_call("write_file",
            {{"path", "result.txt"}, {"content", "255"}, {"overwrite", true}}));
        llm.enqueue_response(make_direct("done"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.tool_allowlist = {"calculator"};
        HarnessRunner runner(llm, config);

        auto trajectory = runner.run_task(make_task(
            "blocked_task", EvalType::Functional, "file_exists(\"result.txt\")"));
        check(trajectory.steps[0].tool_results[0].status == ToolResultStatus::Blocked,
              "denied tool must be Blocked");
        check(trajectory.evaluation->status == EvaluationStatus::Fail,
              "blocked write must fail functional evaluation");
    }, passed, failed);

    run_test("HarnessRunner respects per-task max_steps", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_tool_call("write_file",
            {{"path", "a.txt"}, {"content", "x"}, {"overwrite", true}}));
        llm.enqueue_response(make_tool_call("write_file",
            {{"path", "b.txt"}, {"content", "y"}, {"overwrite", true}}));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        auto trajectory = runner.run_task(make_task(
            "limited", EvalType::Keyword, "never", 1));
        check(trajectory.termination_reason.value_or("") == "MaxStepsReached",
              "max_steps=1 must stop after first tool round");
    }, passed, failed);

    run_test("HarnessRunner propagates bad_alloc from LLM", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_error(std::make_exception_ptr(std::bad_alloc()));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        bool propagated = false;
        try {
            (void)runner.run_task(make_task("boom", EvalType::Keyword, "x"));
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "bad_alloc must propagate out of run_task");
    }, passed, failed);

    run_test("HarnessRunner records trajectory export", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("hello"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        auto trajectory = runner.run_task(make_task("export_task", EvalType::Keyword, "hello"));
        trajectory.save_to_file(temp.path / "out");
        check(std::filesystem::exists(temp.path / "out" / "trajectory_export_task.json"),
              "exported file exists");
    }, passed, failed);

    // ---- WP5.6 BatchRunner / metrics ----
    run_test("compute_batch_summary metrics with partial tokens", []() {
        auto make_traj = [](EvaluationStatus status, long long time_ms,
                            std::optional<long long> tokens) {
            Trajectory t;
            t.evaluation = EvaluationResult{status, "m", std::nullopt};
            t.total_time_ms = time_ms;
            t.total_tokens = tokens;
            StepRecord step;
            step.llm_latency_ms = 10;
            t.steps.push_back(step);
            return t;
        };
        const std::vector<Trajectory> trajectories = {
            make_traj(EvaluationStatus::Pass, 100, 10),
            make_traj(EvaluationStatus::Fail, 200, 20),
            make_traj(EvaluationStatus::Error, 300, std::nullopt),
            make_traj(EvaluationStatus::Pass, 400, 30),
        };
        const auto summary = compute_batch_summary(trajectories);
        check(summary.total_tasks == 4 && summary.passed == 2 &&
                  summary.failed == 1 && summary.errors == 1, "counts");
        check(summary.overall_success_rate.has_value() &&
                  near(*summary.overall_success_rate, 50.0), "overall rate");
        check(summary.evaluable_success_rate.has_value() &&
                  near(*summary.evaluable_success_rate, 200.0 / 3.0), "evaluable rate");
        check(summary.average_task_time_ms.has_value() &&
                  near(*summary.average_task_time_ms, 250.0), "average time");
        check(summary.average_llm_latency_ms.has_value() &&
                  near(*summary.average_llm_latency_ms, 10.0), "average llm latency");
        check(!summary.total_tokens.has_value(), "partial tokens -> null total");
        check(summary.tasks_with_token_usage == 3, "token usage count");
    }, passed, failed);

    run_test("BatchRunner runs sequentially, continues past failures, writes summary", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("yes 1"));
        llm.enqueue_response(make_direct("no"));
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);

        const std::vector<TaskDefinition> tasks = {
            make_task("b1", EvalType::Keyword, "1"),
            make_task("b2", EvalType::Keyword, "1"),
            make_task("b3", EvalType::Functional, "shell_exec(\"x\")"),
        };
        auto result = batch.run(tasks, temp.path / "out");
        check(result.trajectories.size() == 3, "all tasks ran");
        check(result.summary.passed == 1 && result.summary.failed == 1 &&
                  result.summary.errors == 1, "batch counts");
        check(std::filesystem::exists(temp.path / "out" / "trajectory_b1.json"), "b1 file");
        check(std::filesystem::exists(temp.path / "out" / "trajectory_b3.json"), "b3 file");
        check(std::filesystem::exists(temp.path / "out" / "batch_summary.json"), "summary file");

        std::ifstream in(temp.path / "out" / "batch_summary.json");
        const json summary = json::parse(in);
        check(summary["total_tasks"] == 3 && summary["passed"] == 1, "summary json");
    }, passed, failed);

    run_test("BatchRunner empty batch and all-error metrics", []() {
        TempDir temp;
        FakeLLMClient llm;
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);

        auto empty = batch.run({}, temp.path / "empty_out");
        check(empty.summary.total_tasks == 0, "empty total");
        check(!empty.summary.overall_success_rate.has_value(), "empty overall null");
        check(!empty.summary.evaluable_success_rate.has_value(), "empty evaluable null");
        check(std::filesystem::exists(temp.path / "empty_out" / "batch_summary.json"),
              "empty summary file");

        Trajectory e1;
        e1.evaluation = EvaluationResult{EvaluationStatus::Error, "x", std::nullopt};
        Trajectory e2 = e1;
        const auto summary = compute_batch_summary({e1, e2});
        check(summary.errors == 2, "all error count");
        check(!summary.evaluable_success_rate.has_value(), "all-error evaluable null");
        check(summary.overall_success_rate.has_value() &&
                  near(*summary.overall_success_rate, 0.0), "all-error overall 0");
    }, passed, failed);

    run_test("WP6.1.2: repeated same-task run cannot see stale workspace file", []() {
        TempDir temp;
        const auto config = make_config(temp.path / "ws");
        const TaskDefinition task =
            make_task("repeat_task", EvalType::Functional, "file_exists(\"result.txt\")");

        {
            FakeLLMClient llm;
            llm.enqueue_response(make_tool_call(
                "write_file",
                json{{"path", "result.txt"}, {"content", "255"}, {"overwrite", true}}));
            llm.enqueue_response(make_direct("done"));
            HarnessRunner runner(llm, config);
            const auto trajectory = runner.run_task(task);
            check(trajectory.evaluation.has_value() &&
                      trajectory.evaluation->status == EvaluationStatus::Pass,
                  "first run creates the file and passes");
        }

        {
            FakeLLMClient llm;
            llm.enqueue_response(make_direct("done"));
            HarnessRunner runner(llm, config);
            const auto trajectory = runner.run_task(task);
            check(trajectory.evaluation.has_value() &&
                      trajectory.evaluation->status == EvaluationStatus::Fail,
                  "second run must not observe the stale file from the first run");
        }
    }, passed, failed);

    run_test("WP6.1.2: SQLite memory does not leak across repeated runs", []() {
        TempDir temp;
        const auto config = make_config(temp.path / "ws");

        {
            FakeLLMClient llm;
            llm.enqueue_response(make_tool_call(
                "memory_save",
                json{{"content", "secret-token-123"},
                     {"tags", json::array({"t1"})}}));
            llm.enqueue_response(make_direct("saved"));
            HarnessRunner runner(llm, config);
            const auto trajectory = runner.run_task(
                make_task("mem_task", EvalType::Keyword, "saved"));
            check(trajectory.evaluation.has_value() &&
                      trajectory.evaluation->status == EvaluationStatus::Pass,
                  "first run saves memory and passes");
        }

        {
            FakeLLMClient llm;
            llm.enqueue_response(make_tool_call(
                "memory_search",
                json{{"query", "secret-token-123"}, {"limit", 5}}));
            llm.enqueue_response(make_direct("searched"));
            HarnessRunner runner(llm, config);
            const auto trajectory = runner.run_task(
                make_task("mem_task", EvalType::Keyword, "searched"));
            check(!trajectory.steps.empty() && !trajectory.steps[0].tool_results.empty(),
                  "search result recorded");
            if (!trajectory.steps.empty() && !trajectory.steps[0].tool_results.empty()) {
                const auto& serialized =
                    trajectory.steps[0].tool_results[0].serialized_result;
                check(serialized.has_value() &&
                          serialized->find("secret-token-123") == std::string::npos,
                      "second run search must not return first run memory");
            }
        }
    }, passed, failed);

    run_test("WP6.1.3: repeated batch cannot see previous batch workspace state", []() {
        TempDir temp;
        const auto config = make_config(temp.path / "ws");
        const std::vector<TaskDefinition> tasks{
            make_task("batch_task", EvalType::Functional, "file_exists(\"result.txt\")")};

        {
            FakeLLMClient llm;
            llm.enqueue_response(make_tool_call(
                "write_file",
                json{{"path", "result.txt"}, {"content", "7"}, {"overwrite", true}}));
            llm.enqueue_response(make_direct("done"));
            HarnessRunner runner(llm, config);
            BatchRunner batch(runner);
            const auto result = batch.run(tasks, temp.path / "out1");
            check(result.summary.passed == 1, "first batch passes");
        }

        {
            FakeLLMClient llm;
            llm.enqueue_response(make_direct("done"));
            HarnessRunner runner(llm, config);
            BatchRunner batch(runner);
            const auto result = batch.run(tasks, temp.path / "out2");
            check(result.summary.failed == 1,
                  "second batch must not pass from stale workspace file");
        }
    }, passed, failed);

    run_test("WP6.1.4: export failure visible in summary and keeps evaluation semantics", []() {
        TempDir temp;
        const auto out = temp.path / "out";
        std::filesystem::create_directories(out / "trajectory_exp_task.json");

        FakeLLMClient llm;
        llm.enqueue_response(make_direct("yes"));
        llm.enqueue_response(make_direct("yes2"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        const auto result = batch.run(
            {make_task("exp_task", EvalType::Keyword, "yes"),
             make_task("ok_task", EvalType::Keyword, "yes2")},
            out);

        check(result.trajectories.size() == 2, "both tasks ran");
        check(result.trajectories[0].evaluation.has_value() &&
                  result.trajectories[0].evaluation->status == EvaluationStatus::Pass,
              "export failure must not change PASS evaluation");
        check(result.trajectories[0].error.has_value() &&
                  result.trajectories[0].error->find("Export failed") != std::string::npos,
              "export failure visible in returned trajectory");
        check(std::filesystem::exists(out / "trajectory_ok_task.json"),
              "other task still exported");

        check(result.summary.export_failures == 1, "struct counts the export failure");

        std::ifstream in(out / "batch_summary.json");
        const json summary = json::parse(in);
        check(summary.contains("export_failures") && summary["export_failures"] == 1,
              "export failure counted in batch_summary.json");
        check(summary["passed"] == 2 && summary["total_tasks"] == 2,
              "summary counts reflect evaluations");
    }, passed, failed);

    std::cout << "\nHarness tests: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
