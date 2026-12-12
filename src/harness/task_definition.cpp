#include <ogk/harness/task_definition.hpp>

#include <fstream>
#include <new>
#include <set>
#include <sstream>
#include <utility>

namespace ogk::harness {

[[noreturn]] void fail_validation(const std::string& message) {
    throw TaskLoadError(TaskLoadError::Kind::ValidationError, message);
}

namespace {

bool is_reserved_windows_name(std::string_view name) {
    static const std::array<std::string_view, 22> reserved = {
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
    };
    std::string upper(name);
    for (char& ch : upper) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    for (const auto& r : reserved) {
        if (upper == r) {
            return true;
        }
    }
    return false;
}

} // namespace

bool is_valid_workspace_id(std::string_view id) {
    if (id.empty()) {
        return false;
    }
    if (id.size() > 255) {
        return false;
    }

    // Check all characters are in [A-Za-z0-9._-]
    for (const char ch : id) {
        const bool alnum = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                           (ch >= '0' && ch <= '9');
        if (!alnum && ch != '.' && ch != '_' && ch != '-') {
            return false;
        }
    }

    // Check not dot-only string
    bool all_dots = true;
    for (const char ch : id) {
        if (ch != '.') {
            all_dots = false;
            break;
        }
    }
    if (all_dots) {
        return false;
    }

    // Check last character is not a dot
    if (id.back() == '.') {
        return false;
    }

    // Check stem before first dot is not a reserved Windows name
    const auto dot_pos = id.find('.');
    std::string_view stem = (dot_pos == std::string_view::npos) ? id : id.substr(0, dot_pos);
    if (is_reserved_windows_name(stem)) {
        return false;
    }

    return true;
}

bool is_valid_task_id(std::string_view id) {
    return is_valid_workspace_id(id);
}

std::string required_string(const nlohmann::json& object, const char* field,
                            std::size_t index) {
    const auto it = object.find(field);
    if (it == object.end()) {
        fail_validation("Task at index " + std::to_string(index) +
                        " is missing required field '" + field + "'");
    }
    if (!it->is_string()) {
        fail_validation("Task field '" + std::string(field) + "' at index " +
                        std::to_string(index) + " must be a string");
    }
    return it->get<std::string>();
}

TaskDefinition parse_task_at(const nlohmann::json& value, std::size_t index);

std::vector<TaskDefinition> parse_task_list(const nlohmann::json& array) {
    std::vector<TaskDefinition> tasks;
    tasks.reserve(array.size());

    std::set<std::string> seen_ids;
    for (std::size_t i = 0; i < array.size(); ++i) {
        TaskDefinition task = parse_task_at(array[i], i);
        if (!seen_ids.insert(task.id).second) {
            throw TaskLoadError(TaskLoadError::Kind::DuplicateId,
                                "Duplicate task id '" + task.id + "'");
        }
        tasks.push_back(std::move(task));
    }
    return tasks;
}

TaskDefinition parse_task_at(const nlohmann::json& value, std::size_t index) {
    if (!value.is_object()) {
        fail_validation("Task at index " + std::to_string(index) +
                        " must be a JSON object");
    }

    TaskDefinition task;
    task.id = required_string(value, "id", index);
    if (!is_valid_task_id(task.id)) {
        fail_validation("Task id '" + task.id +
                        "' must be non-empty and contain only [A-Za-z0-9._-]");
    }

    task.description = required_string(value, "description", index);
    task.instruction = required_string(value, "instruction", index);
    if (task.instruction.empty()) {
        fail_validation("Task field 'instruction' must not be empty");
    }

    const std::string eval_type_text = required_string(value, "eval_type", index);
    task.eval_type = parse_eval_type(eval_type_text);
    task.eval_script = required_string(value, "eval_script", index);

    const auto it = value.find("max_steps");
    if (it == value.end()) {
        fail_validation("Task at index " + std::to_string(index) +
                        " is missing required field 'max_steps'");
    }
    if (!it->is_number_integer() && !it->is_number_unsigned()) {
        fail_validation("Task field 'max_steps' must be an integer");
    }
    const long long max_steps = it->get<long long>();
    if (max_steps <= 0 || max_steps > 1000000) {
        fail_validation("Task field 'max_steps' must be > 0");
    }
    task.max_steps = static_cast<int>(max_steps);

    return task;
}

std::string to_string(EvalType type) {
    switch (type) {
        case EvalType::Keyword:
            return "keyword";
        case EvalType::Functional:
            return "functional";
    }
    return "unknown";
}

EvalType parse_eval_type(std::string_view value) {
    if (value == "keyword") {
        return EvalType::Keyword;
    }
    if (value == "functional") {
        return EvalType::Functional;
    }
    fail_validation("Invalid eval_type '" + std::string(value) +
                    "' (expected 'keyword' or 'functional')");
}

TaskDefinition TaskLoader::parse_task(const nlohmann::json& value) {
    return parse_task_at(value, 0);
}

std::vector<TaskDefinition> TaskLoader::load_from_json(const nlohmann::json& value) {
    if (value.is_array()) {
        return parse_task_list(value);
    }
    if (value.is_object()) {
        const auto it = value.find("tasks");
        if (it != value.end()) {
            if (!it->is_array()) {
                fail_validation("Field 'tasks' must be an array");
            }
            return parse_task_list(*it);
        }
        return {parse_task(value)};
    }
    fail_validation("Task JSON must be an array, an object with 'tasks', or a single task object");
}

std::vector<TaskDefinition> TaskLoader::load_from_file(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) {
        throw TaskLoadError(TaskLoadError::Kind::IoError,
                            "Cannot open task file '" + path.string() + "'");
    }

    std::stringstream buffer;
    buffer << input.rdbuf();
    if (input.bad()) {
        throw TaskLoadError(TaskLoadError::Kind::IoError,
                            "Failed to read task file '" + path.string() + "'");
    }

    try {
        const nlohmann::json parsed = nlohmann::json::parse(buffer.str());
        return load_from_json(parsed);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const TaskLoadError&) {
        throw;
    } catch (const nlohmann::json::exception& error) {
        throw TaskLoadError(TaskLoadError::Kind::ParseError,
                            std::string("Invalid task JSON: ") + error.what());
    }
}

nlohmann::json TaskDefinition::to_json() const {
    nlohmann::json out = nlohmann::json::object();
    out["id"] = id;
    out["description"] = description;
    out["instruction"] = instruction;
    out["eval_type"] = to_string(eval_type);
    out["eval_script"] = eval_script;
    out["max_steps"] = max_steps;
    return out;
}

} // namespace ogk::harness

