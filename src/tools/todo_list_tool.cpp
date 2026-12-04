#include <ogk/tools/todo_list_tool.hpp>

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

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

std::string_view TodoListTool::name() const noexcept
{
    return "todo_list";
}

std::string TodoListTool::description() const
{
    return "Manages an in-memory list of tasks.";
}

nlohmann::json TodoListTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"operation", {
                {"type", "string"},
                {"enum", nlohmann::json::array({
                    "add", "list", "complete", "remove"
                })}
            }},
            {"text", {
                {"type", "string"},
                {"minLength", 1}
            }},
            {"id", {
                {"type", "integer"},
                {"minimum", 1}
            }}
        }},
        {"required", nlohmann::json::array({"operation"})},
        {"additionalProperties", false}
    };
}

nlohmann::json TodoListTool::to_json(const Task& task) const
{
    return {
        {"id", task.id},
        {"text", task.text},
        {"completed", task.completed}
    };
}

ToolResult TodoListTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return invalid_argument("Arguments must be an object", "/");
    }
    const auto operation_iterator = arguments.find("operation");
    if (operation_iterator == arguments.end() ||
        !operation_iterator->is_string()) {
        return invalid_argument(
            "Operation is required and must be a string",
            "/operation"
        );
    }
    const std::string operation = operation_iterator->get<std::string>();
    if (operation != "add" && operation != "list" &&
        operation != "complete" && operation != "remove") {
        return invalid_argument("Unknown operation", "/operation");
    }

    const bool has_text = arguments.contains("text");
    const bool has_id = arguments.contains("id");
    const auto reject_unexpected_field = [&](std::string_view expected) {
        for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
            if (iterator.key() != "operation" && iterator.key() != expected) {
                return invalid_argument(
                    "Unexpected argument for operation",
                    "/" + iterator.key()
                );
            }
        }
        return ToolResult::make_success();
    };

    if (operation == "add") {
        const ToolResult unexpected = reject_unexpected_field("text");
        if (!unexpected.success()) {
            return unexpected;
        }
        if (!has_text || !arguments["text"].is_string() ||
            arguments["text"].get_ref<const std::string&>().empty()) {
            return invalid_argument(
                "Non-empty text is required",
                "/text"
            );
        }
        if (tasks_.size() >= 100 || !next_id_) {
            return ToolResult::make_error(
                ErrorCode::ResourceUnavailable,
                "Task list capacity is exhausted"
            );
        }

        const std::int64_t id = *next_id_;
        if (id == std::numeric_limits<std::int64_t>::max()) {
            next_id_.reset();
        }
        else {
            ++*next_id_;
        }
        tasks_.push_back({
            id,
            arguments["text"].get<std::string>(),
            false
        });
        return ToolResult::make_success({
            {"item", to_json(tasks_.back())}
        });
    }

    if (operation == "list") {
        const ToolResult unexpected = reject_unexpected_field({});
        if (!unexpected.success()) {
            return unexpected;
        }
        nlohmann::json items = nlohmann::json::array();
        for (const Task& task : tasks_) {
            items.push_back(to_json(task));
        }
        return ToolResult::make_success({{"items", std::move(items)}});
    }

    const ToolResult unexpected = reject_unexpected_field("id");
    if (!unexpected.success()) {
        return unexpected;
    }
    if (!has_id) {
        return invalid_argument("Task ID is required", "/id");
    }
    const nlohmann::json& id_argument = arguments["id"];
    std::int64_t id = 0;
    if (id_argument.type() == nlohmann::json::value_t::number_integer) {
        id = id_argument.get<std::int64_t>();
    }
    else if (id_argument.type() == nlohmann::json::value_t::number_unsigned) {
        const std::uint64_t unsigned_id =
            id_argument.get<std::uint64_t>();
        if (unsigned_id > static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max())) {
            return invalid_argument("Task ID must be a positive integer", "/id");
        }
        id = static_cast<std::int64_t>(unsigned_id);
    }
    else {
        return invalid_argument("Task ID must be a positive integer", "/id");
    }
    if (id < 1) {
        return invalid_argument("Task ID must be a positive integer", "/id");
    }

    const auto task_iterator = std::find_if(
        tasks_.begin(),
        tasks_.end(),
        [id](const Task& task) { return task.id == id; }
    );
    if (task_iterator == tasks_.end()) {
        return ToolResult::make_error(
            ErrorCode::ResourceNotFound,
            "Task ID was not found",
            "/id"
        );
    }

    if (operation == "complete") {
        task_iterator->completed = true;
        return ToolResult::make_success({
            {"item", to_json(*task_iterator)}
        });
    }

    tasks_.erase(task_iterator);
    return ToolResult::make_success({
        {"removed", true},
        {"id", id}
    });
}

} // namespace ogk::tools
