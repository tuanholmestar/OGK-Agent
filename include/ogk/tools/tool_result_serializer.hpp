#pragma once

#include <ogk/tools/tool_result.hpp>

#include <cstddef>
#include <stdexcept>
#include <string>

namespace ogk::tools {

class ToolResultSerializationError final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class ToolResultSerializer final {
public:
    static constexpr std::size_t max_serialized_bytes = 8U * 1024U;

    [[nodiscard]]
    static std::string serialize(const ToolResult& result);
};

} // namespace ogk::tools
