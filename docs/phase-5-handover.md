# Phase 5 Handover — Harness & Evaluation

Branch: `feature/phase5-harness-evaluation` (base `main` @ `0f76e46`)

## Delivered

- WP4.7: `std::bad_alloc` propagation fixes in `agent_loop.cpp`,
  `tool_registry.cpp`, `tool_result_serializer.cpp` + regression tests in
  `tests/agent_loop_tests.cpp`. Business-error mapping unchanged;
  `curl_http_client.cpp` C ABI `noexcept` callbacks intentionally retain
  `catch (...)`.
- WP5.2: `TaskDefinition` / `TaskLoader` / `TaskLoadError`
  (`include/ogk/harness/task_definition.hpp`).
- WP5.3: `Trajectory` schema v1 + `TrajectoryCollector`
  (`trajectory.hpp/.cpp`); `save_to_file` writes `trajectory_<id>.json`.
- WP5.4: `KeywordEvaluator`, `FunctionalEvaluator` DSL, `make_evaluator`
  (`evaluator.hpp/.cpp`, `evaluation.hpp`).
- WP5.5: `HarnessRunner` — isolated per-task workspace, fresh environment /
  memory store / AgentLoop, timing LLM decorator, collector observer
  (`harness_runner.hpp/.cpp`).
- WP5.6: `BatchRunner` + `BatchSummary` metrics, writes
  `trajectory_<id>.json` + `batch_summary.json` (`batch_runner.hpp/.cpp`).
- `tests/harness_tests.cpp` (`ogk_harness_tests`) registered in CTest.
- `examples/phase5_benchmark.cpp` (opt-in `-DOGK_BUILD_EXAMPLES=ON`).
- `docs/phase-5-design.md` (this design), README/architecture status updates.

## Verification

- Local full build: PASS (all targets incl. `ogk_harness_tests` and
  `ogk_phase5_benchmark`) with MSYS2 ucrt64 gcc/g++ 16.1, CMake/Ninja.
- Local test execution on the dev machine is blocked by Application Control
  (WinError 4551) — binaries cannot spawn; GitHub Actions Ubuntu CI is the
  authoritative `ctest` result. Do not treat local "0% passed" as a failure
  of the code.
- CI: `.github/workflows/ci.yml` (Ubuntu, `-DBUILD_TESTING=ON`, mock Ollama
  via `python3 tests/mock_server.py`).

## Known semantics / caveats

- `Trajectory.success` means evaluation PASS; `total_tokens` is `null` unless
  every step reports both token counts.
- LLM latency comes from the harness timing decorator (AgentLoop events
  report 0); tool latency from collector timestamps.
- Functional DSL paths are workspace-relative; `..` escapes are rejected.
- One `HarnessRunner`/`BatchRunner` run is sequential; parallel batch
  execution is a Phase 6 concern.

## Next (Phase 6)

- Integration & benchmark hardening: parallel batch, richer evaluators,
  regression comparison across runs/models.
