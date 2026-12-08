#include <ogk/tools/calculator_tool.hpp>

#include <charconv>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace ogk::tools {
namespace {

enum class EvaluationError {
    invalid_expression,
    non_finite_result
};

class ParseFailure final {
public:
    explicit ParseFailure(EvaluationError error) noexcept
        : error_(error)
    {}

    EvaluationError error() const noexcept
    {
        return error_;
    }

private:
    EvaluationError error_;
};

std::optional<std::size_t> utf8_code_point_count(std::string_view text)
{
    std::size_t count = 0;
    for (std::size_t index = 0; index < text.size(); ++count) {
        const auto first = static_cast<unsigned char>(text[index]);
        std::size_t length = 0;
        if (first <= 0x7f) {
            length = 1;
        }
        else if (first >= 0xc2 && first <= 0xdf) {
            length = 2;
        }
        else if (first >= 0xe0 && first <= 0xef) {
            length = 3;
        }
        else if (first >= 0xf0 && first <= 0xf4) {
            length = 4;
        }
        else {
            return std::nullopt;
        }

        if (index + length > text.size()) {
            return std::nullopt;
        }
        for (std::size_t offset = 1; offset < length; ++offset) {
            const auto continuation =
                static_cast<unsigned char>(text[index + offset]);
            if ((continuation & 0xc0) != 0x80) {
                return std::nullopt;
            }
        }
        if (length == 3) {
            const auto second =
                static_cast<unsigned char>(text[index + 1]);
            if ((first == 0xe0 && second < 0xa0) ||
                (first == 0xed && second >= 0xa0)) {
                return std::nullopt;
            }
        }
        if (length == 4) {
            const auto second =
                static_cast<unsigned char>(text[index + 1]);
            if ((first == 0xf0 && second < 0x90) ||
                (first == 0xf4 && second >= 0x90)) {
                return std::nullopt;
            }
        }
        index += length;
    }
    return count;
}

class Parser final {
public:
    explicit Parser(std::string_view expression) noexcept
        : expression_(expression)
    {}

    double evaluate()
    {
        const double result = parse_additive();
        skip_whitespace();
        if (position_ != expression_.size()) {
            fail(EvaluationError::invalid_expression);
        }
        return result;
    }

private:
    class DepthGuard final {
    public:
        explicit DepthGuard(Parser& parser)
            : parser_(parser)
        {
            if (parser_.depth_ >= 64) {
                fail(EvaluationError::invalid_expression);
            }
            ++parser_.depth_;
        }

        ~DepthGuard()
        {
            --parser_.depth_;
        }

        DepthGuard(const DepthGuard&) = delete;
        DepthGuard& operator=(const DepthGuard&) = delete;

    private:
        Parser& parser_;
    };

    [[noreturn]]
    static void fail(EvaluationError error)
    {
        throw ParseFailure(error);
    }

    void skip_whitespace() noexcept
    {
        while (position_ < expression_.size()) {
            const char character = expression_[position_];
            if (character != ' ' && character != '\t' &&
                character != '\n' && character != '\r') {
                break;
            }
            ++position_;
        }
    }

    bool consume(char expected) noexcept
    {
        skip_whitespace();
        if (position_ < expression_.size() &&
            expression_[position_] == expected) {
            ++position_;
            return true;
        }
        return false;
    }

    double parse_additive()
    {
        double result = parse_multiplicative();
        while (true) {
            if (consume('+')) {
                result = checked_result(result + parse_multiplicative());
            }
            else if (consume('-')) {
                result = checked_result(result - parse_multiplicative());
            }
            else {
                return result;
            }
        }
    }

    double parse_multiplicative()
    {
        double result = parse_unary();
        while (true) {
            if (consume('*')) {
                result = checked_result(result * parse_unary());
            }
            else if (consume('/')) {
                const double divisor = parse_unary();
                if (divisor == 0.0) {
                    fail(EvaluationError::invalid_expression);
                }
                result = checked_result(result / divisor);
            }
            else if (consume('%')) {
                const double divisor = parse_unary();
                if (std::trunc(result) != result ||
                    std::trunc(divisor) != divisor ||
                    divisor == 0.0) {
                    fail(EvaluationError::invalid_expression);
                }
                result = checked_result(std::fmod(result, divisor));
            }
            else {
                return result;
            }
        }
    }

    double parse_unary()
    {
        if (consume('+')) {
            const DepthGuard depth(*this);
            return parse_unary();
        }
        if (consume('-')) {
            const DepthGuard depth(*this);
            return checked_result(-parse_unary());
        }
        return parse_power();
    }

    double parse_power()
    {
        const double base = parse_primary();
        if (!consume('^')) {
            return base;
        }
        const DepthGuard depth(*this);
        return checked_result(std::pow(base, parse_unary()));
    }

    double parse_primary()
    {
        if (consume('(')) {
            const DepthGuard depth(*this);
            const double result = parse_additive();
            if (!consume(')')) {
                fail(EvaluationError::invalid_expression);
            }
            return result;
        }
        return parse_number();
    }

    double parse_number()
    {
        skip_whitespace();
        const std::size_t start = position_;
        bool has_digit = false;
        while (position_ < expression_.size() &&
               expression_[position_] >= '0' &&
               expression_[position_] <= '9') {
            has_digit = true;
            ++position_;
        }
        if (position_ < expression_.size() &&
            expression_[position_] == '.') {
            ++position_;
            while (position_ < expression_.size() &&
                   expression_[position_] >= '0' &&
                   expression_[position_] <= '9') {
                has_digit = true;
                ++position_;
            }
        }
        if (!has_digit) {
            fail(EvaluationError::invalid_expression);
        }
        if (position_ < expression_.size() &&
            (expression_[position_] == 'e' ||
             expression_[position_] == 'E')) {
            ++position_;
            if (position_ < expression_.size() &&
                (expression_[position_] == '+' ||
                 expression_[position_] == '-')) {
                ++position_;
            }
            const std::size_t exponent_start = position_;
            while (position_ < expression_.size() &&
                   expression_[position_] >= '0' &&
                   expression_[position_] <= '9') {
                ++position_;
            }
            if (position_ == exponent_start) {
                fail(EvaluationError::invalid_expression);
            }
        }

        double value = 0.0;
        const char* first = expression_.data() + start;
        const char* last = expression_.data() + position_;
        const auto conversion = std::from_chars(
            first,
            last,
            value,
            std::chars_format::general
        );
        if (conversion.ec == std::errc::result_out_of_range) {
            fail(EvaluationError::non_finite_result);
        }
        if (conversion.ec != std::errc{} || conversion.ptr != last) {
            fail(EvaluationError::invalid_expression);
        }
        return checked_result(value);
    }

    static double checked_result(double result)
    {
        if (!std::isfinite(result)) {
            fail(EvaluationError::non_finite_result);
        }
        return result;
    }

    std::string_view expression_;
    std::size_t position_ = 0;
    std::size_t depth_ = 0;
};

} // namespace

std::string_view CalculatorTool::name() const noexcept
{
    return "calculator";
}

std::string CalculatorTool::description() const
{
    return "Evaluates a mathematical expression.";
}

nlohmann::json CalculatorTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"expression", {
                {"type", "string"},
                {"minLength", 1},
                {"maxLength", 256}
            }}
        }},
        {"required", nlohmann::json::array({"expression"})},
        {"additionalProperties", false}
    };
}

ToolResult CalculatorTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Arguments must be an object",
            "/"
        );
    }
    const auto expression_iterator = arguments.find("expression");
    if (expression_iterator == arguments.end() ||
        !expression_iterator->is_string()) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Expression is required and must be a string",
            "/expression"
        );
    }
    const std::string& expression = expression_iterator->get_ref<const std::string&>();
    const auto code_points = utf8_code_point_count(expression);
    if (!code_points || *code_points == 0 || *code_points > 256) {
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Expression must contain between 1 and 256 Unicode code points",
            "/expression"
        );
    }
    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "expression") {
            return ToolResult::make_error(
                ErrorCode::InvalidArguments,
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    try {
        const double result = Parser(expression).evaluate();
        return ToolResult::make_success({{"result", result}});
    }
    catch (const ParseFailure& failure) {
        if (failure.error() == EvaluationError::non_finite_result) {
            return ToolResult::make_error(
                ErrorCode::ExecutionFailed,
                "Expression produced a non-finite result",
                "/expression"
            );
        }
        return ToolResult::make_error(
            ErrorCode::InvalidArguments,
            "Expression is malformed or contains an invalid operation",
            "/expression"
        );
    }
}

} // namespace ogk::tools
