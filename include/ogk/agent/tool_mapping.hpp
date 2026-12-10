#pragma once

#include <ogk/llm/tool_definition.hpp>
#include <ogk/tools/tool_registry.hpp>

#include <vector>

namespace ogk::agent {

std::vector<ogk::llm::ToolDefinition> to_llm_tool_definitions(
    const std::vector<ogk::tools::ToolDefinition>& tool_definitions
);

} // namespace ogk::agent