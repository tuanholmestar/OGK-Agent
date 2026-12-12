#pragma once

#include <ogk/env/environment.hpp>

#include <optional>
#include <string>

namespace ogk::harness {

enum class EvaluationStatus {
    Pass,
    Fail,
    Error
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
};

} // namespace ogk::harness
