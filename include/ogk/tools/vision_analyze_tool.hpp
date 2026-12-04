#pragma once

#include <ogk/env/environment.hpp>
#include <ogk/llm/llm_client.hpp>
#include <ogk/tools/tool.hpp>

#include <string>
#include <string_view>

namespace ogk::tools {

class VisionAnalyzeTool final : public Tool {
public:
    VisionAnalyzeTool(
        env::Environment& environment,
        llm::LLMClient& llm_client,
        std::string default_model
    );

    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    env::Environment& environment_;
    llm::LLMClient& llm_client_;
    std::string default_model_;
};

} // namespace ogk::tools
