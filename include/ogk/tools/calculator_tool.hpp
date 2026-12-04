#pragma once

#include <ogk/tools/tool.hpp>

namespace ogk::tools {

class CalculatorTool final : public Tool {
public:
    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;
};

} // namespace ogk::tools
