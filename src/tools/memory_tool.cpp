#include <ogk/tools/memory_tool.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ogk::tools {
namespace {

ToolResult invalid_argument(
    std::string message,
    std::string field_path
)
{
    return ToolResult::make_error(
        ErrorCode::InvalidArguments,
        std::move(message),
        std::move(field_path)
    );
}

ToolResult unavailable_error()
{
    return ToolResult::make_error(
        ErrorCode::ResourceUnavailable,
        "Memory store is unavailable"
    );
}

ToolResult storage_error()
{
    return ToolResult::make_error(
        ErrorCode::ExecutionFailed,
        "Memory operation failed"
    );
}

} // namespace

MemorySaveTool::MemorySaveTool(infrastructure::MemoryStore& store) noexcept
    : store_(store)
{}

std::string_view MemorySaveTool::name() const noexcept
{
    return "memory_save";
}

std::string MemorySaveTool::description() const
{
    return "Saves text and tags through the configured MemoryStore.";
}

nlohmann::json MemorySaveTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"content", {{"type", "string"}}},
            {"tags", {
                {"type", "array"},
                {"items", {{"type", "string"}}},
                {"minItems", 0},
                {"maxItems", 20}
            }}
        }},
        {"required", nlohmann::json::array({"content"})},
        {"additionalProperties", false}
    };
}

ToolResult MemorySaveTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return invalid_argument("Arguments must be an object", "/");
    }

    const auto content_iterator = arguments.find("content");
    if (content_iterator == arguments.end() ||
        !content_iterator->is_string()) {
        return invalid_argument(
            "Content is required and must be a string",
            "/content"
        );
    }
    const std::string& content =
        content_iterator->get_ref<const std::string&>();
    if (content.empty()) {
        return invalid_argument("Content must not be empty", "/content");
    }

    std::vector<std::string> tags;
    const auto tags_iterator = arguments.find("tags");
    if (tags_iterator != arguments.end()) {
        if (!tags_iterator->is_array()) {
            return invalid_argument("Tags must be an array", "/tags");
        }
        if (tags_iterator->size() > 20) {
            return invalid_argument(
                "At most 20 tags may be saved",
                "/tags"
            );
        }
        tags.reserve(tags_iterator->size());
        for (const nlohmann::json& tag : *tags_iterator) {
            if (!tag.is_string()) {
                return invalid_argument(
                    "Each tag must be a string",
                    "/tags"
                );
            }
            tags.push_back(tag.get<std::string>());
        }
    }

    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "content" && iterator.key() != "tags") {
            return invalid_argument(
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    std::optional<infrastructure::MemoryRecord> record;
    try {
        record.emplace(store_.save(content, tags));
    }
    catch (const std::runtime_error&) {
        return unavailable_error();
    }
    catch (const std::length_error&) {
        return storage_error();
    }
    catch (const std::invalid_argument&) {
        return storage_error();
    }
    return ToolResult::make_success({
        {"memory_id", record->memory_id},
        {"created", record->created}
    });
}

MemorySearchTool::MemorySearchTool(infrastructure::MemoryStore& store) noexcept
    : store_(store)
{}

std::string_view MemorySearchTool::name() const noexcept
{
    return "memory_search";
}

std::string MemorySearchTool::description() const
{
    return "Searches memories through the configured MemoryStore.";
}

nlohmann::json MemorySearchTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"query", {
                {"type", "string"},
                {"minLength", 1}
            }},
            {"limit", {
                {"type", "integer"},
                {"minimum", 1},
                {"maximum", 50}
            }}
        }},
        {"required", nlohmann::json::array({"query"})},
        {"additionalProperties", false}
    };
}

ToolResult MemorySearchTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return invalid_argument("Arguments must be an object", "/");
    }

    const auto query_iterator = arguments.find("query");
    if (query_iterator == arguments.end() ||
        !query_iterator->is_string()) {
        return invalid_argument(
            "Query is required and must be a string",
            "/query"
        );
    }
    const std::string& query =
        query_iterator->get_ref<const std::string&>();
    if (query.empty()) {
        return invalid_argument("Query must not be empty", "/query");
    }

    std::size_t limit = 10;
    const auto limit_iterator = arguments.find("limit");
    if (limit_iterator != arguments.end()) {
        std::uint64_t requested_limit = 0;
        if (limit_iterator->type() ==
            nlohmann::json::value_t::number_integer) {
            const std::int64_t signed_value =
                limit_iterator->get<std::int64_t>();
            if (signed_value < 1 || signed_value > 50) {
                return invalid_argument(
                    "limit must be between 1 and 50",
                    "/limit"
                );
            }
            requested_limit = static_cast<std::uint64_t>(signed_value);
        }
        else if (limit_iterator->type() ==
                 nlohmann::json::value_t::number_unsigned) {
            requested_limit = limit_iterator->get<std::uint64_t>();
            if (requested_limit < 1 || requested_limit > 50) {
                return invalid_argument(
                    "limit must be between 1 and 50",
                    "/limit"
                );
            }
        }
        else {
            return invalid_argument(
                "limit must be an integer between 1 and 50",
                "/limit"
            );
        }
        limit = static_cast<std::size_t>(requested_limit);
    }

    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "query" && iterator.key() != "limit") {
            return invalid_argument(
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    std::vector<infrastructure::MemoryRecord> records;
    try {
        records = store_.search(query, limit);
    }
    catch (const std::runtime_error&) {
        return unavailable_error();
    }
    catch (const std::length_error&) {
        return storage_error();
    }
    catch (const std::invalid_argument&) {
        return storage_error();
    }
    nlohmann::json results = nlohmann::json::array();
    for (const infrastructure::MemoryRecord& record : records) {
        results.push_back({
            {"memory_id", record.memory_id},
            {"content", record.content},
            {"tags", record.tags},
            {"created", record.created}
        });
    }
    return ToolResult::make_success({{"results", std::move(results)}});
}

} // namespace ogk::tools
