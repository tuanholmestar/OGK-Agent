# OGK-Agent

A modular C++23 AI-agent framework with a generic LLM client layer, a
policy-aware tool system, a skill system, a ReAct agent loop, loop detection,
and a harness/evaluation/benchmark pipeline. It works with Ollama and with
OpenAI-compatible/Strata endpoints (including Cerebras/Qwen4 targets).

The project is developed incrementally with clear boundaries between the LLM
Client, Tool System, Skill System, Agent Core, Environment, and Harness &
Evaluation. See [Architecture Overview](docs/architecture.md) for the approved
Architecture v1.0 boundaries and principles.

## Project status

- [x] Repository and CMake foundation
- [x] Phase 2: LLM Client & Infrastructure
- [x] Phase 3: Tool System & Skill System
- [x] Phase 4: Agent Core
- [x] Phase 5: Harness & Evaluation
- [x] Phase 6: Benchmark & Run Management (mock/CI; live backend BLOCKED)
- [x] C++17/20/23 compliance and isolated C++26 P2741R3 verification
- [x] CI: Ubuntu GCC, Windows MSYS2 UCRT64 GCC, Windows MSVC+vcpkg, Clang 18 C++26
- [ ] Live Strata/Qwen4 integration and live benchmark (BLOCKED without credentials/endpoint)

Implementation and verification status, including the distinction between
mock/CI and live runs, is in
[`docs/development/IMPLEMENTATION_STATUS.md`](docs/development/IMPLEMENTATION_STATUS.md)
and [`docs/development/FINAL_AUDIT_REPORT.md`](docs/development/FINAL_AUDIT_REPORT.md).

### Current implementation

- Generic `LLMClient`, `OllamaClient`, and `StrataClient` (OpenAI-compatible
  Chat Completions) with request/response/tool-call/usage models, configuration,
  timeouts, response limits, HTTP/error mapping, and environment-based keys.
- Tool system with `ToolRegistry`, `ToolPolicy`, argument/schema validation,
  result serialization, and executable/file/web/memory/calculator tools, plus
  extended `clarify`, `todo_list`, and `vision_analyze` tools.
- Skill system with front-matter/Markdown loading, keyword/multi-skill
  selection, and prompt injection; three substantive skills.
- ReAct `AgentLoop` with tool calling, conversation history, max steps/tool
  budget, generic repeat and ping-pong loop detection, observers/step hooks,
  and graceful termination.
- Harness/evaluation: `HarnessRunner`, `BatchRunner`, `Step`/`Trajectory`,
  keyword and functional-DSL evaluators (including tool-verified predicates),
  JSON export, regression comparison, SQLite history, and a dashboard.
- Benchmark `ogk-core` v1.1.0 with 11 tasks (5 easy, 4 medium, 2 hard),
  `ogk_benchmark`, `ogk_compare`, and `ogk_history`.
- C++23 project standard with 6 C++17, 3 C++20, and 2 C++23 verified features;
  independent C++26 P2741R3 compile/run target and CI job. See
  [C++ standards compliance](docs/CPP_STANDARD_COMPLIANCE.md).

> Local note: on some hosts, Windows Application Control (Device Guard/WinError
> 4551) can block execution of freshly built unsigned test binaries even when
> the build succeeds. GitHub Actions CI is the authoritative execution
> environment. Build success and CI/test results are distinguished from local
> execution blocks in the status/audit docs.

## Tools

| Tool | Name | Purpose / notes |
|------|------|-----------------|
| ExecTool | `exec` | Runs a configured executable with an argument vector (no shell), policy/environment allowlist, timeout, output limits, workspace working directory. Not a complete sandbox. |
| ReadFileTool | `read_file` | Reads a file inside the Environment workspace root (relative paths only). |
| WriteFileTool | `write_file` | Writes a file inside the Environment workspace root. |
| WebSearchTool | `web_search` | Calls a configured search HTTP endpoint with timeouts/response limits and JSON/error handling; endpoint/API behavior depends on configuration. |
| MemorySaveTool | `memory_save` | Stores a fact in the SQLite memory store. |
| MemorySearchTool | `memory_search` | Searches the SQLite memory store. |
| CalculatorTool | `calculator` | Evaluates arithmetic expressions with validation. |
| ClarifyTool | `clarify` | Requests clarification/user interaction when needed. |
| TodoListTool | `todo_list` | Manages a todo/plan list for multi-step work. |
| VisionAnalyzeTool | `vision_analyze` | Analyzes image input/bytes when the backend/model supports it. |

Tool availability/permissions are controlled by the composition root and
`ToolPolicy` (allow/deny). `ExecTool` is not a complete sandbox; see
[SECURITY](docs/SECURITY.md) and the tool/environment documentation. Tool
executable allowlists, file workspace roots, and policy configuration are
deployment settings, not LLM arguments.

## Skills

| Skill | File | Use |
|-------|------|-----|
| file_management | `skills/file_management.md` | Safe read/write/transform workflow within the workspace. |
| problem_solving | `skills/problem_solving.md` | Reproduce, diagnose, make a minimal fix, and verify. |
| web_research | `skills/web_research.md` | Research/search workflow with source/evidence discipline. |

Skills are loaded from `skills/`, selected by keywords/metadata, and injected
into the system prompt by `SkillInjector`. Selection is keyword/front-matter
based (no embedding/semantic ranking).

## Backend configuration

OGK-Agent talks to any backend that implements `LLMClient`. Today that is:

- **Ollama** (local, `/api/chat` via `OllamaClient`).
- **Strata / Cerebras / any OpenAI-compatible** `/v1/chat/completions` endpoint
  via `StrataClient`. The current Cerebras default model is
  `qwen4-35b-a3b-balanced`; the prompt reference model ID is
  `smtek/Qwen4-35B-A3B:IQ4_XS` — set `OGK_CEREBRAS_MODEL` to use it if your
  endpoint exposes that ID.

Environment variables (names unified with the code):

| Variable | Purpose | Default |
|----------|---------|--------|
| `OGK_CEREBRAS_API_KEY` | API key read by `StrataClient` (default `api_key_env`) | (none; env only) |
| `OGK_CEREBRAS_BASE_URL` | Base URL/prefix for an OpenAI-compatible endpoint, e.g. `https://api.cerebras.ai/v1` | required by your configuration |
| `OGK_CEREBRAS_MODEL` | Model ID | `qwen4-35b-a3b-balanced` |
| `STRATA_API_KEY` | Alternative key name if you override `StrataClientConfig::api_key_env` | (none) |
| `OGK_OLLAMA_BASE_URL` | Ollama base URL | `http://localhost:11434` |
| `OGK_MODEL` | Model tag for Ollama/real tests | (none) |
| `OGK_REAL_CEREBRAS` | Enables the opt-in live Cerebras test | unset |
| `OGK_REAL_OLLAMA` | Enables the opt-in live Ollama test | unset |

> **Provider selection:** There is no provider factory or composition root that
> switches backends via `OGK_LLM_PROVIDER`. That variable is **not implemented**.
> Construct the corresponding client (`OllamaClient` or `StrataClient`) in your
> code/example and pass it to the agent. `StrataClient` reads its key from the
> env var named by `StrataClientConfig::api_key_env`
> (default `OGK_CEREBRAS_API_KEY`; override to `STRATA_API_KEY` for a
> self-hosted endpoint if you prefer).

Never hardcode or commit API keys. Clients read credentials from the environment
and never log them. See [Cerebras Integration](docs/cerebras-integration.md)
and [SECURITY](docs/SECURITY.md).

## Ollama configuration

Ollama remains supported via `OllamaClient`. Start a server (`ollama serve`),
ensure the model is installed (`ollama pull <model>`), and set
`OGK_OLLAMA_BASE_URL` if it is not `http://localhost:11434`. Real-model tests
are opt-in and runtime-skipped unless enabled.

## Live Strata / Qwen4 integration checkpoints

Live integration is opt-in and requires a reachable endpoint plus credentials.
It is not part of normal CI and must not be marked PASS unless actually run.

1. **Connectivity** — verify base URL, auth, model ID, request/response format,
   and HTTP status.
2. **Tool calling** — verify the model emits tool calls in the format the
   parser supports; check malformed/non-tool responses.
3. **ReAct** — ask for `25 * 4`; verify the model selects `calculator`, the
   agent executes it, the tool result is returned to history, and the final
   answer is `100`.
4. **Multi-tool** — verify a task requiring at least two sequential tools.
5. **Benchmark** — run the 11-task benchmark on the real model if available;
   record success rate, latency, token usage (only if provided), and failures.

If the endpoint/Kaggle workspace is offline: do not block coding; mark live
tests BLOCKED/NOT RUN. The mock/CI suite still validates the framework.

## Requirements

- CMake 3.20 or newer
- C++23-compatible compiler/standard library with required C++23 features
  (GCC 13+/libstdc++ 13+, recent MSVC, or Clang with a C++23-capable STL)
- libcurl (development headers)
- SQLite3 (development headers)
- nlohmann/json 3.11.3 or newer (system or pinned FetchContent fallback)
- Python 3 for integration-test mock server/CLI wrappers

The project uses C++23 as its main C++ standard. C++26 P2741R3 is an optional
extension verified independently with Clang 18; it does not change the
project-wide standard. See [C++26 testing](#c26-testing) and
[CPP_STANDARD_COMPLIANCE](docs/CPP_STANDARD_COMPLIANCE.md).

## Supported platforms

- Ubuntu 24.04 + GCC (primary Linux platform)
- Windows + MSYS2 UCRT64 + GCC (primary Windows platform)
- Windows + MSVC + vcpkg (additional validation)
- Clang 18 for the isolated C++26 verification job

## Build — Ubuntu 24.04

Install dependencies:

```sh
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build \
  libcurl4-openssl-dev libsqlite3-dev \
  nlohmann-json3-dev libssl-dev python3
```

Configure (Debug):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON
cmake --build build --parallel
```

See [docs/development/BUILD.md](docs/development/BUILD.md) for MSVC/vcpkg,
Clang, release, options, and troubleshooting.

## Build — Windows MSYS2 UCRT64 + GCC

Use the UCRT64 shell and install the toolchain/dependencies (curl, sqlite3,
nlohmann-json, python, ninja, git):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON
cmake --build build --parallel
export PATH="/ucrt64/bin:$PATH"
ctest --test-dir build --output-on-failure
```

Ensure `/ucrt64/bin` and dependency DLL directories are on `PATH`. On hosts
with Application Control, execution of freshly built unsigned binaries may be
blocked with `WinError 4551`; CI is authoritative.

## Build — Windows MSVC + vcpkg

```powershell
vcpkg install curl sqlite3 nlohmann-json --triplet x64-windows
cmake -S . -B build -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build --config Debug --parallel
ctest --test-dir build -C Debug --output-on-failure
```

This is distinct from MSYS2 UCRT64 + GCC and is not a substitute for it.

## C++26 testing

No C++26 target is part of the standard build. The project-wide standard
remains C++23. P2741R3 (user-generated `static_assert` messages) is verified
independently with a dedicated target that never links the framework library
and never changes the C++23 setting:

```sh
cmake -S . -B build-cpp26 \
  -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
  -DBUILD_TESTING=ON -DOGK_BUILD_CPP26_TEST=ON -DOGK_REQUIRE_CPP26_TEST=ON
cmake --build build-cpp26 --target ogk_cpp26_compile_test
ctest --test-dir build-cpp26 -R ogk_cpp26_compile_test --output-on-failure
```

Direct compile:

```sh
clang++-18 -std=c++2c -Wall -Wextra -Wpedantic -pedantic-errors \
  -c tests/cpp26/p2741_static_assert.cpp -o p2741_static_assert.o
```

See [C++ standards compliance](docs/CPP_STANDARD_COMPLIANCE.md) for the full
inventory and compatibility matrix.

## Run tests

CTest starts/stops the local mock Ollama server automatically for integration
tests:

```sh
ctest --test-dir build --output-on-failure
```

On Windows MSYS2 UCRT64, ensure `/ucrt64/bin` is on `PATH` first so dependency
DLLs are found.

The suite includes unit, agent-loop, loop-detector, exec-tool, harness,
comparison, history, memory-store, mock HTTP integration, harness HTTP
integration, platform-native environment, CLI (when examples are built), and
opt-in live targets (not run by default). Integration tests use a local mock
HTTP server and do not require a running Ollama model. Platform-specific tests
run on their respective OS; live tests skip (exit 77) unless explicitly
enabled.

## Benchmark

Build with examples enabled, then run the batch benchmark against a configured
backend (Ollama by default in the example; use a Strata-enabled example/client
for a Strata endpoint):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON
cmake --build build --parallel
./build/ogk_benchmark benchmarks/ogk-core/dataset.json <output_dir> <model>
```

Outputs include `run_manifest.json`, `batch_summary.json`, and
`trajectory_<task_id>.json`. Compare runs or inspect history:

```sh
./build/ogk_compare <baseline_dir> <candidate_dir> [--format json]
./build/ogk_history import <run_dir> --database ogk_history.db
./build/ogk_history trend --database ogk_history.db --format json
./build/ogk_history dashboard --database ogk_history.db --output dashboard.html
```

See [benchmarks/README.md](benchmarks/README.md) for schemas, exit codes,
thresholds, history/dashboard behavior, and the mock/local/live distinction.
Live benchmark success rates are not claimed unless a real backend run was
performed; the checked-in benchmark report records BLOCKED/NOT RUN.

## Documentation

- [Architecture](docs/architecture.md)
- [C++ Standards Compliance](docs/CPP_STANDARD_COMPLIANCE.md)
- [Build and Development Guide](docs/development/BUILD.md)
- [Implementation Status](docs/development/IMPLEMENTATION_STATUS.md)
- [Final Audit Report](docs/development/FINAL_AUDIT_REPORT.md)
- [Security](docs/SECURITY.md)
- [Changelog](docs/CHANGELOG.md)
- [Cerebras/Strata Integration](docs/cerebras-integration.md)
- [Benchmarks](benchmarks/README.md)
- [Diagrams](docs/diagrams/class-diagram.md), [agent run sequence](docs/diagrams/agent-run-sequence.md), [batch evaluation sequence](docs/diagrams/batch-evaluation-sequence.md), [component diagram](docs/diagrams/component-diagram.md)
- [ADRs](docs/adr/0001-architecture-v1.md), [CPP standard](docs/adr/0002-cpp-standard.md), [build system](docs/adr/0003-build-system.md)
- Phase interface/design/handover documents under `docs/`

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for branch/commit conventions, build/test
expectations, and the PR checklist.