#include <ogk/tools/read_file_tool.hpp>

#include "file_tool_utils.hpp"

#include <string>
#include <utility>

namespace ogk::tools {

ReadFileTool::ReadFileTool(env::Environment& environment) noexcept
    : environment_(environment)
{}

std::string_view ReadFileTool::name() const noexcept
{
    return "read_file";
}

std::string ReadFileTool::description() const
{
    return "Reads a UTF-8 text file through the configured Environment.";
}

nlohmann::json ReadFileTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"path", {{"type", "string"}}}
        }},
        {"required", nlohmann::json::array({"path"})},
        {"additionalProperties", false}
    };
}

ToolResult ReadFileTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Arguments must be an object",
            "/"
        );
    }
    const auto path_iterator = arguments.find("path");
    if (path_iterator == arguments.end() || !path_iterator->is_string()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Path is required and must be a string",
            "/path"
        );
    }
    const std::string& path = path_iterator->get_ref<const std::string&>();
    if (!detail::is_valid_utf8(path)) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Path must be valid UTF-8",
            "/path"
        );
    }
    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "path") {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    try {
        std::string content = environment_.read_text(path);
        if (!detail::is_valid_utf8(content)) {
            return ToolResult::make_error(
                ErrorCode::ExecutionFailed,
                "File content is not valid UTF-8",
                "/path"
            );
        }
        return ToolResult::make_success({
            {"content", std::move(content)}
        });
    }
    catch (const env::EnvironmentError& error) {
        return detail::map_file_environment_error(error, true);
    }
}

} // namespace ogk::tools
