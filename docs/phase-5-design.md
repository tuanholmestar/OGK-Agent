# Phase 5 Design — Harness & Evaluation

Branch: `feature/phase5-harness-evaluation`
Namespace: `ogk::harness` (`include/ogk/harness/`, `src/harness/`)
No changes to Phase 1–4 public APIs except WP4.7 (`std::bad_alloc` propagation).

## Components

| File | Role |
|---|---|
| `task_definition.hpp/.cpp` | `TaskDefinition{id, description, instruction, eval_type, eval_script, max_steps}`, `TaskLoader` (array / `{"tasks":[...]}` / single object), `TaskLoadError{ParseError, ValidationError, DuplicateId, IoError}`. Id validation rejects empty, `.`, `..`, and characters outside `[A-Za-z0-9._-]`. |
| `evaluation.hpp` | `EvaluationStatus{Pass, Fail, Error}`, `EvaluationResult{status, message, optional score}`, `EvaluationContext{final_response, Environment*}`. |
| `evaluator.hpp/.cpp` | `Evaluator` interface; `KeywordEvaluator` (case-insensitive by default, score 1.0/0.0); `FunctionalEvaluator` DSL; `make_evaluator(EvalType)`. |
| `trajectory.hpp/.cpp` | `ToolActionRecord`, `ToolResultRecord{executed/blocked/failed/not_executed}`, `StepRecord`, `Trajectory{schema_version=1}`, `to_json()`, `to_json_string()`, `save_to_file(dir)` → `trajectory_<task_id>.json`; `TrajectoryCollector` (`AgentObserver`). |
| `harness_runner.hpp/.cpp` | `HarnessConfig{model, workspace_root, skills_directory, agent_config, tool_allowlist}`, `HarnessRunner::run_task`. |
| `batch_runner.hpp/.cpp` | `BatchSummary`, `BatchResult`, `compute_batch_summary`, `batch_summary_to_json`, `BatchRunner::run(tasks, output_directory)`. |

## Functional DSL

Grammar (precedence: `!` > `&&` > `||`, parentheses supported):

```
expr := or
or   := and ("||" and)*
and  := unary ("&&" unary)*
unary:= "!" unary | primary
primary := "(" expr ")" | atom
atom := file_exists("path") | file_not_exists("path")
      | file_contains("path", "text") | file_equals("path", "text")
      | response_contains("text") | response_not_contains("text")
      | response_equals("text")
```

- String literals support escapes `\" \\ \/ \n \t \r`.
- Response predicates inspect `EvaluationContext::final_response` directly:
  exact, case-sensitive substring/equality checks with no trimming.
  Empty arguments are an evaluation ERROR. Response-only expressions work
  without an `Environment`; expressions containing file predicates require one.
- The whole expression is validated before evaluation (paths and empty
  arguments), so malformed branches are ERROR even if short-circuiting
  would skip them.
- Paths must be relative, non-empty, and must not escape the workspace
  (`..` after lexical normalization is rejected).
- Parse/evaluation problems return `EvaluationStatus::Error`, never throw
  (except `std::bad_alloc`, which always propagates).

## HarnessRunner

Per task, in order:

1. Validate task id; create isolated workspace `workspace_root/<task_id>`.
2. Fresh `NativeEnvironment(workspace)`, `SQLiteMemoryStore(<workspace>/memory.db)`.
3. Tools: Calculator, WriteFile, ReadFile, MemorySave, MemorySearch.
   (`ToolPolicy` denies tools not on its allowlist, so an empty
   `tool_allowlist` config allows exactly these; a non-empty config
   replaces the list.)
4. SkillLoader/Selector/Injector, `LoopDetector` (thresholds from `agent_config`),
   `ToolResultSerializer`, fresh `AgentLoop`.
5. `TrajectoryCollector` shared via `shared_ptr` + adapter observer
   (AgentLoop owns observers via `unique_ptr`).
6. LLM latency measured by a timing decorator around the injected `LLMClient`
   (AgentLoop events carry latency `0`); tool latency measured by the collector
   between Started/Completed events.
7. Run agent with `max_steps = task.max_steps`; evaluate with
   `make_evaluator(task.eval_type)`; evaluator exceptions become
   `EvaluationStatus::Error` (except `bad_alloc`).

Semantics:

- `Trajectory.success` == evaluation `PASS` (false when not evaluated / run failed).
- `total_tokens` is `null` unless every step has both input and output token counts.
- Agent-run exceptions are captured into `trajectory.error` +
  `evaluation = ERROR("Agent run failed: ...")`, `termination_reason = InfrastructureError`.
- `std::bad_alloc` always propagates out of `run_task`.

## BatchRunner & metrics

Sequential execution via one `HarnessRunner`; writes
`trajectory_<task_id>.json` per task plus `batch_summary.json`:

`total_tasks, passed, failed, errors, overall_success_rate`
(passed/total), `evaluable_success_rate` (passed/(passed+failed), null when the
denominator is 0), `average_task_time_ms`, `average_llm_latency_ms`,
`total_tokens` (null unless every trajectory reports tokens),
`tasks_with_token_usage`.

## WP4.7 — `std::bad_alloc` propagation

`std::bad_alloc` must never be swallowed as a business error. Added
`catch (const std::bad_alloc&) { throw; }` before `std::exception` handlers in:

- `src/agent/agent_loop.cpp` — `build_request`, `think()`, `execute_tool_call()`,
  serializer boundaries (agent remains reusable: `running_` is reset).
- `src/tools/tool_registry.cpp` — `ToolRegistry::execute`.
- `src/tools/tool_result_serializer.cpp` — `dump_compact`.
- Harness catch sites (`evaluator.cpp`, `trajectory.cpp`, `harness_runner.cpp`).

Deliberate exception: `src/infrastructure/curl_http_client.cpp` C ABI
`noexcept` callbacks keep `catch (...)` + `callback_failed = true`;
rethrowing there would call `std::terminate`.

Regression tests live in `tests/agent_loop_tests.cpp`
(`RegistryTestToolState::throw_bad_alloc`): LLM `bad_alloc`, `build_request`
`bad_alloc`, `execute_tool_call` `bad_alloc`, Tool `bad_alloc` through
`ToolRegistry::execute`.

## Tests

`tests/harness_tests.cpp` (`ogk_harness_tests`, registered with CTest) covers
TaskLoader shapes/validation/duplicates, Trajectory JSON + collector,
Keyword/Functional evaluators (incl. DSL operators, escapes, path escape),
HarnessRunner isolation/evaluation/error capture, BatchRunner files/metrics.

## Example

```sh
cmake -S . -B build -DOGK_BUILD_EXAMPLES=ON
cmake --build build --parallel
./build/ogk_phase5_benchmark [tasks.json] [output_dir] [model]
```

Without `tasks.json` it runs two built-in sample tasks against Ollama
(`OGK_MODEL`, `OGK_OLLAMA_BASE_URL` env overrides).
