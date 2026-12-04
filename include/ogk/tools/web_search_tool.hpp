#pragma once

#include <ogk/infrastructure/http_client.hpp>
#include <ogk/tools/tool.hpp>

#include <memory>
#include <string>

namespace ogk::tools {

class WebSearchTool final : public Tool {
public:
    WebSearchTool(
        std::string search_endpoint,
        std::unique_ptr<infrastructure::HttpClient> http_client
    );

    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    std::string search_endpoint_;
    std::unique_ptr<infrastructure::HttpClient> http_client_;
};

} // namespace ogk::tools
