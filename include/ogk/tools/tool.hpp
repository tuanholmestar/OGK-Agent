#pragma once

#include <ogk/tools/tool_result.hpp>

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace ogk::tools {

class Tool {
public:
    virtual ~Tool() = default;

    virtual std::string_view name() const noexcept = 0;

    virtual std::string description() const = 0;

    virtual nlohmann::json parameters() const = 0;

    virtual ToolResult execute(
        const nlohmann::json& arguments
    ) = 0;
};

} // namespace ogk::tools
