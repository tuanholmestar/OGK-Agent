#pragma once

#include <ogk/tools/user_interaction.hpp>

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ogk::tools::testing {

class FakeUserInteraction final : public UserInteraction {
public:
    InteractionResult ask(const InteractionRequest& request) override
    {
        requests.push_back(request);
        if (throw_on_ask) {
            throw std::runtime_error("Private interaction provider details");
        }
        return result;
    }

    std::vector<InteractionRequest> requests;
    InteractionResult result{
        InteractionKind::FreeText,
        "User response",
        std::nullopt
    };
    bool throw_on_ask = false;
};

} // namespace ogk::tools::testing
