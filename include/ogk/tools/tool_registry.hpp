#pragma once

#include <ogk/tools/json_schema_validator.hpp>
#include <ogk/tools/tool.hpp>
#include <ogk/tools/tool_policy.hpp>

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ogk::tools {

struct ToolDefinition {
    std::string name;
    std::string description;
    nlohmann::json parameters;
};

class ToolRegistry {
public:
    explicit ToolRegistry(ToolPolicy policy = {});

    void register_tool(std::unique_ptr<Tool> tool);

    std::vector<ToolDefinition> get_definitions() const;

    ToolResult execute(
        std::string_view tool_name,
        const nlohmann::json& arguments
    );

private:
    struct RegisteredTool {
        std::unique_ptr<Tool> tool;
        std::string description;
        nlohmann::json parameters;
    };

    ToolPolicy policy_;
    JsonSchemaValidator validator_;
    std::map<std::string, RegisteredTool, std::less<>> tools_;
};

} // namespace ogk::tools
