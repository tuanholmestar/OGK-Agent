#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ogk::tools {

enum class ErrorCode {
    InvalidArguments,
    PermissionDenied,
    ResourceNotFound,
    ResourceUnavailable,
    ExecutionFailed,
    Timeout,
    InternalError,
    InteractionUnavailable
};

[[nodiscard]]
std::string_view to_string(ErrorCode code) noexcept;

struct ErrorInfo {
    ErrorCode code;
    std::string message;
    std::optional<std::string> field_path;
};

} // namespace ogk::tools
