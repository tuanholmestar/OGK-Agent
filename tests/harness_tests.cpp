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
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <new>
#include <set>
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
    bool throw_bad_alloc = false;

    [[nodiscard]] std::string read_text(std::string_view path) override {
        if (throw_bad_alloc) {
            throw std::bad_alloc();
        }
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

    // Test-only seam: invoked at the start of every chat() call.
    std::function<void()> chat_hook;

    // Tool names offered to the LLM on each chat() call, in call order.
    // Lets tests assert which tools ToolPolicy exposes via HarnessRunner.
    std::vector<std::vector<std::string>> seen_tool_names;

    ogk::llm::ChatResponse chat(const ogk::llm::ChatRequest& request) override {
        std::vector<std::string> offered;
        offered.reserve(request.tools.size());
        for (const auto& tool : request.tools) {
            offered.push_back(tool.name);
        }
        seen_tool_names.push_back(std::move(offered));
        if (chat_hook) {
            chat_hook();
        }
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

bool first_request_offers_tool(const FakeLLMClient& llm, const std::string& name) {
    if (llm.seen_tool_names.empty()) {
        return false;
    }
    for (const auto& offered : llm.seen_tool_names.front()) {
        if (offered == name) {
            return true;
        }
    }
    return false;
}

// An existing canonical path, usable as a would-be executable argument.
// Reaching the Environment allowlist check requires the path to exist and
// be canonical, otherwise the failure would be NotFound instead.
std::filesystem::path existing_canonical_path() {
    return std::filesystem::canonical(std::filesystem::temp_directory_path());
}

// Harmless executable for the both-gates-allow case. On Linux this is the
// real /usr/bin/true (no arguments, no output, exit 0). Elsewhere the
// NativeEnvironment backend is unavailable by design, so any existing
// canonical path only needs to pass allowlist construction.
std::filesystem::path harmless_allowlisted_executable() {
#if defined(__linux__)
    return std::filesystem::canonical("/usr/bin/true");
#else
    return existing_canonical_path();
#endif
}

json first_tool_result_json(const Trajectory& trajectory) {
    check(!trajectory.steps.empty() && !trajectory.steps[0].tool_results.empty(),
          "a tool result must be recorded");
    const auto& record = trajectory.steps[0].tool_results[0];
    check(record.serialized_result.has_value(),
          "serialized tool result must be recorded");
    return json::parse(*record.serialized_result);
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

    // ---- WP6.2 F1: Validation helper and unified ID rules ----
    run_test("is_valid_workspace_id accepts valid IDs", []() {
        check(is_valid_workspace_id("task_001"), "simple alphanumeric with underscore");
        check(is_valid_workspace_id("a.b-c_d"), "mixed punctuation");
        check(is_valid_workspace_id(".hidden"), "leading dot hidden-style");
        check(is_valid_workspace_id("run-123-456-abcd"), "generated run ID format");
        check(is_valid_workspace_id("task1.task2"), "dot in middle");
        check(is_valid_workspace_id("UPPERCASE"), "uppercase");
        check(is_valid_workspace_id("lowercase"), "lowercase");
        check(is_valid_workspace_id("123numeric"), "numeric start");
    }, passed, failed);

    run_test("is_valid_workspace_id rejects empty and dot-only", []() {
        check(!is_valid_workspace_id(""), "empty");
        check(!is_valid_workspace_id("."), "single dot");
        check(!is_valid_workspace_id(".."), "double dot");
        check(!is_valid_workspace_id("..."), "triple dot");
    }, passed, failed);

    run_test("is_valid_workspace_id rejects trailing dot", []() {
        check(!is_valid_workspace_id("a."), "trailing dot");
        check(!is_valid_workspace_id("task."), "trailing dot on word");
    }, passed, failed);

    run_test("is_valid_workspace_id rejects path separators and colon", []() {
        check(!is_valid_workspace_id("a/b"), "forward slash");
        check(!is_valid_workspace_id("a\\b"), "backslash");
        check(!is_valid_workspace_id("a:b"), "colon");
        check(!is_valid_workspace_id("path/to"), "path-like");
    }, passed, failed);

    run_test("is_valid_workspace_id rejects reserved Windows names", []() {
        check(!is_valid_workspace_id("CON"), "CON");
        check(!is_valid_workspace_id("PRN"), "PRN");
        check(!is_valid_workspace_id("AUX"), "AUX");
        check(!is_valid_workspace_id("NUL"), "NUL");
        check(!is_valid_workspace_id("con"), "con lowercase");
        check(!is_valid_workspace_id("nul.txt"), "NUL with extension");
        check(!is_valid_workspace_id("COM1"), "COM1");
        check(!is_valid_workspace_id("COM9"), "COM9");
        check(!is_valid_workspace_id("com1.txt"), "COM1 with extension");
        check(!is_valid_workspace_id("LPT1"), "LPT1");
        check(!is_valid_workspace_id("LPT9"), "LPT9");
        check(!is_valid_workspace_id("lpt1.log"), "LPT1 with extension");
    }, passed, failed);

    run_test("is_valid_workspace_id rejects control characters and length > 255", []() {
        check(!is_valid_workspace_id("a\nb"), "newline");
        check(!is_valid_workspace_id("a\tb"), "tab");
        check(!is_valid_workspace_id("a\x00b"), "null byte");
        std::string long_id(256, 'a');
        check(!is_valid_workspace_id(long_id), "length 256");
        std::string max_id(255, 'a');
        check(is_valid_workspace_id(max_id), "length 255 accepted");
    }, passed, failed);

    run_test("TaskLoader uses unified validation for task_id", []() {
        expect_task_load_error(task_json(""), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("."), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json(".."), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("..."), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("a."), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("a/b"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("a\\b"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("a:b"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("CON"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("nul.txt"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("COM1"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("LPT9.txt"), TaskLoadError::Kind::ValidationError);
        expect_task_load_error(task_json("a\nb"), TaskLoadError::Kind::ValidationError);
        std::string long_id(256, 'a');
        json j = task_json("valid");
        j["id"] = long_id;
        expect_task_load_error(j, TaskLoadError::Kind::ValidationError);
    }, passed, failed);

    run_test("TaskLoader accepts valid IDs per unified rules", []() {
        check(TaskLoader::load_from_json(task_json("task_001")).size() == 1, "simple valid");
        check(TaskLoader::load_from_json(task_json("a.b-c_d")).size() == 1, "mixed punctuation");
        check(TaskLoader::load_from_json(task_json(".hidden")).size() == 1, "hidden-style");
        check(TaskLoader::load_from_json(task_json("run-123-456-abcd")).size() == 1, "run-like ID");
    }, passed, failed);

    run_test("HarnessConfig run_id validation uses unified rules", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("ok"));

        HarnessConfig config = make_config(temp.path / "ws");
        config.run_id = "valid-run";
        check([&]() {
            HarnessRunner runner(llm, config);
            return true;
        }(), "explicit valid run_id accepted");

        config.run_id = "";
        check([&]() {
            HarnessRunner runner(llm, config);
            return true;
        }(), "empty run_id means auto-generate");

        config.run_id = ".";
        bool threw = false;
        try {
            HarnessRunner runner(llm, config);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "dot-only run_id rejected");

        config.run_id = "a.";
        threw = false;
        try {
            HarnessRunner runner(llm, config);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "trailing dot run_id rejected");

        config.run_id = "a/b";
        threw = false;
        try {
            HarnessRunner runner(llm, config);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "slash run_id rejected");

        config.run_id = "CON";
        threw = false;
        try {
            HarnessRunner runner(llm, config);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "reserved name run_id rejected");
    }, passed, failed);

    run_test("HarnessRunner set_run_id uses unified rules", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("ok"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        runner.set_run_id("explicit-valid");
        check(runner.has_explicit_run_id(), "valid ID set");
        check(*runner.run_id_override() == "explicit-valid", "override value correct");

        bool threw = false;
        try {
            runner.set_run_id("bad/name");
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "invalid ID throws");
        check(runner.has_explicit_run_id(), "override unchanged after failed set");
        check(*runner.run_id_override() == "explicit-valid", "override preserved");

        runner.set_run_id("");
        check(!runner.has_explicit_run_id(), "empty string clears override");
    }, passed, failed);

    run_test("HarnessRunner task_id validation in run_task uses unified rules", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("ok"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        const auto bad_task = make_task("bad/name", EvalType::Keyword, "ok");
        bool threw = false;
        try {
            (void)runner.run_task(bad_task);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "invalid task_id throws in run_task");
    }, passed, failed);

    run_test("Trajectory save_to_file validates task_id", []() {
        TempDir temp;
        Trajectory trajectory;
        trajectory.task_id = "bad/name";
        trajectory.model = "m";

        bool threw = false;
        try {
            trajectory.save_to_file(temp.path);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "invalid task_id throws on save");

        trajectory.task_id = "valid_task";
        trajectory.save_to_file(temp.path);
        check(std::filesystem::exists(temp.path / "trajectory_valid_task.json"), "valid task_id saves");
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

    // ---- WP6.3 FunctionalEvaluator response predicates ----
    run_test("FunctionalEvaluator response predicates", []() {
        FakeEnvironment env;
        env.files["result.txt"] = "255";
        EvaluationContext ctx;
        ctx.environment = &env;
        ctx.final_response = "The answer is 42";

        auto eval = [&](const std::string& script) {
            return FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, script), ctx).status;
        };
        check(eval("response_contains(\"42\")") == EvaluationStatus::Pass, "contains pass");
        check(eval("response_contains(\"43\")") == EvaluationStatus::Fail, "contains fail");
        check(eval("response_not_contains(\"43\")") == EvaluationStatus::Pass,
              "not-contains pass");
        check(eval("response_not_contains(\"42\")") == EvaluationStatus::Fail,
              "not-contains fail");
        check(eval("response_equals(\"The answer is 42\")") == EvaluationStatus::Pass,
              "equals pass");
        check(eval("response_equals(\"42\")") == EvaluationStatus::Fail, "equals fail");
        check(eval("response_contains(\"the\")") == EvaluationStatus::Fail,
              "matching is case-sensitive");
        check(eval("response_equals(\"The answer is 42 \")") == EvaluationStatus::Fail,
              "equals does not trim the final response");
    }, passed, failed);

    run_test("FunctionalEvaluator response predicates combine with files and operators", []() {
        FakeEnvironment env;
        env.files["result.txt"] = "255";
        EvaluationContext ctx;
        ctx.environment = &env;
        ctx.final_response = "done 42";

        auto eval = [&](const std::string& script) {
            return FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, script), ctx).status;
        };
        check(eval("response_contains(\"42\") && file_exists(\"result.txt\")") ==
                  EvaluationStatus::Pass,
              "response && file pass");
        check(eval("response_contains(\"42\") && file_exists(\"nope.txt\")") ==
                  EvaluationStatus::Fail,
              "response && missing file fail");
        check(eval("response_contains(\"zzz\") || file_equals(\"result.txt\", \"255\")") ==
                  EvaluationStatus::Pass,
              "response || file pass");
        check(eval("!response_not_contains(\"done\")") == EvaluationStatus::Pass,
              "not of not-contains");
        check(eval("response_contains(\"42\") || file_exists(\"nope.txt\") && "
                   "response_contains(\"zzz\")") == EvaluationStatus::Pass,
              "&& binds tighter than ||");
        check(eval("(response_contains(\"42\") || file_exists(\"nope.txt\")) && "
                   "response_contains(\"zzz\")") == EvaluationStatus::Fail,
              "parentheses override precedence");
        check(eval("!(response_contains(\"42\") && file_exists(\"result.txt\"))") ==
                  EvaluationStatus::Fail,
              "not of true conjunction fails");
    }, passed, failed);

    run_test("FunctionalEvaluator response-only works without environment", []() {
        EvaluationContext ctx;
        ctx.final_response = "completed";
        auto eval = [&](const std::string& script) {
            return FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, script), ctx).status;
        };
        check(eval("response_contains(\"completed\")") == EvaluationStatus::Pass,
              "response-only contains without environment");
        check(eval("response_equals(\"completed\") && !response_contains(\"failed\")") ==
                  EvaluationStatus::Pass,
              "response-only combination without environment");
        check(eval("response_contains(\"completed\") && file_exists(\"result.txt\")") ==
                  EvaluationStatus::Error,
              "file predicate without environment is Error");
        check(eval("file_exists(\"result.txt\") || response_contains(\"completed\")") ==
                  EvaluationStatus::Error,
              "mixed expression without environment is Error");
        check(eval("response_contains(\"completed\") || file_exists(\"../bad.txt\")") ==
                  EvaluationStatus::Error,
              "malformed branch is Error even when short-circuit would pass");
        check(eval("!file_exists(\"result.txt\") || response_contains(\"completed\")") ==
                  EvaluationStatus::Error,
              "file predicate anywhere requires an environment");
    }, passed, failed);

    run_test("FunctionalEvaluator response predicate empty arguments and escaping", []() {
        EvaluationContext ctx;
        auto eval = [&](const std::string& script) {
            return FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, script), ctx).status;
        };
        ctx.final_response = "anything";
        check(eval("response_contains(\"\")") == EvaluationStatus::Error,
              "empty contains argument is Error");
        check(eval("response_not_contains(\"\")") == EvaluationStatus::Error,
              "empty not-contains argument is Error");
        check(eval("response_equals(\"\")") == EvaluationStatus::Error,
              "empty equals argument is Error");

        ctx.final_response = "line1\nline2";
        check(eval("response_contains(\"line1\\nline2\")") == EvaluationStatus::Pass,
              "newline escape matches");
        ctx.final_response = "say \"hi\"";
        check(eval("response_contains(\"say \\\"hi\\\"\")") == EvaluationStatus::Pass,
              "quote escape matches");
        ctx.final_response = "a\\b";
        check(eval("response_contains(\"a\\\\b\")") == EvaluationStatus::Pass,
              "backslash escape matches");
    }, passed, failed);

    run_test("FunctionalEvaluator diagnostics, malformed DSL, and bad_alloc", []() {
        FakeEnvironment env;
        env.files["result.txt"] = "255";
        EvaluationContext ctx;
        ctx.environment = &env;
        ctx.final_response = "nope";

        const auto failed = FunctionalEvaluator().evaluate(
            make_task("f", EvalType::Functional, "response_contains(\"42\")"), ctx);
        check(failed.status == EvaluationStatus::Fail, "failed predicate is Fail");
        check(failed.message.find("response_contains") != std::string::npos &&
                  failed.message.find("42") != std::string::npos,
              "failure message identifies the failed predicate");

        auto eval = [&](const std::string& script) {
            return FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, script), ctx).status;
        };
        check(eval("response_matches(\"x\")") == EvaluationStatus::Error,
              "unsupported response function is Error");
        check(eval("response_contains(\"x\"") == EvaluationStatus::Error,
              "unterminated call is Error");
        check(eval("response_contains(x)") == EvaluationStatus::Error,
              "unquoted argument is Error");
        check(eval("response_contains(\"x\") garbage") == EvaluationStatus::Error,
              "trailing garbage is Error");

        env.throw_bad_alloc = true;
        bool propagated = false;
        try {
            (void)FunctionalEvaluator().evaluate(
                make_task("f", EvalType::Functional, "file_exists(\"result.txt\")"), ctx);
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "std::bad_alloc from the environment propagates");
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

    run_test("HarnessRunner default config does not offer or run exec", []() {
        TempDir temp;
        FakeLLMClient llm;
        // The fake LLM ignores the offered definitions and emits the call
        // anyway, so this also covers direct execution under the default
        // ToolPolicy (which must deny "exec").
        llm.enqueue_response(make_tool_call("exec",
            {{"executable", existing_canonical_path().string()},
             {"arguments", json::array()}}));
        llm.enqueue_response(make_direct("done"));
        // make_config leaves tool_allowlist empty (default list without
        // "exec") and executable_allowlist empty.
        HarnessRunner runner(llm, make_config(temp.path / "ws"));

        auto trajectory = runner.run_task(make_task(
            "exec_default", EvalType::Keyword, "done"));
        check(!llm.seen_tool_names.empty(), "LLM must have been called");
        check(first_request_offers_tool(llm, "calculator"),
              "default tools must be offered (capture sanity check)");
        check(!first_request_offers_tool(llm, "exec"),
              "default config must not offer exec to the LLM");
        check(trajectory.steps[0].tool_results[0].status == ToolResultStatus::Blocked,
              "policy-denied exec must be Blocked");
        const json result = first_tool_result_json(trajectory);
        check(result["success"] == false &&
                  result["error"]["code"] == "PERMISSION_DENIED",
              "default config must deny exec with PERMISSION_DENIED");
        check(result["error"]["message"] == "Tool execution is not permitted",
              "denial must come from ToolPolicy in the registry");
    }, passed, failed);

    run_test("HarnessRunner exec allowed by policy but not by executable allowlist is denied", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_tool_call("exec",
            {{"executable", existing_canonical_path().string()},
             {"arguments", json::array()}}));
        llm.enqueue_response(make_direct("done"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.tool_allowlist = {"exec"};
        // executable_allowlist intentionally left empty: the Environment
        // layer must still refuse to launch anything.
        HarnessRunner runner(llm, config);

        auto trajectory = runner.run_task(make_task(
            "exec_no_allowlist", EvalType::Keyword, "done"));
        check(first_request_offers_tool(llm, "exec"),
              "policy-allowed exec must be offered to the LLM");
        const json result = first_tool_result_json(trajectory);
        check(result["success"] == false, "exec must not succeed");
#if defined(__linux__)
        // The Linux allowlist check runs before fork, so no process is
        // launched; the denial surfaces as PERMISSION_DENIED.
        check(trajectory.steps[0].tool_results[0].status == ToolResultStatus::Blocked,
              "allowlist-denied exec must be Blocked");
        check(result["error"]["code"] == "PERMISSION_DENIED",
              "empty executable allowlist must deny with PERMISSION_DENIED");
        check(result["error"]["message"] == "Process execution is not permitted",
              "denial must come from the Environment allowlist via ExecTool");
#else
        // Non-Linux NativeEnvironment reports ResourceUnavailable before
        // any process launch.
        check(trajectory.steps[0].tool_results[0].status == ToolResultStatus::Failed,
              "unavailable backend must be Failed");
        check(result["error"]["code"] == "RESOURCE_UNAVAILABLE",
              "non-Linux backend must report RESOURCE_UNAVAILABLE");
        check(result["error"]["message"] ==
                  "Process execution is unavailable on this platform",
              "denial must come from the unavailable backend via ExecTool");
#endif
    }, passed, failed);

    run_test("HarnessRunner exec passes both gates when fully configured", []() {
        TempDir temp;
        FakeLLMClient llm;
        const std::filesystem::path executable = harmless_allowlisted_executable();
        llm.enqueue_response(make_tool_call("exec",
            {{"executable", executable.string()},
             {"arguments", json::array()}}));
        llm.enqueue_response(make_direct("done"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.tool_allowlist = {"exec"};
        config.executable_allowlist = {executable};
        HarnessRunner runner(llm, config);

        auto trajectory = runner.run_task(make_task(
            "exec_allowed", EvalType::Keyword, "done"));
        check(first_request_offers_tool(llm, "exec"),
              "fully configured exec must be offered to the LLM");
        const json result = first_tool_result_json(trajectory);
#if defined(__linux__)
        // /usr/bin/true with no arguments: a real harmless process
        // through the real NativeEnvironment (HarnessRunner has no
        // FakeEnvironment seam), succeeding with exit code 0.
        check(trajectory.steps[0].tool_results[0].status == ToolResultStatus::Executed,
              "fully configured exec must execute");
        check(result["success"] == true, "exec result must succeed");
        check(result["data"]["exit_code"] == 0, "true must exit 0");
        check(result["data"]["stdout"] == "", "true writes no stdout");
        check(result["data"]["stderr"] == "", "true writes no stderr");
        check(result["data"]["truncated"] == false &&
                  result["data"]["response_truncated"] == false,
              "empty output must not be truncated");
#else
        // Passing both gates reaches the Environment layer, which is
        // unavailable by design off Linux: RESOURCE_UNAVAILABLE proves
        // the request got past ToolPolicy and the allowlist wiring.
        check(trajectory.steps[0].tool_results[0].status == ToolResultStatus::Failed,
              "unavailable backend must be Failed");
        check(result["success"] == false &&
                  result["error"]["code"] == "RESOURCE_UNAVAILABLE",
              "request must reach the unavailable backend");
#endif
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

    run_test("WP6.2 Output isolation: existing directory throws and preserves artifacts", []() {
        TempDir temp;
        const auto out = temp.path / "out";
        std::filesystem::create_directories(out / "trajectory_exp_task.json");

        FakeLLMClient llm;
        llm.enqueue_response(make_direct("yes"));
        llm.enqueue_response(make_direct("yes2"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);

        // With stricter output isolation, running into an existing directory should throw
        bool threw = false;
        try {
            batch.run(
                {make_task("exp_task", EvalType::Keyword, "yes"),
                 make_task("ok_task", EvalType::Keyword, "yes2")},
                out);
        } catch (const std::runtime_error& error) {
            threw = true;
            check(std::string(error.what()).find("already exists") != std::string::npos,
                  "error message mentions existing directory");
        }
        check(threw, "run into existing directory throws");

        // First run artifacts preserved
        check(std::filesystem::exists(out / "trajectory_exp_task.json"),
              "pre-existing artifact preserved");
    }, passed, failed);

    run_test("WP6.1.4: export failure visible in summary and keeps evaluation semantics", []() {
        TempDir temp;
        const auto out = temp.path / "out";

        FakeLLMClient llm;
        llm.enqueue_response(make_direct("yes"));
        llm.enqueue_response(make_direct("yes2"));

        // Deterministically force the first task's trajectory export to fail:
        // during the first LLM call, create a directory at the path where
        // BatchRunner will later write trajectory_exp_task.json. Opening that
        // path as a file then fails on both Windows and Linux, without
        // relying on permission bits or any production test seam.
        bool blocked = false;
        llm.chat_hook = [&]() {
            if (!blocked) {
                blocked = true;
                std::filesystem::create_directories(out / "trajectory_exp_task.json");
            }
        };

        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        const auto result = batch.run(
            {make_task("exp_task", EvalType::Keyword, "yes"),
             make_task("ok_task", EvalType::Keyword, "yes2")},
            out);

        check(blocked, "export-blocking directory was created during the run");
        check(result.trajectories.size() == 2, "both tasks ran");
        check(result.trajectories[0].evaluation.has_value() &&
                  result.trajectories[0].evaluation->status == EvaluationStatus::Pass,
              "export failure must not change PASS evaluation");
        check(result.trajectories[0].error.has_value() &&
                  result.trajectories[0].error->find("Export failed") != std::string::npos,
              "export failure visible in returned trajectory");
        check(!result.trajectories[1].error.has_value() ||
                  result.trajectories[1].error->find("Export failed") == std::string::npos,
              "second task has no export failure");
        check(std::filesystem::exists(out / "trajectory_ok_task.json"),
              "other task still exported");

        check(result.summary.export_failures == 1, "struct counts the export failure");
        check(result.summary.passed == 2 && result.summary.total_tasks == 2,
              "summary counts reflect evaluations");

        std::ifstream in(out / "batch_summary.json");
        const json summary = json::parse(in);
        check(summary.contains("export_failures") && summary["export_failures"] == 1,
              "export failure counted in batch_summary.json");
        check(summary["passed"] == 2 && summary["total_tasks"] == 2,
              "serialized summary counts reflect evaluations");
    }, passed, failed);

    // ---- WP6.2 F2: Run ID lifecycle tests ----

    run_test("WP6.2 F2-A: runner without explicit run_id restores auto mode after exception", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_error(std::make_exception_ptr(std::bad_alloc()));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        check(!runner.has_explicit_run_id(), "initially no explicit run_id");

        bool propagated = false;
        try {
            (void)runner.run_task(make_task("boom", EvalType::Keyword, "x"));
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "bad_alloc must propagate");
        check(!runner.has_explicit_run_id(),
              "after exception, runner must not have auto-generated override");
    }, passed, failed);

    run_test("WP6.2 F2-A: runner with explicit run_id preserves it after exception", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_error(std::make_exception_ptr(std::bad_alloc()));
        HarnessConfig config = make_config(temp.path / "ws");
        config.run_id = "exp-fixed";
        HarnessRunner runner(llm, config);
        check(runner.has_explicit_run_id(), "initially has explicit run_id");
        check(*runner.run_id_override() == "exp-fixed", "explicit ID correct");

        bool propagated = false;
        try {
            (void)runner.run_task(make_task("boom", EvalType::Keyword, "x"));
        } catch (const std::bad_alloc&) {
            propagated = true;
        }
        check(propagated, "bad_alloc must propagate");
        check(runner.has_explicit_run_id(), "explicit run_id preserved after exception");
        check(*runner.run_id_override() == "exp-fixed", "explicit ID unchanged");
    }, passed, failed);

    run_test("WP6.2 F2-B: explicit run_id used for all tasks in batch", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        llm.enqueue_response(make_direct("done"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.run_id = "exp-fixed";
        HarnessRunner runner(llm, config);
        BatchRunner batch(runner);

        const std::vector<TaskDefinition> tasks = {
            make_task("t1", EvalType::Keyword, "done"),
            make_task("t2", EvalType::Keyword, "done"),
        };
        auto result = batch.run(tasks, temp.path / "out");

        check(result.trajectories.size() == 2, "both tasks ran");
        const auto ws_root = temp.path / "ws" / "exp-fixed";
        check(std::filesystem::exists(ws_root / "t1"), "task t1 workspace under exp-fixed");
        check(std::filesystem::exists(ws_root / "t2"), "task t2 workspace under exp-fixed");
        check(!std::filesystem::exists(temp.path / "ws" / "run-"), "no auto-generated run dir");
        check(runner.has_explicit_run_id(), "explicit run_id not cleared after batch");
        check(*runner.run_id_override() == "exp-fixed", "explicit ID unchanged");
    }, passed, failed);

    run_test("WP6.2 F2-C: reuse same runner for two batches gets different auto run_ids", []() {
        TempDir temp;
        FakeLLMClient llm1;
        llm1.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm1, make_config(temp.path / "ws"));
        BatchRunner batch(runner);

        const std::vector<TaskDefinition> tasks = {make_task("t1", EvalType::Keyword, "done")};

        auto result1 = batch.run(tasks, temp.path / "out1");
        check(result1.trajectories.size() == 1, "first batch ran");

        // Find the auto-generated run_id from first batch
        std::string first_run_id;
        for (const auto& entry : std::filesystem::directory_iterator(temp.path / "ws")) {
            if (entry.is_directory() && entry.path().filename().string().rfind("run-", 0) == 0) {
                first_run_id = entry.path().filename().string();
                break;
            }
        }
        check(!first_run_id.empty(), "first batch created auto run_id");

        FakeLLMClient llm2;
        llm2.enqueue_response(make_direct("done"));
        auto result2 = batch.run(tasks, temp.path / "out2");
        check(result2.trajectories.size() == 1, "second batch ran");

        // Find the auto-generated run_id from second batch
        std::string second_run_id;
        for (const auto& entry : std::filesystem::directory_iterator(temp.path / "ws")) {
            const std::string name = entry.path().filename().string();
            if (entry.is_directory() && name.rfind("run-", 0) == 0 && name != first_run_id) {
                second_run_id = name;
                break;
            }
        }
        check(!second_run_id.empty(), "second batch created different auto run_id");
        check(second_run_id != first_run_id, "run_ids must differ between batches");

        // Verify task workspace isolation
        check(std::filesystem::exists(temp.path / "ws" / first_run_id / "t1"), "first task workspace exists");
        check(std::filesystem::exists(temp.path / "ws" / second_run_id / "t1"), "second task workspace exists");

        // Second task must not see first task's files
        FakeLLMClient llm3;
        llm3.enqueue_response(make_direct("done"));
        auto trajectory = runner.run_task(make_task("t1", EvalType::Functional, "file_exists(\"result.txt\")"));
        check(trajectory.evaluation.has_value() &&
                  trajectory.evaluation->status == EvaluationStatus::Fail,
              "third run must not see files from previous auto run_ids");
    }, passed, failed);

    // ---- WP6.2 Dataset and Manifest Tests ----

    const std::string dataset_path = std::string(OGK_TEST_DATASET_DIR) + "/benchmarks/ogk-core/dataset.json";

    run_test("WP6.2 Dataset: load ogk-core dataset successfully", [&dataset_path]() {
        const auto tasks = TaskLoader::load_from_file(dataset_path);
        check(tasks.size() == 11, "dataset has 11 tasks");
    }, passed, failed);

    run_test("WP6.2 Dataset: all task IDs unique", [&dataset_path]() {
        const auto tasks = TaskLoader::load_from_file(dataset_path);
        std::set<std::string> ids;
        for (const auto& task : tasks) {
            check(ids.insert(task.id).second, "duplicate task id: " + task.id);
        }
    }, passed, failed);

    run_test("WP6.2 Dataset: difficulty map covers all 11 tasks", [&dataset_path]() {
        std::ifstream in(dataset_path);
        const json dataset = json::parse(in);
        const auto& difficulties = dataset["dataset"]["difficulties"];
        check(difficulties.size() == 11, "difficulty map has 11 entries");
        std::set<std::string> task_ids;
        for (const auto& task : TaskLoader::load_from_file(dataset_path)) {
            task_ids.insert(task.id);
        }
        for (const auto& [id, diff] : difficulties.items()) {
            check(task_ids.count(id) > 0, "difficulty references existing task: " + id);
        }
    }, passed, failed);

    run_test("WP6.2 Dataset: correct difficulty distribution", [&dataset_path]() {
        std::ifstream in(dataset_path);
        const json dataset = json::parse(in);
        const auto& difficulties = dataset["dataset"]["difficulties"];
        int easy = 0, medium = 0, hard = 0;
        for (const auto& [id, diff] : difficulties.items()) {
            const std::string d = diff.get<std::string>();
            if (d == "easy") ++easy;
            else if (d == "medium") ++medium;
            else if (d == "hard") ++hard;
            else check(false, "unknown difficulty: " + d);
        }
        check(easy == 5, "5 easy tasks");
        check(medium == 4, "4 medium tasks");
        check(hard == 2, "2 hard tasks");
    }, passed, failed);

    run_test("WP6.2 Dataset: task_count matches actual task count", [&dataset_path]() {
        std::ifstream in(dataset_path);
        const json dataset = json::parse(in);
        const auto tasks = TaskLoader::load_from_file(dataset_path);
        check(dataset["dataset"]["task_count"].get<int>() == static_cast<int>(tasks.size()),
              "task_count matches actual");
    }, passed, failed);

    run_test("WP6.2 Dataset: all evaluation scripts valid", [&dataset_path]() {
        const auto tasks = TaskLoader::load_from_file(dataset_path);
        for (const auto& task : tasks) {
            check(!task.eval_script.empty(), "eval_script not empty for " + task.id);
            check(task.eval_type == EvalType::Keyword || task.eval_type == EvalType::Functional,
                  "eval_type valid for " + task.id);
            check(task.max_steps > 0 && task.max_steps <= 1000000,
                  "max_steps reasonable for " + task.id);
        }
        const TaskDefinition* journal = nullptr;
        for (const auto& task : tasks) {
            if (task.id == "journal-synthesis") {
                journal = &task;
            }
        }
        check(journal != nullptr, "journal-synthesis task exists");
        check(journal->eval_script ==
                  "file_contains(\"journal.txt\", \"Q3 budget\") && "
                  "file_contains(\"journal.txt\", \"approved\") && "
                  "file_contains(\"journal.txt\", \"launch the project in October\")",
              "journal-synthesis evaluator requires both facts");
    }, passed, failed);

    run_test("WP6.2 Output isolation: two runs produce separate output directories", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks = std::vector{make_task("iso_test", EvalType::Keyword, "done")};

        auto result1 = batch.run(tasks, temp.path / "out1");
        check(result1.trajectories.size() == 1, "first run");

        auto result2 = batch.run(tasks, temp.path / "out2");
        check(result2.trajectories.size() == 1, "second run");

        check(std::filesystem::exists(temp.path / "out1" / "trajectory_iso_test.json"),
              "first output exists");
        check(std::filesystem::exists(temp.path / "out2" / "trajectory_iso_test.json"),
              "second output exists");
        check(std::filesystem::exists(temp.path / "out1" / "run_manifest.json"),
              "first manifest exists");
        check(std::filesystem::exists(temp.path / "out2" / "run_manifest.json"),
              "second manifest exists");
    }, passed, failed);

    run_test("WP6.2 Output isolation: second run into existing directory throws", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks = std::vector{make_task("iso_test", EvalType::Keyword, "done")};

        batch.run(tasks, temp.path / "out_collision");

        bool threw = false;
        try {
            batch.run(tasks, temp.path / "out_collision");
        } catch (const std::runtime_error& error) {
            threw = true;
            check(std::string(error.what()).find("already exists") != std::string::npos,
                  "error message mentions existing directory");
        }
        check(threw, "second run into same directory throws");

        check(std::filesystem::exists(temp.path / "out_collision" / "trajectory_iso_test.json"),
              "first run artifacts preserved");
    }, passed, failed);

    run_test("WP6.2 Output isolation: existing empty directory blocks second run", []() {
        TempDir temp;
        std::filesystem::create_directories(temp.path / "out_empty");

        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks = std::vector{make_task("iso_test", EvalType::Keyword, "done")};

        bool threw = false;
        try {
            batch.run(tasks, temp.path / "out_empty");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "existing empty directory blocks run");
    }, passed, failed);

    run_test("WP6.2 Output isolation: existing non-empty directory with artifacts blocks run", []() {
        TempDir temp;
        std::filesystem::create_directories(temp.path / "out_partial");
        std::ofstream traj(temp.path / "out_partial" / "trajectory_some_task.json");
        traj << "{}";

        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks = std::vector{make_task("iso_test", EvalType::Keyword, "done")};

        bool threw = false;
        try {
            batch.run(tasks, temp.path / "out_partial");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "directory with existing trajectory blocks run");
    }, passed, failed);

    run_test("WP6.2 Manifest: all required fields present", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks = std::vector{make_task("manifest_test", EvalType::Keyword, "done")};
        batch.run(tasks, temp.path / "out_manifest");

        std::ifstream in(temp.path / "out_manifest" / "run_manifest.json");
        check(in.good(), "manifest file exists");
        json manifest = json::parse(in);

        check(manifest["schema_version"] == 1, "schema_version");
        check(!manifest["run_id"].get<std::string>().empty(), "run_id");
        check(!manifest["started_at"].get<std::string>().empty(), "started_at");
        check(manifest["dataset"].is_object(), "dataset object");
        check(manifest["dataset"]["dataset_id"] == "ogk-core", "dataset_id");
        check(manifest["dataset"]["version"] == "1.0.0", "dataset version");
        check(manifest["dataset"]["task_count"] == 1, "task_count");
        check(manifest["dataset"]["tasks_hash"].is_string(), "tasks_hash");
        check(manifest["model"]["configured"] == "fake-model", "model configured");
        check(manifest["agent_config"]["max_steps"] == 10, "max_steps");
        check(manifest["agent_config"]["max_tool_calls"] == 20, "max_tool_calls");
        check(manifest["agent_config"]["chat_options"]["temperature"].is_null(), "temperature null");
        check(manifest["agent_config"]["chat_options"]["seed"].is_null(), "seed null");
        check(manifest["agent_config"]["chat_options"]["top_p"].is_null(), "top_p null");
        check(manifest["agent_config"]["chat_options"]["num_ctx"].is_null(), "num_ctx null");
        check(manifest["agent_config"]["chat_options"]["max_tokens"].is_null(), "max_tokens null");
        check(manifest["agent_config"]["chat_options"]["stop"].is_array(), "stop array");
        check(manifest["agent_config"]["loop"]["generic_warning"] == 3, "loop warning");
        check(manifest["agent_config"]["context_warning_ratio"] == 0.8, "context warning ratio");
        check(manifest["tools"]["allowlist"].is_array(), "tools allowlist");
        check(std::filesystem::path(manifest["skills"]["directory"].get<std::string>()).filename() == "no-skills",
              "skills directory matches config");
        check(manifest["skills"]["count"].is_number(), "skills count");
        check(manifest["skills"]["fingerprint"].is_string(), "skills fingerprint");
        check(manifest["git_commit"].is_null() || manifest["git_commit"].is_string(), "git_commit null or string");
        check(manifest["platform"]["os"].is_string(), "platform os");
        check(manifest["platform"]["arch"].is_string(), "platform arch");
        check(!manifest.contains("base_url"), "no base_url in manifest");
    }, passed, failed);

    run_test("WP6.2 Manifest: run_id matches explicit run_id", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.run_id = "exp-manifest-run";
        HarnessRunner runner(llm, config);
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks = std::vector{make_task("manifest_test", EvalType::Keyword, "done")};
        batch.run(tasks, temp.path / "out_manifest");

        std::ifstream in(temp.path / "out_manifest" / "run_manifest.json");
        json manifest = json::parse(in);
        check(manifest["run_id"] == "exp-manifest-run", "manifest run_id matches explicit");
    }, passed, failed);

    run_test("WP6.2 Manifest: tasks_hash stable for same input", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks = std::vector{make_task("hash_test", EvalType::Keyword, "done")};
        batch.run(tasks, temp.path / "out1");

        std::ifstream in1(temp.path / "out1" / "run_manifest.json");
        json manifest1 = json::parse(in1);
        const std::string hash1 = manifest1["dataset"]["tasks_hash"].get<std::string>();

        FakeLLMClient llm2;
        llm2.enqueue_response(make_direct("done"));
        HarnessRunner runner2(llm2, make_config(temp.path / "ws"));
        BatchRunner batch2(runner2);
        batch2.set_dataset_info({"ogk-core", "1.0.0"});

        batch2.run(tasks, temp.path / "out2");

        std::ifstream in2(temp.path / "out2" / "run_manifest.json");
        json manifest2 = json::parse(in2);
        const std::string hash2 = manifest2["dataset"]["tasks_hash"].get<std::string>();

        check(hash1 == hash2, "tasks_hash stable across runs");
    }, passed, failed);

    run_test("WP6.2 Manifest: tasks_hash changes when instruction changes", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks1 = std::vector{make_task("hash_test", EvalType::Keyword, "done")};
        batch.run(tasks1, temp.path / "out1");

        std::ifstream in1(temp.path / "out1" / "run_manifest.json");
        json manifest1 = json::parse(in1);
        const std::string hash1 = manifest1["dataset"]["tasks_hash"].get<std::string>();

        FakeLLMClient llm2;
        llm2.enqueue_response(make_direct("done"));
        HarnessRunner runner2(llm2, make_config(temp.path / "ws"));
        BatchRunner batch2(runner2);
        batch2.set_dataset_info({"ogk-core", "1.0.0"});

        const auto tasks2 = std::vector{make_task("hash_test", EvalType::Keyword, "different instruction")};
        batch2.run(tasks2, temp.path / "out2");

        std::ifstream in2(temp.path / "out2" / "run_manifest.json");
        json manifest2 = json::parse(in2);
        const std::string hash2 = manifest2["dataset"]["tasks_hash"].get<std::string>();

        check(hash1 != hash2, "tasks_hash differs when instruction changes");
    }, passed, failed);

    run_test("WP6.2 Manifest: skills fingerprint changes with content", []() {
        TempDir temp;
        std::filesystem::create_directories(temp.path / "skills1");
        {
            std::ofstream s1(temp.path / "skills1" / "skill1.md");
            s1 << "---\nname: test\n---\ncontent one";
            s1.flush();
        }

        std::filesystem::create_directories(temp.path / "skills2");
        {
            std::ofstream s2(temp.path / "skills2" / "skill1.md");
            s2 << "---\nname: test\n---\ncontent two";
            s2.flush();
        }

        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));

        HarnessConfig config1 = make_config(temp.path / "ws");
        config1.skills_directory = temp.path / "skills1";
        HarnessRunner runner1(llm, config1);
        BatchRunner batch1(runner1);
        batch1.set_dataset_info({"ogk-core", "1.0.0"});
        batch1.run({make_task("skill_test", EvalType::Keyword, "done")}, temp.path / "out1");

        std::ifstream in1(temp.path / "out1" / "run_manifest.json");
        json manifest1 = json::parse(in1);
        const std::string fp1 = manifest1["skills"]["fingerprint"].get<std::string>();
        check(manifest1["skills"]["count"] == 1, "skills count 1");

        FakeLLMClient llm2;
        llm2.enqueue_response(make_direct("done"));
        HarnessConfig config2 = make_config(temp.path / "ws");
        config2.skills_directory = temp.path / "skills2";
        HarnessRunner runner2(llm2, config2);
        BatchRunner batch2(runner2);
        batch2.set_dataset_info({"ogk-core", "1.0.0"});
        batch2.run({make_task("skill_test", EvalType::Keyword, "done")}, temp.path / "out2");

        std::ifstream in2(temp.path / "out2" / "run_manifest.json");
        json manifest2 = json::parse(in2);
        const std::string fp2 = manifest2["skills"]["fingerprint"].get<std::string>();

        check(fp1 != fp2, "fingerprint differs when skill content differs");
    }, passed, failed);

    run_test("WP6.2 Manifest: empty skills directory handled", []() {
        TempDir temp;
        std::filesystem::create_directories(temp.path / "empty_skills");

        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.skills_directory = temp.path / "empty_skills";
        HarnessRunner runner(llm, config);
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        batch.run({make_task("skill_test", EvalType::Keyword, "done")}, temp.path / "out_skills");

        std::ifstream in(temp.path / "out_skills" / "run_manifest.json");
        json manifest = json::parse(in);
        check(manifest["skills"]["count"] == 0, "skills count 0");
        check(manifest["skills"]["fingerprint"].is_string(), "fingerprint is string");
        check(manifest["skills"]["fingerprint"].get<std::string>().rfind("fnv1a64:", 0) == 0,
              "fingerprint has fnv1a64 prefix");
    }, passed, failed);

    run_test("WP6.2 Manifest: git_commit can be null", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        batch.run({make_task("git_test", EvalType::Keyword, "done")}, temp.path / "out_git");

        std::ifstream in(temp.path / "out_git" / "run_manifest.json");
        json manifest = json::parse(in);
        check(manifest["git_commit"].is_null() || manifest["git_commit"].is_string(),
              "git_commit is null or string");
    }, passed, failed);

    run_test("WP6.2 Manifest: no base_url, API key, or secrets", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessRunner runner(llm, make_config(temp.path / "ws"));
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        batch.run({make_task("secret_test", EvalType::Keyword, "done")}, temp.path / "out_secret");

        std::ifstream in(temp.path / "out_secret" / "run_manifest.json");
        json manifest = json::parse(in);

        check(!manifest.contains("base_url"), "no base_url");
        check(!manifest.contains("api_key"), "no api_key");
        check(!manifest.contains("secret"), "no secret key");
        check(!manifest.contains("password"), "no password key");

        std::string manifest_str = manifest.dump();
        check(manifest_str.find("Bearer") == std::string::npos, "no Bearer token");
        check(manifest_str.find("sk-") == std::string::npos, "no API key prefix");
        check(manifest_str.find("ghp_") == std::string::npos, "no GitHub token prefix");
        check(manifest_str.find("gho_") == std::string::npos, "no GitHub OAuth prefix");
    }, passed, failed);

    run_test("WP6.2 Manifest: configured model not verified model", []() {
        TempDir temp;
        FakeLLMClient llm;
        llm.enqueue_response(make_direct("done"));
        HarnessConfig config = make_config(temp.path / "ws");
        config.model = "configured-model-name";
        HarnessRunner runner(llm, config);
        BatchRunner batch(runner);
        batch.set_dataset_info({"ogk-core", "1.0.0"});

        batch.run({make_task("model_test", EvalType::Keyword, "done")}, temp.path / "out_model");

        std::ifstream in(temp.path / "out_model" / "run_manifest.json");
        json manifest = json::parse(in);
        check(manifest["model"]["configured"] == "configured-model-name",
              "manifest shows configured model name");
        check(!manifest["model"].contains("verified"), "no verified model claim");
    }, passed, failed);

    std::cout << "\nHarness tests: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
