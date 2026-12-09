#include <ogk/agent/tool_mapping.hpp>

namespace ogk::agent {

std::vector<ogk::llm::ToolDefinition> to_llm_tool_definitions(
    const std::vector<ogk::tools::ToolDefinition>& tool_definitions
) {
    std::vector<ogk::llm::ToolDefinition> llm_definitions;
    llm_definitions.reserve(tool_definitions.size());

    for (const auto& def : tool_definitions) {
        llm_definitions.push_back({
            def.name,
            def.description,
            def.parameters
        });
    }

    return llm_definitions;
}

} // namespace ogk::agent