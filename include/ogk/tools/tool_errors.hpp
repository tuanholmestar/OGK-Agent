#pragma once

#include <stdexcept>
#include <string>
#include <utility>

namespace ogk::tools {

class ToolConfigError : public std::runtime_error {
public:
    explicit ToolConfigError(std::string message)
        : std::runtime_error(std::move(message)) {}
};

struct ValidationError {
    std::string message;
    std::string field_path;
};

} // namespace ogk::tools
