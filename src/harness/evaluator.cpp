#include <ogk/harness/evaluator.hpp>
#include <ogk/harness/trajectory.hpp>

#include <cctype>
#include <filesystem>
#include <memory>
#include <new>
#include <stdexcept>
#include <vector>

namespace ogk::harness {
namespace {

std::string trim(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::string fold_case(std::string_view text) {
    std::string folded;
    folded.reserve(text.size());
    for (const char ch : text) {
        folded.push_back(
            static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return folded;
}

class DslError final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Node {
    enum class Kind {
        FileExists,
        FileNotExists,
        FileContains,
        FileEquals,
        ResponseContains,
        ResponseNotContains,
        ResponseEquals,
        ToolCalled,
        ToolSucceeded,
        Not,
        And,
        Or
    };

    Kind kind = Kind::FileExists;
    std::string path;
    std::string argument;
    std::vector<std::unique_ptr<Node>> children;
};

class DslParser final {
public:
    explicit DslParser(std::string_view input) : input_(input) {}

    std::unique_ptr<Node> parse() {
        auto node = parse_or();
        skip_whitespace();
        if (pos_ != input_.size()) {
            fail("Unexpected trailing input");
        }
        return node;
    }

private:
    [[noreturn]] void fail(const std::string& message) const {
        throw DslError(message + " at offset " + std::to_string(pos_));
    }

    void skip_whitespace() {
        while (pos_ < input_.size() &&
               std::isspace(static_cast<unsigned char>(input_[pos_])) != 0) {
            ++pos_;
        }
    }

    bool consume(std::string_view token) {
        skip_whitespace();
        if (input_.substr(pos_, token.size()) == token) {
            pos_ += token.size();
            return true;
        }
        return false;
    }

    void expect(char ch) {
        skip_whitespace();
        if (pos_ >= input_.size() || input_[pos_] != ch) {
            fail(std::string("Expected '") + ch + "'");
        }
        ++pos_;
    }

    std::unique_ptr<Node> make_binary(Node::Kind kind,
                                      std::unique_ptr<Node> left,
                                      std::unique_ptr<Node> right) {
        auto node = std::make_unique<Node>();
        node->kind = kind;
        node->children.push_back(std::move(left));
        node->children.push_back(std::move(right));
        return node;
    }

    std::unique_ptr<Node> parse_or() {
        auto left = parse_and();
        while (consume("||")) {
            left = make_binary(Node::Kind::Or, std::move(left), parse_and());
        }
        return left;
    }

    std::unique_ptr<Node> parse_and() {
        auto left = parse_unary();
        while (consume("&&")) {
            left = make_binary(Node::Kind::And, std::move(left), parse_unary());
        }
        return left;
    }

    std::unique_ptr<Node> parse_unary() {
        skip_whitespace();
        if (pos_ < input_.size() && input_[pos_] == '!') {
            ++pos_;
            auto node = std::make_unique<Node>();
            node->kind = Node::Kind::Not;
            node->children.push_back(parse_unary());
            return node;
        }
        return parse_primary();
    }

    std::unique_ptr<Node> parse_primary() {
        skip_whitespace();
        if (pos_ < input_.size() && input_[pos_] == '(') {
            ++pos_;
            auto inner = parse_or();
            expect(')');
            return inner;
        }
        return parse_atom();
    }

    std::string parse_identifier() {
        skip_whitespace();
        const std::size_t start = pos_;
        while (pos_ < input_.size()) {
            const char ch = input_[pos_];
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '_') {
                ++pos_;
            } else {
                break;
            }
        }
        if (pos_ == start) {
            fail("Expected a function name");
        }
        return std::string(input_.substr(start, pos_ - start));
    }

    std::string parse_string_literal() {
        skip_whitespace();
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            fail("Expected a string literal");
        }
        ++pos_;
        std::string value;
        while (pos_ < input_.size()) {
            const char ch = input_[pos_++];
            if (ch == '"') {
                return value;
            }
            if (ch == '\\') {
                if (pos_ >= input_.size()) {
                    break;
                }
                const char esc = input_[pos_++];
                switch (esc) {
                    case '"': value.push_back('"'); break;
                    case '\\': value.push_back('\\'); break;
                    case '/': value.push_back('/'); break;
                    case 'n': value.push_back('\n'); break;
                    case 't': value.push_back('\t'); break;
                    case 'r': value.push_back('\r'); break;
                    default:
                        fail(std::string("Unsupported escape '\\") + esc + "'");
                }
            } else {
                value.push_back(ch);
            }
        }
        fail("Unterminated string literal");
    }

    std::unique_ptr<Node> parse_atom() {
        const std::string name = parse_identifier();

        Node::Kind kind;
        bool two_args = false;
        if (name == "file_exists") {
            kind = Node::Kind::FileExists;
        } else if (name == "file_not_exists") {
            kind = Node::Kind::FileNotExists;
        } else if (name == "file_contains") {
            kind = Node::Kind::FileContains;
            two_args = true;
        } else if (name == "file_equals") {
            kind = Node::Kind::FileEquals;
            two_args = true;
        } else if (name == "response_contains") {
            kind = Node::Kind::ResponseContains;
        } else if (name == "response_not_contains") {
            kind = Node::Kind::ResponseNotContains;
        } else if (name == "response_equals") {
            kind = Node::Kind::ResponseEquals;
        } else if (name == "tool_called") {
            kind = Node::Kind::ToolCalled;
            two_args = false;
        } else if (name == "tool_succeeded") {
            kind = Node::Kind::ToolSucceeded;
            two_args = false;
        } else {
            fail("Unsupported function '" + name + "'");
        }

        auto node = std::make_unique<Node>();
        node->kind = kind;
        expect('(');
        if (kind == Node::Kind::ResponseContains ||
            kind == Node::Kind::ResponseNotContains ||
            kind == Node::Kind::ResponseEquals ||
            kind == Node::Kind::ToolCalled ||
            kind == Node::Kind::ToolSucceeded) {
            node->argument = parse_string_literal();
        } else {
            node->path = parse_string_literal();
            if (two_args) {
                expect(',');
                node->argument = parse_string_literal();
            }
        }
        expect(')');
        return node;
    }

    std::string_view input_;
    std::size_t pos_ = 0;
};

void validate_workspace_path(const std::string& raw_path) {
    if (raw_path.empty()) {
        throw DslError("Path must not be empty");
    }
    const std::filesystem::path path(raw_path);
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
        throw DslError("Absolute paths are not allowed: '" + raw_path + "'");
    }
    const std::filesystem::path normalized = path.lexically_normal();
    for (const auto& part : normalized) {
        if (part == "..") {
            throw DslError("Path escapes the workspace: '" + raw_path + "'");
        }
    }
}

std::string escape_for_message(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size());
    for (const char ch : text) {
        switch (ch) {
            case '\\':
                escaped += "\\\\";
                break;
            case '"':
                escaped += "\\\"";
                break;
            case '\n':
                escaped += "\\n";
                break;
            case '\t':
                escaped += "\\t";
                break;
            case '\r':
                escaped += "\\r";
                break;
            default:
                escaped.push_back(ch);
                break;
        }
    }
    return escaped;
}

std::string_view response_predicate_name(Node::Kind kind) {
    switch (kind) {
        case Node::Kind::ResponseContains:
            return "response_contains";
        case Node::Kind::ResponseNotContains:
            return "response_not_contains";
        case Node::Kind::ResponseEquals:
            return "response_equals";
        case Node::Kind::ToolCalled:
            return "tool_called";
        case Node::Kind::ToolSucceeded:
            return "tool_succeeded";
        default:
            return "";
    }
}

std::string describe_node(const Node& node) {
    using Kind = Node::Kind;
    const auto quoted = [](const std::string& text) {
        return "\"" + escape_for_message(text) + "\"";
    };
    switch (node.kind) {
        case Kind::FileExists:
            return "file_exists(" + quoted(node.path) + ")";
        case Kind::FileNotExists:
            return "file_not_exists(" + quoted(node.path) + ")";
        case Kind::FileContains:
            return "file_contains(" + quoted(node.path) + ", " + quoted(node.argument) + ")";
        case Kind::FileEquals:
            return "file_equals(" + quoted(node.path) + ", " + quoted(node.argument) + ")";
        case Kind::ResponseContains:
        case Kind::ResponseNotContains:
        case Kind::ResponseEquals:
        case Kind::ToolCalled:
        case Kind::ToolSucceeded:
            return std::string(response_predicate_name(node.kind)) + "(" + quoted(node.argument) + ")";
        case Kind::Not: {
            const Node& child = *node.children.at(0);
            const std::string inner = describe_node(child);
            if (child.kind == Kind::And || child.kind == Kind::Or) {
                return "!(" + inner + ")";
            }
            return "!" + inner;
        }
        case Kind::And:
            return describe_node(*node.children.at(0)) + " && " + describe_node(*node.children.at(1));
        case Kind::Or:
            return describe_node(*node.children.at(0)) + " || " + describe_node(*node.children.at(1));
    }
    return "";
}

// Validates the whole parsed expression before any evaluation so that
// malformed branches cannot be hidden by short-circuiting. Returns true
// when the expression contains a file predicate and thus requires an
// Environment; response-only expressions do not.
bool validate_node(const Node& node) {
    using Kind = Node::Kind;
    switch (node.kind) {
        case Kind::And:
        case Kind::Or: {
            const bool left = validate_node(*node.children.at(0));
            const bool right = validate_node(*node.children.at(1));
            return left || right;
        }
        case Kind::Not:
            return validate_node(*node.children.at(0));
        case Kind::FileExists:
        case Kind::FileNotExists:
        case Kind::FileContains:
        case Kind::FileEquals:
            validate_workspace_path(node.path);
            return true;
        case Kind::ResponseContains:
        case Kind::ResponseNotContains:
        case Kind::ResponseEquals:
        case Kind::ToolCalled:
        case Kind::ToolSucceeded:
            if (node.argument.empty()) {
                throw DslError(std::string(response_predicate_name(node.kind)) +
                               " requires a non-empty argument");
            }
            return false;
    }
    return false;
}

bool trajectory_tool_succeeded(const Trajectory* trajectory, const std::string& name) {
    if (trajectory == nullptr) {
        return false;
    }
    for (const auto& step : trajectory->steps) {
        for (const auto& result : step.tool_results) {
            if (result.tool_name == name &&
                result.status == ToolResultStatus::Executed) {
                return true;
            }
        }
    }
    return false;
}

bool evaluate_node(const Node& node, const std::string& final_response,
                   ogk::env::Environment* environment,
                   const Trajectory* trajectory, std::string& failure) {
    using Kind = Node::Kind;
    if (node.kind == Kind::And) {
        if (!evaluate_node(*node.children.at(0), final_response, environment, trajectory, failure)) {
            return false;
        }
        return evaluate_node(*node.children.at(1), final_response, environment, trajectory, failure);
    }
    if (node.kind == Kind::Or) {
        std::string left_failure;
        if (evaluate_node(*node.children.at(0), final_response, environment, trajectory, left_failure)) {
            return true;
        }
        std::string right_failure;
        if (evaluate_node(*node.children.at(1), final_response, environment, trajectory, right_failure)) {
            return true;
        }
        failure = left_failure.empty() ? right_failure : left_failure;
        return false;
    }
    if (node.kind == Kind::Not) {
        std::string child_failure;
        if (evaluate_node(*node.children.at(0), final_response, environment, trajectory, child_failure)) {
            failure = "!(" + describe_node(*node.children.at(0)) + ")";
            return false;
        }
        return true;
    }

    bool result = false;
    switch (node.kind) {
        case Kind::ResponseContains:
            result = final_response.find(node.argument) != std::string::npos;
            break;
        case Kind::ResponseNotContains:
            result = final_response.find(node.argument) == std::string::npos;
            break;
        case Kind::ResponseEquals:
            result = final_response == node.argument;
            break;
        case Kind::ToolCalled: {
            bool called = false;
            if (trajectory == nullptr) {
                throw DslError(
                    "tool_called requires a Trajectory in the EvaluationContext");
            }
            for (const auto& step : trajectory->steps) {
                for (const auto& action : step.actions) {
                    if (action.tool_name == node.argument) {
                        called = true;
                    }
                }
            }
            result = called;
            break;
        }
        case Kind::ToolSucceeded: {
            if (trajectory == nullptr) {
                throw DslError(
                    "tool_succeeded requires a Trajectory in the EvaluationContext");
            }
            result = trajectory_tool_succeeded(trajectory, node.argument);
            break;
        }
        case Kind::FileExists:
        case Kind::FileNotExists:
        case Kind::FileContains:
        case Kind::FileEquals: {
            if (environment == nullptr) {
                throw DslError(
                    "Functional evaluation requires an Environment for file predicates");
            }
            std::string content;
            bool exists = true;
            try {
                content = environment->read_text(node.path);
            } catch (const ogk::env::EnvironmentError& error) {
                if (error.kind() == ogk::env::EnvironmentErrorKind::NotFound) {
                    exists = false;
                } else {
                    throw DslError("Cannot read '" + node.path + "': " + error.what());
                }
            }
            switch (node.kind) {
                case Kind::FileExists:
                    result = exists;
                    break;
                case Kind::FileNotExists:
                    result = !exists;
                    break;
                case Kind::FileContains:
                    result = exists && content.find(node.argument) != std::string::npos;
                    break;
                case Kind::FileEquals:
                    result = exists && content == node.argument;
                    break;
                default:
                    result = false;
                    break;
            }
            break;
        }
        default:
            result = false;
            break;
    }
    if (!result) {
        failure = describe_node(node);
    }
    return result;
}

EvaluationResult make_error(const std::string& message) {
    return EvaluationResult{EvaluationStatus::Error, message, std::nullopt};
}

} // namespace

std::string to_string(EvaluationStatus status) {
    switch (status) {
        case EvaluationStatus::Pass:
            return "PASS";
        case EvaluationStatus::Fail:
            return "FAIL";
        case EvaluationStatus::Error:
            return "ERROR";
        case EvaluationStatus::Blocked:
            return "BLOCKED";
    }
    return "ERROR";
}

EvaluationResult KeywordEvaluator::evaluate(
    const TaskDefinition& task,
    const EvaluationContext& context
) const {
    const std::string keyword = trim(task.eval_script);
    if (keyword.empty()) {
        return make_error("KeywordEvaluator requires a non-empty keyword in eval_script");
    }

    const bool found = case_sensitive_
        ? context.final_response.find(keyword) != std::string::npos
        : fold_case(context.final_response).find(fold_case(keyword)) != std::string::npos;

    if (found) {
        return EvaluationResult{EvaluationStatus::Pass,
                                "Keyword '" + keyword + "' found in final response", 1.0};
    }
    return EvaluationResult{EvaluationStatus::Fail,
                            "Keyword '" + keyword + "' not found in final response", 0.0};
}

EvaluationResult FunctionalEvaluator::evaluate(
    const TaskDefinition& task,
    const EvaluationContext& context
) const {
    if (trim(task.eval_script).empty()) {
        return make_error("FunctionalEvaluator requires a non-empty eval_script");
    }

    try {
        DslParser parser(task.eval_script);
        const auto ast = parser.parse();
        const bool needs_environment = validate_node(*ast);
        if (needs_environment && context.environment == nullptr) {
            return make_error(
                "FunctionalEvaluator requires an Environment for file predicates");
        }
        std::string failure;
        const bool passed =
            evaluate_node(*ast, context.final_response, context.environment,
                          context.trajectory, failure);
        if (passed) {
            return EvaluationResult{EvaluationStatus::Pass,
                                    "All functional checks passed", std::nullopt};
        }
        return EvaluationResult{EvaluationStatus::Fail,
                                failure.empty() ? "Functional checks failed"
                                                : "Functional check failed: " + failure,
                                std::nullopt};
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& error) {
        return make_error(std::string("Functional evaluation error: ") + error.what());
    }
}

std::unique_ptr<Evaluator> make_evaluator(EvalType type) {
    switch (type) {
        case EvalType::Keyword:
            return std::make_unique<KeywordEvaluator>();
        case EvalType::Functional:
            return std::make_unique<FunctionalEvaluator>();
    }
    return std::make_unique<FunctionalEvaluator>();
}

} // namespace ogk::harness
