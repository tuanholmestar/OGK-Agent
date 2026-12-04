#include <ogk/tools/write_file_tool.hpp>

#include "file_tool_utils.hpp"

#include <string>

namespace ogk::tools {

WriteFileTool::WriteFileTool(env::Environment& environment) noexcept
    : environment_(environment)
{}

std::string_view WriteFileTool::name() const noexcept
{
    return "write_file";
}

std::string WriteFileTool::description() const
{
    return "Writes UTF-8 text through the configured Environment.";
}

nlohmann::json WriteFileTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"path", {{"type", "string"}}},
            {"content", {{"type", "string"}}},
            {"overwrite", {{"type", "boolean"}}}
        }},
        {"required", nlohmann::json::array({"content", "path"})},
        {"additionalProperties", false}
    };
}

ToolResult WriteFileTool::execute(const nlohmann::json& arguments)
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
    const auto content_iterator = arguments.find("content");
    if (content_iterator == arguments.end() ||
        !content_iterator->is_string()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Content is required and must be a string",
            "/content"
        );
    }

    const std::string& path = path_iterator->get_ref<const std::string&>();
    const std::string& content =
        content_iterator->get_ref<const std::string&>();
    if (!detail::is_valid_utf8(path)) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Path must be valid UTF-8",
            "/path"
        );
    }
    if (!detail::is_valid_utf8(content)) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Content must be valid UTF-8",
            "/content"
        );
    }

    bool overwrite = false;
    if (arguments.contains("overwrite")) {
        if (!arguments["overwrite"].is_boolean()) {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Overwrite must be a boolean",
                "/overwrite"
            );
        }
        overwrite = arguments["overwrite"].get<bool>();
    }
    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "path" &&
            iterator.key() != "content" &&
            iterator.key() != "overwrite") {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    try {
        environment_.write_text(path, content, overwrite);
        return ToolResult::make_success({{"written", true}});
    }
    catch (const env::EnvironmentError& error) {
        return detail::map_file_environment_error(error, false);
    }
}

} // namespace ogk::tools
