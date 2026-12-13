#include <ogk/harness/benchmark_history.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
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

void run_test(const std::string& name, const std::function<void()>& test, int& passed,
              int& failed) {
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
               ("ogk_history_tests_" + std::to_string(stamp) + "_" +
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

std::string read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    check(static_cast<bool>(in), "cannot read " + path.string());
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

struct RunSpec {
    std::string run_id = "run-1";
    std::string started_at = "2026-12-12T09:00:00.000Z";
    std::string model = "fake-model";
    std::optional<std::string> dataset_id = "ogk-core";
    std::optional<std::string> dataset_version = "1.0.0";
    std::string tasks_hash = "fnv1a64:0123456789abcdef";
    std::vector<std::pair<std::string, std::string>> tasks{{"task-a", "PASS"}};
    std::optional<double> avg_task_time = 1000.0;
    std::optional<double> avg_llm_latency = 200.0;
    std::optional<long long> total_tokens = 5000;
    std::size_t export_failures = 0;
    bool omit_last_trajectory = false;
};

json make_manifest(const RunSpec& spec) {
    json manifest;
    manifest["schema_version"] = 1;
    manifest["run_id"] = spec.run_id;
    manifest["started_at"] = spec.started_at;
    if (spec.dataset_id.has_value()) {
        manifest["dataset"] = json{{"dataset_id", *spec.dataset_id},
                                   {"version", spec.dataset_version.value_or("")},
                                   {"task_count", spec.tasks.size()},
                                   {"tasks_hash", spec.tasks_hash}};
    } else {
        manifest["dataset"] = nullptr;
    }
    manifest["model"] = json{{"configured", spec.model}};
    manifest["agent_config"] = json{{"max_steps", 10}};
    manifest["tools"] = json{{"allowlist", json::array({"calculator"})}};
    manifest["skills"] = json{{"directory", "skills"},
                              {"count", 0},
                              {"fingerprint", "fnv1a64:0000000000000000"}};
    manifest["git_commit"] = "abc123";
    manifest["platform"] = json{{"os", "linux"}, {"arch", "x86_64"}};
    return manifest;
}

json make_trajectory(const std::string& task_id, const std::string& status) {
    json traj;
    traj["schema_version"] = 1;
    traj["task_id"] = task_id;
    traj["model"] = "fake-model";
    traj["success"] = status == "PASS";
    traj["termination_reason"] = "Completed";
    traj["total_tokens"] = 1000;
    traj["total_time_ms"] = 100;
    traj["error"] = nullptr;
    // Step text must never leak into history records or the dashboard.
    traj["steps"] = json::array(
        {json{{"step_id", 0},
              {"assistant_text", "SECRET_MARKER_THOUGHT"},
              {"actions", json::array()},
              {"tool_results", json::array()}}});
    if (status == "NONE") {
        traj["evaluation"] = nullptr;
    } else {
        traj["evaluation"] =
            json{{"status", status}, {"message", "ok"}, {"score", nullptr}};
    }
    return traj;
}

// Writes a run directory; returns its path. Counts are computed from task
// statuses with NONE counted as ERROR (compute_batch_summary semantics).
std::filesystem::path write_run(const std::filesystem::path& root, const RunSpec& spec) {
    const std::filesystem::path dir = root / spec.run_id;
    std::filesystem::create_directories(dir);
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t errors = 0;
    for (const auto& [task_id, status] : spec.tasks) {
        (void)task_id;
        if (status == "PASS") {
            ++passed;
        } else if (status == "FAIL") {
            ++failed;
        } else {
            ++errors;
        }
    }
    json summary;
    summary["total_tasks"] = spec.tasks.size();
    summary["passed"] = passed;
    summary["failed"] = failed;
    summary["errors"] = errors;
    summary["overall_success_rate"] =
        spec.tasks.empty() ? json(nullptr)
                           : json(static_cast<double>(passed) /
                                    static_cast<double>(spec.tasks.size()));
    summary["evaluable_success_rate"] = summary["overall_success_rate"];
    summary["average_task_time_ms"] =
        spec.avg_task_time.has_value() ? json(*spec.avg_task_time) : json(nullptr);
    summary["average_llm_latency_ms"] =
        spec.avg_llm_latency.has_value() ? json(*spec.avg_llm_latency) : json(nullptr);
    summary["total_tokens"] =
        spec.total_tokens.has_value() ? json(*spec.total_tokens) : json(nullptr);
    summary["tasks_with_token_usage"] = spec.tasks.size();
    summary["export_failures"] = spec.export_failures;

    write_text(dir / "run_manifest.json", make_manifest(spec).dump());
    write_text(dir / "batch_summary.json", summary.dump());
    std::size_t written = 0;
    for (const auto& [task_id, status] : spec.tasks) {
        if (spec.omit_last_trajectory && written + 1 == spec.tasks.size()) {
            break;
        }
        write_text(dir / ("trajectory_" + task_id + ".json"),
                   make_trajectory(task_id, status).dump());
        ++written;
    }
    return dir;
}

bool throws_kind(const std::function<void()>& fn, HistoryError::Kind kind) {
    try {
        fn();
    } catch (const HistoryError& error) {
        return error.kind() == kind;
    }
    return false;
}

} // namespace

int main() {
    int passed = 0;
    int failed = 0;
    TempDir tmp;
    const std::filesystem::path db_path = tmp.path / "history.db";

    run_test("fresh database has schema v1 and is empty", [&] {
        BenchmarkHistoryStore store(db_path);
        check(store.schema_version() == 1, "schema_version must be 1");
        check(store.list_runs().empty(), "fresh database must have no runs");
        const HistoryOverview overview = store.overview();
        check(overview.total_runs == 0 && overview.total_tasks == 0, "empty overview counts");
        check(!overview.success_rate.has_value(), "empty success rate must be null, not 0");
        check(!overview.average_task_time_ms.has_value(), "empty avg time must be null");
        check(!overview.total_tokens.has_value(), "empty tokens must be null");
        const TrendReport trend = store.trend();
        check(trend.points.empty() && trend.transitions.empty(), "empty trend");
    }, passed, failed);

    RunSpec spec1;
    spec1.run_id = "run-1";
    spec1.tasks = {{"task-a", "PASS"}, {"task-b", "FAIL"}, {"task-c", "NONE"}};
    const std::filesystem::path run1 = write_run(tmp.path / "runs", spec1);

    run_test("import success stores run and effective task statuses", [&] {
        BenchmarkHistoryStore store(db_path);
        const ImportResult result = store.import_run(run1);
        check(result.outcome == ImportOutcome::Imported, "outcome imported");
        check(result.run_id == "run-1" && result.task_count == 3, "result fields");
        const auto detail = store.get_run("run-1");
        check(detail.has_value(), "run must be retrievable");
        check(detail->run.passed == 1 && detail->run.failed == 1 &&
                  detail->run.errors == 1,
              "counts from summary");
        check(detail->run.success_rate.has_value() &&
                  near(*detail->run.success_rate, 1.0 / 3.0),
              "success rate 1/3");
        check(detail->tasks.size() == 3, "3 task rows");
        check(detail->tasks[0].task_id == "task-a" &&
                  detail->tasks[0].status == EvaluationStatus::Pass,
              "task-a PASS");
        check(detail->tasks[2].task_id == "task-c" &&
                  detail->tasks[2].status == EvaluationStatus::Error &&
                  !detail->tasks[2].has_evaluation,
              "missing evaluation counts as ERROR");
        check(detail->manifest_json.value("run_id", std::string()) == "run-1",
              "raw manifest preserved");
    }, passed, failed);

    run_test("identical re-import is a deterministic no-op", [&] {
        BenchmarkHistoryStore store(db_path);
        const ImportResult result = store.import_run(run1);
        check(result.outcome == ImportOutcome::AlreadyExists, "already exists outcome");
        check(store.list_runs().size() == 1, "still exactly one run");
    }, passed, failed);

    run_test("differing duplicate run_id is rejected without overwrite", [&] {
        RunSpec changed = spec1;
        changed.avg_task_time = 9999.0;
        const std::filesystem::path other = write_run(tmp.path / "runs2", changed);
        BenchmarkHistoryStore store(db_path);
        check(throws_kind([&] { (void)store.import_run(other); },
                           HistoryError::Kind::DuplicateRun),
              "must throw DuplicateRun");
        const auto detail = store.get_run("run-1");
        check(detail.has_value() && detail->run.average_task_time_ms.has_value() &&
                  near(*detail->run.average_task_time_ms, 1000.0),
              "original metrics untouched");
    }, passed, failed);

    run_test("malformed manifest and missing trajectory fail; no partial run", [&] {
        BenchmarkHistoryStore store(db_path);
        const std::filesystem::path bad = tmp.path / "bad-run";
        std::filesystem::create_directories(bad);
        write_text(bad / "run_manifest.json", "{not json");
        write_text(bad / "batch_summary.json", "{}");
        check(throws_kind([&] { (void)store.import_run(bad); },
                           HistoryError::Kind::ValidationError),
              "malformed manifest -> ValidationError");

        RunSpec missing = spec1;
        missing.run_id = "run-missing";
        missing.omit_last_trajectory = true;
        const std::filesystem::path missing_dir = write_run(tmp.path / "runs3", missing);
        check(throws_kind([&] { (void)store.import_run(missing_dir); },
                           HistoryError::Kind::InputError),
              "missing trajectory (export_failures=0) -> InputError");
        check(!store.get_run("run-missing").has_value(), "no partial run stored");
        check(store.list_runs().size() == 1, "history unchanged after failures");
    }, passed, failed);

    run_test("incomplete run with export_failures imports but is not trend-comparable", [&] {
        RunSpec incomplete = spec1;
        incomplete.run_id = "run-incomplete";
        incomplete.omit_last_trajectory = true;
        incomplete.export_failures = 1;
        const std::filesystem::path dir = write_run(tmp.path / "runs4", incomplete);
        BenchmarkHistoryStore store(db_path);
        const ImportResult result = store.import_run(dir);
        check(result.outcome == ImportOutcome::Imported && result.task_count == 2,
              "imports loaded trajectories");
        const TrendReport trend = store.trend();
        bool saw_incomplete = false;
        for (const TrendPoint& point : trend.points) {
            if (point.run_id == "run-incomplete") {
                saw_incomplete = true;
                check(point.loaded_tasks == 2 && point.export_failures == 1,
                      "point records incomplete artifacts");
            }
        }
        check(saw_incomplete, "trend contains incomplete point");
    }, passed, failed);

    run_test("multiple runs: chronological order and filters", [&] {
        RunSpec later = spec1;
        later.run_id = "run-2";
        later.started_at = "2026-12-13T09:00:00.000Z";
        later.model = "other-model";
        later.tasks = {{"task-a", "PASS"}};
        RunSpec earlier_other = spec1;
        earlier_other.run_id = "run-0";
        earlier_other.started_at = "2026-12-11T09:00:00.000Z";
        earlier_other.dataset_id = "other-data";
        earlier_other.tasks = {{"task-a", "PASS"}};
        BenchmarkHistoryStore store(db_path);
        (void)store.import_run(write_run(tmp.path / "runs5", later));
        (void)store.import_run(write_run(tmp.path / "runs6", earlier_other));

        const auto all = store.list_runs();
        check(all.size() == 4, "four runs stored");
        check(all.front().run_id == "run-0" && all.back().run_id == "run-2",
              "chronological by started_at");

        RunFilter by_dataset;
        by_dataset.dataset_id = "other-data";
        const auto filtered = store.list_runs(by_dataset);
        check(filtered.size() == 1 && filtered[0].run_id == "run-0", "dataset filter");

        RunFilter by_model;
        by_model.model = "other-model";
        check(store.list_runs(by_model).size() == 1, "model filter");

        RunFilter by_time;
        by_time.started_from = "2026-12-12T00:00:00.000Z";
        by_time.started_to = "2026-12-12T23:59:59.999Z";
        const auto day = store.list_runs(by_time);
        check(day.size() == 2, "time filter includes run-1 and run-incomplete");
    }, passed, failed);

    run_test("unknown run lookups", [&] {
        BenchmarkHistoryStore store(db_path);
        check(!store.get_run("nope").has_value(), "get_run nullopt for unknown");
        check(throws_kind([&] { (void)store.get_task_results("nope"); },
                           HistoryError::Kind::NotFound),
              "get_task_results throws NotFound");
    }, passed, failed);

    run_test("overview aggregates without dividing by zero", [&] {
        BenchmarkHistoryStore store(db_path);
        const HistoryOverview overview = store.overview();
        check(overview.total_runs == 4, "4 runs");
        check(overview.passed + overview.failed + overview.errors == overview.total_tasks,
              "status sums equal total tasks");
        check(overview.success_rate.has_value() && overview.average_task_time_ms.has_value() &&
                  overview.total_tokens.has_value(),
              "aggregates present");
    }, passed, failed);

    run_test("trend comparable transition reports deltas", [&] {
        const std::filesystem::path trend_db = tmp.path / "trend.db";
        RunSpec first = spec1;
        first.run_id = "trend-1";
        first.started_at = "2026-12-12T09:00:00.000Z";
        first.tasks = {{"task-a", "PASS"}, {"task-b", "FAIL"}};
        first.avg_task_time = 1000.0;
        first.total_tokens = 5000;
        RunSpec second = first;
        second.run_id = "trend-2";
        second.started_at = "2026-12-13T09:00:00.000Z";
        second.tasks = {{"task-a", "PASS"}, {"task-b", "PASS"}};
        second.avg_task_time = 1200.0;
        second.total_tokens = 6000;
        // Missing latency on the second run: deltas must stay null, not 0.
        second.avg_llm_latency = std::nullopt;
        BenchmarkHistoryStore store(trend_db);
        (void)store.import_run(write_run(tmp.path / "truns1", first));
        (void)store.import_run(write_run(tmp.path / "truns2", second));

        const TrendReport trend = store.trend();
        check(trend.points.size() == 2 && trend.transitions.size() == 1, "one transition");
        const TrendTransition& transition = trend.transitions.front();
        check(transition.comparable, "same dataset/tasks/complete must be comparable");
        check(transition.success_rate_delta.has_value() &&
                  near(*transition.success_rate_delta, 0.5),
              "success rate delta +0.5");
        check(transition.average_task_time_ms_delta_percent.has_value() &&
                  near(*transition.average_task_time_ms_delta_percent, 20.0),
              "task time +20%");
        check(!transition.average_llm_latency_ms_delta.has_value(),
              "missing latency delta is null, not 0");
        const json as_json = trend_report_to_json(trend);
        check(as_json.value("schema_version", 0) == 1, "trend json schema_version");
        check(as_json["points"].size() == 2, "trend json points");
    }, passed, failed);

    run_test("trend warns and is not comparable across datasets / task sets", [&] {
        const std::filesystem::path trend_db2 = tmp.path / "trend2.db";
        RunSpec first = spec1;
        first.run_id = "t2-1";
        first.tasks = {{"task-a", "PASS"}};
        RunSpec diff_dataset = first;
        diff_dataset.run_id = "t2-2";
        diff_dataset.started_at = "2026-12-13T09:00:00.000Z";
        diff_dataset.dataset_id = "other-data";
        diff_dataset.tasks_hash = "fnv1a64:aaaaaaaaaaaaaaaa";
        RunSpec diff_tasks = diff_dataset;
        diff_tasks.run_id = "t2-3";
        diff_tasks.started_at = "2026-12-14T09:00:00.000Z";
        diff_tasks.dataset_id = "ogk-core";
        diff_tasks.tasks_hash = "fnv1a64:0123456789abcdef";
        diff_tasks.tasks = {{"task-z", "PASS"}};
        BenchmarkHistoryStore store(trend_db2);
        (void)store.import_run(write_run(tmp.path / "t2runs", first));
        (void)store.import_run(write_run(tmp.path / "t2runs2", diff_dataset));
        (void)store.import_run(write_run(tmp.path / "t2runs3", diff_tasks));
        const TrendReport trend = store.trend();
        check(trend.transitions.size() == 2, "two transitions");
        check(!trend.transitions[0].comparable && !trend.transitions[0].warnings.empty(),
              "dataset change is not comparable");
        check(!trend.transitions[1].comparable && !trend.transitions[1].warnings.empty(),
              "task-set change is not comparable");
        check(!trend.warnings.empty(), "report-level warnings present");
    }, passed, failed);

    run_test("zero-task run has null success rate; null dataset imports", [&] {
        BenchmarkHistoryStore store(tmp.path / "zero.db");
        RunSpec zero;
        zero.run_id = "run-zero";
        zero.tasks = {};
        zero.dataset_id = std::nullopt;
        zero.avg_task_time = std::nullopt;
        zero.avg_llm_latency = std::nullopt;
        zero.total_tokens = std::nullopt;
        (void)store.import_run(write_run(tmp.path / "zruns", zero));
        const auto detail = store.get_run("run-zero");
        check(detail.has_value(), "zero-task run stored");
        check(!detail->run.dataset_id.has_value(), "null dataset preserved as null");
        check(!detail->run.success_rate.has_value(), "success rate null for 0 tasks");
        const HistoryOverview overview = store.overview();
        check(!overview.success_rate.has_value(), "overview success rate null");
    }, passed, failed);

    run_test("unwritable database path raises DatabaseError", [&] {
        const std::filesystem::path blocker = tmp.path / "blocker-file";
        {
            std::ofstream out(blocker);
            out << "x";
        }
        check(throws_kind(
                  [&] { BenchmarkHistoryStore store(blocker / "history.db"); },
                  HistoryError::Kind::DatabaseError),
              "database under a regular file must fail");
    }, passed, failed);

    run_test("dashboard: empty, populated, no-overwrite, sanitized", [&] {
        BenchmarkHistoryStore empty_store(tmp.path / "dash-empty.db");
        const std::filesystem::path empty_html = tmp.path / "empty.html";
        empty_store.write_dashboard_html(empty_html);
        const std::string empty_text = read_text(empty_html);
        check(empty_text.find("No benchmark runs") != std::string::npos,
              "empty dashboard shows empty-state message");
        check(throws_kind([&] { empty_store.write_dashboard_html(empty_html); },
                           HistoryError::Kind::IoError),
              "dashboard refuses to overwrite");

        BenchmarkHistoryStore store(db_path);
        const std::filesystem::path html = tmp.path / "dash.html";
        store.write_dashboard_html(html);
        const std::string text = read_text(html);
        check(text.find("run-1") != std::string::npos, "dashboard lists run-1");
        check(text.find("SECRET_MARKER_THOUGHT") == std::string::npos,
              "dashboard must not contain trajectory step text");
        check(text.find("ogk-data") != std::string::npos, "embedded data present");

        // Special characters in stored data are escaped in the JSON payload.
        RunSpec evil = spec1;
        evil.run_id = "run-evil";
        evil.model = "</script><script>alert(1)</script>";
        evil.tasks = {{"task-a", "PASS"}};
        (void)store.import_run(write_run(tmp.path / "eruns", evil));
        const std::filesystem::path html2 = tmp.path / "dash2.html";
        store.write_dashboard_html(html2);
        const std::string text2 = read_text(html2);
        check(text2.find("<script>alert(1)") == std::string::npos,
              "model string must not break out of the script block");
        check(text2.find("\\u003c/script>") != std::string::npos,
              "angle brackets escaped in embedded JSON");
    }, passed, failed);

    run_test("fingerprint covers every sanitized task field (P1)", [&] {
        // Base run: one PASS task. Each variant keeps run_id/manifest/summary
        // identical and changes exactly one sanitized trajectory field;
        // every variant must be rejected as a conflicting duplicate.
        RunSpec base;
        base.run_id = "run-fp";
        base.tasks = {{"task-a", "PASS"}};
        const std::filesystem::path base_dir = write_run(tmp.path / "fpbase", base);
        BenchmarkHistoryStore store(tmp.path / "fp.db");
        (void)store.import_run(base_dir);

        const auto variant_dir = [&](const std::string& name,
                                     const std::function<void(json&)>& mutate) {
            const std::filesystem::path dir = tmp.path / ("fp-" + name);
            std::filesystem::create_directories(dir);
            write_text(dir / "run_manifest.json",
                       read_text(base_dir / "run_manifest.json"));
            write_text(dir / "batch_summary.json",
                       read_text(base_dir / "batch_summary.json"));
            json traj = json::parse(read_text(base_dir / "trajectory_task-a.json"));
            mutate(traj);
            write_text(dir / "trajectory_task-a.json", traj.dump());
            return dir;
        };
        const std::vector<std::pair<std::string, std::function<void(json&)>>> variants = {
            {"model", [](json& t) { t["model"] = "other-model"; }},
            {"success", [](json& t) { t["success"] = false; }},
            {"termination", [](json& t) { t["termination_reason"] = "Aborted"; }},
            {"steps", [](json& t) { t["steps"].push_back(t["steps"][0]); }},
            {"actions",
             [](json& t) {
                 t["steps"][0]["actions"] =
                     json::array({json{{"tool_name", "calculator"},
                                       {"arguments", json::object()}}});
             }},
            {"results",
             [](json& t) {
                 t["steps"][0]["tool_results"] =
                     json::array({json{{"tool_name", "calculator"},
                                       {"status", "Executed"}}});
             }},
            {"evalstatus", [](json& t) { t["evaluation"]["status"] = "FAIL"; }},
        };
        for (const auto& [name, mutate] : variants) {
            const std::filesystem::path dir = variant_dir(name, mutate);
            check(throws_kind([&] { (void)store.import_run(dir); },
                               HistoryError::Kind::DuplicateRun),
                  "variant '" + name + "' must be DuplicateRun");
        }
        const auto detail = store.get_run("run-fp");
        check(detail.has_value() && detail->tasks.size() == 1, "base run intact");
        const TaskRecord& task = detail->tasks.front();
        check(task.model.value_or("") == "fake-model", "base model unchanged");
        check(task.success.value_or(false), "base success unchanged");
        check(task.termination_reason.value_or("") == "Completed",
              "base termination unchanged");
        check(task.step_count == 1 && task.tool_action_count == 0 &&
                  task.tool_result_count == 0,
              "base step/tool counts unchanged");
        check(task.status == EvaluationStatus::Pass, "base status unchanged");
    }, passed, failed);

    run_test("manifest secrets are sanitized before persist/export (P2)", [&] {
        RunSpec spec;
        spec.run_id = "run-secret";
        spec.tasks = {{"task-a", "PASS"}};
        const std::filesystem::path dir = write_run(tmp.path / "secretbase", spec);
        json manifest = json::parse(read_text(dir / "run_manifest.json"));
        manifest["api_key"] = "FAKE_SECRET_ROOT";
        manifest["access_token"] = "FAKE_SECRET_ROOT_TOKEN";
        manifest["password"] = "FAKE_SECRET_ROOT_PASSWORD";
        manifest["authorization"] = "FAKE_SECRET_ROOT_AUTH";
        manifest["client_secret"] = "FAKE_SECRET_ROOT_CLIENT";
        manifest["model"]["api_key"] = "FAKE_SECRET_MODEL";
        manifest["agent_config"] = json{
            {"max_steps", 10},
            {"api_key", "FAKE_SECRET_AGENT"},
            {"chat_options",
             json{{"temperature", 0.0},
                  {"max_tokens", 128},
                  {"access_token", "FAKE_SECRET_CHAT"}}},
            {"nested", json{{"password", "FAKE_SECRET_NESTED"}}},
        };
        write_text(dir / "run_manifest.json", manifest.dump());
        json summary = json::parse(read_text(dir / "batch_summary.json"));
        summary["api_key"] = "FAKE_SECRET_SUMMARY";
        write_text(dir / "batch_summary.json", summary.dump());

        const std::filesystem::path secret_db = tmp.path / "secret.db";
        BenchmarkHistoryStore store(secret_db);
        (void)store.import_run(dir);

        const auto detail = store.get_run("run-secret");
        check(detail.has_value(), "secret-bearing manifest still imports");
        const std::string manifest_dump = detail->manifest_json.dump();
        check(manifest_dump.find("FAKE_SECRET") == std::string::npos,
              "manifest_json must not contain secret values");
        check(detail->summary_json.dump().find("FAKE_SECRET") == std::string::npos,
              "summary_json must not contain secret values");
        check(run_detail_to_json(*detail).dump().find("FAKE_SECRET") ==
                  std::string::npos,
              "show JSON must not contain secret values");
        check(read_text(secret_db).find("FAKE_SECRET") == std::string::npos,
              "SQLite file must not contain secret values");

        // Safe provenance/configuration fields survive sanitization.
        const json& kept = detail->manifest_json;
        check(kept.value("run_id", std::string()) == "run-secret", "run_id kept");
        check(kept["dataset"].value("dataset_id", std::string()) == "ogk-core",
              "dataset kept");
        check(kept["model"].value("configured", std::string()) == "fake-model",
              "model kept");
        check(kept.value("git_commit", json(nullptr)) == json("abc123"),
              "git_commit kept");
        check(kept["platform"].value("os", std::string()) == "linux", "platform kept");
        check(kept["agent_config"].value("max_steps", 0) == 10, "max_steps kept");
        check(kept["agent_config"]["chat_options"].value("temperature", -1.0) == 0.0,
              "temperature kept");
        check(kept["agent_config"]["chat_options"].value("max_tokens", 0) == 128,
              "max_tokens kept (not a credential key)");
        check(!kept["agent_config"].contains("nested"),
              "unknown nested agent_config object dropped");

        const std::filesystem::path html = tmp.path / "secret-dash.html";
        store.write_dashboard_html(html);
        check(read_text(html).find("FAKE_SECRET") == std::string::npos,
              "dashboard must not contain secret values");
    }, passed, failed);

    run_test("persistence across reopen", [&] {
        {
            BenchmarkHistoryStore store(db_path);
            check(store.list_runs().size() == 5, "five runs before reopen");
        }
        BenchmarkHistoryStore reopened(db_path);
        check(reopened.schema_version() == 1, "schema version persists");
        check(reopened.list_runs().size() == 5, "runs persist across reopen");
        check(reopened.get_run("run-evil").has_value(), "evil run persisted");
    }, passed, failed);

    std::cout << "\n" << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
