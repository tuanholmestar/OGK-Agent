#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace ogk::tools {

struct InteractionRequest {
    std::string question;
    std::vector<std::string> options;
};

enum class InteractionKind {
    FreeText,
    SelectedOption,
    Cancelled
};

struct InteractionResult {
    InteractionKind kind;
    std::string answer;
    std::optional<std::size_t> selected_option_index;
};

class UserInteraction {
public:
    virtual ~UserInteraction() = default;

    virtual InteractionResult ask(
        const InteractionRequest& request
    ) = 0;
};

} // namespace ogk::tools
