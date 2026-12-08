#pragma once

#include <ogk/tools/tool_error.hpp>

#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace ogk::tools {

class ToolResult {
public:
    [[nodiscard]]
    bool success() const noexcept
    {
        return !error_.has_value();
    }

    const nlohmann::json& data() const noexcept
    {
        return data_;
    }

    const std::optional<ErrorInfo>& error() const noexcept
    {
        return error_;
    }

    [[nodiscard]]
    static ToolResult make_success(
        nlohmann::json data = nlohmann::json::object()
    );

    [[nodiscard]]
    static ToolResult make_error(ErrorInfo error);

    [[nodiscard]]
    static ToolResult make_error(
        ErrorCode code,
        std::string message,
        std::optional<std::string> field_path = std::nullopt
    );

private:
    ToolResult(
        nlohmann::json data,
        std::optional<ErrorInfo> error
    );

    nlohmann::json data_;
    std::optional<ErrorInfo> error_;
};

} // namespace ogk::tools
