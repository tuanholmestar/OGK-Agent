#include <ogk/tools/tool_error.hpp>

namespace ogk::tools {

std::string_view to_string(ErrorCode code) noexcept
{
    switch (code) {
    case ErrorCode::InvalidArguments:
        return "INVALID_ARGUMENTS";
    case ErrorCode::PermissionDenied:
        return "PERMISSION_DENIED";
    case ErrorCode::ResourceNotFound:
        return "RESOURCE_NOT_FOUND";
    case ErrorCode::ResourceUnavailable:
        return "RESOURCE_UNAVAILABLE";
    case ErrorCode::ExecutionFailed:
        return "EXECUTION_FAILED";
    case ErrorCode::Timeout:
        return "TIMEOUT";
    case ErrorCode::InternalError:
        return "INTERNAL_ERROR";
    case ErrorCode::InteractionUnavailable:
        return "INTERACTION_UNAVAILABLE";
    }

    return "UNKNOWN_ERROR_CODE";
}

} // namespace ogk::tools
