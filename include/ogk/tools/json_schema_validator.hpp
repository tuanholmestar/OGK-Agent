#pragma once

#include <ogk/tools/tool_errors.hpp>

#include <nlohmann/json.hpp>

#include <optional>
#include <vector>

namespace ogk::tools {

class JsonSchemaValidator {
public:
    void validate_schema(const nlohmann::json& schema) const;

    std::optional<ValidationError> validate(
        const nlohmann::json& arguments,
        const nlohmann::json& schema
    ) const;

private:
    mutable std::vector<nlohmann::json> validated_schemas_;
};

} // namespace ogk::tools
