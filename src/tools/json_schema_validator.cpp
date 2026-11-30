#include <ogk/tools/json_schema_validator.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ogk::tools {
namespace {

using Json = nlohmann::json;

constexpr std::size_t kMaximumSchemaDepth = 16;
constexpr std::size_t kMaximumArgumentsDepth = 32;

bool bytewise_less(std::string_view left, std::string_view right)
{
    const std::size_t common_size = std::min(left.size(), right.size());
    for (std::size_t index = 0; index < common_size; ++index) {
        const auto left_byte =
            static_cast<unsigned char>(left[index]);
        const auto right_byte =
            static_cast<unsigned char>(right[index]);

        if (left_byte != right_byte) {
            return left_byte < right_byte;
        }
    }

    return left.size() < right.size();
}

std::vector<std::string> sorted_keys(const Json& object)
{
    std::vector<std::string> keys;
    keys.reserve(object.size());
    for (auto iterator = object.begin(); iterator != object.end(); ++iterator) {
        keys.push_back(iterator.key());
    }

    std::sort(keys.begin(), keys.end(), bytewise_less);
    return keys;
}

std::string child_path(
    std::string_view parent,
    std::string_view segment
)
{
    std::string result(parent);
    result.push_back('/');
    for (const char character : segment) {
        if (character == '~') {
            result += "~0";
        }
        else if (character == '/') {
            result += "~1";
        }
        else {
            result.push_back(character);
        }
    }
    return result;
}

bool is_valid_utf8(std::string_view text)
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

std::size_t code_point_count(std::string_view text)
{
    std::size_t count = 0;
    for (const char character : text) {
        const auto byte = static_cast<unsigned char>(character);
        if ((byte & 0xc0) != 0x80) {
            ++count;
        }
    }
    return count;
}

bool is_integer(const Json& value)
{
    return value.type() == Json::value_t::number_integer ||
        value.type() == Json::value_t::number_unsigned;
}

bool is_finite_number(const Json& value)
{
    if (!value.is_number()) {
        return false;
    }
    return value.type() != Json::value_t::number_float ||
        std::isfinite(value.get<double>());
}

int compare_signed_to_unsigned(std::int64_t signed_value,
                               std::uint64_t unsigned_value)
{
    if (signed_value < 0) {
        return -1;
    }

    const auto nonnegative =
        static_cast<std::uint64_t>(signed_value);
    if (nonnegative < unsigned_value) {
        return -1;
    }
    if (nonnegative > unsigned_value) {
        return 1;
    }
    return 0;
}

int compare_signed_to_double(std::int64_t integer, double floating)
{
    if (floating == std::numeric_limits<double>::infinity()) {
        return -1;
    }
    if (floating == -std::numeric_limits<double>::infinity()) {
        return 1;
    }
    if (std::isnan(floating)) {
        return 1;
    }

    constexpr double kSignedMinimum = -0x1p63;
    constexpr double kSignedUpperBound = 0x1p63;
    if (floating < kSignedMinimum) {
        return 1;
    }
    if (floating >= kSignedUpperBound) {
        return -1;
    }

    double integral_part = 0.0;
    const double fractional_part =
        std::modf(floating, &integral_part);
    const auto truncated =
        static_cast<std::int64_t>(integral_part);

    if (integer < truncated) {
        return -1;
    }
    if (integer > truncated) {
        return 1;
    }
    if (fractional_part > 0.0) {
        return -1;
    }
    if (fractional_part < 0.0) {
        return 1;
    }
    return 0;
}

int compare_unsigned_to_double(std::uint64_t integer, double floating)
{
    if (floating == std::numeric_limits<double>::infinity()) {
        return -1;
    }
    if (floating == -std::numeric_limits<double>::infinity()) {
        return 1;
    }
    if (std::isnan(floating)) {
        return 1;
    }
    if (floating < 0.0) {
        return 1;
    }
    if (floating >= 0x1p64) {
        return -1;
    }

    double integral_part = 0.0;
    const double fractional_part =
        std::modf(floating, &integral_part);
    const auto truncated =
        static_cast<std::uint64_t>(integral_part);

    if (integer < truncated) {
        return -1;
    }
    if (integer > truncated) {
        return 1;
    }
    if (fractional_part > 0.0) {
        return -1;
    }
    if (fractional_part < 0.0) {
        return 1;
    }
    return 0;
}

int compare_numbers(const Json& left, const Json& right)
{
    const auto left_type = left.type();
    const auto right_type = right.type();

    const bool left_signed =
        left_type == Json::value_t::number_integer;
    const bool left_unsigned =
        left_type == Json::value_t::number_unsigned;
    const bool right_signed =
        right_type == Json::value_t::number_integer;
    const bool right_unsigned =
        right_type == Json::value_t::number_unsigned;

    if (left_signed && right_signed) {
        const auto lhs = left.get<std::int64_t>();
        const auto rhs = right.get<std::int64_t>();
        return lhs < rhs ? -1 : (lhs > rhs ? 1 : 0);
    }
    if (left_unsigned && right_unsigned) {
        const auto lhs = left.get<std::uint64_t>();
        const auto rhs = right.get<std::uint64_t>();
        return lhs < rhs ? -1 : (lhs > rhs ? 1 : 0);
    }
    if (left_signed && right_unsigned) {
        return compare_signed_to_unsigned(
            left.get<std::int64_t>(),
            right.get<std::uint64_t>()
        );
    }
    if (left_unsigned && right_signed) {
        return -compare_signed_to_unsigned(
            right.get<std::int64_t>(),
            left.get<std::uint64_t>()
        );
    }
    if (left_signed && right_type == Json::value_t::number_float) {
        return compare_signed_to_double(
            left.get<std::int64_t>(),
            right.get<double>()
        );
    }
    if (left_type == Json::value_t::number_float && right_signed) {
        return -compare_signed_to_double(
            right.get<std::int64_t>(),
            left.get<double>()
        );
    }
    if (left_unsigned && right_type == Json::value_t::number_float) {
        return compare_unsigned_to_double(
            left.get<std::uint64_t>(),
            right.get<double>()
        );
    }
    if (left_type == Json::value_t::number_float && right_unsigned) {
        return -compare_unsigned_to_double(
            right.get<std::uint64_t>(),
            left.get<double>()
        );
    }

    const double lhs = left.get<double>();
    const double rhs = right.get<double>();
    return lhs < rhs ? -1 : (lhs > rhs ? 1 : 0);
}

bool equal_integer_values(const Json& left, const Json& right)
{
    if (left.type() == Json::value_t::number_integer &&
        right.type() == Json::value_t::number_integer) {
        return left.get<std::int64_t>() ==
            right.get<std::int64_t>();
    }
    if (left.type() == Json::value_t::number_unsigned &&
        right.type() == Json::value_t::number_unsigned) {
        return left.get<std::uint64_t>() ==
            right.get<std::uint64_t>();
    }
    if (left.type() == Json::value_t::number_integer) {
        return compare_signed_to_unsigned(
            left.get<std::int64_t>(),
            right.get<std::uint64_t>()
        ) == 0;
    }
    return compare_signed_to_unsigned(
        right.get<std::int64_t>(),
        left.get<std::uint64_t>()
    ) == 0;
}

bool enum_equal(const Json& left, const Json& right)
{
    if (is_integer(left) && is_integer(right)) {
        return equal_integer_values(left, right);
    }

    if (left.type() != right.type()) {
        return false;
    }

    switch (left.type()) {
    case Json::value_t::null:
        return true;
    case Json::value_t::boolean:
        return left.get<bool>() == right.get<bool>();
    case Json::value_t::number_float:
        return left.get<double>() == right.get<double>();
    case Json::value_t::string:
        return left.get<std::string>() == right.get<std::string>();
    case Json::value_t::array:
        if (left.size() != right.size()) {
            return false;
        }
        for (std::size_t index = 0; index < left.size(); ++index) {
            if (!enum_equal(left[index], right[index])) {
                return false;
            }
        }
        return true;
    case Json::value_t::object:
        if (left.size() != right.size()) {
            return false;
        }
        for (auto iterator = left.begin(); iterator != left.end(); ++iterator) {
            const auto other = right.find(iterator.key());
            if (other == right.end() ||
                !enum_equal(iterator.value(), other.value())) {
                return false;
            }
        }
        return true;
    case Json::value_t::number_integer:
    case Json::value_t::number_unsigned:
    case Json::value_t::discarded:
    case Json::value_t::binary:
        return false;
    }
    return false;
}

bool cache_equal(const Json& left, const Json& right)
{
    if (left.type() != right.type()) {
        return false;
    }

    switch (left.type()) {
    case Json::value_t::null:
        return true;
    case Json::value_t::boolean:
        return left.get<bool>() == right.get<bool>();
    case Json::value_t::number_integer:
        return left.get<std::int64_t>() == right.get<std::int64_t>();
    case Json::value_t::number_unsigned:
        return left.get<std::uint64_t>() == right.get<std::uint64_t>();
    case Json::value_t::number_float:
        return left.get<double>() == right.get<double>();
    case Json::value_t::string:
        return left.get<std::string>() == right.get<std::string>();
    case Json::value_t::array:
        if (left.size() != right.size()) {
            return false;
        }
        for (std::size_t index = 0; index < left.size(); ++index) {
            if (!cache_equal(left[index], right[index])) {
                return false;
            }
        }
        return true;
    case Json::value_t::object:
        if (left.size() != right.size()) {
            return false;
        }
        for (auto iterator = left.begin(); iterator != left.end(); ++iterator) {
            const auto other = right.find(iterator.key());
            if (other == right.end() ||
                !cache_equal(iterator.value(), other.value())) {
                return false;
            }
        }
        return true;
    case Json::value_t::discarded:
    case Json::value_t::binary:
        return false;
    }
    return false;
}

bool is_supported_type(std::string_view type)
{
    return type == "object" ||
        type == "array" ||
        type == "string" ||
        type == "integer" ||
        type == "number" ||
        type == "boolean" ||
        type == "null";
}

bool is_supported_keyword(std::string_view keyword)
{
    return keyword == "type" ||
        keyword == "properties" ||
        keyword == "required" ||
        keyword == "enum" ||
        keyword == "additionalProperties" ||
        keyword == "items" ||
        keyword == "minimum" ||
        keyword == "maximum" ||
        keyword == "minLength" ||
        keyword == "maxLength" ||
        keyword == "minItems" ||
        keyword == "maxItems";
}

[[noreturn]]
void schema_error(std::string message)
{
    throw ToolConfigError(std::move(message));
}

std::uint64_t nonnegative_integer(
    const Json& value,
    std::string_view keyword
)
{
    if (value.type() == Json::value_t::number_unsigned) {
        return value.get<std::uint64_t>();
    }
    if (value.type() == Json::value_t::number_integer) {
        const auto integer = value.get<std::int64_t>();
        if (integer >= 0) {
            return static_cast<std::uint64_t>(integer);
        }
    }

    schema_error(
        std::string(keyword) +
        " must be a nonnegative JSON integer"
    );
}

void check_schema_tree(
    const Json& node,
    std::size_t depth,
    const std::string& path
)
{
    if (depth > kMaximumSchemaDepth) {
        schema_error("Schema exceeds maximum depth 16 at " + path);
    }

    if (node.is_string() &&
        !is_valid_utf8(node.get_ref<const std::string&>())) {
        schema_error("Schema string contains invalid UTF-8 at " + path);
    }

    if (node.is_object()) {
        const auto keys = sorted_keys(node);
        for (const std::string& key : keys) {
            if (!is_valid_utf8(key)) {
                schema_error(
                    "Schema object key contains invalid UTF-8 at " +
                    child_path(path, key)
                );
            }
        }
        for (const std::string& key : keys) {
            check_schema_tree(
                node.at(key),
                depth + 1,
                child_path(path, key)
            );
        }
    }
    else if (node.is_array()) {
        for (std::size_t index = 0; index < node.size(); ++index) {
            check_schema_tree(
                node[index],
                depth + 1,
                child_path(path, std::to_string(index))
            );
        }
    }
}

void validate_schema_node(const Json& schema, const std::string& path)
{
    if (!schema.is_object()) {
        schema_error("Schema node must be an object at " + path);
    }

    for (const std::string& key : sorted_keys(schema)) {
        if (!is_supported_keyword(key)) {
            schema_error("Unsupported schema keyword '" + key + "'");
        }
    }

    const auto type_iterator = schema.find("type");
    if (type_iterator == schema.end()) {
        schema_error("Schema node is missing type at " + path);
    }
    if (!type_iterator->is_string()) {
        schema_error("Schema type must be a string at " + path);
    }

    const std::string type = type_iterator->get<std::string>();
    if (!is_supported_type(type)) {
        schema_error("Unsupported schema type '" + type + "'");
    }

    const auto properties_iterator = schema.find("properties");
    if (properties_iterator != schema.end() &&
        !properties_iterator->is_object()) {
        schema_error("Schema properties must be an object at " + path);
    }

    const auto required_iterator = schema.find("required");
    std::vector<std::string> required_names;
    if (required_iterator != schema.end()) {
        if (!required_iterator->is_array()) {
            schema_error("Schema required must be an array at " + path);
        }
        required_names.reserve(required_iterator->size());
        for (const Json& required_name : *required_iterator) {
            if (!required_name.is_string()) {
                schema_error(
                    "Schema required entries must be strings at " + path
                );
            }
            required_names.push_back(required_name.get<std::string>());
        }
        std::sort(required_names.begin(), required_names.end(), bytewise_less);
        if (std::adjacent_find(required_names.begin(), required_names.end()) !=
            required_names.end()) {
            schema_error("Schema required contains duplicate names at " + path);
        }
        for (const std::string& required_name : required_names) {
            if (properties_iterator == schema.end() ||
                properties_iterator->find(required_name) ==
                    properties_iterator->end()) {
                schema_error(
                    "Required field '" + required_name +
                    "' is not declared in properties"
                );
            }
        }
    }

    const auto additional_iterator = schema.find("additionalProperties");
    if (additional_iterator != schema.end() &&
        !additional_iterator->is_boolean()) {
        schema_error(
            "Schema additionalProperties must be a boolean at " + path
        );
    }

    const auto items_iterator = schema.find("items");
    if (items_iterator != schema.end()) {
        validate_schema_node(
            *items_iterator,
            child_path(path, "items")
        );
    }

    const auto minimum_iterator = schema.find("minimum");
    const auto maximum_iterator = schema.find("maximum");
    if (minimum_iterator != schema.end() &&
        !is_finite_number(*minimum_iterator)) {
        schema_error("Schema minimum must be a finite JSON number at " + path);
    }
    if (maximum_iterator != schema.end() &&
        !is_finite_number(*maximum_iterator)) {
        schema_error("Schema maximum must be a finite JSON number at " + path);
    }
    if (minimum_iterator != schema.end() &&
        maximum_iterator != schema.end() &&
        compare_numbers(*minimum_iterator, *maximum_iterator) > 0) {
        schema_error("Schema minimum must not exceed maximum at " + path);
    }

    const auto min_length_iterator = schema.find("minLength");
    const auto max_length_iterator = schema.find("maxLength");
    if (min_length_iterator != schema.end()) {
        (void)nonnegative_integer(*min_length_iterator, "minLength");
    }
    if (max_length_iterator != schema.end()) {
        (void)nonnegative_integer(*max_length_iterator, "maxLength");
    }
    if (min_length_iterator != schema.end() &&
        max_length_iterator != schema.end() &&
        nonnegative_integer(*min_length_iterator, "minLength") >
            nonnegative_integer(*max_length_iterator, "maxLength")) {
        schema_error("Schema minLength must not exceed maxLength at " + path);
    }

    const auto min_items_iterator = schema.find("minItems");
    const auto max_items_iterator = schema.find("maxItems");
    if (min_items_iterator != schema.end()) {
        (void)nonnegative_integer(*min_items_iterator, "minItems");
    }
    if (max_items_iterator != schema.end()) {
        (void)nonnegative_integer(*max_items_iterator, "maxItems");
    }
    if (type == "array" && max_items_iterator == schema.end()) {
        schema_error("Array schema must define maxItems at " + path);
    }
    if (min_items_iterator != schema.end() &&
        max_items_iterator != schema.end() &&
        nonnegative_integer(*min_items_iterator, "minItems") >
            nonnegative_integer(*max_items_iterator, "maxItems")) {
        schema_error("Schema minItems must not exceed maxItems at " + path);
    }

    const auto enum_iterator = schema.find("enum");
    if (enum_iterator != schema.end()) {
        if (!enum_iterator->is_array() || enum_iterator->empty()) {
            schema_error("Schema enum must be a nonempty array at " + path);
        }
        for (const Json& value : *enum_iterator) {
            bool compatible = false;
            if (type == "object") {
                compatible = value.is_object();
            }
            else if (type == "array") {
                compatible = value.is_array();
            }
            else if (type == "string") {
                compatible = value.is_string();
            }
            else if (type == "integer") {
                compatible = is_integer(value);
            }
            else if (type == "number") {
                compatible = is_finite_number(value);
            }
            else if (type == "boolean") {
                compatible = value.is_boolean();
            }
            else if (type == "null") {
                compatible = value.is_null();
            }
            if (!compatible) {
                schema_error(
                    "Schema enum value does not match type '" + type +
                    "' at " + path
                );
            }
        }
    }

    if (type == "array" && max_items_iterator != schema.end()) {
        (void)nonnegative_integer(*max_items_iterator, "maxItems");
    }

    if (properties_iterator != schema.end()) {
        for (const std::string& key : sorted_keys(*properties_iterator)) {
            validate_schema_node(
                properties_iterator->at(key),
                child_path(child_path(path, "properties"), key)
            );
        }
    }
}

std::optional<ValidationError> current_node_utf8_error(
    const Json& node,
    const std::string& path
)
{
    if (node.is_string() &&
        !is_valid_utf8(node.get_ref<const std::string&>())) {
        return ValidationError{
            "String contains invalid UTF-8",
            path
        };
    }

    if (node.is_object()) {
        for (const std::string& key : sorted_keys(node)) {
            if (!is_valid_utf8(key)) {
                return ValidationError{
                    "Object key contains invalid UTF-8",
                    child_path(path, key)
                };
            }
        }
    }
    return std::nullopt;
}

std::optional<ValidationError> validate_unconstrained_tree(
    const Json& node,
    std::size_t depth,
    const std::string& path
)
{
    if (depth > kMaximumArgumentsDepth) {
        return ValidationError{
            "Arguments exceed maximum depth 32",
            path
        };
    }

    if (auto error = current_node_utf8_error(node, path)) {
        return error;
    }

    if (node.is_object()) {
        for (const std::string& key : sorted_keys(node)) {
            if (auto error = validate_unconstrained_tree(
                    node.at(key),
                    depth + 1,
                    child_path(path, key))) {
                return error;
            }
        }
    }
    else if (node.is_array()) {
        for (std::size_t index = 0; index < node.size(); ++index) {
            if (auto error = validate_unconstrained_tree(
                    node[index],
                    depth + 1,
                    child_path(path, std::to_string(index)))) {
                return error;
            }
        }
    }
    return std::nullopt;
}

bool matches_type(const Json& value, std::string_view type)
{
    if (type == "object") {
        return value.is_object();
    }
    if (type == "array") {
        return value.is_array();
    }
    if (type == "string") {
        return value.is_string();
    }
    if (type == "integer") {
        return is_integer(value);
    }
    if (type == "number") {
        return is_finite_number(value);
    }
    if (type == "boolean") {
        return value.is_boolean();
    }
    return type == "null" && value.is_null();
}

std::optional<ValidationError> validate_node(
    const Json& value,
    const Json& schema,
    std::size_t depth,
    const std::string& path
)
{
    if (depth > kMaximumArgumentsDepth) {
        return ValidationError{
            "Arguments exceed maximum depth 32",
            path
        };
    }

    if (auto error = current_node_utf8_error(value, path)) {
        return error;
    }

    const std::string type = schema.at("type").get<std::string>();
    if (!matches_type(value, type)) {
        return ValidationError{
            "Expected value of type '" + type + "'",
            path
        };
    }

    const auto enum_iterator = schema.find("enum");
    if (enum_iterator != schema.end()) {
        bool found = false;
        for (const Json& allowed_value : *enum_iterator) {
            if (enum_equal(value, allowed_value)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return ValidationError{
                "Value is not one of the allowed enum values",
                path
            };
        }
    }

    if (type == "string") {
        const std::size_t length =
            code_point_count(value.get_ref<const std::string&>());
        const auto min_iterator = schema.find("minLength");
        if (min_iterator != schema.end() &&
            std::cmp_less(
                length,
                nonnegative_integer(*min_iterator, "minLength"))) {
            return ValidationError{
                "String is shorter than minLength",
                path
            };
        }
        const auto max_iterator = schema.find("maxLength");
        if (max_iterator != schema.end() &&
            std::cmp_greater(
                length,
                nonnegative_integer(*max_iterator, "maxLength"))) {
            return ValidationError{
                "String exceeds maxLength",
                path
            };
        }
    }
    else if (type == "integer" || type == "number") {
        const auto minimum_iterator = schema.find("minimum");
        if (minimum_iterator != schema.end() &&
            compare_numbers(value, *minimum_iterator) < 0) {
            return ValidationError{
                "Number is below minimum",
                path
            };
        }
        const auto maximum_iterator = schema.find("maximum");
        if (maximum_iterator != schema.end() &&
            compare_numbers(value, *maximum_iterator) > 0) {
            return ValidationError{
                "Number exceeds maximum",
                path
            };
        }
    }
    else if (type == "array") {
        const auto min_iterator = schema.find("minItems");
        if (min_iterator != schema.end() &&
            std::cmp_less(
                value.size(),
                nonnegative_integer(*min_iterator, "minItems"))) {
            return ValidationError{
                "Array has fewer elements than minItems",
                path
            };
        }
        const auto max_iterator = schema.find("maxItems");
        if (max_iterator != schema.end() &&
            std::cmp_greater(
                value.size(),
                nonnegative_integer(*max_iterator, "maxItems"))) {
            return ValidationError{
                "Array exceeds maxItems",
                path
            };
        }
    }

    if (type == "object") {
        const auto properties_iterator = schema.find("properties");
        std::vector<std::string> required_names;
        const auto required_iterator = schema.find("required");
        if (required_iterator != schema.end()) {
            for (const Json& name : *required_iterator) {
                required_names.push_back(name.get<std::string>());
            }
            std::sort(required_names.begin(), required_names.end(), bytewise_less);
            for (const std::string& name : required_names) {
                if (!value.contains(name)) {
                    return ValidationError{
                        "Missing required field '" + name + "'",
                        child_path(path, name)
                    };
                }
            }
        }

        const bool allow_additional =
            schema.value("additionalProperties", true);
        const auto input_keys = sorted_keys(value);
        if (!allow_additional) {
            for (const std::string& key : input_keys) {
                if (properties_iterator == schema.end() ||
                    !properties_iterator->contains(key)) {
                    return ValidationError{
                        "Additional property '" + key + "' is not allowed",
                        child_path(path, key)
                    };
                }
            }
        }

        for (const std::string& key : input_keys) {
            const std::string property_path = child_path(path, key);
            if (properties_iterator != schema.end() &&
                properties_iterator->contains(key)) {
                if (auto error = validate_node(
                        value.at(key),
                        properties_iterator->at(key),
                        depth + 1,
                        property_path)) {
                    return error;
                }
            }
            else if (auto error = validate_unconstrained_tree(
                         value.at(key),
                         depth + 1,
                         property_path)) {
                return error;
            }
        }
    }
    else if (type == "array") {
        const auto items_iterator = schema.find("items");
        for (std::size_t index = 0; index < value.size(); ++index) {
            const std::string item_path =
                child_path(path, std::to_string(index));
            if (items_iterator != schema.end()) {
                if (auto error = validate_node(
                        value[index],
                        *items_iterator,
                        depth + 1,
                        item_path)) {
                    return error;
                }
            }
            else if (auto error = validate_unconstrained_tree(
                         value[index],
                         depth + 1,
                         item_path)) {
                return error;
            }
        }
    }

    return std::nullopt;
}

} // namespace

void JsonSchemaValidator::validate_schema(const nlohmann::json& schema) const
{
    check_schema_tree(schema, 0, "");
    validate_schema_node(schema, "");

    const auto cached = std::find_if(
        validated_schemas_.begin(),
        validated_schemas_.end(),
        [&schema](const Json& candidate)
        {
            return cache_equal(candidate, schema);
        }
    );
    if (cached == validated_schemas_.end()) {
        Json owned_schema(schema);
        validated_schemas_.push_back(std::move(owned_schema));
    }
}

std::optional<ValidationError> JsonSchemaValidator::validate(
    const nlohmann::json& arguments,
    const nlohmann::json& schema
) const
{
    const auto cached = std::find_if(
        validated_schemas_.begin(),
        validated_schemas_.end(),
        [&schema](const Json& candidate)
        {
            return cache_equal(candidate, schema);
        }
    );
    if (cached == validated_schemas_.end()) {
        throw ToolConfigError(
            "Schema must be validated before validating arguments"
        );
    }

    return validate_node(arguments, *cached, 0, "");
}

} // namespace ogk::tools
