#include <ogk/tools/vision_analyze_tool.hpp>

#include "file_tool_utils.hpp"

#include <ogk/llm/llm_errors.hpp>
#include <ogk/llm/message.hpp>
#include <ogk/tools/tool_errors.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ogk::tools {
namespace {

constexpr std::size_t max_image_size_bytes = 10 * 1024 * 1024;
constexpr std::string_view default_prompt = "Describe the image.";

using ByteSpan = std::span<const std::byte>;

std::uint8_t byte_value(std::byte value) noexcept
{
    return std::to_integer<std::uint8_t>(value);
}

bool has_bytes(
    ByteSpan bytes,
    std::size_t offset,
    std::string_view expected
) noexcept
{
    if (offset > bytes.size() || expected.size() > bytes.size() - offset) {
        return false;
    }

    for (std::size_t index = 0; index < expected.size(); ++index) {
        if (byte_value(bytes[offset + index]) !=
            static_cast<std::uint8_t>(expected[index])) {
            return false;
        }
    }
    return true;
}

std::uint32_t read_u32_be(ByteSpan bytes, std::size_t offset) noexcept
{
    return
        (static_cast<std::uint32_t>(byte_value(bytes[offset])) << 24) |
        (static_cast<std::uint32_t>(byte_value(bytes[offset + 1])) << 16) |
        (static_cast<std::uint32_t>(byte_value(bytes[offset + 2])) << 8) |
        static_cast<std::uint32_t>(byte_value(bytes[offset + 3]));
}

std::uint32_t png_crc32(ByteSpan bytes) noexcept
{
    std::uint32_t crc = 0xffffffff;
    for (const std::byte value : bytes) {
        crc ^= byte_value(value);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1) != 0
                ? (crc >> 1) ^ 0xedb88320
                : crc >> 1;
        }
    }
    return crc ^ 0xffffffff;
}

bool is_png(ByteSpan bytes) noexcept
{
    constexpr std::array<std::uint8_t, 8> signature{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a
    };

    if (bytes.size() < signature.size()) {
        return false;
    }
    for (std::size_t index = 0; index < signature.size(); ++index) {
        if (byte_value(bytes[index]) != signature[index]) {
            return false;
        }
    }

    bool first_chunk = true;
    bool has_image_data = false;
    std::size_t offset = signature.size();
    while (offset < bytes.size()) {
        if (bytes.size() - offset < 12) {
            return false;
        }

        const std::size_t chunk_length = read_u32_be(bytes, offset);
        if (chunk_length > bytes.size() - offset - 12) {
            return false;
        }
        const std::size_t data_offset = offset + 8;
        const std::size_t crc_offset = data_offset + chunk_length;
        const std::uint32_t expected_crc = read_u32_be(bytes, crc_offset);
        if (png_crc32(bytes.subspan(offset + 4, chunk_length + 4)) !=
            expected_crc) {
            return false;
        }

        const bool is_ihdr = has_bytes(bytes, offset + 4, "IHDR");
        const bool is_idat = has_bytes(bytes, offset + 4, "IDAT");
        const bool is_iend = has_bytes(bytes, offset + 4, "IEND");
        if (first_chunk) {
            if (!is_ihdr ||
                chunk_length != 13 ||
                read_u32_be(bytes, data_offset) == 0 ||
                read_u32_be(bytes, data_offset + 4) == 0) {
                return false;
            }
            first_chunk = false;
        }
        if (is_idat) {
            has_image_data = true;
        }

        offset = crc_offset + 4;
        if (is_iend) {
            return chunk_length == 0 &&
                has_image_data &&
                offset == bytes.size();
        }
    }

    return false;
}

bool is_jpeg_frame_marker(std::uint8_t marker) noexcept
{
    return
        (marker >= 0xc0 && marker <= 0xc3) ||
        (marker >= 0xc5 && marker <= 0xc7) ||
        (marker >= 0xc9 && marker <= 0xcb) ||
        (marker >= 0xcd && marker <= 0xcf);
}

bool is_jpeg(ByteSpan bytes) noexcept
{
    if (bytes.size() < 12 ||
        byte_value(bytes[0]) != 0xff ||
        byte_value(bytes[1]) != 0xd8 ||
        byte_value(bytes[bytes.size() - 2]) != 0xff ||
        byte_value(bytes[bytes.size() - 1]) != 0xd9) {
        return false;
    }

    bool has_frame = false;
    std::size_t offset = 2;
    while (offset + 2 < bytes.size() - 2) {
        if (byte_value(bytes[offset]) != 0xff) {
            return false;
        }
        while (offset < bytes.size() &&
               byte_value(bytes[offset]) == 0xff) {
            ++offset;
        }
        if (offset >= bytes.size() - 2) {
            return false;
        }

        const std::uint8_t marker = byte_value(bytes[offset++]);
        if (marker == 0xda) {
            if (!has_frame || offset + 2 > bytes.size() - 2) {
                return false;
            }
            const std::size_t segment_length =
                (static_cast<std::size_t>(byte_value(bytes[offset])) << 8) |
                byte_value(bytes[offset + 1]);
            const std::size_t scan_start = offset + segment_length;
            return segment_length >= 6 &&
                scan_start < bytes.size() - 2;
        }
        if (marker == 0xd8 ||
            marker == 0x01 ||
            (marker >= 0xd0 && marker <= 0xd7)) {
            continue;
        }

        if (offset + 2 > bytes.size() - 2) {
            return false;
        }
        const std::size_t segment_length =
            (static_cast<std::size_t>(byte_value(bytes[offset])) << 8) |
            byte_value(bytes[offset + 1]);
        if (segment_length < 2 ||
            segment_length > bytes.size() - 2 - offset) {
            return false;
        }

        if (is_jpeg_frame_marker(marker)) {
            if (segment_length < 8 ||
                offset + 7 >= bytes.size() - 2) {
                return false;
            }
            const std::uint16_t height =
                (static_cast<std::uint16_t>(byte_value(bytes[offset + 3])) << 8) |
                byte_value(bytes[offset + 4]);
            const std::uint16_t width =
                (static_cast<std::uint16_t>(byte_value(bytes[offset + 5])) << 8) |
                byte_value(bytes[offset + 6]);
            if (width == 0 || height == 0) {
                return false;
            }
            has_frame = true;
        }

        offset += segment_length;
    }

    return false;
}

std::string encode_base64(ByteSpan bytes)
{
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve(((bytes.size() + 2) / 3) * 4);

    for (std::size_t offset = 0; offset < bytes.size(); offset += 3) {
        const std::uint32_t first = byte_value(bytes[offset]);
        const std::uint32_t second = offset + 1 < bytes.size()
            ? byte_value(bytes[offset + 1])
            : 0;
        const std::uint32_t third = offset + 2 < bytes.size()
            ? byte_value(bytes[offset + 2])
            : 0;
        const std::uint32_t block =
            (first << 16) | (second << 8) | third;

        encoded.push_back(alphabet[(block >> 18) & 0x3f]);
        encoded.push_back(alphabet[(block >> 12) & 0x3f]);
        encoded.push_back(
            offset + 1 < bytes.size()
                ? alphabet[(block >> 6) & 0x3f]
                : '='
        );
        encoded.push_back(
            offset + 2 < bytes.size()
                ? alphabet[block & 0x3f]
                : '='
        );
    }

    return encoded;
}

ToolResult map_environment_error(const env::EnvironmentError& error)
{
    ErrorCode code = ErrorCode::ExecutionFailed;
    std::string message = "Image could not be read";
    switch (error.kind()) {
    case env::EnvironmentErrorKind::InvalidArgument:
        code = ErrorCode::InvalidArguments;
        message = "Image path is invalid";
        break;
    case env::EnvironmentErrorKind::PermissionDenied:
        code = ErrorCode::PermissionDenied;
        message = "Image path is not permitted";
        break;
    case env::EnvironmentErrorKind::NotFound:
        code = ErrorCode::ResourceNotFound;
        message = "Image was not found";
        break;
    case env::EnvironmentErrorKind::ResourceUnavailable:
        code = ErrorCode::ResourceUnavailable;
        break;
    case env::EnvironmentErrorKind::ExecutionFailed:
        break;
    }

    return ToolResult::make_error(
        code,
        std::move(message),
        "/image_path"
    );
}

} // namespace

VisionAnalyzeTool::VisionAnalyzeTool(
    env::Environment& environment,
    llm::LLMClient& llm_client,
    std::string default_model
)
    : environment_(environment),
      llm_client_(llm_client),
      default_model_(std::move(default_model))
{
    if (default_model_.empty()) {
        throw ToolConfigError("VisionAnalyzeTool requires a default model");
    }
}

std::string_view VisionAnalyzeTool::name() const noexcept
{
    return "vision_analyze";
}

std::string VisionAnalyzeTool::description() const
{
    return "Analyzes a PNG or JPEG image through the configured vision model.";
}

nlohmann::json VisionAnalyzeTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"image_path", {{"type", "string"}}},
            {"prompt", {{"type", "string"}}},
            {"model", {{"type", "string"}}}
        }},
        {"required", nlohmann::json::array({"image_path"})},
        {"additionalProperties", false}
    };
}

ToolResult VisionAnalyzeTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Arguments must be an object",
            "/"
        );
    }

    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "image_path" &&
            iterator.key() != "prompt" &&
            iterator.key() != "model") {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    const auto path_iterator = arguments.find("image_path");
    if (path_iterator == arguments.end() ||
        !path_iterator->is_string() ||
        path_iterator->get_ref<const std::string&>().empty()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Image path is required and must be a non-empty string",
            "/image_path"
        );
    }
    const std::string& image_path =
        path_iterator->get_ref<const std::string&>();
    if (!detail::is_valid_utf8(image_path)) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Image path must be valid UTF-8",
            "/image_path"
        );
    }

    std::string prompt(default_prompt);
    const auto prompt_iterator = arguments.find("prompt");
    if (prompt_iterator != arguments.end()) {
        if (!prompt_iterator->is_string()) {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Prompt must be a string",
                "/prompt"
            );
        }
        prompt = prompt_iterator->get<std::string>();
        if (!detail::is_valid_utf8(prompt)) {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Prompt must be valid UTF-8",
                "/prompt"
            );
        }
    }

    std::string model = default_model_;
    const auto model_iterator = arguments.find("model");
    if (model_iterator != arguments.end()) {
        if (!model_iterator->is_string() ||
            model_iterator->get_ref<const std::string&>().empty()) {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Model must be a non-empty string",
                "/model"
            );
        }
        model = model_iterator->get<std::string>();
        if (!detail::is_valid_utf8(model)) {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Model must be valid UTF-8",
                "/model"
            );
        }
    }

    std::vector<std::byte> image_bytes;
    try {
        image_bytes = environment_.read_binary(image_path);
    }
    catch (const env::EnvironmentError& error) {
        return map_environment_error(error);
    }

    if (image_bytes.size() > max_image_size_bytes) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Image exceeds the 10 MiB size limit",
            "/image_path"
        );
    }

    const ByteSpan image_span{image_bytes};
    if (!is_png(image_span) && !is_jpeg(image_span)) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Image must contain a supported PNG or JPEG image",
            "/image_path"
        );
    }

    llm::Message user_message{
        llm::MessageRole::User,
        {
            llm::TextContent{std::move(prompt)},
            llm::ImageContent{encode_base64(image_span)}
        },
        {},
        std::nullopt,
        std::nullopt
    };
    llm::ChatRequest request;
    request.messages.push_back(std::move(user_message));
    request.model = std::move(model);

    try {
        const llm::ChatResponse response = llm_client_.chat(request);
        std::string analysis;
        bool has_text = false;
        for (const auto& part : response.message.content) {
            if (const auto* text = std::get_if<llm::TextContent>(&part)) {
                has_text = true;
                analysis += text->text;
            }
        }
        if (!has_text || analysis.empty()) {
            return ToolResult::make_error(
                ErrorCode::ExecutionFailed,
                "Vision model returned no analysis"
            );
        }
        return ToolResult::make_success({
            {"analysis", std::move(analysis)}
        });
    }
    catch (const llm::TimeoutError&) {
        return ToolResult::make_error(
            ErrorCode::Timeout,
            "Vision analysis timed out"
        );
    }
    catch (const llm::ConnectionError&) {
        return ToolResult::make_error(
            ErrorCode::ResourceUnavailable,
            "Vision service is unavailable"
        );
    }
    catch (const llm::ApiError&) {
        return ToolResult::make_error(
            ErrorCode::ResourceUnavailable,
            "Vision service could not process the image"
        );
    }
    catch (const llm::ResponseParseError&) {
        return ToolResult::make_error(
            ErrorCode::ExecutionFailed,
            "Vision service returned an invalid response"
        );
    }
    catch (const llm::InvalidRequestError&) {
        return ToolResult::make_error(
            ErrorCode::ExecutionFailed,
            "Vision request could not be processed"
        );
    }
    catch (const llm::LLMError&) {
        return ToolResult::make_error(
            ErrorCode::ResourceUnavailable,
            "Vision service is unavailable"
        );
    }
}

} // namespace ogk::tools
