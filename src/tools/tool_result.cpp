#include <ogk/tools/tool_result.hpp>

#include <stdexcept>
#include <utility>

namespace ogk::tools {

ToolResult::ToolResult(
    nlohmann::json data,
    std::optional<ErrorInfo> error
) : data_(std::move(data)),
    error_(std::move(error))
{}

ToolResult ToolResult::make_success(nlohmann::json data)
{
    if (!data.is_object()) {
        throw std::invalid_argument(
            "ToolResult success data must be a JSON object"
        );
    }

    return ToolResult(std::move(data), std::nullopt);
}

ToolResult ToolResult::make_error(ErrorInfo error)
{
    return ToolResult(
        nullptr,
        std::optional<ErrorInfo>(std::move(error))
    );
}

ToolResult ToolResult::make_error(
    ErrorCode code,
    std::string message,
    std::optional<std::string> field_path
)
{
    return make_error({
        code,
        std::move(message),
        std::move(field_path)
    });
}

} // namespace ogk::tools
