#pragma once

#include <ogk/tools/tool.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ogk::tools {

class TodoListTool final : public Tool {
public:
    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    struct Task {
        std::int64_t id;
        std::string text;
        bool completed;
    };

    nlohmann::json to_json(const Task& task) const;

    std::vector<Task> tasks_;
    std::optional<std::int64_t> next_id_ = 1;
};

} // namespace ogk::tools
