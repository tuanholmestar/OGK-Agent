# OGK-Agent

A modular C++ AI agent framework using the Ollama API.

The project is developed incrementally, with clear boundaries between the
LLM Client, Tool System, Skill System, Agent Core, and Harness & Evaluation.

See [Architecture Overview](docs/architecture.md) for the approved
Architecture v1.0 boundaries and principles.

## Project Status

- [x] Repository and CMake Foundation
- [x] Phase 2: LLM Client & Infrastructure
- [x] Phase 3: Tool System & Skill System
- [x] Phase 4: Agent Core
- [x] Phase 5: Harness & Evaluation
- [ ] Phase 6: Integration & Benchmark

### Current implementation

Phase 2 provides:

- Generic `LLMClient` interface.
- Ollama API implementation through `OllamaClient`.
- Request, response, message, and tool-calling data models.
- Configuration and error handling.
- Unit tests and HTTP integration tests.
- GitHub Actions CI workflow.

Phase 5 provides the Harness & Evaluation layer (`ogk::harness`):
task definitions/loading, trajectory export (schema v1), keyword and
functional-DSL evaluators, `HarnessRunner`, and sequential `BatchRunner`
with summary metrics. See
[Phase 5 Design](docs/phase-5-design.md) and
[Phase 5 Handover](docs/phase-5-handover.md).

Phase 6 (in progress) adds the `ogk-core` benchmark dataset (11 tasks) and run
management (WP6.2), response predicates (`response_contains`,
`response_not_contains`, `response_equals`) for the functional-DSL
evaluator (WP6.3), the `ogk_compare` regression comparison tool (WP6.4)
for manifest/trajectory diffs and performance-threshold reporting between
two benchmark runs, and benchmark history persistence in SQLite with
historical/trend queries, a standalone HTML dashboard, and the
`ogk_history` CI/CD CLI (WP6.5). See [Phase 6 Design](docs/phase-6-design.md).
Optional benchmark example: build with `-DOGK_BUILD_EXAMPLES=ON` and run
`ogk_phase5_benchmark [tasks.json] [output_dir] [model]`; compare runs with
`ogk_compare <baseline_dir> <candidate_dir>` (exit 0 = no regression,
1 = regression, 2 = error); record and query run history with
`ogk_history import|list|show|trend|overview|dashboard` (exit 0 = success,
2 = invalid input, 3 = runtime/database error; `--format json` for CI).

## Requirements

- CMake 3.20 or newer
- C++23-compatible compiler
- libcurl
- nlohmann/json 3.11.3 or newer
- Python 3 for the integration-test mock server

The project uses C++23 as its main C++ standard.
C++26 P2741R3 is an optional extension verified independently with Clang 18;
it does not change the project-wide standard.

## Build

Configure the project:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
```

Build:

```sh
cmake --build build --parallel
```

## Run tests

CTest starts and stops the local mock Ollama server automatically:

```sh
ctest --test-dir build --output-on-failure
```

The test suite contains:

- `ogk_unit_tests`
- `ogk_agent_loop_tests`
- `ogk_loop_detector_tests`
- `ogk_harness_tests`
- `ogk_comparison_tests`
- `ogk_compare_cli_tests` (when examples are built)
- `ogk_history_tests`
- `ogk_history_cli_tests` (when examples are built)
- `ogk_memory_store_tests`
- `ogk_integration_tests`

The integration tests use a mock HTTP server. They do not require a running
Ollama model. Python 3 is required to run the integration-test server.

## Documentation

- [Architecture](docs/architecture.md)
- [Phase 2 Interface Specification](docs/phase-2-interface-spec.md)
- [Phase 2 Handover](docs/phase-2-handover.md)
- [Phase 5 Design](docs/phase-5-design.md)
- [Phase 5 Handover](docs/phase-5-handover.md)
