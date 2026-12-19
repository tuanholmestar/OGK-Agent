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

### WP7.5 / WP7.6 additions

WP7.5 added a second `LLMClient` implementation, `StrataClient`
(OpenAI-compatible Chat Completions), usable with Cerebras
(`qwen4-35b-a3b-balanced`) or a self-hosted Strata endpoint. See
[Cerebras Integration](docs/cerebras-integration.md) for the protocol,
configuration, supported features, and what is blocked/not verified.

WP7.6 hardened the benchmark evaluators: added `Blocked` evaluation status
(never counted as PASS), added tool-aware functional predicates
(`tool_called`, `tool_succeeded`) that require trajectory evidence, and upgraded
three dataset tasks (`calc-plain`, `write-read-back`, `memory-recall`) from
keyword-only to functional checks that require the relevant tool to have run.
Dataset version is now 1.1.0 (all 11 tasks and difficulty distribution preserved).

> Note on local execution: on some hosts, Windows Application Control (Device
> Guard, WinError 4551) can block execution of freshly built unsigned test
> binaries even though the build succeeds. GitHub Actions CI (Ubuntu) is the
> authoritative execution environment. See the handover report for details.

## Backend configuration

OGK-Agent talks to any backend that implements `LLMClient`. Today that is:

- **Ollama** (local, OpenAI-style `/api/chat` via `OllamaClient`), and
- **Strata / Cerebras** (OpenAI-compatible `/v1/chat/completions` via
  `StrataClient`). The Cerebras target model is `qwen4-35b-a3b-balanced`.

Environment variables (names are unified with the code):

| Variable | Purpose | Default |
|----------|---------|--------|
| `OGK_CEREBRAS_API_KEY` | API key read by `StrataClient` (its `api_key_env`) | (none; read from env only) |
| `OGK_CEREBRAS_BASE_URL` | Cerebras/OpenAI-compatible base URL or prefix (e.g. `https://api.cerebras.ai/v1`) | see docs |
| `OGK_CEREBRAS_MODEL` | Model id | `qwen4-35b-a3b-balanced` |
| `STRATA_API_KEY` | Alternative key name if you override `StrataClientConfig::api_key_env` | (none) |
| `OGK_OLLAMA_BASE_URL` | Ollama base URL | `http://localhost:11434` |
| `OGK_MODEL` | Model tag for Ollama/real tests | (none) |

> **Provider selection:** There is no provider factory or composition root that
> switches backend via `OGK_LLM_PROVIDER`. That variable is **not implemented**.
> To use a backend, construct the corresponding client (`OllamaClient` or
> `StrataClient`) in your own code / example and pass it to the agent. The
> `StrataClient` reads its key from the env var named by
> `StrataClientConfig::api_key_env` (default `OGK_CEREBRAS_API_KEY`; override to
> `STRATA_API_KEY` for self-hosted if you prefer).

Never hardcode or commit API keys. The clients read credentials from the
environment and never log them. See
[Cerebras Integration](docs/cerebras-integration.md) for the exact client config
struct and the BLOCKED live-testing status.

## Ollama configuration

Ollama remains supported via `OllamaClient`. Start a server (`ollama serve`), ensure
the model is installed (`ollama pull <model>`), and set `OGK_OLLAMA_BASE_URL` if
it is not `http://localhost:11434`. Real-model tests are opt-in.

## Run live model tests

Live provider tests require credentials and a reachable endpoint and are
opt-in. They are not part of normal CI. If no credential is available, the code
and mock tests still complete; live items are reported `BLOCKED`/`NOT RUN`. See
the handover report for the exact commands and for host Application Control
constraints that may block local execution of unsigned binaries (CI is authoritative).

## Requirements

- CMake 3.20 or newer
- C++23-compatible compiler (GCC, Clang, or MSVC)
- libcurl (development headers)
- SQLite3 (development headers)
- nlohmann/json 3.11.3 or newer
- Python 3 for the integration-test mock server

The project uses C++23 as its main C++ standard.
C++26 P2741R3 is an optional extension verified independently with Clang 18;
it does not change the project-wide standard. See
[C++26 testing](#c26-testing) below.

## Supported platforms

- Ubuntu 24.04 + GCC (primary Linux platform)
- Windows + MSYS2 UCRT64 + GCC (primary Windows platform)
- Windows + MSVC + vcpkg (additional validation, preserved in CI)

## Build — Ubuntu 24.04

Install dependencies:

```sh
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential \
  cmake \
  libcurl4-openssl-dev \
  libsqlite3-dev \
  nlohmann-json3-dev \
  libssl-dev \
  python3
```

Configure (Debug):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON
```

Build:

```sh
cmake --build build --parallel
```

## Build — Windows MSYS2 UCRT64 + GCC

Prerequisite: install [MSYS2](https://www.msys2.org/), then open the
**UCRT64** environment (`ucrt64` shell). Install required packages:

```sh
pacman -S mingw-w64-ucrt-x86_64-gcc \
          mingw-w64-ucrt-x86_64-cmake \
          mingw-w64-ucrt-x86_64-ninja \
          mingw-w64-ucrt-x86_64-curl \
          mingw-w64-ucrt-x86_64-sqlite3 \
          mingw-w64-ucrt-x86_64-nlohmann-json \
          python git
```

Configure (Debug) using the Ninja generator:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON
```

Build:

```sh
cmake --build build --parallel
```

Ensure `/ucrt64/bin` is on `PATH` when running the built executables and tests,
so the MSYS2 runtime and dependency DLLs (libcurl, SQLite, libwinpthread) are
discoverable. Linking alone does not prove an executable can run.

## Build — Windows MSVC + vcpkg

Additional validation platform. From a developer PowerShell with vcpkg
available:

```powershell
vcpkg install curl sqlite3 nlohmann-json --triplet x64-windows
cmake -S . -B build -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build --config Debug --parallel
```

This is distinct from Windows MSYS2 UCRT64 + GCC and is not a substitute for it.

## C++26 testing

No C++26 target is part of the standard build. The project-wide standard remains
C++23. The C++26 feature P2741R3 (user-generated `static_assert` messages) is
verified independently with a dedicated target that never links the framework
library and never changes the C++23 setting:

```sh
cmake -S . -B build-cpp26 \
  -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
  -DBUILD_TESTING=ON -DOGK_BUILD_CPP26_TEST=ON -DOGK_REQUIRE_CPP26_TEST=ON
cmake --build build-cpp26 --target ogk_cpp26_compile_test
ctest --test-dir build-cpp26 -R ogk_cpp26_compile_test --output-on-failure
```

The same check can be compiled directly:

```sh
clang++-18 -std=c++2c -Wall -Wextra -Wpedantic -pedantic-errors \
  -c tests/cpp26/p2741_static_assert.cpp -o p2741_static_assert.o
```

See [C++ standards compliance](docs/cpp-compliance.md) for the full
C++17/C++20/C++23/C++26 feature inventory.

## Run tests

CTest starts and stops the local mock Ollama server automatically for the
integration tests:

```sh
ctest --test-dir build --output-on-failure
```

On Windows MSYS2 UCRT64, make sure `/ucrt64/bin` is on `PATH` before running
ctest so dependency DLLs are found:

```sh
export PATH="/ucrt64/bin:$PATH"
ctest --test-dir build --output-on-failure
```

The test suite contains:

- `ogk_unit_tests`
- `ogk_agent_loop_tests`
- `ogk_loop_detector_tests`
- `ogk_exec_tool_tests`
- `ogk_harness_tests`
- `ogk_comparison_tests`
- `ogk_history_tests`
- `ogk_memory_store_tests`
- `ogk_integration_tests`
- `ogk_harness_integration_tests`
- `ogk_compare_cli_tests` (when examples are built)
- `ogk_history_cli_tests` (when examples are built)
- `ogk_native_environment_linux_tests` (Linux only)
- `ogk_native_environment_windows_tests` (Windows only)

The integration tests use a mock HTTP server. They do not require a running
Ollama model. Python 3 is required to run the integration-test server.

Platform-specific tests are not skipped or removed: the Linux NativeEnvironment
test runs only on Linux, and the Windows NativeEnvironment test runs only on
Windows.

## Documentation

- [Architecture](docs/architecture.md)
- [Phase 2 Interface Specification](docs/phase-2-interface-spec.md)
- [Phase 2 Handover](docs/phase-2-handover.md)
- [Phase 5 Design](docs/phase-5-design.md)
- [Phase 5 Handover](docs/phase-5-handover.md)
- [C++ Standards Compliance](docs/cpp-compliance.md)
