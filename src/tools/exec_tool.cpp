#include <ogk/tools/exec_tool.hpp>

#include "file_tool_utils.hpp"

#include <ogk/tools/tool_error.hpp>
#include <ogk/tools/tool_errors.hpp>
#include <ogk/tools/tool_result_serializer.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ogk::tools {
namespace {

constexpr std::size_t kMaximumArguments = 64;
constexpr auto kMaximumTimeout = std::chrono::seconds(60);
constexpr std::size_t kMaximumOutputBytes = 1024U * 1024U;

// Approved D03 input limits, measured in bytes (std::string size), not
// Unicode code points. Enforced by runtime validation in execute();
// the JSON Schema intentionally carries no maxLength because the
// validator counts code points, which is not equivalent.
constexpr std::size_t kMaximumExecutableBytes = 4U * 1024U;
constexpr std::size_t kMaximumArgumentBytes = 16U * 1024U;
constexpr std::size_t kMaximumArgumentsTotalBytes = 64U * 1024U;

[[nodiscard]] bool contains_nul(std::string_view text) noexcept
{
    return text.find('\0') != std::string_view::npos;
}

[[nodiscard]] ToolResult invalid_arguments(
    std::string message,
    std::string field_path
)
{
    return ToolResult::make_error(
        ErrorCode::InvalidArguments,
        std::move(message),
        std::move(field_path)
    );
}

[[nodiscard]] std::string bytes_to_string(
    const std::vector<std::byte>& bytes
)
{
    std::string result;
    result.reserve(bytes.size());
    for (const std::byte value : bytes) {
        result.push_back(
            static_cast<char>(std::to_integer<unsigned char>(value))
        );
    }
    return result;
}

// Length of the longest prefix of a validated UTF-8 string that fits in
// max_bytes without splitting a code point.
[[nodiscard]] std::size_t utf8_prefix_length(
    std::string_view text,
    std::size_t max_bytes
) noexcept
{
    const std::size_t limit = std::min(max_bytes, text.size());
    std::size_t offset = 0;
    while (offset < limit) {
        const auto lead = static_cast<unsigned char>(text[offset]);
        const std::size_t sequence_size = lead <= 0x7f
            ? 1
            : lead <= 0xdf
                ? 2
                : lead <= 0xef
                    ? 3
                    : 4;
        if (sequence_size > limit - offset) {
            break;
        }
        offset += sequence_size;
    }
    return offset;
}

using Json = nlohmann::json;

[[nodiscard]] Json make_success_data(
    const std::optional<int>& exit_code,
    std::string_view stdout_text,
    std::string_view stderr_text,
    bool process_truncated,
    bool response_truncated,
    std::size_t stdout_captured_size,
    std::size_t stderr_captured_size
)
{
    Json data = Json::object();
    data["exit_code"] = exit_code.has_value()
        ? Json(*exit_code)
        : Json(nullptr);
    data["stdout"] = std::string(stdout_text);
    data["stderr"] = std::string(stderr_text);
    data["truncated"] = process_truncated;
    data["response_truncated"] = response_truncated;
    // Captured sizes are the byte counts ExecTool received in the
    // ProcessResult (already bounded by the Environment output limits).
    // They are not the total bytes the process produced, which the
    // Environment does not report.
    data["stdout_captured_size_bytes"] =
        static_cast<std::uint64_t>(stdout_captured_size);
    data["stderr_captured_size_bytes"] =
        static_cast<std::uint64_t>(stderr_captured_size);
    return data;
}

// Byte size of the normal (non-envelope) serialized success result, i.e.
// the size before ToolResultSerializer would substitute its oversized
// envelope. This mirrors the serializer's success mapping so ExecTool can
// guarantee its own result stays within max_serialized_bytes as structured
// data instead of degrading into a preview envelope.
[[nodiscard]] std::size_t normal_serialized_size(const Json& data)
{
    Json normal = Json::object();
    normal["success"] = true;
    normal["data"] = data;
    normal["error"] = nullptr;
    return normal.dump(
        -1,
        ' ',
        false,
        Json::error_handler_t::strict
    ).size();
}

[[nodiscard]] ToolResult make_bounded_success(
    const std::optional<int>& exit_code,
    const std::string& stdout_text,
    const std::string& stderr_text,
    bool process_truncated
)
{
    const std::size_t stdout_captured_size = stdout_text.size();
    const std::size_t stderr_captured_size = stderr_text.size();

    Json data = make_success_data(
        exit_code,
        stdout_text,
        stderr_text,
        process_truncated,
        false,
        stdout_captured_size,
        stderr_captured_size
    );
    if (normal_serialized_size(data) <=
        ToolResultSerializer::max_serialized_bytes) {
        return ToolResult::make_success(std::move(data));
    }

    // Response truncation: keep a prefix of each stream, capped at the
    // same per-stream length, at the largest cap whose serialized form
    // fits. An equal cap preserves a short stream in full while the long
    // stream is cut. JSON escaping is accounted for because every
    // candidate is measured after serialization, never by assuming a
    // fixed raw-byte budget.
    const std::size_t largest_captured =
        std::max(stdout_captured_size, stderr_captured_size);

    const auto make_prefix_candidate = [&](std::size_t per_stream_cap) {
        const std::size_t stdout_prefix = utf8_prefix_length(
            stdout_text,
            std::min(per_stream_cap, stdout_captured_size)
        );
        const std::size_t stderr_prefix = utf8_prefix_length(
            stderr_text,
            std::min(per_stream_cap, stderr_captured_size)
        );
        return make_success_data(
            exit_code,
            std::string_view(stdout_text).substr(0, stdout_prefix),
            std::string_view(stderr_text).substr(0, stderr_prefix),
            process_truncated,
            stdout_prefix < stdout_captured_size ||
                stderr_prefix < stderr_captured_size,
            stdout_captured_size,
            stderr_captured_size
        );
    };

    std::size_t low = 0;
    std::size_t high = largest_captured;
    while (low < high) {
        const std::size_t middle = low + (high - low + 1) / 2;
        if (normal_serialized_size(make_prefix_candidate(middle)) <=
            ToolResultSerializer::max_serialized_bytes) {
            low = middle;
        }
        else {
            high = middle - 1;
        }
    }

    Json bounded = make_prefix_candidate(low);

    // Safety net: the search above measures candidates directly, so this
    // should never trigger. If it ever did (e.g. a future serializer
    // mapping change), shrink the larger stream until the result fits
    // rather than returning an oversized structured result.
    while (normal_serialized_size(bounded) >
           ToolResultSerializer::max_serialized_bytes) {
        std::string kept_stdout =
            bounded["stdout"].get_ref<const std::string&>();
        std::string kept_stderr =
            bounded["stderr"].get_ref<const std::string&>();
        if (kept_stdout.empty() && kept_stderr.empty()) {
            break;
        }
        if (kept_stdout.size() >= kept_stderr.size()) {
            kept_stdout.resize(
                utf8_prefix_length(kept_stdout, kept_stdout.size() / 2)
            );
        }
        else {
            kept_stderr.resize(
                utf8_prefix_length(kept_stderr, kept_stderr.size() / 2)
            );
        }
        bounded = make_success_data(
            exit_code,
            kept_stdout,
            kept_stderr,
            process_truncated,
            true,
            stdout_captured_size,
            stderr_captured_size
        );
    }

    return ToolResult::make_success(std::move(bounded));
}

[[nodiscard]] ToolResult map_environment_error(
    const env::EnvironmentError& error
)
{
    // Messages are deliberately generic: raw OS errors, resolved paths,
    // and internal exception text must not reach the LLM.
    switch (error.kind()) {
    case env::EnvironmentErrorKind::InvalidArgument:
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Process request is invalid"
        );
    case env::EnvironmentErrorKind::PermissionDenied:
        return ToolResult::make_error(
            ErrorCode::PermissionDenied,
            "Process execution is not permitted"
        );
    case env::EnvironmentErrorKind::NotFound:
        return ToolResult::make_error(
            ErrorCode::ResourceNotFound,
            "Executable was not found"
        );
    case env::EnvironmentErrorKind::ResourceUnavailable:
        return ToolResult::make_error(
            ErrorCode::ResourceUnavailable,
            "Process execution is unavailable on this platform"
        );
    case env::EnvironmentErrorKind::ExecutionFailed:
        return ToolResult::make_error(
            ErrorCode::ExecutionFailed,
            "Process execution failed"
        );
    }

    return ToolResult::make_error(
        ErrorCode::ExecutionFailed,
        "Process execution failed"
    );
}

} // namespace

ExecTool::ExecTool(env::Environment& environment, ExecToolConfig config)
    : environment_(environment),
      config_(config)
{
    if (config_.timeout.count() <= 0 || config_.timeout > kMaximumTimeout) {
        throw ToolConfigError(
            "ExecTool timeout must be greater than zero and at most 60 seconds"
        );
    }
    if (config_.stdout_limit_bytes > kMaximumOutputBytes ||
        config_.stderr_limit_bytes > kMaximumOutputBytes) {
        throw ToolConfigError(
            "ExecTool output limits cannot exceed 1 MiB per stream"
        );
    }
}

std::string_view ExecTool::name() const noexcept
{
    return "exec";
}

std::string ExecTool::description() const
{
    return "Runs one allowlisted executable with separate arguments and "
           "returns its stdout/stderr. This is not a shell and the "
           "workspace is not a sandbox.";
}

nlohmann::json ExecTool::parameters() const
{
    // No maxLength on executable/arguments items: approved D03 limits
    // are byte-based and are enforced by runtime validation in
    // execute(); schema maxLength counts Unicode code points and must
    // not be mistaken for a byte limit. maxItems (64) is kept because
    // the count limit is exact in both layers.
    // The Environment still rejects empty, NUL-containing, and
    // non-absolute executable paths before launching anything.
    return {
        {"type", "object"},
        {"properties", {
            {"executable", {{"type", "string"}, {"minLength", 1}}},
            {"arguments", {
                {"type", "array"},
                {"items", {{"type", "string"}}},
                {"minItems", 0},
                {"maxItems", kMaximumArguments}
            }}
        }},
        {"required", nlohmann::json::array({"arguments", "executable"})},
        {"additionalProperties", false}
    };
}

ToolResult ExecTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return invalid_arguments("Arguments must be an object", "/");
    }

    const auto executable_iterator = arguments.find("executable");
    if (executable_iterator == arguments.end() ||
        !executable_iterator->is_string()) {
        return invalid_arguments(
            "Executable is required and must be a string",
            "/executable"
        );
    }
    const std::string& executable =
        executable_iterator->get_ref<const std::string&>();
    if (executable.empty()) {
        return invalid_arguments(
            "Executable must not be empty",
            "/executable"
        );
    }
    if (executable.size() > kMaximumExecutableBytes) {
        return invalid_arguments(
            "Executable exceeds the maximum length of 4 KiB",
            "/executable"
        );
    }
    if (!detail::is_valid_utf8(executable)) {
        return invalid_arguments(
            "Executable must be valid UTF-8",
            "/executable"
        );
    }
    if (contains_nul(executable)) {
        return invalid_arguments(
            "Executable must not contain NUL bytes",
            "/executable"
        );
    }
    // Only absolute paths are accepted. Bare names are never resolved
    // through PATH; canonicalization, existence, and the executable
    // allowlist remain the Environment's responsibility.
    if (!std::filesystem::path(executable).is_absolute()) {
        return invalid_arguments(
            "Executable must be an absolute path",
            "/executable"
        );
    }

    const auto arguments_iterator = arguments.find("arguments");
    if (arguments_iterator == arguments.end() ||
        !arguments_iterator->is_array()) {
        return invalid_arguments(
            "Arguments are required and must be an array of strings",
            "/arguments"
        );
    }
    if (arguments_iterator->size() > kMaximumArguments) {
        return invalid_arguments(
            "Arguments exceed the maximum of 64 items",
            "/arguments"
        );
    }

    std::vector<std::string> process_arguments;
    process_arguments.reserve(arguments_iterator->size());
    // Overflow-safe total: total_arguments_bytes never exceeds the
    // 64 KiB budget because each item is checked against the remaining
    // budget before being added. The running sum therefore cannot
    // overflow size_t for any input (per-item and count caps also bound
    // any accepted sum to at most 64 x 16 KiB before rejection).
    std::size_t total_arguments_bytes = 0;
    for (std::size_t index = 0; index < arguments_iterator->size(); ++index) {
        const auto& item = arguments_iterator->at(index);
        const std::string field_path =
            "/arguments/" + std::to_string(index);
        if (!item.is_string()) {
            return invalid_arguments(
                "Each argument must be a string",
                field_path
            );
        }
        const std::string& value = item.get_ref<const std::string&>();
        if (!detail::is_valid_utf8(value)) {
            return invalid_arguments(
                "Argument must be valid UTF-8",
                field_path
            );
        }
        if (contains_nul(value)) {
            return invalid_arguments(
                "Argument must not contain NUL bytes",
                field_path
            );
        }
        if (value.size() > kMaximumArgumentBytes) {
            return invalid_arguments(
                "Argument exceeds the maximum length of 16 KiB",
                field_path
            );
        }
        if (value.size() >
            kMaximumArgumentsTotalBytes - total_arguments_bytes) {
            return invalid_arguments(
                "Arguments exceed the maximum total size of 64 KiB",
                "/arguments"
            );
        }
        total_arguments_bytes += value.size();
        process_arguments.push_back(value);
    }

    for (auto iterator = arguments.begin(); iterator != arguments.end();
         ++iterator) {
        if (iterator.key() != "executable" &&
            iterator.key() != "arguments") {
            return invalid_arguments(
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    env::ProcessResult result;
    try {
        result = environment_.run_process(env::ProcessRequest{
            executable,
            std::move(process_arguments),
            config_.timeout,
            config_.stdout_limit_bytes,
            config_.stderr_limit_bytes
        });
    }
    catch (const env::EnvironmentError& error) {
        return map_environment_error(error);
    }

    std::string stdout_text = bytes_to_string(result.stdout_bytes);
    std::string stderr_text = bytes_to_string(result.stderr_bytes);

    // P3-D50 (Approved): validate both streams strictly. If either is
    // invalid UTF-8, fail without exposing either stream. No bytes are
    // replaced, and a trailing partial code point is never dropped based
    // on the global ProcessResult::truncated flag (which carries no
    // per-stream information).
    // Precedence: this validation intentionally runs before the
    // stop_reason classification below, so invalid UTF-8 combined with
    // TimedOut/Signaled reports ExecutionFailed (never Timeout) and
    // exposes neither stream. Pinned by tests.
    if (!detail::is_valid_utf8(stdout_text) ||
        !detail::is_valid_utf8(stderr_text)) {
        return ToolResult::make_error(
            ErrorCode::ExecutionFailed,
            "Process output is not valid UTF-8"
        );
    }

    switch (result.stop_reason) {
    case env::ProcessStopReason::TimedOut:
        return ToolResult::make_error(
            ErrorCode::Timeout,
            "Process timed out"
        );
    case env::ProcessStopReason::Signaled:
        return ToolResult::make_error(
            ErrorCode::ExecutionFailed,
            "Process terminated abnormally"
        );
    case env::ProcessStopReason::Exited:
        if (!result.exit_code.has_value()) {
            return ToolResult::make_error(
                ErrorCode::ExecutionFailed,
                "Process execution failed"
            );
        }
        break;
    case env::ProcessStopReason::OutputLimit:
        break;
    }

    // Process-level truncation is distinct from the response-level
    // truncation applied inside make_bounded_success.
    const bool process_truncated =
        result.truncated ||
        result.stop_reason == env::ProcessStopReason::OutputLimit;

    return make_bounded_success(
        result.exit_code,
        stdout_text,
        stderr_text,
        process_truncated
    );
}

} // namespace ogk::tools
