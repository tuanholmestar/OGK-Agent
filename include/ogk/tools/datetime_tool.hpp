#pragma once

#include <ogk/tools/tool.hpp>

#include <string>
#include <string_view>

namespace ogk::tools {

class DateTimeTool final : public Tool {
public:
    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;
};

} // namespace ogk::tools