#pragma once

#include <ogk/harness/evaluation.hpp>
#include <ogk/harness/task_definition.hpp>

#include <memory>

namespace ogk::harness {

class Evaluator {
public:
    virtual ~Evaluator() = default;

    [[nodiscard]] virtual EvaluationResult evaluate(
        const TaskDefinition& task,
        const EvaluationContext& context
    ) const = 0;
};

class KeywordEvaluator final : public Evaluator {
public:
    explicit KeywordEvaluator(bool case_sensitive = false)
        : case_sensitive_(case_sensitive) {}

    [[nodiscard]] EvaluationResult evaluate(
        const TaskDefinition& task,
        const EvaluationContext& context
    ) const override;

private:
    bool case_sensitive_ = false;
};

class FunctionalEvaluator final : public Evaluator {
public:
    [[nodiscard]] EvaluationResult evaluate(
        const TaskDefinition& task,
        const EvaluationContext& context
    ) const override;
};

[[nodiscard]] std::unique_ptr<Evaluator> make_evaluator(EvalType type);

} // namespace ogk::harness
