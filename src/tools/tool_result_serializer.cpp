#include <ogk/tools/tool_result_serializer.hpp>

#include "file_tool_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <new>
#include <string_view>
#include <utility>
#include <vector>

namespace ogk::tools {
namespace {

using Json = nlohmann::json;

void validate_json_value(const Json& value)
{
    if (value.is_discarded()) {
        throw ToolResultSerializationError(
            "ToolResult contains a discarded JSON value"
        );
    }

    if (value.is_binary()) {
        throw ToolResultSerializationError(
            "ToolResult contains a non-JSON binary value"
        );
    }

    if (value.is_string()) {
        if (!detail::is_valid_utf8(value.get_ref<const std::string&>())) {
            throw ToolResultSerializationError(
                "ToolResult contains invalid UTF-8"
            );
        }
        return;
    }

    if (value.is_number_float() && !std::isfinite(value.get<double>())) {
        throw ToolResultSerializationError(
            "ToolResult contains a non-finite number"
        );
    }

    if (value.is_array()) {
        for (const auto& element : value) {
            validate_json_value(element);
        }
        return;
    }

    if (value.is_object()) {
        for (auto iterator = value.begin(); iterator != value.end(); ++iterator) {
            if (!detail::is_valid_utf8(iterator.key())) {
                throw ToolResultSerializationError(
                    "ToolResult contains invalid UTF-8"
                );
            }
            validate_json_value(iterator.value());
        }
    }
}

std::string dump_compact(const Json& value)
{
    try {
        return value.dump(
            -1,
            ' ',
            false,
            Json::error_handler_t::strict
        );
    }
    catch (const std::bad_alloc&) {
        throw;
    }
    catch (const Json::exception&) {
        throw ToolResultSerializationError(
            "ToolResult could not be serialized as valid JSON"
        );
    }
}

Json make_normal_result(const ToolResult& result)
{
    Json serialized = Json::object();
    serialized["success"] = result.success();
    serialized["data"] = result.data();

    if (!result.error().has_value()) {
        serialized["error"] = nullptr;
        return serialized;
    }

    const ErrorInfo& error = *result.error();
    Json error_json = Json::object();
    error_json["code"] = std::string(to_string(error.code));
    error_json["message"] = error.message;
    error_json["field_path"] = error.field_path.has_value()
        ? Json(*error.field_path)
        : Json(nullptr);
    serialized["error"] = std::move(error_json);
    return serialized;
}

Json make_truncated_envelope(
    bool success,
    std::size_t original_size,
    std::string_view preview
)
{
    Json envelope = Json::object();
    envelope["success"] = success;
    envelope["truncated"] = true;
    envelope["original_size_bytes"] =
        static_cast<std::uint64_t>(original_size);
    envelope["preview"] = std::string(preview);
    return envelope;
}

std::vector<std::size_t> utf8_prefix_boundaries(std::string_view text)
{
    const std::size_t max_prefix_bytes = std::min(
        text.size(),
        ToolResultSerializer::max_serialized_bytes
    );
    std::vector<std::size_t> boundaries{0};

    std::size_t offset = 0;
    while (offset < max_prefix_bytes) {
        const auto lead = static_cast<unsigned char>(text[offset]);
        const std::size_t sequence_size = lead <= 0x7f
            ? 1
            : lead <= 0xdf
                ? 2
                : lead <= 0xef
                    ? 3
                    : 4;

        if (sequence_size > max_prefix_bytes - offset) {
            break;
        }

        offset += sequence_size;
        boundaries.push_back(offset);
    }

    return boundaries;
}

std::string serialize_oversized(
    std::string_view normal_json,
    bool success
)
{
    const std::size_t original_size = normal_json.size();
    const std::vector<std::size_t> boundaries =
        utf8_prefix_boundaries(normal_json);

    const auto serialize_prefix = [&](std::size_t boundary_index) {
        const std::size_t preview_size = boundaries[boundary_index];
        const Json envelope = make_truncated_envelope(
            success,
            original_size,
            normal_json.substr(0, preview_size)
        );
        return dump_compact(envelope);
    };

    const std::string empty_preview = serialize_prefix(0);
    if (empty_preview.size() > ToolResultSerializer::max_serialized_bytes) {
        throw ToolResultSerializationError(
            "ToolResult truncation envelope exceeds its byte limit"
        );
    }

    std::size_t low = 0;
    std::size_t high = boundaries.size();
    std::size_t best = 0;
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        const std::string candidate = serialize_prefix(middle);
        if (candidate.size() <= ToolResultSerializer::max_serialized_bytes) {
            best = middle;
            low = middle + 1;
        }
        else {
            high = middle;
        }
    }

    return serialize_prefix(best);
}

} // namespace

std::string ToolResultSerializer::serialize(const ToolResult& result)
{
    const Json normal = make_normal_result(result);
    validate_json_value(normal);

    const std::string serialized = dump_compact(normal);
    if (serialized.size() <= max_serialized_bytes) {
        return serialized;
    }

    return serialize_oversized(serialized, result.success());
}

} // namespace ogk::tools
