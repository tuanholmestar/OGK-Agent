#pragma once

#include <nlohmann/json.hpp>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ogk::harness {

enum class EvalType {
    Keyword,
    Functional
};

[[nodiscard]] std::string to_string(EvalType type);

[[nodiscard]] bool is_valid_workspace_id(std::string_view id);


struct TaskDefinition {
    std::string id;
    std::string description;
    std::string instruction;
    EvalType eval_type = EvalType::Functional;
    std::string eval_script;
    int max_steps = 10;

    [[nodiscard]] nlohmann::json to_json() const;
};

class TaskLoadError final : public std::runtime_error {
public:
    enum class Kind {
        ParseError,
        ValidationError,
        DuplicateId,
        IoError
    };

    TaskLoadError(Kind kind, const std::string& message)
        : std::runtime_error(message), kind_(kind) {}

    [[nodiscard]] Kind kind() const noexcept {
        return kind_;
    }

private:
    Kind kind_;
};

[[nodiscard]] EvalType parse_eval_type(std::string_view value);

class TaskLoader final {
public:
    [[nodiscard]] static std::vector<TaskDefinition> load_from_file(
        const std::filesystem::path& path
    );

    [[nodiscard]] static std::vector<TaskDefinition> load_from_json(
        const nlohmann::json& value
    );

    [[nodiscard]] static TaskDefinition parse_task(const nlohmann::json& value);
};

} // namespace ogk::harness
