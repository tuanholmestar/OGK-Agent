#pragma once

#include <ogk/env/environment.hpp>

#include <optional>
#include <string>

namespace ogk::harness {

class Trajectory;

enum class EvaluationStatus {
    Pass,
    Fail,
    Error,
    Blocked
};

[[nodiscard]] std::string to_string(EvaluationStatus status);

struct EvaluationResult {
    EvaluationStatus status = EvaluationStatus::Error;
    std::string message;
    std::optional<double> score;
};

struct EvaluationContext {
    std::string final_response;
    ogk::env::Environment* environment = nullptr;

    // Optional trajectory/tool-call evidence. When null, evaluators that need
    // tool-use evidence return Error (not PASS/FAIL) so they never silently
    // accept an answer that did not use a tool. Backwards-compatible: existing
    // callers that leave this null keep the prior behaviour for predicates
    // that do not require it.
    const Trajectory* trajectory = nullptr;
};

} // namespace ogk::harness
