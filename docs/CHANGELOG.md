# Changelog

All notable changes to OGK-Agent are recorded here. Format follows
Keep a Changelog conventions; this project does not yet claim a formal SemVer
release line.

## Unreleased / delivery line (post-WP7.9)

- Documentation cleanup and delivery audit:
  - Added `docs/development/IMPLEMENTATION_STATUS.md` and
    `docs/development/FINAL_AUDIT_REPORT.md` with requirement traceability
    and explicit PASS/BLOCKED/NOT RUN evidence.
  - Made `docs/CPP_STANDARD_COMPLIANCE.md` canonical; `docs/cpp-compliance.md`
    is now a compatibility redirect.
  - Added `docs/SECURITY.md`, `docs/CHANGELOG.md`,
    `docs/development/BUILD.md`, and `CONTRIBUTING.md`.
  - Expanded README with tool/skill lists, benchmark usage, live Strata
    checkpoints, and documentation links.
  - Added `__pycache__/` to `.gitignore`.
- Build quality: prefer non-deprecated `SQLite3::SQLite3`; removed dead
  `optional_string`; handled `EvaluationStatus::Blocked` in comparison ranking;
  copied JSON instead of referencing potentially temporary values; replaced
  deprecated `filesystem::u8path`; added default initializers/`(void)` casts
  to eliminate build warnings. Local GCC 16.1.0 build exits 0 with no warnings.
- Preserved the provided user document and all uncommitted changes; no force
  pushes and no merges into `main`.

## WP7.9 — CI path repair

- Fixed MSYS2/Ninja CTest passing Windows-style paths to POSIX Python and
  executables by converting script paths when the Python interpreter or
  `MSYSTEM` indicates MSYS2, and resolving executables in test wrappers.
- Result: cross-platform CI green (Ubuntu, Windows MSYS2 UCRT64 + GCC,
  Windows MSVC + vcpkg, C++26 Clang 18) on the WP7.9 commit.

## WP7.5–WP7.7 — Backend, evaluators, benchmark hardening

- Added `StrataClient` (OpenAI-compatible Chat Completions) with configurable
  base URL/model/path, environment-based API key, timeouts, response limits,
  and error mapping; added an opt-in live Cerebras test target.
- Hardened benchmark evaluators with explicit `Blocked` status,
  tool-aware predicates (`tool_called`, `tool_succeeded`), and functional
  checks for calculator/file/memory tasks.
- Dataset `ogk-core` v1.1.0: 11 tasks (5 easy, 4 medium, 2 hard) with
  functional evaluation criteria and max steps.

## Phase 6 — Benchmark and run management

- `ogk-core` dataset and `ogk_benchmark` batch runner with run manifests,
  per-task trajectories, batch summaries, JSON export, and workspace
  isolation.
- `ogk_compare` regression comparison with exit codes and JSON output.
- SQLite benchmark history, `ogk_history` CLI, trend queries, and a
  standalone HTML dashboard with sanitized outputs.

## Phase 5 — Harness and evaluation

- `HarnessRunner`, `BatchRunner`, `Trajectory`/`StepRecord`, keyword and
  functional-DSL evaluators, batch metrics, and trajectory JSON export.

## Phase 4 — Agent core

- ReAct `AgentLoop` with tool calling, conversation history, max steps/tool
  budget, loop detection, observer/step hooks, and graceful termination.

## Phase 3 — Tools and skills

- Tool registry/policy/result serialization; required tools (exec, read/write
  file, web search, memory save/search, calculator); extended tools (clarify,
  todo list, vision analysis); skill loader/selector/injector and three
  substantive skills.

## Phase 2 — LLM client and infrastructure

- Generic `LLMClient`, `OllamaClient`, `StrataClient`, HTTP infrastructure,
  chat models, tool-call models, configuration, and error handling.

## Phase 1 — Foundation

- CMake build system, C++23 baseline, independent C++26 P2741R3 verification,
  CI workflows, and repository structure.

## Security notes

- Secrets are read from environment variables and are not logged by the
  clients.
- Exec is argv-based with policy, environment allowlist, timeout, and output
  limits; it is not a complete sandbox. See `docs/SECURITY.md`.
- No API keys or credentials are recorded in this changelog.