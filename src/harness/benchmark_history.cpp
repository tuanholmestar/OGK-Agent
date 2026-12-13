#include <ogk/harness/benchmark_history.hpp>

#include <ogk/harness/task_definition.hpp>

#include <sqlite3.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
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
using ErrorKind = HistoryError::Kind;

[[noreturn]] void fail(ErrorKind kind, const std::string& message) {
    throw HistoryError(kind, message);
}

// ---- SQLite RAII helpers (same conventions as SQLiteMemoryStore) ----

std::string sqlite_detail(sqlite3* db, int result) {
    const char* detail = db == nullptr ? sqlite3_errstr(result) : sqlite3_errmsg(db);
    return detail == nullptr ? "SQLite error" : detail;
}

void check_sqlite(sqlite3* db, int result, const char* operation) {
    if (result != SQLITE_OK) {
        fail(ErrorKind::DatabaseError,
             std::string(operation) + ": " + sqlite_detail(db, result));
    }
}

void execute_sql(sqlite3* db, const char* sql, const char* operation) {
    char* error_message = nullptr;
    const int result = sqlite3_exec(db, sql, nullptr, nullptr, &error_message);
    if (result != SQLITE_OK) {
        const std::string detail =
            error_message == nullptr ? sqlite_detail(db, result) : error_message;
        sqlite3_free(error_message);
        fail(ErrorKind::DatabaseError, std::string(operation) + ": " + detail);
    }
}

class DatabaseHandle {
public:
    DatabaseHandle() = default;
    explicit DatabaseHandle(sqlite3* db) noexcept : db_(db) {}
    ~DatabaseHandle() { reset(); }
    DatabaseHandle(const DatabaseHandle&) = delete;
    DatabaseHandle& operator=(const DatabaseHandle&) = delete;
    DatabaseHandle(DatabaseHandle&& other) noexcept
        : db_(std::exchange(other.db_, nullptr)) {}
    DatabaseHandle& operator=(DatabaseHandle&& other) noexcept {
        if (this != &other) {
            reset();
            db_ = std::exchange(other.db_, nullptr);
        }
        return *this;
    }
    [[nodiscard]] sqlite3* get() const noexcept { return db_; }
    void reset(sqlite3* db = nullptr) noexcept {
        if (db_ != nullptr) {
            sqlite3_close_v2(db_);
        }
        db_ = db;
    }

private:
    sqlite3* db_ = nullptr;
};

class Statement {
public:
    Statement(sqlite3* db, const char* sql, const char* operation) : db_(db) {
        const int result = sqlite3_prepare_v2(db_, sql, -1, &stmt_, nullptr);
        if (result != SQLITE_OK) {
            if (stmt_ != nullptr) {
                sqlite3_finalize(stmt_);
                stmt_ = nullptr;
            }
            fail(ErrorKind::DatabaseError,
                 std::string(operation) + ": " + sqlite_detail(db_, result));
        }
    }
    ~Statement() {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
    }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    [[nodiscard]] sqlite3_stmt* get() const noexcept { return stmt_; }
    void reset(const char* operation) {
        check_sqlite(db_, sqlite3_reset(stmt_), operation);
        check_sqlite(db_, sqlite3_clear_bindings(stmt_), operation);
    }

private:
    sqlite3* db_;
    sqlite3_stmt* stmt_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) {
        execute_sql(db_, "BEGIN IMMEDIATE", "Unable to begin transaction");
    }
    ~Transaction() {
        if (active_) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit() {
        execute_sql(db_, "COMMIT", "Unable to commit transaction");
        active_ = false;
    }

private:
    sqlite3* db_;
    bool active_ = true;
};

std::string path_as_utf8(const std::filesystem::path& path) {
    const std::u8string value = path.u8string();
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}

void bind_text(sqlite3* db, sqlite3_stmt* stmt, int index, std::string_view value,
               const char* operation) {
    if (value.size() > std::numeric_limits<sqlite3_uint64>::max()) {
        fail(ErrorKind::DatabaseError, "SQLite text value is too large");
    }
    check_sqlite(db,
                 sqlite3_bind_text64(stmt, index, value.empty() ? "" : value.data(),
                                     static_cast<sqlite3_uint64>(value.size()),
                                     SQLITE_TRANSIENT, SQLITE_UTF8),
                 operation);
}

void bind_opt_text(sqlite3* db, sqlite3_stmt* stmt, int index,
                   const std::optional<std::string>& value, const char* operation) {
    if (value.has_value()) {
        bind_text(db, stmt, index, *value, operation);
    } else {
        check_sqlite(db, sqlite3_bind_null(stmt, index), operation);
    }
}

void bind_opt_ll(sqlite3* db, sqlite3_stmt* stmt, int index,
                 const std::optional<long long>& value, const char* operation) {
    if (value.has_value()) {
        check_sqlite(db, sqlite3_bind_int64(stmt, index, *value), operation);
    } else {
        check_sqlite(db, sqlite3_bind_null(stmt, index), operation);
    }
}

void bind_opt_size(sqlite3* db, sqlite3_stmt* stmt, int index,
                   const std::optional<std::size_t>& value, const char* operation) {
    if (value.has_value()) {
        bind_opt_ll(db, stmt, index, static_cast<long long>(*value), operation);
    } else {
        check_sqlite(db, sqlite3_bind_null(stmt, index), operation);
    }
}

void bind_opt_double(sqlite3* db, sqlite3_stmt* stmt, int index,
                     const std::optional<double>& value, const char* operation) {
    if (value.has_value()) {
        check_sqlite(db, sqlite3_bind_double(stmt, index, *value), operation);
    } else {
        check_sqlite(db, sqlite3_bind_null(stmt, index), operation);
    }
}

std::optional<std::string> column_opt_text(sqlite3_stmt* stmt, int index) {
    if (sqlite3_column_type(stmt, index) == SQLITE_NULL) {
        return std::nullopt;
    }
    const auto* data = sqlite3_column_text(stmt, index);
    const int size = sqlite3_column_bytes(stmt, index);
    return std::string(data == nullptr ? "" : reinterpret_cast<const char*>(data),
                       static_cast<std::size_t>(size));
}

std::string column_text(sqlite3_stmt* stmt, int index, const char* operation) {
    auto value = column_opt_text(stmt, index);
    if (!value.has_value()) {
        fail(ErrorKind::DatabaseError,
             std::string("Unexpected NULL SQLite value for ") + operation);
    }
    return *value;
}

std::optional<long long> column_opt_ll(sqlite3_stmt* stmt, int index) {
    if (sqlite3_column_type(stmt, index) == SQLITE_NULL) {
        return std::nullopt;
    }
    return sqlite3_column_int64(stmt, index);
}

std::optional<double> column_opt_double(sqlite3_stmt* stmt, int index) {
    if (sqlite3_column_type(stmt, index) == SQLITE_NULL) {
        return std::nullopt;
    }
    return sqlite3_column_double(stmt, index);
}

long long column_ll(sqlite3_stmt* stmt, int index, const char* operation) {
    auto value = column_opt_ll(stmt, index);
    if (!value.has_value()) {
        fail(ErrorKind::DatabaseError,
             std::string("Unexpected NULL SQLite value for ") + operation);
    }
    return *value;
}

// ---- Artifact loading (mirrors WP6.4 load_run validation semantics) ----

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
        fail(ErrorKind::ValidationError,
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

void require_schema_version(const Json& object, const std::string& ctx) {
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
                                           const std::string& ctx) {
    const auto it = object.find(field);
    if (it == object.end() || it->is_null()) {
        return std::nullopt;
    }
    const Json& value = *it;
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
            fail(ErrorKind::ValidationError, ctx + " '" + field + "' must not be negative");
        }
        return parsed;
    }
    if (value.is_number_float()) {
        const double parsed = value.get<double>();
        if (!std::isfinite(parsed) || parsed < 0.0 || std::floor(parsed) != parsed ||
            parsed > static_cast<double>(std::numeric_limits<long long>::max())) {
            fail(ErrorKind::ValidationError,
                 ctx + " '" + field + "' must be a non-negative integer");
        }
        return static_cast<long long>(parsed);
    }
    fail(ErrorKind::ValidationError, ctx + " '" + field + "' must be a number or null");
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
         ctx + " has unsupported evaluation status '" + text +
             "' (expected PASS, FAIL or ERROR)");
}

std::string truncate(const std::string& value, std::size_t limit) {
    if (value.size() <= limit) {
        return value;
    }
    return value.substr(0, limit) + "...";
}

struct LoadedArtifacts {
    Json manifest;
    Json summary;
    std::size_t summary_total_tasks = 0;
    std::size_t summary_passed = 0;
    std::size_t summary_failed = 0;
    std::size_t summary_errors = 0;
    std::optional<double> overall_success_rate;
    std::optional<double> evaluable_success_rate;
    std::optional<double> average_task_time_ms;
    std::optional<double> average_llm_latency_ms;
    std::optional<long long> total_tokens;
    std::size_t tasks_with_token_usage = 0;
    std::size_t export_failures = 0;
    std::map<std::string, TaskRecord> tasks; // by task_id; run_id filled later
    std::vector<std::string> warnings;
};

TaskRecord parse_trajectory(const Json& value, const std::filesystem::path& path,
                            const std::string& run_id) {
    const std::string ctx = "Trajectory file '" + path.filename().string() + "'";
    require_object(value, ctx);
    require_schema_version(value, ctx);

    TaskRecord record;
    record.run_id = run_id;
    record.task_id =
        require_string(require_field(value, "task_id", ctx), ctx + " 'task_id'");
    if (!is_valid_workspace_id(record.task_id)) {
        fail(ErrorKind::ValidationError,
             ctx + " has invalid task_id '" + record.task_id + "'");
    }

    const auto model_it = value.find("model");
    if (model_it != value.end()) {
        record.model = require_string(*model_it, ctx + " 'model'");
    }

    const auto success_it = value.find("success");
    if (success_it != value.end()) {
        if (!success_it->is_boolean()) {
            fail(ErrorKind::ValidationError, ctx + " 'success' must be a boolean");
        }
        record.success = success_it->get<bool>();
    }

    const auto reason_it = value.find("termination_reason");
    if (reason_it != value.end() && !reason_it->is_null()) {
        record.termination_reason =
            require_string(*reason_it, ctx + " 'termination_reason'");
    }

    record.total_tokens = trajectory_number(value, "total_tokens", ctx);
    record.total_time_ms = trajectory_number(value, "total_time_ms", ctx);

    const auto steps_it = value.find("steps");
    if (steps_it != value.end()) {
        if (!steps_it->is_array()) {
            fail(ErrorKind::ValidationError, ctx + " 'steps' must be an array");
        }
        record.step_count = steps_it->size();
        for (const auto& step : *steps_it) {
            require_object(step, ctx + " step");
            const auto actions_it = step.find("actions");
            if (actions_it != step.end()) {
                if (!actions_it->is_array()) {
                    fail(ErrorKind::ValidationError, ctx + " step 'actions' must be an array");
                }
                record.tool_action_count += actions_it->size();
            }
            const auto results_it = step.find("tool_results");
            if (results_it != step.end()) {
                if (!results_it->is_array()) {
                    fail(ErrorKind::ValidationError,
                         ctx + " step 'tool_results' must be an array");
                }
                record.tool_result_count += results_it->size();
            }
        }
    }

    const auto eval_it = value.find("evaluation");
    if (eval_it != value.end() && !eval_it->is_null()) {
        require_object(*eval_it, ctx + " 'evaluation'");
        record.evaluation_status = parse_evaluation_status(
            require_string(require_field(*eval_it, "status", ctx + " 'evaluation'"),
                           ctx + " 'evaluation.status'"),
            ctx);
        record.has_evaluation = true;
        record.status = *record.evaluation_status;
        const auto message_it = eval_it->find("message");
        if (message_it != eval_it->end()) {
            // Stored truncated; step text / raw thought never enters history.
            record.evaluation_message =
                truncate(require_string(*message_it, ctx + " 'evaluation.message'"), 200);
        }
    }
    return record;
}

LoadedArtifacts load_run_artifacts(const std::filesystem::path& directory) {
    const std::string ctx = "Run '" + directory.string() + "'";
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) {
        fail(ErrorKind::InputError,
             "Run directory does not exist or is not a directory: '" + directory.string() + "'");
    }

    LoadedArtifacts artifacts;

    const std::filesystem::path manifest_path = directory / "run_manifest.json";
    if (!std::filesystem::is_regular_file(manifest_path, ec)) {
        fail(ErrorKind::InputError, ctx + " is missing 'run_manifest.json'");
    }
    artifacts.manifest = read_json_file(manifest_path, "manifest");
    const Json& manifest = artifacts.manifest;
    const std::string mctx = "manifest '" + manifest_path.string() + "'";
    require_object(manifest, mctx);
    require_schema_version(manifest, mctx);
    const std::string run_id =
        require_string(require_field(manifest, "run_id", mctx), mctx + " 'run_id'");
    if (run_id.empty() || !is_valid_workspace_id(run_id)) {
        fail(ErrorKind::ValidationError, mctx + " has invalid 'run_id' '" + run_id + "'");
    }
    (void)require_string(require_field(manifest, "started_at", mctx), mctx + " 'started_at'");

    const Json& dataset = require_field(manifest, "dataset", mctx);
    if (!dataset.is_null()) {
        require_object(dataset, mctx + " 'dataset'");
        (void)require_string(require_field(dataset, "dataset_id", mctx + " 'dataset'"),
                             mctx + " 'dataset.dataset_id'");
        (void)require_string(require_field(dataset, "version", mctx + " 'dataset'"),
                             mctx + " 'dataset.version'");
        (void)require_nonnegative_count(
            require_field(dataset, "task_count", mctx + " 'dataset'"),
            mctx + " 'dataset.task_count'");
        (void)require_string(require_field(dataset, "tasks_hash", mctx + " 'dataset'"),
                             mctx + " 'dataset.tasks_hash'");
    }

    const Json& model = require_field(manifest, "model", mctx);
    require_object(model, mctx + " 'model'");
    (void)require_string(require_field(model, "configured", mctx + " 'model'"),
                         mctx + " 'model.configured'");

    require_object(require_field(manifest, "agent_config", mctx), mctx + " 'agent_config'");

    const Json& tools = require_field(manifest, "tools", mctx);
    require_object(tools, mctx + " 'tools'");
    const Json& allowlist = require_field(tools, "allowlist", mctx + " 'tools'");
    if (!allowlist.is_array()) {
        fail(ErrorKind::ValidationError, mctx + " 'tools.allowlist' must be an array");
    }
    for (const auto& tool : allowlist) {
        (void)require_string(tool, mctx + " 'tools.allowlist' entry");
    }

    const Json& skills = require_field(manifest, "skills", mctx);
    require_object(skills, mctx + " 'skills'");
    (void)require_nonnegative_count(require_field(skills, "count", mctx + " 'skills'"),
                                    mctx + " 'skills.count'");
    (void)require_string(require_field(skills, "fingerprint", mctx + " 'skills'"),
                         mctx + " 'skills.fingerprint'");

    const Json& git_commit = require_field(manifest, "git_commit", mctx);
    if (!git_commit.is_null()) {
        (void)require_string(git_commit, mctx + " 'git_commit'");
    }

    const Json& platform = require_field(manifest, "platform", mctx);
    require_object(platform, mctx + " 'platform'");
    (void)require_string(require_field(platform, "os", mctx + " 'platform'"),
                         mctx + " 'platform.os'");
    (void)require_string(require_field(platform, "arch", mctx + " 'platform'"),
                         mctx + " 'platform.arch'");

    const std::filesystem::path summary_path = directory / "batch_summary.json";
    if (!std::filesystem::is_regular_file(summary_path, ec)) {
        fail(ErrorKind::InputError, ctx + " is missing 'batch_summary.json'");
    }
    artifacts.summary = read_json_file(summary_path, "batch summary");
    const Json& summary = artifacts.summary;
    const std::string sctx = "batch summary '" + summary_path.string() + "'";
    require_object(summary, sctx);
    artifacts.summary_total_tasks = require_nonnegative_count(
        require_field(summary, "total_tasks", sctx), sctx + " 'total_tasks'");
    artifacts.summary_passed = require_nonnegative_count(
        require_field(summary, "passed", sctx), sctx + " 'passed'");
    artifacts.summary_failed = require_nonnegative_count(
        require_field(summary, "failed", sctx), sctx + " 'failed'");
    artifacts.summary_errors = require_nonnegative_count(
        require_field(summary, "errors", sctx), sctx + " 'errors'");
    artifacts.overall_success_rate =
        optional_metric(summary, "overall_success_rate", sctx);
    artifacts.evaluable_success_rate =
        optional_metric(summary, "evaluable_success_rate", sctx);
    artifacts.average_task_time_ms = optional_metric(summary, "average_task_time_ms", sctx);
    artifacts.average_llm_latency_ms =
        optional_metric(summary, "average_llm_latency_ms", sctx);
    artifacts.total_tokens = optional_count_metric(summary, "total_tokens", sctx);
    const auto usage_it = summary.find("tasks_with_token_usage");
    if (usage_it != summary.end()) {
        artifacts.tasks_with_token_usage =
            require_nonnegative_count(*usage_it, sctx + " 'tasks_with_token_usage'");
    }
    const auto export_it = summary.find("export_failures");
    if (export_it != summary.end()) {
        artifacts.export_failures =
            require_nonnegative_count(*export_it, sctx + " 'export_failures'");
    }

    if (artifacts.summary_passed + artifacts.summary_failed + artifacts.summary_errors !=
        artifacts.summary_total_tasks) {
        fail(ErrorKind::ValidationError,
             sctx + " counts (passed+failed+errors) do not add up to total_tasks");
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
        TaskRecord record =
            parse_trajectory(read_json_file(file, "trajectory"), file, run_id);
        const std::string task_id = record.task_id;
        if (!artifacts.tasks.emplace(task_id, std::move(record)).second) {
            fail(ErrorKind::ValidationError,
                 ctx + " contains duplicate trajectories for task_id '" + task_id + "'");
        }
    }

    if (artifacts.tasks.size() != artifacts.summary_total_tasks) {
        const std::string message =
            "run summary reports " + std::to_string(artifacts.summary_total_tasks) +
            " task(s) but " + std::to_string(artifacts.tasks.size()) +
            " trajectory file(s) were found";
        if (artifacts.export_failures == 0) {
            fail(ErrorKind::InputError, message);
        }
        artifacts.warnings.push_back(message + " (export_failures=" +
                                     std::to_string(artifacts.export_failures) + ")");
    }
    return artifacts;
}

// ---- Manifest/summary sanitization (WP6.5 review fix) ----
//
// The persisted manifest is a SANITIZED allowlist copy of the source
// manifest, never the raw file: only schema-v1 provenance/configuration
// fields (§4.2) are kept, and any key whose normalized name matches a
// known credential pattern is dropped at every nesting level. This runs
// before persistence and again on read, so secrets planted in artifact
// fields cannot reach SQLite, JSON output, or the dashboard.
//
// Limits (documented, not absolute): an allowlist cannot prove that a
// *kept* free-text field (e.g. a chat_options.stop entry or a skills
// directory name) never contains sensitive data. The schema-v1 fields
// kept here are provenance/configuration values, not credentials, by
// construction of BatchRunner; unknown/extra keys are dropped entirely.

bool is_sensitive_key(std::string_view key) {
    std::string lowered;
    lowered.reserve(key.size());
    for (const char ch : key) {
        lowered += static_cast<char>(
            (ch >= 'A' && ch <= 'Z') ? (ch - 'A' + 'a') : ch);
    }
    static const std::set<std::string> sensitive = {
        "api_key", "apikey", "access_token", "auth_token", "token",
        "password", "passwd", "pwd", "secret", "client_secret",
        "authorization", "auth", "credential", "credentials",
        "private_key", "access_key", "secret_key", "session_key",
        "cookie", "set_cookie",
    };
    return sensitive.contains(lowered);
}

Json clone_sanitized(const Json& value) {
    if (value.is_object()) {
        Json out = Json::object();
        for (const auto& [key, entry] : value.items()) {
            if (!is_sensitive_key(key)) {
                out[key] = clone_sanitized(entry);
            }
        }
        return out;
    }
    if (value.is_array()) {
        Json out = Json::array();
        for (const auto& entry : value) {
            out.push_back(clone_sanitized(entry));
        }
        return out;
    }
    return value;
}

Json sanitize_agent_config(const Json& agent_config) {
    Json out = Json::object();
    const auto pick = [&out](const Json& source, const char* key) {
        const auto it = source.find(key);
        if (it != source.end() && !is_sensitive_key(key)) {
            out[key] = clone_sanitized(*it);
        }
    };
    pick(agent_config, "max_steps");
    pick(agent_config, "max_tool_calls");
    pick(agent_config, "context_warning_ratio");
    if (const auto it = agent_config.find("chat_options");
        it != agent_config.end() && it->is_object()) {
        Json chat = Json::object();
        for (const char* key :
             {"temperature", "seed", "top_p", "num_ctx", "max_tokens", "stop"}) {
            const auto entry = it->find(key);
            if (entry != it->end()) {
                chat[key] = clone_sanitized(*entry);
            }
        }
        out["chat_options"] = std::move(chat);
    }
    if (const auto it = agent_config.find("loop");
        it != agent_config.end() && it->is_object()) {
        Json loop = Json::object();
        for (const char* key : {"generic_warning", "generic_critical",
                                "ping_pong_warning_cycles",
                                "ping_pong_critical_cycles"}) {
            const auto entry = it->find(key);
            if (entry != it->end()) {
                loop[key] = clone_sanitized(*entry);
            }
        }
        out["loop"] = std::move(loop);
    }
    return out;
}

Json sanitize_manifest(const Json& manifest) {
    Json out = Json::object();
    const auto copy_field = [&manifest, &out](const char* key) {
        const auto it = manifest.find(key);
        if (it != manifest.end()) {
            out[key] = clone_sanitized(*it);
        }
    };
    copy_field("schema_version");
    copy_field("run_id");
    copy_field("started_at");
    copy_field("git_commit");

    const Json dataset = manifest.value("dataset", Json(nullptr));
    if (dataset.is_null()) {
        out["dataset"] = nullptr;
    } else if (dataset.is_object()) {
        Json kept = Json::object();
        for (const char* key : {"dataset_id", "version", "task_count", "tasks_hash"}) {
            const auto it = dataset.find(key);
            if (it != dataset.end()) {
                kept[key] = clone_sanitized(*it);
            }
        }
        out["dataset"] = std::move(kept);
    }

    if (const auto it = manifest.find("model");
        it != manifest.end() && it->is_object()) {
        Json model = Json::object();
        if (const auto configured = it->find("configured");
            configured != it->end()) {
            model["configured"] = clone_sanitized(*configured);
        }
        out["model"] = std::move(model);
    }

    if (const auto it = manifest.find("agent_config"); it != manifest.end()) {
        out["agent_config"] =
            it->is_object() ? sanitize_agent_config(*it) : Json::object();
    }

    if (const auto it = manifest.find("tools");
        it != manifest.end() && it->is_object()) {
        Json tools = Json::object();
        if (const auto allowlist = it->find("allowlist");
            allowlist != it->end() && allowlist->is_array()) {
            Json kept = Json::array();
            for (const auto& entry : *allowlist) {
                if (entry.is_string()) {
                    kept.push_back(entry);
                }
            }
            tools["allowlist"] = std::move(kept);
        }
        out["tools"] = std::move(tools);
    }

    if (const auto it = manifest.find("skills");
        it != manifest.end() && it->is_object()) {
        Json skills = Json::object();
        for (const char* key : {"directory", "count", "fingerprint"}) {
            const auto entry = it->find(key);
            if (entry != it->end()) {
                skills[key] = clone_sanitized(*entry);
            }
        }
        out["skills"] = std::move(skills);
    }

    if (const auto it = manifest.find("platform");
        it != manifest.end() && it->is_object()) {
        Json platform = Json::object();
        for (const char* key : {"os", "arch"}) {
            const auto entry = it->find(key);
            if (entry != it->end()) {
                platform[key] = clone_sanitized(*entry);
            }
        }
        out["platform"] = std::move(platform);
    }
    return out;
}

Json sanitize_summary(const Json& summary) {
    Json out = Json::object();
    for (const char* key : {"total_tasks", "passed", "failed", "errors",
                            "overall_success_rate", "evaluable_success_rate",
                            "average_task_time_ms", "average_llm_latency_ms",
                            "total_tokens", "tasks_with_token_usage",
                            "export_failures"}) {
        const auto it = summary.find(key);
        if (it != summary.end()) {
            out[key] = clone_sanitized(*it);
        }
    }
    return out;
}

// FNV-1a 64-bit fingerprint (change detection only, same convention as
// manifest tasks_hash) over the SANITIZED manifest, the SANITIZED summary
// and the canonical JSON dump of every stored task snapshot
// (task_record_to_json: task_id, effective status, has_evaluation,
// evaluation_status, model, success, termination_reason, total_tokens,
// total_time_ms, step/tool counts, evaluation_message). JSON dumps make
// null vs empty-string vs false vs 0 unambiguous. No step text, tool
// arguments or tool results enter the fingerprint.
std::string fingerprint_artifacts(const LoadedArtifacts& artifacts) {
    std::uint64_t hash = 14695981039346656037ull;
    const auto feed = [&hash](std::string_view data) {
        for (const unsigned char ch : data) {
            hash ^= ch;
            hash *= 1099511628211ull;
        }
        hash ^= 0xff;
        hash *= 1099511628211ull;
    };
    const auto dump = [](const Json& value) {
        return value.dump(-1, ' ', false, Json::error_handler_t::replace);
    };
    feed(dump(sanitize_manifest(artifacts.manifest)));
    feed(dump(sanitize_summary(artifacts.summary)));
    for (const auto& [task_id, task] : artifacts.tasks) {
        (void)task_id;
        feed(dump(task_record_to_json(task)));
    }
    std::ostringstream out;
    out << "fnv1a64:" << std::hex << std::setw(16) << std::setfill('0') << hash;
    return out.str();
}

std::optional<double> success_rate_of(std::size_t passed, std::size_t total) {
    if (total == 0) {
        return std::nullopt;
    }
    return static_cast<double>(passed) / static_cast<double>(total);
}

std::optional<double> delta_of(const std::optional<double>& from,
                               const std::optional<double>& to) {
    if (!from.has_value() || !to.has_value()) {
        return std::nullopt;
    }
    return *to - *from;
}

std::optional<double> delta_percent_of(const std::optional<double>& from,
                                       const std::optional<double>& to) {
    if (!from.has_value() || !to.has_value()) {
        return std::nullopt;
    }
    if (*from == 0.0) {
        if (*to == 0.0) {
            return 0.0;
        }
        return std::nullopt; // undefined, mirrors WP6.4
    }
    return (*to - *from) / *from * 100.0;
}

Json opt_double_json(const std::optional<double>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

Json opt_ll_json(const std::optional<long long>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

Json opt_size_json(const std::optional<std::size_t>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

Json opt_string_json(const std::optional<std::string>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

const char* kRunColumns =
    "run_id, started_at, dataset_id, dataset_version, dataset_task_count, tasks_hash,"
    " model_configured, manifest_schema_version, git_commit, platform_os, platform_arch,"
    " skills_count, skills_fingerprint, total_tasks, passed, failed, errors,"
    " overall_success_rate, evaluable_success_rate, average_task_time_ms,"
    " average_llm_latency_ms, total_tokens, tasks_with_token_usage, export_failures,"
    " imported_at_unix_ms, source_directory";

RunRecord run_from_row(sqlite3_stmt* stmt) {
    RunRecord run;
    int col = 0;
    run.run_id = column_text(stmt, col++, "run_id");
    run.started_at = column_text(stmt, col++, "started_at");
    run.dataset_id = column_opt_text(stmt, col++);
    run.dataset_version = column_opt_text(stmt, col++);
    const auto task_count = column_opt_ll(stmt, col++);
    run.dataset_task_count =
        task_count.has_value() ? std::optional<std::size_t>(static_cast<std::size_t>(*task_count))
                               : std::nullopt;
    run.tasks_hash = column_opt_text(stmt, col++);
    run.model_configured = column_text(stmt, col++, "model_configured");
    run.manifest_schema_version =
        static_cast<int>(column_ll(stmt, col++, "manifest_schema_version"));
    run.git_commit = column_opt_text(stmt, col++);
    run.platform_os = column_opt_text(stmt, col++);
    run.platform_arch = column_opt_text(stmt, col++);
    const auto skills_count = column_opt_ll(stmt, col++);
    run.skills_count =
        skills_count.has_value()
            ? std::optional<std::size_t>(static_cast<std::size_t>(*skills_count))
            : std::nullopt;
    run.skills_fingerprint = column_opt_text(stmt, col++);
    run.total_tasks =
        static_cast<std::size_t>(column_ll(stmt, col++, "total_tasks"));
    run.passed = static_cast<std::size_t>(column_ll(stmt, col++, "passed"));
    run.failed = static_cast<std::size_t>(column_ll(stmt, col++, "failed"));
    run.errors = static_cast<std::size_t>(column_ll(stmt, col++, "errors"));
    run.overall_success_rate = column_opt_double(stmt, col++);
    run.evaluable_success_rate = column_opt_double(stmt, col++);
    run.average_task_time_ms = column_opt_double(stmt, col++);
    run.average_llm_latency_ms = column_opt_double(stmt, col++);
    run.total_tokens = column_opt_ll(stmt, col++);
    run.tasks_with_token_usage =
        static_cast<std::size_t>(column_ll(stmt, col++, "tasks_with_token_usage"));
    run.export_failures =
        static_cast<std::size_t>(column_ll(stmt, col++, "export_failures"));
    run.imported_at_unix_ms = column_ll(stmt, col++, "imported_at_unix_ms");
    run.source_directory = column_text(stmt, col++, "source_directory");
    run.success_rate = success_rate_of(run.passed, run.total_tasks);
    return run;
}

std::string html_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        switch (ch) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += ch; break;
        }
    }
    return out;
}

// Exclusive-create output file (CREATE_NEW / O_CREAT|O_EXCL), same pattern
// as WP6.4 write_comparison_report_json: an existing file is never touched.
class ExclusiveOutputFile final {
public:
    ExclusiveOutputFile(std::filesystem::path path) : path_(std::move(path)) {
#if defined(_WIN32)
        handle_ = ::CreateFileW(path_.wstring().c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            const DWORD error = ::GetLastError();
            if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) {
                fail(ErrorKind::IoError,
                     "Output file already exists and will not be overwritten: '" +
                         path_.string() + "'");
            }
            fail(ErrorKind::IoError,
                 "Cannot create output file '" + path_.string() + "': " +
                     std::error_code(static_cast<int>(error), std::system_category()).message());
        }
#else
        handle_ =
            ::open(path_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (handle_ < 0) {
            if (errno == EEXIST) {
                fail(ErrorKind::IoError,
                     "Output file already exists and will not be overwritten: '" +
                         path_.string() + "'");
            }
            fail(ErrorKind::IoError,
                 "Cannot create output file '" + path_.string() + "': " +
                     std::error_code(errno, std::system_category()).message());
        }
#endif
    }
    ~ExclusiveOutputFile() {
        if (!committed_) {
            close_quietly();
        }
    }
    ExclusiveOutputFile(const ExclusiveOutputFile&) = delete;
    ExclusiveOutputFile& operator=(const ExclusiveOutputFile&) = delete;

    void write_all(std::string_view data) {
        try {
#if defined(_WIN32)
            std::size_t offset = 0;
            while (offset < data.size()) {
                const DWORD chunk = static_cast<DWORD>(
                    std::min<std::size_t>(data.size() - offset, 1u << 20));
                DWORD written = 0;
                if (!::WriteFile(handle_, data.data() + offset, chunk, &written, nullptr) ||
                    written == 0) {
                    fail(ErrorKind::IoError, "Failed to write output file '" + path_.string() + "'");
                }
                offset += written;
            }
#else
            std::size_t offset = 0;
            while (offset < data.size()) {
                const ssize_t written =
                    ::write(handle_, data.data() + offset, data.size() - offset);
                if (written < 0 && errno == EINTR) {
                    continue;
                }
                if (written <= 0) {
                    fail(ErrorKind::IoError, "Failed to write output file '" + path_.string() + "'");
                }
                offset += static_cast<std::size_t>(written);
            }
#endif
        } catch (...) {
            close_quietly();
            std::error_code remove_ec;
            std::filesystem::remove(path_, remove_ec);
            throw;
        }
    }

    void commit() {
#if defined(_WIN32)
        const bool ok = ::CloseHandle(handle_) != 0;
#else
        const bool ok = ::close(handle_) == 0;
#endif
        handle_ = invalid_handle();
        committed_ = true;
        if (!ok) {
            std::error_code remove_ec;
            std::filesystem::remove(path_, remove_ec);
            fail(ErrorKind::IoError, "Failed to close output file '" + path_.string() + "'");
        }
    }

private:
#if defined(_WIN32)
    using Handle = HANDLE;
    static Handle invalid_handle() { return INVALID_HANDLE_VALUE; }
#else
    using Handle = int;
    static constexpr Handle invalid_handle() { return -1; }
#endif
    void close_quietly() {
        if (handle_ != invalid_handle()) {
#if defined(_WIN32)
            ::CloseHandle(handle_);
#else
            ::close(handle_);
#endif
            handle_ = invalid_handle();
        }
    }

    Handle handle_ = invalid_handle();
    bool committed_ = false;
    std::filesystem::path path_;
};

} // namespace

std::string to_string(ImportOutcome outcome) {
    switch (outcome) {
        case ImportOutcome::Imported:
            return "imported";
        case ImportOutcome::AlreadyExists:
            return "already_exists";
    }
    return "imported";
}

struct BenchmarkHistoryStore::Impl {
    std::filesystem::path path;
    DatabaseHandle database;
};

BenchmarkHistoryStore::BenchmarkHistoryStore(const std::filesystem::path& database_path)
    : impl_(std::make_unique<Impl>()) {
    impl_->path = database_path;
    const std::string filename = path_as_utf8(database_path);
    if (filename.empty() || filename.find('\0') != std::string::npos) {
        fail(ErrorKind::DatabaseError, "SQLite database path must be non-empty");
    }
    sqlite3* db = nullptr;
    const int result = sqlite3_open_v2(filename.c_str(), &db,
                                       SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    impl_->database.reset(db);
    if (result != SQLITE_OK) {
        fail(ErrorKind::DatabaseError,
             "Unable to open SQLite database '" + database_path.string() +
                 "': " + sqlite_detail(db, result));
    }
    execute_sql(db, "PRAGMA foreign_keys = ON", "Unable to enable SQLite foreign keys");
    execute_sql(db, "PRAGMA busy_timeout = 5000", "Unable to set SQLite busy timeout");

    int version = 0;
    {
        Statement stmt(db, "PRAGMA user_version", "Unable to read schema version");
        if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
            version = sqlite3_column_int(stmt.get(), 0);
        }
    }
    if (version > 1) {
        fail(ErrorKind::DatabaseError,
             "Unsupported benchmark history schema version " + std::to_string(version) +
                 " (supported: 1)");
    }
    Transaction transaction(db);
    execute_sql(db,
                "CREATE TABLE IF NOT EXISTS runs ("
                " run_id TEXT PRIMARY KEY,"
                " started_at TEXT NOT NULL,"
                " dataset_id TEXT,"
                " dataset_version TEXT,"
                " dataset_task_count INTEGER,"
                " tasks_hash TEXT,"
                " model_configured TEXT NOT NULL,"
                " manifest_schema_version INTEGER NOT NULL,"
                " git_commit TEXT,"
                " platform_os TEXT,"
                " platform_arch TEXT,"
                " skills_count INTEGER,"
                " skills_fingerprint TEXT,"
                " total_tasks INTEGER NOT NULL,"
                " passed INTEGER NOT NULL,"
                " failed INTEGER NOT NULL,"
                " errors INTEGER NOT NULL,"
                " overall_success_rate REAL,"
                " evaluable_success_rate REAL,"
                " average_task_time_ms REAL,"
                " average_llm_latency_ms REAL,"
                " total_tokens INTEGER,"
                " tasks_with_token_usage INTEGER NOT NULL,"
                " export_failures INTEGER NOT NULL,"
                " manifest_json TEXT NOT NULL,"
                " summary_json TEXT NOT NULL,"
                " artifact_fingerprint TEXT NOT NULL,"
                " agent_config_json TEXT,"
                " tools_json TEXT,"
                " imported_at_unix_ms INTEGER NOT NULL,"
                " source_directory TEXT NOT NULL"
                ")",
                "Unable to create runs table");
    execute_sql(db,
                "CREATE TABLE IF NOT EXISTS task_results ("
                " run_id TEXT NOT NULL REFERENCES runs(run_id) ON DELETE CASCADE,"
                " task_id TEXT NOT NULL,"
                " status TEXT NOT NULL,"
                " has_evaluation INTEGER NOT NULL,"
                " evaluation_status TEXT,"
                " model TEXT,"
                " success INTEGER,"
                " termination_reason TEXT,"
                " total_tokens INTEGER,"
                " total_time_ms INTEGER,"
                " step_count INTEGER NOT NULL,"
                " tool_action_count INTEGER NOT NULL,"
                " tool_result_count INTEGER NOT NULL,"
                " evaluation_message TEXT NOT NULL,"
                " PRIMARY KEY(run_id, task_id)"
                ")",
                "Unable to create task_results table");
    execute_sql(db, "CREATE INDEX IF NOT EXISTS idx_runs_started_at ON runs(started_at)",
                "Unable to create started_at index");
    execute_sql(db,
                "CREATE INDEX IF NOT EXISTS idx_runs_dataset ON runs(dataset_id, dataset_version)",
                "Unable to create dataset index");
    execute_sql(db, "CREATE INDEX IF NOT EXISTS idx_runs_model ON runs(model_configured)",
                "Unable to create model index");
    execute_sql(db, "CREATE INDEX IF NOT EXISTS idx_tasks_status ON task_results(status)",
                "Unable to create task status index");
    if (version == 0) {
        execute_sql(db, "PRAGMA user_version = 1", "Unable to set schema version");
    }
    transaction.commit();
}

BenchmarkHistoryStore::~BenchmarkHistoryStore() = default;

const std::filesystem::path& BenchmarkHistoryStore::database_path() const noexcept {
    return impl_->path;
}

int BenchmarkHistoryStore::schema_version() const {
    sqlite3* db = impl_->database.get();
    Statement stmt(db, "PRAGMA user_version", "Unable to read schema version");
    const int result = sqlite3_step(stmt.get());
    if (result == SQLITE_ROW) {
        return sqlite3_column_int(stmt.get(), 0);
    }
    if (result != SQLITE_DONE) {
        fail(ErrorKind::DatabaseError,
             "Unable to read schema version: " + sqlite_detail(db, result));
    }
    return 0;
}

namespace {

std::int64_t now_unix_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::optional<std::string> manifest_dataset_string(const Json& manifest, const char* field) {
    const Json dataset = manifest.value("dataset", Json(nullptr));
    if (dataset.is_null()) {
        return std::nullopt;
    }
    const auto it = dataset.find(field);
    if (it == dataset.end() || it->is_null()) {
        return std::nullopt;
    }
    return it->get<std::string>();
}

} // namespace

ImportResult BenchmarkHistoryStore::import_run(const std::filesystem::path& run_directory) {
    // Validation happens entirely before the transaction, so a malformed
    // run can never leave a partial row behind.
    LoadedArtifacts artifacts = load_run_artifacts(run_directory);
    const Json& manifest = artifacts.manifest;
    const std::string run_id = manifest.value("run_id", std::string());
    const std::string fingerprint = fingerprint_artifacts(artifacts);

    sqlite3* db = impl_->database.get();
    Transaction transaction(db);

    std::optional<std::string> existing_fingerprint;
    {
        Statement stmt(db,
                       "SELECT artifact_fingerprint FROM runs WHERE run_id = ?1",
                       "Unable to prepare run lookup");
        bind_text(db, stmt.get(), 1, run_id, "Unable to bind run_id");
        const int result = sqlite3_step(stmt.get());
        if (result == SQLITE_ROW) {
            existing_fingerprint = column_opt_text(stmt.get(), 0);
        } else if (result != SQLITE_DONE) {
            fail(ErrorKind::DatabaseError,
                 "Unable to look up run: " + sqlite_detail(db, result));
        }
    }
    if (existing_fingerprint.has_value()) {
        if (*existing_fingerprint == fingerprint) {
            // Deterministic duplicate: identical artifacts -> no-op success.
            transaction.commit();
            return ImportResult{ImportOutcome::AlreadyExists, run_id, artifacts.tasks.size()};
        }
        fail(ErrorKind::DuplicateRun,
             "Run '" + run_id +
                 "' already exists with different content; refusing to overwrite");
    }

    const Json& dataset = manifest.value("dataset", Json(nullptr));
    std::optional<std::size_t> dataset_task_count;
    if (!dataset.is_null()) {
        dataset_task_count = static_cast<std::size_t>(
            dataset.value("task_count", 0));
    }
    const Json& tools = manifest.value("tools", Json(nullptr));
    (void)tools;
    // Persist only the sanitized allowlist copies (see sanitize_manifest).
    const Json sanitized_manifest = sanitize_manifest(manifest);
    const Json sanitized_summary = sanitize_summary(artifacts.summary);

    {
        Statement stmt(db,
                       "INSERT INTO runs("
                       " run_id, started_at, dataset_id, dataset_version, dataset_task_count,"
                       " tasks_hash, model_configured, manifest_schema_version, git_commit,"
                       " platform_os, platform_arch, skills_count, skills_fingerprint,"
                       " total_tasks, passed, failed, errors, overall_success_rate,"
                       " evaluable_success_rate, average_task_time_ms, average_llm_latency_ms,"
                       " total_tokens, tasks_with_token_usage, export_failures,"
                       " manifest_json, summary_json, artifact_fingerprint,"
                       " agent_config_json, tools_json, imported_at_unix_ms, source_directory"
                       ") VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,"
                       "?18,?19,?20,?21,?22,?23,?24,?25,?26,?27,?28,?29,?30,?31)",
                       "Unable to prepare run insert");
        int idx = 1;
        const auto bind_ll = [&](long long v) {
            check_sqlite(db, sqlite3_bind_int64(stmt.get(), idx++, v), "Unable to bind run");
        };
        bind_text(db, stmt.get(), idx++, run_id, "Unable to bind run_id");
        bind_text(db, stmt.get(), idx++,
                  manifest.value("started_at", std::string()), "Unable to bind started_at");
        bind_opt_text(db, stmt.get(), idx++,
                      manifest_dataset_string(manifest, "dataset_id"), "Unable to bind dataset");
        bind_opt_text(db, stmt.get(), idx++,
                      manifest_dataset_string(manifest, "dataset_version"),
                      "Unable to bind dataset");
        bind_opt_size(db, stmt.get(), idx++, dataset_task_count, "Unable to bind dataset");
        bind_opt_text(db, stmt.get(), idx++,
                      manifest_dataset_string(manifest, "tasks_hash"), "Unable to bind dataset");
        bind_text(db, stmt.get(), idx++,
                  manifest["model"].value("configured", std::string()),
                  "Unable to bind model");
        bind_ll(manifest.value("schema_version", 1));
        const Json git_commit = manifest.value("git_commit", Json(nullptr));
        bind_opt_text(db, stmt.get(), idx++,
                      git_commit.is_null()
                          ? std::nullopt
                          : std::optional<std::string>(git_commit.get<std::string>()),
                      "Unable to bind git_commit");
        bind_text(db, stmt.get(), idx++,
                  manifest["platform"].value("os", std::string()), "Unable to bind platform");
        bind_text(db, stmt.get(), idx++,
                  manifest["platform"].value("arch", std::string()), "Unable to bind platform");
        bind_ll(static_cast<long long>(
            manifest["skills"].value("count", std::size_t{0})));
        bind_text(db, stmt.get(), idx++,
                  manifest["skills"].value("fingerprint", std::string()),
                  "Unable to bind skills");
        bind_ll(static_cast<long long>(artifacts.summary_total_tasks));
        bind_ll(static_cast<long long>(artifacts.summary_passed));
        bind_ll(static_cast<long long>(artifacts.summary_failed));
        bind_ll(static_cast<long long>(artifacts.summary_errors));
        bind_opt_double(db, stmt.get(), idx++, artifacts.overall_success_rate,
                        "Unable to bind metric");
        bind_opt_double(db, stmt.get(), idx++, artifacts.evaluable_success_rate,
                        "Unable to bind metric");
        bind_opt_double(db, stmt.get(), idx++, artifacts.average_task_time_ms,
                        "Unable to bind metric");
        bind_opt_double(db, stmt.get(), idx++, artifacts.average_llm_latency_ms,
                        "Unable to bind metric");
        bind_opt_ll(db, stmt.get(), idx++, artifacts.total_tokens, "Unable to bind metric");
        bind_ll(static_cast<long long>(artifacts.tasks_with_token_usage));
        bind_ll(static_cast<long long>(artifacts.export_failures));
        bind_text(db, stmt.get(), idx++,
                  sanitized_manifest.dump(-1, ' ', false, Json::error_handler_t::replace),
                  "Unable to bind manifest");
        bind_text(db, stmt.get(), idx++,
                  sanitized_summary.dump(-1, ' ', false, Json::error_handler_t::replace),
                  "Unable to bind summary");
        bind_text(db, stmt.get(), idx++, fingerprint, "Unable to bind fingerprint");
        bind_text(db, stmt.get(), idx++,
                  sanitized_manifest.value("agent_config", Json(nullptr))
                      .dump(-1, ' ', false, Json::error_handler_t::replace),
                  "Unable to bind agent_config");
        bind_text(db, stmt.get(), idx++,
                  sanitized_manifest.value("tools", Json(nullptr))
                      .dump(-1, ' ', false, Json::error_handler_t::replace),
                  "Unable to bind tools");
        bind_ll(now_unix_ms());
        bind_text(db, stmt.get(), idx++, run_directory.string(), "Unable to bind source");
        const int result = sqlite3_step(stmt.get());
        if (result != SQLITE_DONE) {
            if (sqlite3_extended_errcode(db) == SQLITE_CONSTRAINT) {
                fail(ErrorKind::DuplicateRun,
                     "Run '" + run_id + "' already exists; refusing to overwrite");
            }
            fail(ErrorKind::DatabaseError,
                 "Unable to insert run: " + sqlite_detail(db, result));
        }
    }

    {
        Statement stmt(db,
                       "INSERT INTO task_results("
                       " run_id, task_id, status, has_evaluation, evaluation_status, model,"
                       " success, termination_reason, total_tokens, total_time_ms, step_count,"
                       " tool_action_count, tool_result_count, evaluation_message"
                       ") VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14)",
                       "Unable to prepare task insert");
        for (const auto& [task_id, task] : artifacts.tasks) {
            (void)task_id;
            int idx = 1;
            bind_text(db, stmt.get(), idx++, run_id, "Unable to bind task run_id");
            bind_text(db, stmt.get(), idx++, task.task_id, "Unable to bind task_id");
            bind_text(db, stmt.get(), idx++, to_string(task.status), "Unable to bind status");
            check_sqlite(db, sqlite3_bind_int64(stmt.get(), idx++, task.has_evaluation ? 1 : 0),
                         "Unable to bind has_evaluation");
            bind_opt_text(db, stmt.get(), idx++,
                          task.evaluation_status.has_value()
                              ? std::optional<std::string>(to_string(*task.evaluation_status))
                              : std::nullopt,
                          "Unable to bind evaluation_status");
            bind_opt_text(db, stmt.get(), idx++, task.model, "Unable to bind task model");
            if (task.success.has_value()) {
                check_sqlite(db, sqlite3_bind_int64(stmt.get(), idx++, *task.success ? 1 : 0),
                             "Unable to bind success");
            } else {
                check_sqlite(db, sqlite3_bind_null(stmt.get(), idx++), "Unable to bind success");
            }
            bind_opt_text(db, stmt.get(), idx++, task.termination_reason,
                          "Unable to bind termination_reason");
            bind_opt_ll(db, stmt.get(), idx++, task.total_tokens, "Unable to bind tokens");
            bind_opt_ll(db, stmt.get(), idx++, task.total_time_ms, "Unable to bind time");
            check_sqlite(db,
                         sqlite3_bind_int64(stmt.get(), idx++,
                                            static_cast<long long>(task.step_count)),
                         "Unable to bind step_count");
            check_sqlite(db,
                         sqlite3_bind_int64(stmt.get(), idx++,
                                            static_cast<long long>(task.tool_action_count)),
                         "Unable to bind tool_action_count");
            check_sqlite(db,
                         sqlite3_bind_int64(stmt.get(), idx++,
                                            static_cast<long long>(task.tool_result_count)),
                         "Unable to bind tool_result_count");
            bind_text(db, stmt.get(), idx++, task.evaluation_message,
                      "Unable to bind evaluation_message");
            const int result = sqlite3_step(stmt.get());
            if (result != SQLITE_DONE) {
                fail(ErrorKind::DatabaseError,
                     "Unable to insert task result: " + sqlite_detail(db, result));
            }
            stmt.reset("Unable to reset task insert");
        }
    }

    transaction.commit();
    return ImportResult{ImportOutcome::Imported, run_id, artifacts.tasks.size()};
}

namespace {

std::vector<RunRecord> query_runs(sqlite3* db, const RunFilter& filter) {
    std::string sql = std::string("SELECT ") + kRunColumns +
                      " FROM runs WHERE 1=1";
    if (filter.dataset_id.has_value()) {
        sql += " AND dataset_id = ?";
    }
    if (filter.dataset_version.has_value()) {
        sql += " AND dataset_version = ?";
    }
    if (filter.model.has_value()) {
        sql += " AND model_configured = ?";
    }
    if (filter.started_from.has_value()) {
        sql += " AND started_at >= ?";
    }
    if (filter.started_to.has_value()) {
        sql += " AND started_at <= ?";
    }
    sql += " ORDER BY started_at ASC, imported_at_unix_ms ASC, run_id ASC";

    Statement stmt(db, sql.c_str(), "Unable to prepare run query");
    int idx = 1;
    const auto bind_filter = [&](const std::optional<std::string>& value) {
        if (value.has_value()) {
            bind_text(db, stmt.get(), idx++, *value, "Unable to bind run filter");
        }
    };
    bind_filter(filter.dataset_id);
    bind_filter(filter.dataset_version);
    bind_filter(filter.model);
    bind_filter(filter.started_from);
    bind_filter(filter.started_to);

    std::vector<RunRecord> runs;
    int result = SQLITE_OK;
    while ((result = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        runs.push_back(run_from_row(stmt.get()));
    }
    if (result != SQLITE_DONE) {
        fail(ErrorKind::DatabaseError,
             "Unable to query runs: " + sqlite_detail(db, result));
    }
    return runs;
}

TaskRecord task_from_row(sqlite3_stmt* stmt) {
    TaskRecord task;
    int col = 0;
    task.run_id = column_text(stmt, col++, "run_id");
    task.task_id = column_text(stmt, col++, "task_id");
    const std::string status_text = column_text(stmt, col++, "status");
    task.status = parse_evaluation_status(status_text, "stored task result");
    task.has_evaluation = column_ll(stmt, col++, "has_evaluation") != 0;
    const auto eval_status = column_opt_text(stmt, col++);
    if (eval_status.has_value()) {
        task.evaluation_status = parse_evaluation_status(*eval_status, "stored task result");
    }
    task.model = column_opt_text(stmt, col++);
    const auto success = column_opt_ll(stmt, col++);
    task.success = success.has_value() ? std::optional<bool>(*success != 0) : std::nullopt;
    task.termination_reason = column_opt_text(stmt, col++);
    task.total_tokens = column_opt_ll(stmt, col++);
    task.total_time_ms = column_opt_ll(stmt, col++);
    task.step_count = static_cast<std::size_t>(column_ll(stmt, col++, "step_count"));
    task.tool_action_count =
        static_cast<std::size_t>(column_ll(stmt, col++, "tool_action_count"));
    task.tool_result_count =
        static_cast<std::size_t>(column_ll(stmt, col++, "tool_result_count"));
    task.evaluation_message = column_text(stmt, col++, "evaluation_message");
    return task;
}

std::vector<TaskRecord> query_tasks(sqlite3* db, const std::string& run_id) {
    Statement stmt(db,
                   "SELECT run_id, task_id, status, has_evaluation, evaluation_status, model,"
                   " success, termination_reason, total_tokens, total_time_ms, step_count,"
                   " tool_action_count, tool_result_count, evaluation_message"
                   " FROM task_results WHERE run_id = ?1 ORDER BY task_id ASC",
                   "Unable to prepare task query");
    bind_text(db, stmt.get(), 1, run_id, "Unable to bind task query run_id");
    std::vector<TaskRecord> tasks;
    int result = SQLITE_OK;
    while ((result = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        tasks.push_back(task_from_row(stmt.get()));
    }
    if (result != SQLITE_DONE) {
        fail(ErrorKind::DatabaseError,
             "Unable to query task results: " + sqlite_detail(db, result));
    }
    return tasks;
}

} // namespace

std::vector<RunRecord> BenchmarkHistoryStore::list_runs(const RunFilter& filter) const {
    return query_runs(impl_->database.get(), filter);
}

std::optional<RunDetail> BenchmarkHistoryStore::get_run(const std::string& run_id) const {
    sqlite3* db = impl_->database.get();
    RunDetail detail;
    bool found = false;
    const std::string lookup_sql = std::string("SELECT ") + kRunColumns +
                                   ", manifest_json, summary_json FROM runs WHERE run_id = ?1";
    {
        Statement stmt(db, lookup_sql.c_str(), "Unable to prepare run lookup");
        bind_text(db, stmt.get(), 1, run_id, "Unable to bind run_id lookup");
        const int result = sqlite3_step(stmt.get());
        if (result == SQLITE_ROW) {
            found = true;
            detail.run = run_from_row(stmt.get());
            const std::string manifest_text = column_text(stmt.get(), 26, "manifest_json");
            const std::string summary_text = column_text(stmt.get(), 27, "summary_json");
            try {
                // Re-sanitize on read: protects output even for databases
                // written before allowlist sanitization existed.
                detail.manifest_json = sanitize_manifest(Json::parse(manifest_text));
                detail.summary_json = sanitize_summary(Json::parse(summary_text));
            } catch (const std::exception& error) {
                fail(ErrorKind::DatabaseError,
                     std::string("Stored artifact JSON is corrupt for run '") + run_id +
                         "': " + error.what());
            }
        } else if (result != SQLITE_DONE) {
            fail(ErrorKind::DatabaseError,
                 "Unable to look up run: " + sqlite_detail(db, result));
        }
    }
    if (!found) {
        return std::nullopt;
    }
    detail.tasks = query_tasks(db, run_id);
    return detail;
}

std::vector<TaskRecord> BenchmarkHistoryStore::get_task_results(const std::string& run_id) const {
    if (!get_run(run_id).has_value()) {
        fail(ErrorKind::NotFound, "Run '" + run_id + "' not found in history database");
    }
    return query_tasks(impl_->database.get(), run_id);
}

HistoryOverview BenchmarkHistoryStore::overview() const {
    HistoryOverview overview;
    const std::vector<RunRecord> runs = list_runs();
    double task_time_sum = 0.0;
    double latency_sum = 0.0;
    long long token_sum = 0;
    for (const RunRecord& run : runs) {
        ++overview.total_runs;
        overview.total_tasks += run.total_tasks;
        overview.passed += run.passed;
        overview.failed += run.failed;
        overview.errors += run.errors;
        if (run.average_task_time_ms.has_value()) {
            task_time_sum += *run.average_task_time_ms;
            ++overview.runs_with_task_time;
        }
        if (run.average_llm_latency_ms.has_value()) {
            latency_sum += *run.average_llm_latency_ms;
            ++overview.runs_with_llm_latency;
        }
        if (run.total_tokens.has_value()) {
            token_sum += *run.total_tokens;
            ++overview.runs_with_token_usage;
        }
    }
    overview.success_rate = success_rate_of(overview.passed, overview.total_tasks);
    if (overview.runs_with_task_time > 0) {
        overview.average_task_time_ms =
            task_time_sum / static_cast<double>(overview.runs_with_task_time);
    }
    if (overview.runs_with_llm_latency > 0) {
        overview.average_llm_latency_ms =
            latency_sum / static_cast<double>(overview.runs_with_llm_latency);
    }
    if (overview.runs_with_token_usage > 0) {
        overview.total_tokens = token_sum;
    }
    return overview;
}

TrendReport BenchmarkHistoryStore::trend(const RunFilter& filter) const {
    TrendReport report;
    const std::vector<RunRecord> runs = list_runs(filter);
    sqlite3* db = impl_->database.get();

    std::vector<std::set<std::string>> task_sets;
    for (const RunRecord& run : runs) {
        TrendPoint point;
        point.run_id = run.run_id;
        point.started_at = run.started_at;
        point.dataset_id = run.dataset_id;
        point.dataset_version = run.dataset_version;
        point.tasks_hash = run.tasks_hash;
        point.model_configured = run.model_configured;
        point.total_tasks = run.total_tasks;
        point.passed = run.passed;
        point.failed = run.failed;
        point.errors = run.errors;
        point.success_rate = run.success_rate;
        point.average_task_time_ms = run.average_task_time_ms;
        point.average_llm_latency_ms = run.average_llm_latency_ms;
        point.total_tokens = run.total_tokens;
        point.export_failures = run.export_failures;

        std::set<std::string> task_set;
        {
            Statement stmt(db,
                           "SELECT task_id FROM task_results WHERE run_id = ?1",
                           "Unable to prepare trend task query");
            bind_text(db, stmt.get(), 1, run.run_id, "Unable to bind trend run_id");
            int result = SQLITE_OK;
            while ((result = sqlite3_step(stmt.get())) == SQLITE_ROW) {
                task_set.insert(column_text(stmt.get(), 0, "task_id"));
            }
            if (result != SQLITE_DONE) {
                fail(ErrorKind::DatabaseError,
                     "Unable to query trend tasks: " + sqlite_detail(db, result));
            }
        }
        point.loaded_tasks = task_set.size();
        task_sets.push_back(std::move(task_set));
        report.points.push_back(std::move(point));
    }

    const auto tokens_as_double_index = [](const TrendPoint& point) {
        return point.total_tokens.has_value()
                   ? std::optional<double>(static_cast<double>(*point.total_tokens))
                   : std::nullopt;
    };

    for (std::size_t i = 1; i < report.points.size(); ++i) {
        const TrendPoint& from = report.points[i - 1];
        const TrendPoint& to = report.points[i];
        TrendTransition transition;
        transition.from_run_id = from.run_id;
        transition.to_run_id = to.run_id;

        bool dataset_match = true;
        if (!from.dataset_id.has_value() && !to.dataset_id.has_value()) {
            dataset_match = false;
            transition.warnings.push_back(
                "dataset metadata missing (null) in both runs; trend is not comparable");
        } else if (from.dataset_id != to.dataset_id ||
                   from.dataset_version != to.dataset_version ||
                   from.tasks_hash != to.tasks_hash) {
            dataset_match = false;
            transition.warnings.push_back(
                "dataset or tasks_hash differs (" +
                from.dataset_id.value_or("<null>") + " v" +
                from.dataset_version.value_or("<null>") + " -> " +
                to.dataset_id.value_or("<null>") + " v" +
                to.dataset_version.value_or("<null>") +
                "); trend deltas are reference-only, not a regression verdict");
        }
        if (from.model_configured != to.model_configured) {
            transition.warnings.push_back(
                "model differs (" + from.model_configured + " -> " + to.model_configured +
                "); trend may reflect the model change, not only code changes");
        }
        const bool sets_equal = task_sets[i - 1] == task_sets[i];
        if (!sets_equal) {
            transition.warnings.push_back(
                "task sets differ; trend deltas are reference-only, not a regression verdict");
        }
        const bool from_complete = from.export_failures == 0 &&
                                   from.loaded_tasks == from.total_tasks;
        const bool to_complete =
            to.export_failures == 0 && to.loaded_tasks == to.total_tasks;
        if (!from_complete || !to_complete) {
            transition.warnings.push_back(
                "run artifacts incomplete (export failures or missing trajectories);"
                " trend deltas are reference-only, not a regression verdict");
        }
        transition.comparable = dataset_match && sets_equal && from_complete && to_complete;

        transition.success_rate_delta = delta_of(from.success_rate, to.success_rate);
        transition.average_task_time_ms_delta =
            delta_of(from.average_task_time_ms, to.average_task_time_ms);
        transition.average_task_time_ms_delta_percent =
            delta_percent_of(from.average_task_time_ms, to.average_task_time_ms);
        transition.average_llm_latency_ms_delta =
            delta_of(from.average_llm_latency_ms, to.average_llm_latency_ms);
        transition.average_llm_latency_ms_delta_percent =
            delta_percent_of(from.average_llm_latency_ms, to.average_llm_latency_ms);
        const auto from_tokens = tokens_as_double_index(from);
        const auto to_tokens = tokens_as_double_index(to);
        transition.total_tokens_delta = delta_of(from_tokens, to_tokens);
        transition.total_tokens_delta_percent = delta_percent_of(from_tokens, to_tokens);

        for (const std::string& warning : transition.warnings) {
            report.warnings.push_back(from.run_id + " -> " + to.run_id + ": " + warning);
        }
        report.transitions.push_back(std::move(transition));
    }
    return report;
}

namespace {

std::string dashboard_html(BenchmarkHistoryStore& store) {
    // Assemble the embedded dataset from sanitized records only: normalized
    // run/task fields, never raw trajectory step text or secrets.
    Json data = Json::object();
    data["schema_version"] = 1;
    data["overview"] = history_overview_to_json(store.overview());
    Json runs = Json::array();
    for (const RunRecord& run : store.list_runs()) {
        Json entry = run_record_to_json(run);
        Json tasks = Json::array();
        for (const TaskRecord& task : store.get_task_results(run.run_id)) {
            tasks.push_back(task_record_to_json(task));
        }
        entry["tasks"] = std::move(tasks);
        runs.push_back(std::move(entry));
    }
    data["runs"] = std::move(runs);

    std::string data_text =
        data.dump(-1, ' ', false, Json::error_handler_t::replace);
    // Keep the JSON safe inside <script>: '<' cannot start "</script>".
    std::string safe_data;
    safe_data.reserve(data_text.size());
    for (const char ch : data_text) {
        if (ch == '<') {
            safe_data += "\\u003c";
        } else {
            safe_data += ch;
        }
    }

    std::ostringstream html;
    html << "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
            "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
            "<title>OGK Benchmark History Dashboard</title>\n<style>\n"
            "body{font-family:system-ui,Segoe UI,Arial,sans-serif;margin:2rem;color:#1a1a1a;background:#fafafa}\n"
            "h1{font-size:1.4rem} h2{font-size:1.1rem;margin-top:2rem}\n"
            ".cards{display:flex;flex-wrap:wrap;gap:1rem}\n"
            ".card{background:#fff;border:1px solid #ddd;border-radius:8px;padding:1rem;min-width:150px}\n"
            ".card .value{font-size:1.4rem;font-weight:600}\n"
            ".card .label{color:#666;font-size:.85rem}\n"
            "table{border-collapse:collapse;background:#fff;width:100%;margin-top:1rem}\n"
            "th,td{border:1px solid #ddd;padding:.4rem .6rem;text-align:left;font-size:.9rem}\n"
            "th{background:#f0f0f0} tbody tr{cursor:pointer} tbody tr:hover{background:#eef4ff}\n"
            ".empty{border:1px dashed #999;background:#fff;padding:1.5rem;border-radius:8px}\n"
            ".charts{display:grid;grid-template-columns:repeat(auto-fit,minmax(320px,1fr));gap:1rem}\n"
            ".chart{background:#fff;border:1px solid #ddd;border-radius:8px;padding:1rem}\n"
            "canvas{width:100%;height:180px}\n"
            "select,input{margin:.2rem .5rem .2rem 0;padding:.3rem}\n"
            ".pass{color:#137333;font-weight:600}.fail{color:#b06000;font-weight:600}.error{color:#b3261e;font-weight:600}\n"
            "</style>\n</head>\n<body>\n"
            "<h1>OGK Benchmark History</h1>\n"
            "<p>Generated from the WP6.5 benchmark history database. No network access needed.</p>\n"
            "<div id=\"empty\" class=\"empty\" hidden>No benchmark runs in history yet. "
            "Import a run with: ogk_history import &lt;run_dir&gt; --database &lt;db_path&gt;</div>\n"
            "<div id=\"main\">\n"
            "<h2>Overview</h2>\n<div class=\"cards\" id=\"cards\"></div>\n"
            "<h2>Trend analysis</h2>\n"
            "<label>Dataset <select id=\"f-dataset\"></select></label>\n"
            "<label>Model <select id=\"f-model\"></select></label>\n"
            "<label>Search <input id=\"f-search\" type=\"search\" placeholder=\"run id\"></label>\n"
            "<div class=\"charts\">\n"
            "<div class=\"chart\"><h3>Success rate</h3><canvas id=\"c-success\" width=\"640\" height=\"180\"></canvas></div>\n"
            "<div class=\"chart\"><h3>Average task time (ms)</h3><canvas id=\"c-time\" width=\"640\" height=\"180\"></canvas></div>\n"
            "<div class=\"chart\"><h3>Average LLM latency (ms)</h3><canvas id=\"c-latency\" width=\"640\" height=\"180\"></canvas></div>\n"
            "<div class=\"chart\"><h3>Total tokens</h3><canvas id=\"c-tokens\" width=\"640\" height=\"180\"></canvas></div>\n"
            "</div>\n"
            "<h2>Run history</h2>\n"
            "<table id=\"runs\"><thead><tr>"
            "<th data-key=\"run_id\">Run ID</th><th data-key=\"started_at\">Started at</th>"
            "<th data-key=\"dataset_id\">Dataset</th><th data-key=\"model_configured\">Model</th>"
            "<th data-key=\"total_tasks\">Tasks</th><th data-key=\"success_rate\">Success rate</th>"
            "<th data-key=\"average_llm_latency_ms\">Avg LLM latency (ms)</th>"
            "<th data-key=\"total_tokens\">Total tokens</th></tr></thead>"
            "<tbody></tbody></table>\n"
            "<h2>Run details</h2>\n<div id=\"details\">Select a run in the table to see its tasks.</div>\n"
            "</div>\n"
            "<script type=\"application/json\" id=\"ogk-data\">" << safe_data << "</script>\n"
            "<script>\n"
            "var DATA=JSON.parse(document.getElementById('ogk-data').textContent);\n"
            "function fmt(v,d){if(v===null||v===undefined)return 'n/a';return typeof v==='number'?v.toFixed(d===undefined?2:d):String(v);}\n"
            "function el(tag,text,cls){var n=document.createElement(tag);if(cls)n.className=cls;if(text!==undefined)n.textContent=text;return n;}\n"
            "var runs=DATA.runs||[];\n"
            "if(runs.length===0){document.getElementById('empty').hidden=false;document.getElementById('main').hidden=true;}\n"
            "var ov=DATA.overview||{};\n"
            "var cards=[['Total runs',ov.total_runs],['Total tasks evaluated',ov.total_tasks],"
            "['PASS',ov.passed],['FAIL',ov.failed],['ERROR',ov.errors],"
            "['Success rate',ov.success_rate===null?'n/a':(ov.success_rate*100).toFixed(1)+'%'],"
            "['Avg task time (ms)',fmt(ov.average_task_time_ms,1)],"
            "['Avg LLM latency (ms)',fmt(ov.average_llm_latency_ms,1)],['Total tokens',fmt(ov.total_tokens,0)]];\n"
            "var box=document.getElementById('cards');\n"
            "cards.forEach(function(c){var d=el('div',undefined,'card');d.appendChild(el('div',String(c[1]),'value'));d.appendChild(el('div',c[0],'label'));box.appendChild(d);});\n"
            "var ds=document.getElementById('f-dataset'),mf=document.getElementById('f-model'),sf=document.getElementById('f-search');\n"
            "function fill(sel,key){var seen={};sel.appendChild(el('option','All'));sel.value='All';runs.forEach(function(r){var v=r[key]||'(none)';if(!seen[v]){seen[v]=1;sel.appendChild(el('option',v));}});}\n"
            "fill(ds,'dataset_id');fill(mf,'model_configured');\n"
            "function filtered(){return runs.filter(function(r){return (ds.value==='All'||(r.dataset_id||'(none)')===ds.value)&&(mf.value==='All'||r.model_configured===mf.value)&&(!sf.value||r.run_id.indexOf(sf.value)>=0);});}\n"
            "function drawChart(id,key,label){var cv=document.getElementById(id);if(!cv)return;var ctx=cv.getContext('2d');ctx.clearRect(0,0,cv.width,cv.height);"
            "var pts=filtered();var vals=pts.map(function(r){return r[key];}).filter(function(v){return v!==null&&v!==undefined;});"
            "ctx.fillStyle='#333';ctx.font='12px sans-serif';"
            "if(vals.length===0){ctx.fillText('No data',10,20);return;}"
            "var min=Math.min.apply(null,vals),max=Math.max.apply(null,vals);if(min===max){min-=1;max+=1;}"
            "ctx.strokeStyle='#2563eb';ctx.lineWidth=2;ctx.beginPath();var started=false;"
            "pts.forEach(function(r,i){var v=r[key];if(v===null||v===undefined){started=false;return;}var x=pts.length===1?cv.width/2:10+i*(cv.width-20)/Math.max(1,pts.length-1);var y=cv.height-15-(v-min)/(max-min)*(cv.height-30);if(!started){ctx.moveTo(x,y);started=true;}else ctx.lineTo(x,y);ctx.fillStyle='#2563eb';});"
            "ctx.stroke();pts.forEach(function(r,i){var v=r[key];if(v===null||v===undefined)return;var x=pts.length===1?cv.width/2:10+i*(cv.width-20)/Math.max(1,pts.length-1);var y=cv.height-15-(v-min)/(max-min)*(cv.height-30);ctx.beginPath();ctx.arc(x,y,3,0,7);ctx.fill();});"
            "ctx.fillStyle='#333';ctx.fillText(label+' (min '+fmt(min,2)+', max '+fmt(max,2)+')',10,14);}\n"
            "var sortKey='started_at',sortDir=1;\n"
            "function render(){var pts=filtered();"
            "drawChart('c-success','success_rate','Success rate');drawChart('c-time','average_task_time_ms','Avg task time');"
            "drawChart('c-latency','average_llm_latency_ms','Avg LLM latency');drawChart('c-tokens','total_tokens','Total tokens');"
            "var sorted=pts.slice().sort(function(a,b){var x=a[sortKey],y=b[sortKey];if(x===null||x===undefined)return 1;if(y===null||y===undefined)return -1;return (x<y?-1:x>y?1:0)*sortDir;});"
            "var tb=document.querySelector('#runs tbody');tb.textContent='';"
            "sorted.forEach(function(r){var tr=document.createElement('tr');"
            "[r.run_id,r.started_at,r.dataset_id||'(none)',r.model_configured,String(r.total_tasks),fmt(r.success_rate,3),fmt(r.average_llm_latency_ms,1),fmt(r.total_tokens,0)]"
            ".forEach(function(v){tr.appendChild(el('td',v));});"
            "tr.addEventListener('click',function(){showRun(r);});tb.appendChild(tr);});}\n"
            "function showRun(r){var d=document.getElementById('details');d.textContent='';"
            "d.appendChild(el('h3','Run '+r.run_id));"
            "var meta='Started: '+r.started_at+' | Dataset: '+(r.dataset_id||'(none)')+' v'+(r.dataset_version||'?')+' | Model: '+r.model_configured+' | PASS '+r.passed+' / FAIL '+r.failed+' / ERROR '+r.errors+' | Avg task time: '+fmt(r.average_task_time_ms,1)+' ms | Avg LLM latency: '+fmt(r.average_llm_latency_ms,1)+' ms | Tokens: '+fmt(r.total_tokens,0);"
            "d.appendChild(el('p',meta));"
            "var t=document.createElement('table');var h=document.createElement('thead');var hr=document.createElement('tr');"
            "['Task','Status','Model','Time (ms)','Tokens','Termination'].forEach(function(x){hr.appendChild(el('th',x));});h.appendChild(hr);t.appendChild(h);"
            "var b=document.createElement('tbody');"
            "(r.tasks||[]).forEach(function(task){var tr=document.createElement('tr');"
            "tr.appendChild(el('td',task.task_id));tr.appendChild(el('td',task.status,String(task.status).toLowerCase()));"
            "tr.appendChild(el('td',task.model||'n/a'));tr.appendChild(el('td',fmt(task.total_time_ms,0)));"
            "tr.appendChild(el('td',fmt(task.total_tokens,0)));tr.appendChild(el('td',task.termination_reason||'n/a'));"
            "b.appendChild(tr);});t.appendChild(b);d.appendChild(t);}\n"
            "ds.addEventListener('change',render);mf.addEventListener('change',render);sf.addEventListener('input',render);\n"
            "document.querySelectorAll('#runs th').forEach(function(th){th.addEventListener('click',function(){if(sortKey===th.dataset.key)sortDir*=-1;else{sortKey=th.dataset.key;sortDir=1;}render();});});\n"
            "if(runs.length>0)render();\n"
            "</script>\n</body>\n</html>\n";
    (void)html_escape;
    return html.str();
}

} // namespace

void BenchmarkHistoryStore::write_dashboard_html(const std::filesystem::path& output_path) const {
    const std::string html = dashboard_html(const_cast<BenchmarkHistoryStore&>(*this));
    ExclusiveOutputFile file(output_path);
    file.write_all(html);
    file.commit();
}

nlohmann::json run_record_to_json(const RunRecord& run) {
    Json out = Json::object();
    out["run_id"] = run.run_id;
    out["started_at"] = run.started_at;
    out["dataset_id"] = opt_string_json(run.dataset_id);
    out["dataset_version"] = opt_string_json(run.dataset_version);
    out["dataset_task_count"] = opt_size_json(run.dataset_task_count);
    out["tasks_hash"] = opt_string_json(run.tasks_hash);
    out["model_configured"] = run.model_configured;
    out["manifest_schema_version"] = run.manifest_schema_version;
    out["git_commit"] = opt_string_json(run.git_commit);
    out["platform_os"] = opt_string_json(run.platform_os);
    out["platform_arch"] = opt_string_json(run.platform_arch);
    out["skills_count"] = opt_size_json(run.skills_count);
    out["skills_fingerprint"] = opt_string_json(run.skills_fingerprint);
    out["total_tasks"] = run.total_tasks;
    out["passed"] = run.passed;
    out["failed"] = run.failed;
    out["errors"] = run.errors;
    out["success_rate"] = opt_double_json(run.success_rate);
    out["overall_success_rate"] = opt_double_json(run.overall_success_rate);
    out["evaluable_success_rate"] = opt_double_json(run.evaluable_success_rate);
    out["average_task_time_ms"] = opt_double_json(run.average_task_time_ms);
    out["average_llm_latency_ms"] = opt_double_json(run.average_llm_latency_ms);
    out["total_tokens"] = opt_ll_json(run.total_tokens);
    out["tasks_with_token_usage"] = run.tasks_with_token_usage;
    out["export_failures"] = run.export_failures;
    out["imported_at_unix_ms"] = run.imported_at_unix_ms;
    out["source_directory"] = run.source_directory;
    return out;
}

nlohmann::json task_record_to_json(const TaskRecord& task) {
    Json out = Json::object();
    out["run_id"] = task.run_id;
    out["task_id"] = task.task_id;
    out["status"] = to_string(task.status);
    out["has_evaluation"] = task.has_evaluation;
    out["evaluation_status"] =
        task.evaluation_status.has_value() ? Json(to_string(*task.evaluation_status))
                                           : Json(nullptr);
    out["model"] = opt_string_json(task.model);
    out["success"] = task.success.has_value() ? Json(*task.success) : Json(nullptr);
    out["termination_reason"] = opt_string_json(task.termination_reason);
    out["total_tokens"] = opt_ll_json(task.total_tokens);
    out["total_time_ms"] = opt_ll_json(task.total_time_ms);
    out["step_count"] = task.step_count;
    out["tool_action_count"] = task.tool_action_count;
    out["tool_result_count"] = task.tool_result_count;
    out["evaluation_message"] = task.evaluation_message;
    return out;
}

nlohmann::json run_detail_to_json(const RunDetail& detail) {
    Json out = Json::object();
    out["schema_version"] = 1;
    out["run"] = run_record_to_json(detail.run);
    Json tasks = Json::array();
    for (const TaskRecord& task : detail.tasks) {
        tasks.push_back(task_record_to_json(task));
    }
    out["tasks"] = std::move(tasks);
    out["manifest"] = detail.manifest_json;
    out["summary"] = detail.summary_json;
    return out;
}

nlohmann::json history_overview_to_json(const HistoryOverview& overview) {
    Json out = Json::object();
    out["schema_version"] = 1;
    out["total_runs"] = overview.total_runs;
    out["total_tasks"] = overview.total_tasks;
    out["passed"] = overview.passed;
    out["failed"] = overview.failed;
    out["errors"] = overview.errors;
    out["success_rate"] = opt_double_json(overview.success_rate);
    out["average_task_time_ms"] = opt_double_json(overview.average_task_time_ms);
    out["average_llm_latency_ms"] = opt_double_json(overview.average_llm_latency_ms);
    out["runs_with_task_time"] = overview.runs_with_task_time;
    out["runs_with_llm_latency"] = overview.runs_with_llm_latency;
    out["total_tokens"] = opt_ll_json(overview.total_tokens);
    out["runs_with_token_usage"] = overview.runs_with_token_usage;
    return out;
}

nlohmann::json trend_report_to_json(const TrendReport& report) {
    Json out = Json::object();
    out["schema_version"] = 1;
    Json points = Json::array();
    for (const TrendPoint& point : report.points) {
        Json entry = Json::object();
        entry["run_id"] = point.run_id;
        entry["started_at"] = point.started_at;
        entry["dataset_id"] = opt_string_json(point.dataset_id);
        entry["dataset_version"] = opt_string_json(point.dataset_version);
        entry["tasks_hash"] = opt_string_json(point.tasks_hash);
        entry["model_configured"] = point.model_configured;
        entry["total_tasks"] = point.total_tasks;
        entry["passed"] = point.passed;
        entry["failed"] = point.failed;
        entry["errors"] = point.errors;
        entry["success_rate"] = opt_double_json(point.success_rate);
        entry["average_task_time_ms"] = opt_double_json(point.average_task_time_ms);
        entry["average_llm_latency_ms"] = opt_double_json(point.average_llm_latency_ms);
        entry["total_tokens"] = opt_ll_json(point.total_tokens);
        entry["export_failures"] = point.export_failures;
        entry["loaded_tasks"] = point.loaded_tasks;
        points.push_back(std::move(entry));
    }
    out["points"] = std::move(points);
    Json transitions = Json::array();
    for (const TrendTransition& transition : report.transitions) {
        Json entry = Json::object();
        entry["from_run_id"] = transition.from_run_id;
        entry["to_run_id"] = transition.to_run_id;
        entry["comparable"] = transition.comparable;
        entry["warnings"] = transition.warnings;
        entry["success_rate_delta"] = opt_double_json(transition.success_rate_delta);
        entry["average_task_time_ms_delta"] =
            opt_double_json(transition.average_task_time_ms_delta);
        entry["average_task_time_ms_delta_percent"] =
            opt_double_json(transition.average_task_time_ms_delta_percent);
        entry["average_llm_latency_ms_delta"] =
            opt_double_json(transition.average_llm_latency_ms_delta);
        entry["average_llm_latency_ms_delta_percent"] =
            opt_double_json(transition.average_llm_latency_ms_delta_percent);
        entry["total_tokens_delta"] = opt_double_json(transition.total_tokens_delta);
        entry["total_tokens_delta_percent"] =
            opt_double_json(transition.total_tokens_delta_percent);
        transitions.push_back(std::move(entry));
    }
    out["transitions"] = std::move(transitions);
    out["warnings"] = report.warnings;
    return out;
}

bool history_database_exists(const std::filesystem::path& database_path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(database_path, ec);
}

} // namespace ogk::harness
