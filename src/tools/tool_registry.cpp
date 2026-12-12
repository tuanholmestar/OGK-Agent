#include <ogk/tools/tool_registry.hpp>

#include <ogk/tools/tool_errors.hpp>

#include <exception>
#include <new>
#include <utility>

namespace ogk::tools {

ToolRegistry::ToolRegistry(ToolPolicy policy)
    : policy_(std::move(policy))
{}

void ToolRegistry::register_tool(std::unique_ptr<Tool> tool)
{
    if (!tool) {
        throw ToolConfigError("Cannot register a null Tool");
    }

    const std::string name(tool->name());
    if (tools_.find(name) != tools_.end()) {
        throw ToolConfigError("A Tool with this name is already registered");
    }

    nlohmann::json parameters = tool->parameters();
    validator_.validate_schema(parameters);
    std::string description = tool->description();

    tools_.emplace(
        name,
        RegisteredTool{
            std::move(tool),
            std::move(description),
            std::move(parameters)
        }
    );
}

std::vector<ToolDefinition> ToolRegistry::get_definitions() const
{
    std::vector<ToolDefinition> definitions;
    definitions.reserve(tools_.size());

    for (const auto& [name, registered_tool] : tools_) {
        if (policy_.is_allowed(name)) {
            definitions.push_back({
                name,
                registered_tool.description,
                registered_tool.parameters
            });
        }
    }

    return definitions;
}

ToolResult ToolRegistry::execute(
    std::string_view tool_name,
    const nlohmann::json& arguments
)
{
    const auto iterator = tools_.find(tool_name);
    if (iterator == tools_.end()) {
        return ToolResult::make_error(
            ErrorCode::ResourceNotFound,
            "Tool was not found"
        );
    }

    if (!policy_.is_allowed(tool_name)) {
        return ToolResult::make_error(
            ErrorCode::PermissionDenied,
            "Tool execution is not permitted"
        );
    }

    const auto validation_error =
        validator_.validate(arguments, iterator->second.parameters);
    if (validation_error.has_value()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            validation_error->message,
            validation_error->field_path
        );
    }

    try {
        return iterator->second.tool->execute(arguments);
    }
    catch (const std::bad_alloc&) {
        throw;
    }
    catch (const std::exception&) {
        return ToolResult::make_error(
            ErrorCode::InternalError,
            "Tool execution failed due to an internal error"
        );
    }
    catch (...) {
        return ToolResult::make_error(
            ErrorCode::InternalError,
            "Tool execution failed due to an internal error"
        );
    }
}

} // namespace ogk::tools
