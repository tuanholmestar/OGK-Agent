#pragma once

#include <ogk/env/environment.hpp>
#include <ogk/tools/tool.hpp>

namespace ogk::tools {

class WriteFileTool final : public Tool {
public:
    explicit WriteFileTool(env::Environment& environment) noexcept;

    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    env::Environment& environment_;
};

} // namespace ogk::tools
