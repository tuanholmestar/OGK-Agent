#include <ogk/tools/clarify_tool.hpp>

#include <ogk/tools/tool_error.hpp>

#include <cstddef>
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

} // namespace

ClarifyTool::ClarifyTool(UserInteraction* interaction) noexcept
    : interaction_(interaction)
{}

std::string_view ClarifyTool::name() const noexcept
{
    return "clarify";
}

std::string ClarifyTool::description() const
{
    return "Asks the user for clarification through UserInteraction.";
}

nlohmann::json ClarifyTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"question", {
                {"type", "string"},
                {"minLength", 1}
            }},
            {"options", {
                {"type", "array"},
                {"items", {{"type", "string"}}},
                {"minItems", 0},
                {"maxItems", 10}
            }}
        }},
        {"required", nlohmann::json::array({"question"})},
        {"additionalProperties", false}
    };
}

ToolResult ClarifyTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return invalid_argument("Arguments must be an object", "");
    }

    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "question" && iterator.key() != "options") {
            return invalid_argument(
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    const auto question_iterator = arguments.find("question");
    if (question_iterator == arguments.end() ||
        !question_iterator->is_string()) {
        return invalid_argument(
            "Question is required and must be a string",
            "/question"
        );
    }
    const std::string& question =
        question_iterator->get_ref<const std::string&>();
    if (question.empty()) {
        return invalid_argument("Question must not be empty", "/question");
    }

    std::vector<std::string> options;
    const auto options_iterator = arguments.find("options");
    if (options_iterator != arguments.end()) {
        if (!options_iterator->is_array()) {
            return invalid_argument(
                "Options must be an array of strings",
                "/options"
            );
        }
        if (options_iterator->size() > 10) {
            return invalid_argument(
                "Options must contain at most 10 entries",
                "/options"
            );
        }
        options.reserve(options_iterator->size());
        for (std::size_t index = 0; index < options_iterator->size(); ++index) {
            const auto& option = (*options_iterator)[index];
            if (!option.is_string()) {
                return invalid_argument(
                    "Option must be a string",
                    "/options/" + std::to_string(index)
                );
            }
            options.push_back(option.get<std::string>());
        }
    }

    if (interaction_ == nullptr) {
        return ToolResult::make_error(
            ErrorCode::InteractionUnavailable,
            "No user interaction provider is available"
        );
    }

    const InteractionRequest request{question, std::move(options)};
    const InteractionResult response = interaction_->ask(request);
    switch (response.kind) {
    case InteractionKind::FreeText:
        return ToolResult::make_success({
            {"answer", response.answer},
            {"selected_option", nullptr},
            {"cancelled", false}
        });
    case InteractionKind::SelectedOption:
        if (!response.selected_option_index.has_value() ||
            *response.selected_option_index >= request.options.size()) {
            return ToolResult::make_error(
                ErrorCode::ExecutionFailed,
                "Interaction provider returned an invalid option selection"
            );
        }
        return ToolResult::make_success({
            {"answer", response.answer},
            {
                "selected_option",
                request.options[*response.selected_option_index]
            },
            {"cancelled", false}
        });
    case InteractionKind::Cancelled:
        return ToolResult::make_success({
            {"answer", response.answer},
            {"selected_option", nullptr},
            {"cancelled", true}
        });
    }

    return ToolResult::make_error(
        ErrorCode::ExecutionFailed,
        "Interaction provider returned an invalid result"
    );
}

} // namespace ogk::tools
