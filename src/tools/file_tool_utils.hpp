#pragma once

#include <ogk/env/environment.hpp>
#include <ogk/tools/tool_result.hpp>

#include <cstddef>
#include <string_view>

namespace ogk::tools::detail {

inline bool is_valid_utf8(std::string_view text) noexcept
{
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        if (lead <= 0x7f) {
            ++index;
            continue;
        }

        std::size_t continuation_count = 0;
        unsigned char second_minimum = 0x80;
        unsigned char second_maximum = 0xbf;

        if (lead >= 0xc2 && lead <= 0xdf) {
            continuation_count = 1;
        }
        else if (lead == 0xe0) {
            continuation_count = 2;
            second_minimum = 0xa0;
        }
        else if (lead >= 0xe1 && lead <= 0xec) {
            continuation_count = 2;
        }
        else if (lead == 0xed) {
            continuation_count = 2;
            second_maximum = 0x9f;
        }
        else if (lead >= 0xee && lead <= 0xef) {
            continuation_count = 2;
        }
        else if (lead == 0xf0) {
            continuation_count = 3;
            second_minimum = 0x90;
        }
        else if (lead >= 0xf1 && lead <= 0xf3) {
            continuation_count = 3;
        }
        else if (lead == 0xf4) {
            continuation_count = 3;
            second_maximum = 0x8f;
        }
        else {
            return false;
        }

        if (continuation_count > text.size() - index - 1) {
            return false;
        }

        const auto second =
            static_cast<unsigned char>(text[index + 1]);
        if (second < second_minimum || second > second_maximum) {
            return false;
        }

        for (std::size_t offset = 2;
             offset <= continuation_count;
             ++offset) {
            const auto byte =
                static_cast<unsigned char>(text[index + offset]);
            if (byte < 0x80 || byte > 0xbf) {
                return false;
            }
        }

        index += continuation_count + 1;
    }

    return true;
}

inline ToolResult map_file_environment_error(
    const env::EnvironmentError& error,
    bool reading
)
{
    ErrorCode code = ErrorCode::ExecutionFailed;
    switch (error.kind()) {
    case env::EnvironmentErrorKind::InvalidArgument:
        code = ErrorCode::InvalidArguments;
        break;
    case env::EnvironmentErrorKind::PermissionDenied:
        code = ErrorCode::PermissionDenied;
        break;
    case env::EnvironmentErrorKind::NotFound:
        code = reading
            ? ErrorCode::ResourceNotFound
            : ErrorCode::ExecutionFailed;
        break;
    case env::EnvironmentErrorKind::ResourceUnavailable:
    case env::EnvironmentErrorKind::ExecutionFailed:
        code = ErrorCode::ExecutionFailed;
        break;
    }

    return ToolResult::make_error(
        code,
        reading ? "File could not be read" : "File could not be written",
        "/path"
    );
}

} // namespace ogk::tools::detail
