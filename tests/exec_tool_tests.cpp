#include <ogk/env/native_environment.hpp>
#include <ogk/tools/exec_tool.hpp>
#include <ogk/tools/tool_policy.hpp>
#include <ogk/tools/tool_registry.hpp>
#include <ogk/tools/tool_result_serializer.hpp>

#include "support/fake_environment.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace std::chrono_literals;
using ogk::env::testing::FakeEnvironment;
using ogk::tools::ExecTool;
using ogk::tools::ExecToolConfig;
using json = nlohmann::json;

namespace {

int passed_tests = 0;
int failed_tests = 0;

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(
    const std::string& name,
    const std::function<void()>& test
)
{
    try {
        test();
        ++passed_tests;
        std::cout << "[PASS] " << name << '\n';
    }
    catch (const std::exception& error) {
        ++failed_tests;
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
    }
}

// A syntactically absolute path on the host platform. FakeEnvironment
// never touches the filesystem, so existence does not matter here.
std::string absolute_executable()
{
    return (std::filesystem::temp_directory_path() / "ogk-exec-fixture")
        .string();
}

// Absolute path string of exactly `byte_size` bytes, for D03 boundary
// tests on every platform. Callers pass sizes above the base length.
std::string absolute_path_of_byte_size(std::size_t byte_size)
{
    std::string path = absolute_executable() + "/";
    check(byte_size >= path.size(), "test path size below base length");
    path.append(byte_size - path.size(), 'a');
    return path;
}

std::string repeated_utf8(const std::string& unit, std::size_t count)
{
    std::string result;
    result.reserve(unit.size() * count);
    for (std::size_t i = 0; i < count; ++i) {
        result += unit;
    }
    return result;
}

json make_arguments(
    const std::string& executable,
    const std::vector<std::string>& arguments
)
{
    json args = json::object();
    args["executable"] = executable;
    args["arguments"] = arguments;
    return args;
}

std::vector<std::byte> bytes_of(const std::string& text)
{
    std::vector<std::byte> result;
    result.reserve(text.size());
    for (const char ch : text) {
        result.push_back(
            static_cast<std::byte>(static_cast<unsigned char>(ch))
        );
    }
    return result;
}

ogk::env::ProcessResult exited_result(
    int exit_code,
    const std::string& stdout_text = "",
    const std::string& stderr_text = "",
    bool truncated = false
)
{
    ogk::env::ProcessResult result;
    result.stop_reason = ogk::env::ProcessStopReason::Exited;
    result.exit_code = exit_code;
    result.stdout_bytes = bytes_of(stdout_text);
    result.stderr_bytes = bytes_of(stderr_text);
    result.truncated = truncated;
    return result;
}

void check_error(
    const ogk::tools::ToolResult& result,
    ogk::tools::ErrorCode expected,
    const std::string& message
)
{
    check(!result.success(), message + " (expected an error result)");
    check(
        result.error().has_value() && result.error()->code == expected,
        message + " (unexpected error code)"
    );
    check(result.data().is_null(), message + " (error data must be null)");
}

// Direct execute() must reject the input without touching Environment.
void expect_invalid_without_call(const json& args, const std::string& label)
{
    FakeEnvironment environment;
    environment.enqueue_process_result(exited_result(0));
    ExecTool tool(environment);
    const auto result = tool.execute(args);
    check_error(result, ogk::tools::ErrorCode::InvalidArguments, label);
    check(
        environment.call_counters().run_process == 0,
        label + " (run_process must not be called)"
    );
}

} // namespace

int main()
{
    run_test("exec tool exposes name and closed schema", []() {
        FakeEnvironment environment;
        ExecTool tool(environment);
        check(tool.name() == "exec", "tool name must be exec");
        const json parameters = tool.parameters();
        check(parameters["additionalProperties"] == false,
              "schema must reject undeclared fields");
        check(parameters["properties"]["arguments"]["maxItems"] == 64,
              "arguments maxItems must be 64");
        // Membership, not order: JSON Schema gives "required" element
        // order no meaning. (basic_json::contains() is object-key lookup
        // and always returns false on an array, so use std::find.)
        const auto& required = parameters["required"];
        check(required.is_array() && required.size() == 2 &&
                  std::find(required.begin(), required.end(),
                            json("executable")) != required.end() &&
                  std::find(required.begin(), required.end(),
                            json("arguments")) != required.end(),
              "both fields must be required");
    });

    run_test("valid executable with zero arguments", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(
            exited_result(0, "hello", "warn"));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "zero arguments must succeed");
        const auto& data = result.data();
        check(data["exit_code"] == 0, "exit_code must be 0");
        check(data["stdout"] == "hello", "stdout must be captured");
        check(data["stderr"] == "warn", "stderr must be captured");
        check(data["truncated"] == false, "process must not be truncated");
        check(data["response_truncated"] == false,
              "response must not be truncated");
        check(data["stdout_captured_size_bytes"] == 5,
              "original stdout size must be preserved");
        check(data["stderr_captured_size_bytes"] == 4,
              "original stderr size must be preserved");
        check(environment.call_counters().run_process == 1,
              "run_process must be called once");
    });

    run_test("valid executable with multiple arguments", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const auto result = tool.execute(make_arguments(
            absolute_executable(), {"--flag", "value", "a;b $(x)"}));
        check(result.success(), "multiple arguments must succeed");
        const auto& history = environment.process_request_history();
        check(history.size() == 1, "exactly one request expected");
        check(history[0].arguments ==
              std::vector<std::string>{"--flag", "value", "a;b $(x)"},
              "arguments must reach Environment unchanged");
    });

    run_test("exact ProcessRequest passed to Environment", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecToolConfig config;
        config.timeout = 3s;
        config.stdout_limit_bytes = 111;
        config.stderr_limit_bytes = 222;
        ExecTool tool(environment, config);
        const std::string executable = absolute_executable();
        const auto result = tool.execute(
            make_arguments(executable, {"x"}));
        check(result.success(), "request must succeed");
        const auto& request = environment.process_request_history().at(0);
        check(request.executable == executable, "executable mismatch");
        check(request.arguments == std::vector<std::string>{"x"},
              "arguments mismatch");
        check(request.timeout == 3s, "timeout mismatch");
        check(request.stdout_limit_bytes == 111, "stdout limit mismatch");
        check(request.stderr_limit_bytes == 222, "stderr limit mismatch");
    });

    run_test("non-zero exit code is a successful invocation", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(23, "", "bad"));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "non-zero exit must not be a tool error");
        check(result.data()["exit_code"] == 23, "exit code must be 23");
        check(result.data()["stderr"] == "bad", "stderr must be kept");
    });

    run_test("missing executable field is rejected", []() {
        expect_invalid_without_call(
            json{{"arguments", json::array()}}, "missing executable");
    });

    run_test("missing arguments field is rejected", []() {
        expect_invalid_without_call(
            json{{"executable", absolute_executable()}},
            "missing arguments");
    });

    run_test("wrong JSON types are rejected", []() {
        expect_invalid_without_call(
            json{{"executable", 42}, {"arguments", json::array()}},
            "numeric executable");
        expect_invalid_without_call(
            json{{"executable", absolute_executable()},
                 {"arguments", "not-an-array"}},
            "string arguments");
        expect_invalid_without_call(
            json{{"executable", absolute_executable()},
                 {"arguments", json::array({1, 2})}},
            "non-string argument items");
        expect_invalid_without_call(
            json::array({absolute_executable()}),
            "non-object arguments");
    });

    run_test("undeclared fields are rejected", []() {
        json args = make_arguments(absolute_executable(), {});
        args["timeout"] = 999;
        expect_invalid_without_call(args, "llm-controlled timeout field");
        args = make_arguments(absolute_executable(), {});
        args["working_directory"] = "/tmp";
        expect_invalid_without_call(args, "caller working_directory field");
        args = make_arguments(absolute_executable(), {});
        args["command"] = "echo hi";
        expect_invalid_without_call(args, "shell command field");
    });

    run_test("more than 64 arguments are rejected", []() {
        expect_invalid_without_call(
            make_arguments(
                absolute_executable(),
                std::vector<std::string>(65, "x")),
            "65 arguments");
        // Exactly 64 remains valid.
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const auto result = tool.execute(make_arguments(
            absolute_executable(), std::vector<std::string>(64, "x")));
        check(result.success(), "64 arguments must be accepted");
    });

    run_test("empty executable is rejected", []() {
        expect_invalid_without_call(
            make_arguments("", {}), "empty executable");
    });

    run_test("NUL in executable or arguments is rejected", []() {
        expect_invalid_without_call(
            make_arguments(std::string("a\0b", 3), {}),
            "NUL in executable");
        expect_invalid_without_call(
            make_arguments(
                absolute_executable(),
                {std::string("before\0after", 12)}),
            "NUL in argument");
    });

    run_test("invalid UTF-8 input is rejected", []() {
        expect_invalid_without_call(
            make_arguments(std::string("\xFF\xFE", 2), {}),
            "invalid UTF-8 executable");
        expect_invalid_without_call(
            make_arguments(
                absolute_executable(),
                {std::string("\xC3\x28", 2)}),
            "invalid UTF-8 argument");
    });

    run_test("relative executable paths are rejected", []() {
        expect_invalid_without_call(
            make_arguments("relative-tool", {}), "bare name");
        expect_invalid_without_call(
            make_arguments("./tool", {}), "dot-relative path");
        expect_invalid_without_call(
            make_arguments("bin/tool", {}), "relative subpath");
    });

    run_test("invalid trusted configuration is rejected at construction",
             []() {
        FakeEnvironment environment;
        const auto throws_config_error =
            [&](const ExecToolConfig& config) {
                try {
                    ExecTool tool(environment, config);
                    (void)tool;
                }
                catch (const ogk::tools::ToolConfigError&) {
                    return true;
                }
                return false;
            };
        ExecToolConfig zero_timeout;
        zero_timeout.timeout = std::chrono::milliseconds(0);
        check(throws_config_error(zero_timeout),
              "zero timeout must be rejected");
        ExecToolConfig long_timeout;
        long_timeout.timeout = std::chrono::seconds(61);
        check(throws_config_error(long_timeout),
              "timeout above 60s must be rejected");
        ExecToolConfig large_stdout;
        large_stdout.stdout_limit_bytes = 1024U * 1024U + 1;
        check(throws_config_error(large_stdout),
              "stdout limit above 1 MiB must be rejected");
        ExecToolConfig large_stderr;
        large_stderr.stderr_limit_bytes = 1024U * 1024U + 1;
        check(throws_config_error(large_stderr),
              "stderr limit above 1 MiB must be rejected");
        ExecToolConfig edge;
        edge.timeout = std::chrono::seconds(60);
        edge.stdout_limit_bytes = 0;
        edge.stderr_limit_bytes = 1024U * 1024U;
        check(!throws_config_error(edge),
              "boundary configuration must be accepted");
    });

    run_test("executable allowlist denial maps to PermissionDenied", []() {
        FakeEnvironment environment;
        environment.enqueue_process_error(
            ogk::env::EnvironmentErrorKind::PermissionDenied, "internal");
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(result, ogk::tools::ErrorCode::PermissionDenied,
                    "allowlist denial");
        check(environment.call_counters().run_process == 1,
              "Environment must have been consulted");
    });

    run_test("timeout maps to Timeout without output", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult timeout;
        timeout.stop_reason = ogk::env::ProcessStopReason::TimedOut;
        timeout.stdout_bytes = bytes_of("partial");
        environment.enqueue_process_result(timeout);
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(result, ogk::tools::ErrorCode::Timeout, "timeout");
    });

    run_test("invalid UTF-8 takes precedence over timeout", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult timed_out;
        timed_out.stop_reason = ogk::env::ProcessStopReason::TimedOut;
        timed_out.stdout_bytes = {std::byte{0xFF}};
        timed_out.stderr_bytes = bytes_of("stderr-marker");
        environment.enqueue_process_result(timed_out);
        ExecTool tool(environment);
        const auto outcome = tool.execute(
            make_arguments(absolute_executable(), {}));
        // P3-D50 validation runs before stop_reason classification, so
        // invalid UTF-8 wins over TimedOut: ExecutionFailed, not Timeout.
        check_error(outcome, ogk::tools::ErrorCode::ExecutionFailed,
                    "invalid UTF-8 timeout");
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(outcome);
        check(serialized.find("stderr-marker") == std::string::npos,
              "valid stream must not be exposed either (P3-D50)");
        check(serialized.find("TIMEOUT") == std::string::npos,
              "invalid UTF-8 must not be classified as Timeout");
    });

    run_test("process output limit is distinguishable from response limit",
             []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult limited;
        limited.stop_reason = ogk::env::ProcessStopReason::OutputLimit;
        limited.stdout_bytes = bytes_of(std::string(5000, 'o'));
        limited.truncated = true;
        environment.enqueue_process_result(limited);
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "output limit must succeed");
        check(result.data()["truncated"] == true,
              "process truncation must be reported");
        check(result.data()["response_truncated"] == false,
              "response must not be truncated for 5000 bytes");
        check(result.data()["exit_code"].is_null(),
              "forced stop must have null exit_code");
        check(result.data()["stdout_captured_size_bytes"] == 5000,
              "original size must be the captured size");
        check(result.data()["stdout"].get<std::string>().size() == 5000,
              "captured output must be kept in full");
    });

    run_test("response truncation preserves metadata within 8 KiB", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(
            exited_result(7, std::string(100000, 'a'), "err"));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "large output must succeed");
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(result);
        check(serialized.size() <=
              ogk::tools::ToolResultSerializer::max_serialized_bytes,
              "serialized response must fit the 8 KiB budget");
        const json parsed = json::parse(serialized);
        check(parsed.contains("data"),
              "response must stay structured data, not a preview envelope");
        const auto& data = parsed["data"];
        check(data["exit_code"] == 7, "exit status must be preserved");
        check(data["truncated"] == false,
              "process must not be reported truncated");
        check(data["response_truncated"] == true,
              "response truncation must be reported");
        check(data["stdout_captured_size_bytes"] == 100000,
              "original stdout size must be preserved");
        check(data["stderr_captured_size_bytes"] == 3,
              "original stderr size must be preserved");
        check(data["stderr"] == "err", "short stderr must be kept in full");
        const std::string kept = data["stdout"].get<std::string>();
        check(!kept.empty() && kept.size() < 100000,
              "stdout must be a non-empty prefix");
        check(kept == std::string(kept.size(), 'a'),
              "kept stdout must be a prefix of the original");
    });

    run_test("response budget accounts for JSON escaping", []() {
        FakeEnvironment environment;
        // Each quote serializes as \" (2 bytes), so a fixed raw-byte cap
        // assumption would overshoot the budget.
        environment.enqueue_process_result(
            exited_result(0, std::string(50000, '"')));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "escaping-heavy output must succeed");
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(result);
        check(serialized.size() <=
              ogk::tools::ToolResultSerializer::max_serialized_bytes,
              "escaped response must fit the 8 KiB budget");
        const json parsed = json::parse(serialized);
        check(parsed["data"]["response_truncated"] == true,
              "escaping-heavy output must be response-truncated");
        const std::string kept =
            parsed["data"]["stdout"].get<std::string>();
        check(kept == std::string(kept.size(), '"'),
              "kept stdout must be a prefix of the original");
    });

    run_test("response truncation cuts at UTF-8 boundaries", []() {
        FakeEnvironment environment;
        std::string multibyte;
        for (int i = 0; i < 50000; ++i) {
            multibyte += "\xC3\xA9"; // U+00E9 in UTF-8
        }
        environment.enqueue_process_result(exited_result(0, multibyte));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "multibyte output must succeed");
        // Serializer throws on invalid UTF-8; reaching here with a kept
        // prefix that re-encodes cleanly proves boundary-safe cutting.
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(result);
        check(serialized.size() <=
              ogk::tools::ToolResultSerializer::max_serialized_bytes,
              "multibyte response must fit the 8 KiB budget");
        const json parsed = json::parse(serialized);
        check(parsed["data"]["response_truncated"] == true,
              "multibyte output must be response-truncated");
        check(parsed["data"]["stdout_captured_size_bytes"] == 100000,
              "original multibyte size must be preserved");
    });

    run_test("process and response truncation are distinguishable", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult limited;
        limited.stop_reason = ogk::env::ProcessStopReason::OutputLimit;
        limited.stdout_bytes = bytes_of(std::string(100000, 'o'));
        limited.truncated = true;
        environment.enqueue_process_result(limited);
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "combined truncation must succeed");
        check(result.data()["truncated"] == true,
              "process truncation flag must be set");
        check(result.data()["response_truncated"] == true,
              "response truncation flag must be set");
        check(result.data()["exit_code"].is_null(),
              "forced stop must have null exit_code");
    });

    run_test("response truncation cuts both large streams", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(
            3,
            std::string(100000, 'o'),
            repeated_utf8("\xC3\xA9", 50000)));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "both-large output must succeed");
        // Verify with the real serializer, not ExecTool's size mirror.
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(result);
        check(serialized.size() <=
              ogk::tools::ToolResultSerializer::max_serialized_bytes,
              "serialized response must fit the 8 KiB budget");
        const json parsed = json::parse(serialized);
        check(parsed.contains("data"),
              "response must stay structured data, not a preview envelope");
        const auto& data = parsed["data"];
        check(data["exit_code"] == 3, "exit status must be preserved");
        check(data["truncated"] == false,
              "process must not be reported truncated");
        check(data["response_truncated"] == true,
              "response truncation must be reported");
        check(data["stdout_captured_size_bytes"] == 100000,
              "original stdout size must be preserved");
        check(data["stderr_captured_size_bytes"] == 100000,
              "original stderr size must be preserved");
        const std::string kept_stdout =
            data["stdout"].get<std::string>();
        const std::string kept_stderr =
            data["stderr"].get<std::string>();
        check(!kept_stdout.empty() && kept_stdout.size() < 100000,
              "stdout must be a truncated non-empty prefix");
        check(kept_stdout == std::string(kept_stdout.size(), 'o'),
              "kept stdout must be a prefix of the original");
        check(!kept_stderr.empty() && kept_stderr.size() < 100000,
              "stderr must be a truncated non-empty prefix");
        check(kept_stderr.size() % 2 == 0,
              "kept stderr must not split a UTF-8 code point");
        check(kept_stderr ==
                  repeated_utf8("\xC3\xA9", kept_stderr.size() / 2),
              "kept stderr must be a prefix of the original");
    });

    run_test("both large streams distinguish process and response truncation",
             []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult limited;
        limited.stop_reason = ogk::env::ProcessStopReason::OutputLimit;
        limited.stdout_bytes = bytes_of(std::string(100000, 'o'));
        limited.stderr_bytes = bytes_of(std::string(100000, 'e'));
        limited.truncated = true;
        environment.enqueue_process_result(limited);
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "both-large limited output must succeed");
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(result);
        check(serialized.size() <=
              ogk::tools::ToolResultSerializer::max_serialized_bytes,
              "serialized response must fit the 8 KiB budget");
        const json parsed = json::parse(serialized);
        check(parsed.contains("data"),
              "response must stay structured data, not a preview envelope");
        const auto& data = parsed["data"];
        check(data["truncated"] == true,
              "process truncation flag must be set");
        check(data["response_truncated"] == true,
              "response truncation flag must be set");
        check(data["exit_code"].is_null(),
              "forced stop must have null exit_code");
        check(data["stdout_captured_size_bytes"] == 100000,
              "original stdout size must be preserved");
        check(data["stderr_captured_size_bytes"] == 100000,
              "original stderr size must be preserved");
        const std::string kept_stdout =
            data["stdout"].get<std::string>();
        const std::string kept_stderr =
            data["stderr"].get<std::string>();
        check(!kept_stdout.empty() && kept_stdout.size() < 100000,
              "stdout must be a truncated non-empty prefix");
        check(kept_stdout == std::string(kept_stdout.size(), 'o'),
              "kept stdout must be a prefix of the original");
        check(!kept_stderr.empty() && kept_stderr.size() < 100000,
              "stderr must be a truncated non-empty prefix");
        check(kept_stderr == std::string(kept_stderr.size(), 'e'),
              "kept stderr must be a prefix of the original");
    });

    run_test("serialized result of exactly 8192 bytes is kept untruncated",
             []() {
        constexpr std::size_t kBudget =
            ogk::tools::ToolResultSerializer::max_serialized_bytes;
        // Measure the empty-stream overhead through the public
        // serializer. Padding stdout with 'a' (no JSON escaping) then
        // only changes the length and the digit count of
        // stdout_captured_size_bytes, so the exact-fit length can be
        // solved from that measurement alone.
        FakeEnvironment probe_environment;
        probe_environment.enqueue_process_result(exited_result(0, "", ""));
        ExecTool probe_tool(probe_environment);
        const auto probe = probe_tool.execute(
            make_arguments(absolute_executable(), {}));
        check(probe.success(), "probe result must succeed");
        const std::size_t empty_size =
            ogk::tools::ToolResultSerializer::serialize(probe).size();
        check(empty_size < kBudget, "empty overhead must fit the budget");
        const auto raw_size = [&](std::size_t length) {
            return empty_size + length +
                   (std::to_string(length).size() - 1);
        };
        std::size_t length = kBudget - empty_size;
        while (raw_size(length) > kBudget) {
            --length;
        }
        while (raw_size(length + 1) <= kBudget) {
            ++length;
        }
        check(raw_size(length) == kBudget,
              "test setup must land exactly on the budget");
        FakeEnvironment environment;
        environment.enqueue_process_result(
            exited_result(0, std::string(length, 'a'), ""));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "exact-fit output must succeed");
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(result);
        check(serialized.size() == kBudget,
              "serialized response must be exactly the budget");
        const json parsed = json::parse(serialized);
        check(parsed.contains("data"),
              "exact fit must stay structured data, not an envelope");
        const auto& data = parsed["data"];
        check(data["truncated"] == false,
              "process must not be reported truncated");
        check(data["response_truncated"] == false,
              "exact fit must not be response-truncated");
        check(data["stdout_captured_size_bytes"] == length,
              "captured stdout size must match the padding length");
        check(data["stderr_captured_size_bytes"] == 0,
              "captured stderr size must stay zero");
        check(data["stdout"].get<std::string>().size() == length,
              "exact fit must keep stdout in full");
    });

    run_test("invalid UTF-8 in stdout hides both streams", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult result;
        result.stop_reason = ogk::env::ProcessStopReason::Exited;
        result.exit_code = 0;
        result.stdout_bytes = {std::byte{0xFF}};
        result.stderr_bytes = bytes_of("stderr-marker");
        environment.enqueue_process_result(result);
        ExecTool tool(environment);
        const auto outcome = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(outcome, ogk::tools::ErrorCode::ExecutionFailed,
                    "invalid UTF-8 stdout");
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(outcome);
        check(serialized.find("stderr-marker") == std::string::npos,
              "valid stream must not be exposed either (P3-D50)");
    });

    run_test("invalid UTF-8 in stderr hides both streams", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult result;
        result.stop_reason = ogk::env::ProcessStopReason::Exited;
        result.exit_code = 0;
        result.stdout_bytes = bytes_of("stdout-marker");
        result.stderr_bytes = {std::byte{0x80}};
        environment.enqueue_process_result(result);
        ExecTool tool(environment);
        const auto outcome = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(outcome, ogk::tools::ErrorCode::ExecutionFailed,
                    "invalid UTF-8 stderr");
        const std::string serialized =
            ogk::tools::ToolResultSerializer::serialize(outcome);
        check(serialized.find("stdout-marker") == std::string::npos,
              "valid stream must not be exposed either (P3-D50)");
    });

    run_test("invalid UTF-8 in both streams fails", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult result;
        result.stop_reason = ogk::env::ProcessStopReason::Exited;
        result.exit_code = 0;
        result.stdout_bytes = {std::byte{0xFF}};
        result.stderr_bytes = {std::byte{0xFE}};
        environment.enqueue_process_result(result);
        ExecTool tool(environment);
        const auto outcome = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(outcome, ogk::tools::ErrorCode::ExecutionFailed,
                    "invalid UTF-8 in both streams");
    });

    run_test("partial code point at process truncation still fails", []() {
        // Strict validation: a trailing partial code point must not be
        // silently dropped just because the global truncated flag is set.
        FakeEnvironment environment;
        ogk::env::ProcessResult result;
        result.stop_reason = ogk::env::ProcessStopReason::OutputLimit;
        result.stdout_bytes = bytes_of("abc");
        result.stdout_bytes.push_back(std::byte{0xC3});
        result.truncated = true;
        environment.enqueue_process_result(result);
        ExecTool tool(environment);
        const auto outcome = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(outcome, ogk::tools::ErrorCode::ExecutionFailed,
                    "partial code point in truncated output");
    });

    run_test("launch failure maps to generic ExecutionFailed", []() {
        FakeEnvironment environment;
        environment.enqueue_process_error(
            ogk::env::EnvironmentErrorKind::ExecutionFailed,
            "secret internal detail /home/user/key");
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(result, ogk::tools::ErrorCode::ExecutionFailed,
                    "launch failure");
        const std::string& message = result.error()->message;
        check(message.find("secret") == std::string::npos &&
              message.find("/home") == std::string::npos,
              "internal error detail must not leak");
    });

    run_test("missing executable maps to ResourceNotFound", []() {
        FakeEnvironment environment;
        environment.enqueue_process_error(
            ogk::env::EnvironmentErrorKind::NotFound, "internal");
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(result, ogk::tools::ErrorCode::ResourceNotFound,
                    "missing executable");
        check(result.error()->message.find(absolute_executable()) ==
              std::string::npos, "resolved path must not leak");
    });

    run_test("environment InvalidArgument maps to InvalidArguments", []() {
        FakeEnvironment environment;
        environment.enqueue_process_error(
            ogk::env::EnvironmentErrorKind::InvalidArgument, "internal");
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(result, ogk::tools::ErrorCode::InvalidArguments,
                    "environment invalid argument");
    });

    run_test("signaled process maps to ExecutionFailed", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult result;
        result.stop_reason = ogk::env::ProcessStopReason::Signaled;
        result.signal_number = 9;
        result.stdout_bytes = bytes_of("signal-marker");
        environment.enqueue_process_result(result);
        ExecTool tool(environment);
        const auto outcome = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(outcome, ogk::tools::ErrorCode::ExecutionFailed,
                    "signaled process");
    });

    run_test("exited result without exit code fails generically", []() {
        FakeEnvironment environment;
        ogk::env::ProcessResult result;
        result.stop_reason = ogk::env::ProcessStopReason::Exited;
        environment.enqueue_process_result(result);
        ExecTool tool(environment);
        const auto outcome = tool.execute(
            make_arguments(absolute_executable(), {}));
        check_error(outcome, ogk::tools::ErrorCode::ExecutionFailed,
                    "exited without exit code");
    });

    run_test("registry allows exec when ToolPolicy permits it", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0, "ok"));
        ogk::tools::ToolPolicy policy;
        policy.set_allowlist({"exec"});
        ogk::tools::ToolRegistry registry(policy);
        registry.register_tool(std::make_unique<ExecTool>(environment));
        check(registry.get_definitions().size() == 1,
              "exec must be exposed when allowed");
        const auto result = registry.execute(
            "exec", make_arguments(absolute_executable(), {}));
        check(result.success(), "registry execution must succeed");
        check(environment.call_counters().run_process == 1,
              "process must run exactly once");
    });

    run_test("ToolPolicy denial prevents process execution", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ogk::tools::ToolPolicy policy;
        policy.set_allowlist({"calculator"});
        ogk::tools::ToolRegistry registry(policy);
        registry.register_tool(std::make_unique<ExecTool>(environment));
        check(registry.get_definitions().empty(),
              "denied exec must not be exposed to the LLM");
        const auto result = registry.execute(
            "exec", make_arguments(absolute_executable(), {}));
        check_error(result, ogk::tools::ErrorCode::PermissionDenied,
                    "policy denial");
        check(environment.call_counters().run_process == 0,
              "denied tool must never reach the Environment");
    });

    run_test("default ToolPolicy denies exec", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ogk::tools::ToolRegistry registry;
        registry.register_tool(std::make_unique<ExecTool>(environment));
        const auto result = registry.execute(
            "exec", make_arguments(absolute_executable(), {}));
        check_error(result, ogk::tools::ErrorCode::PermissionDenied,
                    "default deny");
        check(environment.call_counters().run_process == 0,
              "default policy must prevent execution");
    });

    run_test("registry validation prevents process execution", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ogk::tools::ToolPolicy policy;
        policy.set_allowlist({"exec"});
        ogk::tools::ToolRegistry registry(policy);
        registry.register_tool(std::make_unique<ExecTool>(environment));
        const auto result = registry.execute(
            "exec",
            make_arguments(
                absolute_executable(),
                std::vector<std::string>(65, "x")));
        check_error(result, ogk::tools::ErrorCode::InvalidArguments,
                    "registry schema validation");
        check(environment.call_counters().run_process == 0,
              "invalid arguments must not reach the Environment");
    });

    run_test("D03 executable path of exactly 4 KiB is accepted", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const std::string executable = absolute_path_of_byte_size(4096);
        check(executable.size() == 4096, "fixture must be 4096 bytes");
        const auto result = tool.execute(make_arguments(executable, {}));
        check(result.success(), "4 KiB executable path must be accepted");
        check(environment.call_counters().run_process == 1,
              "valid input must call Environment exactly once");
        check(environment.process_request_history().at(0).executable ==
              executable, "executable must reach Environment unchanged");
    });

    run_test("D03 executable path of 4 KiB + 1 byte is rejected", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const auto result = tool.execute(make_arguments(
            absolute_path_of_byte_size(4097), {}));
        check_error(result, ogk::tools::ErrorCode::InvalidArguments,
                    "oversized executable path");
        check(result.error()->field_path == "/executable",
              "oversized executable must report /executable");
        check(environment.call_counters().run_process == 0,
              "oversized executable must not reach Environment");
    });

    run_test("D03 executable limit counts bytes not code points", []() {
        // U+00E9 is 2 bytes in UTF-8: 2100 copies exceed 4096 bytes
        // while staying far below 4096 code points on any host path.
        const std::string oversized =
            absolute_executable() + "/" + repeated_utf8("\xC3\xA9", 2100);
        check(oversized.size() > 4096, "fixture must exceed 4 KiB");
        expect_invalid_without_call(
            make_arguments(oversized, {}),
            "multibyte executable over 4 KiB of bytes");
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const std::string fitting =
            absolute_executable() + "/" + repeated_utf8("\xC3\xA9", 2000);
        check(fitting.size() <= 4096, "fixture must fit in 4 KiB");
        const auto result = tool.execute(make_arguments(fitting, {}));
        check(result.success(), "multibyte executable within 4 KiB of "
                                "bytes must be accepted");
        check(environment.call_counters().run_process == 1,
              "fitting multibyte executable must run once");
    });

    run_test("D03 single argument of exactly 16 KiB is accepted", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const std::string argument(16384, 'x');
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {argument}));
        check(result.success(), "16 KiB argument must be accepted");
        check(environment.call_counters().run_process == 1,
              "valid argument must call Environment exactly once");
        check(environment.process_request_history().at(0).arguments ==
              std::vector<std::string>{argument},
              "argument must reach Environment unchanged");
    });

    run_test("D03 single argument of 16 KiB + 1 byte is rejected", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const auto result = tool.execute(make_arguments(
            absolute_executable(), {std::string(16385, 'x')}));
        check_error(result, ogk::tools::ErrorCode::InvalidArguments,
                    "oversized single argument");
        check(result.error()->field_path == "/arguments/0",
              "oversized argument must report its index");
        check(environment.call_counters().run_process == 0,
              "oversized argument must not reach Environment");
    });

    run_test("D03 total arguments of exactly 64 KiB are accepted", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const std::vector<std::string> arguments(
            4, std::string(16384, 'x'));
        const auto result = tool.execute(
            make_arguments(absolute_executable(), arguments));
        check(result.success(), "64 KiB total must be accepted");
        check(environment.call_counters().run_process == 1,
              "valid total must call Environment exactly once");
    });

    run_test("D03 total arguments of 64 KiB + 1 byte are rejected", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        std::vector<std::string> arguments(4, std::string(16384, 'x'));
        arguments.push_back("y");
        const auto result = tool.execute(
            make_arguments(absolute_executable(), arguments));
        check_error(result, ogk::tools::ErrorCode::InvalidArguments,
                    "total size over 64 KiB");
        check(result.error()->field_path == "/arguments",
              "total-size violation must report /arguments");
        check(environment.call_counters().run_process == 0,
              "over-limit total must not reach Environment");
    });

    run_test("D03 empty argument is accepted", []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {""}));
        check(result.success(), "empty argument must be accepted");
        check(environment.process_request_history().at(0).arguments ==
              std::vector<std::string>{""},
              "empty argument must reach Environment unchanged");
    });

    run_test("D03 many arguments exceeding the total are rejected", []() {
        expect_invalid_without_call(
            make_arguments(
                absolute_executable(),
                std::vector<std::string>(8, std::string(16384, 'x'))),
            "8 x 16 KiB arguments");
    });

    run_test("D03 total accumulation is overflow-safe", []() {
        // 64 arguments of the maximum per-item size would sum to 1 MiB
        // if accumulated unchecked. The budget-remaining comparison
        // rejects at the first item that exceeds the remaining budget,
        // so the running total can never overflow size_t.
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const auto result = tool.execute(make_arguments(
            absolute_executable(),
            std::vector<std::string>(64, std::string(16384, 'x'))));
        check_error(result, ogk::tools::ErrorCode::InvalidArguments,
                    "overflow-risk total");
        check(result.error()->field_path == "/arguments",
              "overflow-risk total must report /arguments");
        check(environment.call_counters().run_process == 0,
              "overflow-risk total must not reach Environment");
    });

    run_test("D03 argument limits count bytes not code points", []() {
        // U+00E9: 8192 copies = 16384 bytes (accepted);
        // 8193 copies = 16386 bytes (rejected) although the code-point
        // count is well below any character-based reading of 16 KiB.
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0));
        ExecTool tool(environment);
        const std::string fitting = repeated_utf8("\xC3\xA9", 8192);
        check(fitting.size() == 16384, "fixture must be 16384 bytes");
        const auto accepted = tool.execute(
            make_arguments(absolute_executable(), {fitting}));
        check(accepted.success(),
              "16384-byte multibyte argument must be accepted");
        check(environment.call_counters().run_process == 1,
              "fitting multibyte argument must run once");
        const std::string oversized = repeated_utf8("\xC3\xA9", 8193);
        check(oversized.size() == 16386, "fixture must be 16386 bytes");
        expect_invalid_without_call(
            make_arguments(absolute_executable(), {oversized}),
            "multibyte argument over 16 KiB of bytes");
    });

    run_test("success data reports captured sizes and no signal field",
             []() {
        FakeEnvironment environment;
        environment.enqueue_process_result(exited_result(0, "abc", "de"));
        ExecTool tool(environment);
        const auto result = tool.execute(
            make_arguments(absolute_executable(), {}));
        check(result.success(), "invocation must succeed");
        check(result.data()["stdout_captured_size_bytes"] == 3,
              "captured stdout size must be reported");
        check(result.data()["stderr_captured_size_bytes"] == 2,
              "captured stderr size must be reported");
        check(!result.data().contains("signal_number"),
              "success data must not carry an always-null signal_number");
        check(!result.data().contains("stdout_original_size_bytes"),
              "captured sizes must not be labeled as original sizes");
    });

#if defined(_WIN32)
    run_test("windows native execution via helper", []() {
        wchar_t buf[MAX_PATH];
        GetModuleFileNameW(nullptr, buf, MAX_PATH);
        const std::filesystem::path helper =
            std::filesystem::path(buf).parent_path() / "ogk_windows_helper.exe";
        check(std::filesystem::exists(helper), "windows helper fixture exists");
        const std::filesystem::path workspace =
            std::filesystem::temp_directory_path() /
            ("ogk-exec-tool-windows-" +
             std::to_string(std::chrono::steady_clock::now()
                                .time_since_epoch()
                                .count()));
        std::filesystem::create_directories(workspace);
        ogk::env::NativeEnvironment environment(workspace, {helper}, {});
        ExecTool tool(environment);
        const auto result = tool.execute(make_arguments(
            helper.string(), {"echo-args", "hello"}));
        check(result.success(), "windows native execution succeeds");
        check(result.data().contains("stdout"), "result carries stdout");
        std::error_code ignored;
        std::filesystem::remove_all(workspace, ignored);
    });
#endif

    std::cout << "\n========== EXEC TOOL TEST SUMMARY ==========\n";
    std::cout << "Passed: " << passed_tests << '\n';
    std::cout << "Failed: " << failed_tests << '\n';
    std::cout << "============================================\n";
    return failed_tests == 0 ? 0 : 1;
}
