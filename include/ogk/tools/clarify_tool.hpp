#pragma once

#include <ogk/tools/tool.hpp>
#include <ogk/tools/user_interaction.hpp>

#include <string_view>

namespace ogk::tools {

class ClarifyTool final : public Tool {
public:
    explicit ClarifyTool(UserInteraction* interaction = nullptr) noexcept;

    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    UserInteraction* interaction_;
};

} // namespace ogk::tools
