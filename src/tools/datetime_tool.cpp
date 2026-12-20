#include <ogk/tools/datetime_tool.hpp>

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>

namespace ogk::tools {
namespace {

ToolResult invalid_argument(std::string message, std::string field_path)
{
    return ToolResult::make_error(
        ErrorCode::InvalidArguments,
        std::move(message),
        std::move(field_path)
    );
}

} // namespace

std::string_view DateTimeTool::name() const noexcept
{
    return "get_time";
}

std::string DateTimeTool::description() const
{
    return "Returns the current UTC time in ISO 8601 format.";
}

nlohmann::json DateTimeTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", nlohmann::json::object()},
        {"required", nlohmann::json::array()},
        {"additionalProperties", false}
    };
}

ToolResult DateTimeTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return invalid_argument("Arguments must be an object", "/");
    }

    for (auto iterator = arguments.begin(); iterator != arguments.end();
         ++iterator) {
        return invalid_argument(
            "Unexpected argument: " + iterator.key(),
            "/" + iterator.key()
        );
    }

    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const std::tm* utc_time = std::gmtime(&seconds);
    if (utc_time == nullptr) {
        return ToolResult::make_error(
            ErrorCode::ExecutionFailed,
            "Unable to read the current time"
        );
    }

    std::ostringstream iso;
    iso << std::put_time(utc_time, "%Y-%m-%dT%H:%M:%SZ");

    return ToolResult::make_success({
        {"utc", iso.str()},
        {"unix_seconds", static_cast<long long>(seconds)}
    });
}

} // namespace ogk::tools