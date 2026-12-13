#include <ogk/harness/trajectory.hpp>
#include <ogk/harness/task_definition.hpp>

#include <cmath>
#include <fstream>
#include <new>
#include <stdexcept>
#include <utility>

namespace ogk::harness {
namespace {

using Json = nlohmann::json;

Json optional_string(const std::optional<std::string>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

Json optional_long_long(const std::optional<long long>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

template <typename T>
Json optional_scalar(const std::optional<T>& value) {
    return value.has_value() ? Json(*value) : Json(nullptr);
}

ToolResultStatus classify_serialized_result(const std::string& serialized) {
    try {
        const Json parsed = Json::parse(serialized);
        if (!parsed.is_object()) {
            return ToolResultStatus::Failed;
        }
        const auto success_it = parsed.find("success");
        if (success_it == parsed.end() || !success_it->is_boolean()) {
            return ToolResultStatus::Failed;
        }
        if (success_it->get<bool>()) {
            return ToolResultStatus::Executed;
        }
        const auto error_it = parsed.find("error");
        if (error_it != parsed.end() && error_it->is_object()) {
            const auto code_it = error_it->find("code");
            if (code_it != error_it->end() && code_it->is_string()) {
                const std::string code = code_it->get<std::string>();
                if (code == "PERMISSION_DENIED" || code == "PermissionDenied") {
                    return ToolResultStatus::Blocked;
                }
            }
        }
        return ToolResultStatus::Failed;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return ToolResultStatus::Failed;
    }
}

Json evaluation_to_json(const std::optional<EvaluationResult>& evaluation) {
    if (!evaluation.has_value()) {
        return Json(nullptr);
    }
    Json result = Json::object();
    result["status"] = to_string(evaluation->status);
    result["message"] = evaluation->message;
    if (evaluation->score.has_value() && std::isfinite(*evaluation->score)) {
        result["score"] = *evaluation->score;
    } else {
        result["score"] = nullptr;
    }
    return result;
}

} // namespace

std::string to_string(ToolResultStatus status) {
    switch (status) {
        case ToolResultStatus::Executed:
            return "executed";
        case ToolResultStatus::Blocked:
            return "blocked";
        case ToolResultStatus::Failed:
            return "failed";
        case ToolResultStatus::NotExecuted:
            return "not_executed";
    }
    return "failed";
}

std::string termination_reason_to_string(ogk::agent::TerminationReason reason) {
    switch (reason) {
        case ogk::agent::TerminationReason::Completed:
            return "Completed";
        case ogk::agent::TerminationReason::MaxStepsReached:
            return "MaxStepsReached";
        case ogk::agent::TerminationReason::MaxToolCallsReached:
            return "MaxToolCallsReached";
        case ogk::agent::TerminationReason::LoopDetected:
            return "LoopDetected";
        case ogk::agent::TerminationReason::LLMError:
            return "LLMError";
        case ogk::agent::TerminationReason::RequestBuildError:
            return "RequestBuildError";
        case ogk::agent::TerminationReason::InvalidLLMResponse:
            return "InvalidLLMResponse";
        case ogk::agent::TerminationReason::ResponseTruncated:
            return "ResponseTruncated";
        case ogk::agent::TerminationReason::ToolExecutionError:
            return "ToolExecutionError";
        case ogk::agent::TerminationReason::SerializationError:
            return "SerializationError";
    }
    return "Completed";
}

void refresh_trajectory_token_total(Trajectory& trajectory) {
    if (trajectory.steps.empty()) {
        trajectory.total_tokens = std::nullopt;
        return;
    }
    long long total = 0;
    for (const auto& step : trajectory.steps) {
        if (!step.input_tokens.has_value() || !step.output_tokens.has_value()) {
            trajectory.total_tokens = std::nullopt;
            return;
        }
        total += *step.input_tokens + *step.output_tokens;
    }
    trajectory.total_tokens = total;
}

Json Trajectory::to_json() const {
    Json out = Json::object();
    out["schema_version"] = schema_version;
    out["task_id"] = task_id;
    out["model"] = model;
    out["success"] = success;
    out["termination_reason"] = optional_string(termination_reason);
    out["total_tokens"] = optional_long_long(total_tokens);
    out["total_time_ms"] = optional_long_long(total_time_ms);
    out["error"] = optional_string(error);

    Json steps_json = Json::array();
    for (const auto& step : steps) {
        Json step_json = Json::object();
        step_json["step_id"] = step.step_id;
        step_json["assistant_text"] = step.assistant_text;

        Json actions_json = Json::array();
        for (const auto& action : step.actions) {
            Json action_json = Json::object();
            action_json["tool_name"] = action.tool_name;
            action_json["arguments"] = action.arguments;
            actions_json.push_back(std::move(action_json));
        }
        step_json["actions"] = std::move(actions_json);

        Json results_json = Json::array();
        for (const auto& result : step.tool_results) {
            Json result_json = Json::object();
            result_json["tool_name"] = result.tool_name;
            result_json["serialized_result"] = optional_string(result.serialized_result);
            result_json["status"] = to_string(result.status);
            result_json["tool_latency_ms"] = optional_long_long(result.tool_latency_ms);
            results_json.push_back(std::move(result_json));
        }
        step_json["tool_results"] = std::move(results_json);

        step_json["input_tokens"] = optional_scalar(step.input_tokens);
        step_json["output_tokens"] = optional_scalar(step.output_tokens);
        step_json["llm_latency_ms"] = optional_long_long(step.llm_latency_ms);
        steps_json.push_back(std::move(step_json));
    }
    out["steps"] = std::move(steps_json);
    out["evaluation"] = evaluation_to_json(evaluation);
    return out;
}

std::string Trajectory::to_json_string() const {
    return to_json().dump(-1, ' ', false, Json::error_handler_t::replace);
}

void Trajectory::save_to_file(const std::filesystem::path& output_directory) const {
    if (!is_valid_workspace_id(task_id)) {
        throw std::invalid_argument("Invalid task id for trajectory filename: '" + task_id + "'");
    }
    std::error_code ec;
    std::filesystem::create_directories(output_directory, ec);
    if (ec) {
        throw std::runtime_error("Cannot create trajectory output directory '" +
                                 output_directory.string() + "': " + ec.message());
    }
    const std::filesystem::path file = output_directory / ("trajectory_" + task_id + ".json");
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("Cannot open trajectory file '" + file.string() + "'");
    }
    output << to_json_string();
    if (!output) {
        throw std::runtime_error("Failed to write trajectory file '" + file.string() + "'");
    }
}

TrajectoryCollector::TrajectoryCollector(std::string task_id, std::string model)
    : task_id_(std::move(task_id)), model_(std::move(model)) {}

void TrajectoryCollector::finalize_current_step() {
    if (!current_step_.has_value()) {
        return;
    }
    for (std::size_t i = current_step_->tool_results.size();
         i < current_step_->actions.size(); ++i) {
        ToolResultRecord missing;
        missing.tool_name = current_step_->actions[i].tool_name;
        missing.serialized_result = std::nullopt;
        missing.status = ToolResultStatus::NotExecuted;
        current_step_->tool_results.push_back(std::move(missing));
    }
    steps_.push_back(std::move(*current_step_));
    current_step_ = std::nullopt;
    tool_started_at_ = std::nullopt;
}

void TrajectoryCollector::on_event(const ogk::agent::AgentEvent& event) {
    using ogk::agent::AgentEventType;
    switch (event.type) {
        case AgentEventType::LlmResponseReceived: {
            finalize_current_step();
            StepRecord step;
            step.step_id = event.step_index;
            step.assistant_text = event.assistant_content;
            if (event.usage.has_value()) {
                step.input_tokens = event.usage->input_tokens;
                step.output_tokens = event.usage->output_tokens;
            }
            current_step_ = std::move(step);
            break;
        }
        case AgentEventType::ToolExecutionStarted: {
            if (!current_step_.has_value()) {
                StepRecord step;
                step.step_id = event.step_index;
                current_step_ = step;
            }
            if (event.tool_call.has_value()) {
                ToolActionRecord action;
                action.tool_name = event.tool_call->name;
                action.arguments = event.tool_call->arguments;
                current_step_->actions.push_back(std::move(action));
            }
            tool_started_at_ = std::chrono::steady_clock::now();
            break;
        }
        case AgentEventType::ToolExecutionCompleted: {
            if (!current_step_.has_value()) {
                StepRecord step;
                step.step_id = event.step_index;
                current_step_ = step;
            }
            ToolResultRecord record;
            if (event.tool_call.has_value()) {
                record.tool_name = event.tool_call->name;
            } else if (!current_step_->actions.empty()) {
                record.tool_name = current_step_->actions.back().tool_name;
            }
            record.serialized_result = event.serialized_tool_result;
            record.status = event.serialized_tool_result.has_value()
                ? classify_serialized_result(*event.serialized_tool_result)
                : ToolResultStatus::Failed;
            if (tool_started_at_.has_value()) {
                record.tool_latency_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - *tool_started_at_).count();
                tool_started_at_ = std::nullopt;
            }
            current_step_->tool_results.push_back(std::move(record));
            break;
        }
        case AgentEventType::LoopWarning:
            break;
        case AgentEventType::RunTerminated: {
            if (event.termination_reason.has_value()) {
                termination_reason_ =
                    termination_reason_to_string(*event.termination_reason);
            }
            break;
        }
    }
}

Trajectory TrajectoryCollector::trajectory() {
    finalize_current_step();
    Trajectory result;
    result.task_id = task_id_;
    result.model = model_;
    result.termination_reason = termination_reason_;
    result.steps = steps_;
    refresh_trajectory_token_total(result);
    return result;
}

} // namespace ogk::harness
